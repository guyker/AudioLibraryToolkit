
#include "MediaConversionTask.h"

#include <algorithm>
#include <array>
#include <string>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <spdlog/spdlog.h>

#include "AppSettings.h"
#include "CommonUtils.h"
#include "FFmpeg.h"
#include "FFmpegRuntime.h"
#include "PlatformUtils.h"
#include "FlacMetadata.h"
#include "FlacTagEditor.h"
#include "JsonUtils.h"
#include "MediaTrack.h"
#include "Mp3TagMetadata.h"
#include "RunLogging.h"

namespace fs = std::filesystem;

namespace
{
std::mutex processLaunchMutex;

bool matchesExpectedSnapshot(const fs::path& path, const ConversionFileSnapshot& expected)
{
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return false;
    const auto size = fs::file_size(path, ec);
    if (ec || size != expected.sizeBytes) return false;
    const auto modified = fs::last_write_time(path, ec);
    return !ec && Jobs::FileTimeValue(modified) == expected.modifiedTicks;
}

class FFmpegProgressOutput
{
public:
    FFmpegProgressOutput(std::optional<double> duration, const MediaConversionTask::ProgressCallback& callback)
        : _duration(duration), _callback(callback) {}

    bool ConsumePictureHash(std::string_view line, std::map<int, std::string>& hashes)
    {
        constexpr std::string_view separator = ",v,SHA256=";
        const auto offset = line.find(separator);
        if (offset == std::string_view::npos) return false;
        int index = -1;
        const auto parsed = std::from_chars(line.data(), line.data() + offset, index);
        const auto hash = line.substr(offset + separator.size());
        if (parsed.ec != std::errc{} || parsed.ptr != line.data() + offset || index < 0 || hash.size() != 64 ||
            hash.find_first_not_of("0123456789abcdef") != std::string_view::npos ||
            !hashes.emplace(index, hash).second) {
            invalidPictureHashes = true;
        }
        return true;
    }

    bool invalidPictureHashes{ false };

    bool Consume(std::string_view line)
    {
        // Machine progress shares the capture pipe with diagnostics; consume only protocol keys.
        const auto separator = line.find('=');
        if (separator == std::string_view::npos) return false;
        const auto key = line.substr(0, separator);
        const auto value = line.substr(separator + 1);
        // Mux-wide out_time_us may be N/A for MP3s with attached pictures.
        if (key == "afc_audio_time") {
            double seconds = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                ReportTime(seconds);
            }
            return true;
        }
        if (key == "out_time_us") {
            std::int64_t microseconds = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), microseconds);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && microseconds >= 0) {
                ReportTime(static_cast<double>(microseconds) / 1000000.0);
            }
            return true;
        }
        if (key == "progress") {
            if (value == "end") {
                _fraction = 1.0;
                _reported = true;
                _lastReport = std::chrono::steady_clock::now();
                if (_callback) _callback(_fraction, "Encoding");
            }
            else if (value == "continue" && !_reported && _callback) _callback(std::nullopt, "Encoding");
            return value == "end" || value == "continue";
        }
        return key == "frame" || key == "fps" || key == "bitrate" || key == "total_size" ||
            key == "out_time_ms" || key == "out_time" || key == "dup_frames" ||
            key == "drop_frames" || key == "speed" ||
            (key.starts_with("stream_") && key.ends_with("_q"));
    }

private:
    void ReportTime(double seconds)
    {
        if (!_duration || !std::isfinite(*_duration) || *_duration <= 0 || !std::isfinite(seconds)) return;
        _fraction = (std::max)(_fraction, std::clamp(seconds / *_duration, 0.0, 1.0));
        const auto now = std::chrono::steady_clock::now();
        if (_reported && now - _lastReport < std::chrono::milliseconds(250)) return;
        if (_callback) _callback(_fraction, "Encoding");
        _lastReport = now;
        _reported = true;
    }

    std::optional<double> _duration;
    const MediaConversionTask::ProgressCallback& _callback;
    double _fraction{ 0 };
    bool _reported = false;
    std::chrono::steady_clock::time_point _lastReport{};
};

void logFFmpegOutput(std::string& pending, std::string_view chunk, const fs::path& source,
    FFmpegProgressOutput& progress, std::map<int, std::string>& pictureHashes)
{
    pending.append(chunk);
    std::size_t newline = 0;
    while ((newline = pending.find('\n')) != std::string::npos) {
        auto line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && !progress.ConsumePictureHash(line, pictureHashes) && !progress.Consume(line)) {
            RunLogging::RecordWarning(fmt::format("FFmpeg [{}]: {}", CommonUtils::path_to_utf8(source), line));
        }
    }
    constexpr std::size_t maxPendingBytes = 8192;
    while (pending.size() >= maxPendingBytes) {
        RunLogging::RecordWarning(fmt::format("FFmpeg [{}]: {}", CommonUtils::path_to_utf8(source),
            pending.substr(0, maxPendingBytes)));
        pending.erase(0, maxPendingBytes);
    }
}

void flushFFmpegOutput(std::string& pending, const fs::path& source, FFmpegProgressOutput& progress,
    std::map<int, std::string>& pictureHashes)
{
    if (!pending.empty() && pending.back() == '\r') pending.pop_back();
    if (!pending.empty() && !progress.ConsumePictureHash(pending, pictureHashes) && !progress.Consume(pending)) {
        RunLogging::RecordWarning(fmt::format("FFmpeg [{}]: {}", CommonUtils::path_to_utf8(source), pending));
    }
}

std::optional<int> parseInteger(const std::optional<std::string>& value)
{
    if (!value || value->empty()) {
        return std::nullopt;
    }

    int parsed = 0;
    const auto result = std::from_chars(value->data(), value->data() + value->size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value->data() + value->size()) {
        return std::nullopt;
    }
    return parsed;
}

// allowLossy: a lossy-target transcode of a lossy source; such codecs have no PCM bit depth to verify.
bool isAtLeastCDQuality(const fs::path& source, const FFprobeOutput& metadata, bool allowLossy)
{
    const auto audioStream = std::find_if(metadata.streams.begin(), metadata.streams.end(),
        [](const Stream& stream) {
            return stream.codec_type && *stream.codec_type == "audio";
        });
    if (audioStream == metadata.streams.end()) {
        spdlog::error("Cannot convert '{}': no readable audio stream was found.",
            CommonUtils::path_to_utf8(source));
        return false;
    }

    const auto sampleRate = parseInteger(audioStream->sample_rate);
    const bool isAac = audioStream->codec_name && *audioStream->codec_name == "aac";
    // DSD is 1-bit by definition; its resolution is the sample rate, not a PCM bit depth.
    const bool isDsd = audioStream->codec_name && audioStream->codec_name->rfind("dsd_", 0) == 0;
    const bool isLossy = allowLossy && audioStream->codec_name && !IsLosslessAudioCodec(*audioStream->codec_name);
    std::vector<std::string> issues;
    if (!sampleRate) {
        issues.emplace_back("sample rate could not be verified");
    }
    else if (*sampleRate < 44100) {
        issues.emplace_back("sample rate " + std::to_string(*sampleRate) + " Hz is below 44100 Hz");
    }
    if (!isAac && !isDsd && !isLossy) {
        const auto bitDepth = audioStream->bits_per_sample;
        if (!bitDepth) {
            issues.emplace_back("bit depth could not be verified");
        }
        else if (*bitDepth < 16) {
            issues.emplace_back("bit depth " + std::to_string(*bitDepth) + " is below 16-bit");
        }
    }

    if (issues.empty()) {
        if (isLossy && !isAac) {
            spdlog::warn("Lossy source '{}' ({}) is transcoded; the output cannot restore quality lost during the original encoding.",
                CommonUtils::path_to_utf8(source), *audioStream->codec_name);
        }
        if (isAac) {
            spdlog::warn("AAC source '{}' is lossy; conversion cannot restore quality lost during AAC encoding.",
                CommonUtils::path_to_utf8(source));
        }
        return true;
    }

    std::ostringstream reason;
    for (std::size_t i = 0; i < issues.size(); ++i) {
        if (i > 0) {
            reason << "; ";
        }
        reason << issues[i];
    }
    spdlog::error("Rejecting source '{}': {}. Conversion requires at least 16-bit audio at 44100 Hz.",
        CommonUtils::path_to_utf8(source), reason.str());
    return false;
}

fs::path sidecarPath(const fs::path& audio, MetadataSidecarFormat format)
{
    return FlacMetadata::SidecarPath(audio, format);
}

fs::path temporaryInputPath(fs::path audio)
{
    audio += ".input.flac";
    return audio;
}

bool installFile(const fs::path& temporary, const fs::path& target, bool overwrite)
{
    std::error_code ec;
#ifdef _WIN32
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (overwrite ? MOVEFILE_REPLACE_EXISTING : 0);
    const auto sourcePath = PlatformUtils::WindowsLongPath(temporary);
    const auto targetPath = PlatformUtils::WindowsLongPath(target);
    for (unsigned attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(sourcePath.c_str(), targetPath.c_str(), flags)) {
            return true;
        }
        const auto error = GetLastError();
        ec = std::error_code(static_cast<int>(error), std::system_category());
        // Windows also reports ACCESS_DENIED when replacing a destination held without delete sharing.
        if ((error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION &&
                error != ERROR_ACCESS_DENIED) || attempt == 5) break;
        if (attempt == 0) {
            spdlog::debug("Output '{}' is temporarily locked; retrying installation.",
                CommonUtils::path_to_utf8(target));
        }
        Sleep(50u << attempt);
    }
#else
    if (overwrite) {
        fs::rename(temporary, target, ec);
        if (!ec) {
            return true;
        }
    }
    else {
        fs::create_hard_link(temporary, target, ec);
        if (ec && ec != std::errc::file_exists) {
            std::error_code copyError;
            if (fs::copy_file(temporary, target, fs::copy_options::none, copyError)) {
                ec.clear();
            }
            else if (copyError) {
                ec = copyError;
            }
        }
        if (!ec) {
            fs::remove(temporary, ec);
            if (ec) {
                spdlog::warn("Installed output but cannot remove temporary '{}': {}",
                    CommonUtils::path_to_utf8(temporary), ec.message());
            }
            return true;
        }
    }
#endif
    spdlog::error("Cannot install '{}': {}", CommonUtils::path_to_utf8(target), ec.message());
    return false;
}

void removeTemporary(const fs::path& path)
{
    std::error_code ec;
    fs::remove(path, ec);
    if (ec) {
        spdlog::warn("Cannot remove temporary '{}': {}", CommonUtils::path_to_utf8(path), ec.message());
    }
}

void removeSidecars(const fs::path& audio, MetadataSidecarFormat format)
{
    for (const auto concrete : SidecarFormats(format)) removeTemporary(sidecarPath(audio, concrete));
}

std::string resamplerArguments(const ResamplerSettings& settings, int rate,
    std::optional<int> bits = std::nullopt)
{
    std::string value = "aresample=osr=" + std::to_string(rate);
    if (bits) value += std::string(":osf=") + (*bits == 16 ? "s16" : "s32");
    value += ":resampler=" + settings.Engine + ":dither_method=" + settings.DitherMethod +
        ":cutoff=" + std::to_string(settings.Cutoff);
    if (settings.Engine == "soxr") value += ":precision=" + std::to_string(settings.Precision);
    else value += ":filter_size=" + std::to_string(settings.FilterSize) +
        ":phase_shift=" + std::to_string(settings.PhaseShift) +
        ":linear_interp=" + std::to_string(settings.LinearInterpolation) +
        ":exact_rational=" + std::to_string(settings.ExactRational);
    return value;
}

int preservedOutputRate(int configuredRate, int fallbackRate, int sourceRate)
{
    if (configuredRate != 0) return configuredRate;
    return sourceRate == 44100 || sourceRate == 48000 ? sourceRate : fallbackRate;
}

constexpr int OpusSampleRate = 48000;

// Output sample rate of a lossy target for one source rate.
int lossyOutputRate(const ConversionOptions& options, int sourceRate)
{
    switch (options.target) {
    case AudioTarget::Opus: return OpusSampleRate;
    case AudioTarget::Aac:
        return preservedOutputRate(options.ffmpeg.Aac.SampleRateHz, options.ffmpeg.Aac.FallbackSampleRateHz, sourceRate);
    default:
        return preservedOutputRate(options.ffmpeg.Mp3.SampleRateHz, options.ffmpeg.Mp3.FallbackSampleRateHz, sourceRate);
    }
}

const ResamplerSettings& lossyResampler(const ConversionOptions& options)
{
    switch (options.target) {
    case AudioTarget::Opus: return options.ffmpeg.Opus.Resampler;
    case AudioTarget::Aac: return options.ffmpeg.Aac.Resampler;
    default: return options.ffmpeg.Mp3.Resampler;
    }
}

int targetBitrate(const ConversionOptions& options)
{
    if (options.bitrate > 0) return options.bitrate;
    return options.target == AudioTarget::Opus ? options.ffmpeg.Opus.BitrateKbps : options.ffmpeg.Aac.BitrateKbps;
}

void appendEncoderOptions(std::vector<std::string>& arguments, const std::map<std::string, int>& options)
{
    for (const auto& [key, value] : options)
        arguments.insert(arguments.end(), { "-" + key + ":a:0", std::to_string(value) });
}

constexpr int FlacMaxSampleRate = 655350;

bool isDsdCodec(const std::optional<std::string>& codec)
{
    return codec && codec->rfind("dsd_", 0) == 0;
}

int layoutChannelCount(const std::string& layout)
{
    static const std::map<std::string, int> counts{ { "mono", 1 }, { "stereo", 2 }, { "2.1", 3 }, { "3.0", 3 },
        { "3.1", 4 }, { "4.0", 4 }, { "quad", 4 }, { "4.1", 5 }, { "5.0", 5 }, { "5.1", 6 }, { "6.0", 6 },
        { "6.1", 7 }, { "7.0", 7 }, { "7.1", 8 } };
    const auto found = counts.find(layout);
    return found == counts.end() ? 0 : found->second;
}

// Highest rate of the source's 44.1 kHz or 48 kHz family (base * 2^k) that stays within `ceiling`. Other rates are
// capped. A family with no member under the ceiling also falls back to the cap.
int familySampleRate(int source, int ceiling)
{
    const int limit = (std::min)(source, ceiling);
    for (const int base : { 44100, 48000 }) {
        if (source % base != 0) continue;
        const int ratio = source / base;
        if ((ratio & (ratio - 1)) != 0) continue;
        if (base > limit) break;
        int rate = base;
        while (rate * 2 <= limit) rate *= 2;
        return rate;
    }
    return limit;
}

// The output format of one FLAC conversion, derived from the settings and the source's audio stream. Used for both
// the FFmpeg arguments and the verification of the converted file.
struct FlacTarget
{
    int sampleRate{ 0 };
    int bits{ 0 };
    int channels{ 0 };
    std::string relabelLayout{}; // Layout assigned to the source channels before any other processing.
    bool downmix{ false };
    bool hdcd{ false };
    bool deemphasis{ false };
};

std::optional<FlacTarget> planFlacTarget(const FlacFormatSettings& settings, const Stream& audio, std::string& error)
{
    const auto sourceRate = parseInteger(audio.sample_rate);
    if (!sourceRate || !audio.channels || *audio.channels < 1) {
        error = "the source sample rate or channel count is unknown";
        return std::nullopt;
    }
    const bool dsd = isDsdCodec(audio.codec_name);
    // keep-format only recompresses a FLAC source: its rate, depth and channels stay as they are.
    const bool keepFormat = settings.ExistingFlac == "keep-format" && audio.codec_name && *audio.codec_name == "flac";
    const auto& rateMode = keepFormat ? std::string("keep") : settings.SampleRateMode;
    const auto& depthMode = keepFormat ? std::string("keep") : settings.BitDepthMode;
    const int sourceBits = dsd ? 24 : audio.bits_per_sample.value_or(16);
    int normalizedBits = sourceBits <= 16 ? 16 : 24;

    FlacTarget target;
    target.channels = *audio.channels;
    if (!keepFormat && settings.Sources.Hdcd && !dsd && *sourceRate == 44100 && target.channels == 2 &&
        sourceBits == 16) {
        // HDCD carries 20 significant bits in a 16-bit stream.
        target.hdcd = true;
        normalizedBits = 24;
    }
    target.deemphasis = !keepFormat && settings.Sources.RemovePreEmphasis && !dsd && *sourceRate == 44100;

    int rate = *sourceRate;
    if (rateMode == "fixed") rate = settings.SampleRateHz;
    else if (rateMode == "cap") rate = (std::min)(*sourceRate, settings.SampleRateHz);
    else if (rateMode == "family") rate = familySampleRate(*sourceRate, settings.SampleRateHz);
    if (dsd && !keepFormat && settings.Sources.DsdSampleRateHz != 0) rate = settings.Sources.DsdSampleRateHz;
    while (rate > FlacMaxSampleRate) rate /= 2;
    target.sampleRate = rate;
    target.bits = depthMode == "fixed" ? settings.BitsPerSample
        : depthMode == "cap" ? (std::min)(normalizedBits, settings.BitsPerSample) : normalizedBits;

    std::string layout = audio.channel_layout.value_or("");
    if (!keepFormat && settings.Channels.AssumeLayout != "auto") {
        const auto& assumed = settings.Channels.AssumeLayout;
        if (layoutChannelCount(assumed) != target.channels) {
            spdlog::warn("Channels.AssumeLayout {} needs {} channels but the source has {}; its layout is left as is.",
                assumed, layoutChannelCount(assumed), target.channels);
        }
        else if (layout != assumed) {
            target.relabelLayout = assumed;
            layout = assumed;
        }
    }
    if (!keepFormat && settings.Channels.Downmix == "stereo" && target.channels > 2) {
        if (layout.empty() || layout.find("channels") != std::string::npos || layout.find("unspec") != std::string::npos) {
            error = "cannot downmix " + std::to_string(target.channels) +
                " channels with an unknown layout; set Channels.AssumeLayout";
            return std::nullopt;
        }
        target.downmix = true;
        target.channels = 2;
    }
    return target;
}

// copy-matching: a FLAC source that already has the target format, needs no filter and has no artwork work is copied
// as it is instead of being re-encoded.
bool canCopyFlac(const FlacFormatSettings& settings, const Stream& audio, const FlacTarget& target)
{
    return settings.ExistingFlac == "copy-matching" && audio.codec_name && *audio.codec_name == "flac" &&
        parseInteger(audio.sample_rate) == target.sampleRate && audio.bits_per_sample == target.bits &&
        audio.channels == target.channels && target.relabelLayout.empty() && !target.downmix && !target.hdcd &&
        !target.deemphasis && settings.Artwork.MaxSize == 0 && !settings.Artwork.FrontCoverOnly &&
        !settings.Artwork.EmbedFolderArt;
}

std::string flacFilter(const FlacFormatSettings& settings, const FlacTarget& target)
{
    std::vector<std::string> chain;
    if (!target.relabelLayout.empty()) chain.push_back("channelmap=channel_layout=" + target.relabelLayout);
    if (target.hdcd) chain.push_back("hdcd");
    if (target.deemphasis) chain.push_back("aemphasis=type=cd:mode=reproduction");
    if (settings.Sources.DsdLowPassHz > 0) chain.push_back(fmt::format("lowpass=f={}", settings.Sources.DsdLowPassHz));
    if (settings.Sources.DsdGainDb != 0) chain.push_back(fmt::format("volume={:.3f}dB", settings.Sources.DsdGainDb));
    auto resample = resamplerArguments(settings.Resampler, target.sampleRate, target.bits);
    if (target.downmix) {
        resample += fmt::format(":ochl=stereo:center_mix_level={:.6f}:surround_mix_level={:.6f}:lfe_mix_level={:.6f}",
            settings.Channels.CenterMixLevel, settings.Channels.SurroundMixLevel, settings.Channels.LfeMixLevel);
        if (settings.Channels.MatrixEncoding != "none") resample += ":matrix_encoding=" + settings.Channels.MatrixEncoding;
    }
    chain.push_back(std::move(resample));
    std::string filter;
    for (const auto& element : chain) filter += (filter.empty() ? "" : ",") + element;
    return filter;
}

struct FolderArt
{
    fs::path path;
    std::string codec;
    std::optional<int> width;
    std::optional<int> height;
};

bool isFrontCover(const Stream& stream)
{
    if (!stream.tags) return false;
    const auto comment = stream.tags->find("comment");
    return comment != stream.tags->end() &&
        JsonUtils::caseInsensitiveEquals(comment->second.c_str(), "Cover (front)");
}

bool hasAttachedPicture(const FFprobeOutput& metadata)
{
    return std::any_of(metadata.streams.begin(), metadata.streams.end(), [](const Stream& stream) {
        return stream.disposition && stream.disposition->attached_pic;
    });
}

std::string asciiLowerCopy(std::string text)
{
    for (auto& character : text) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    return text;
}

// The best cover/folder/front/albumart JPEG or PNG in the folder (read-only), or nothing.
std::optional<fs::path> findFolderArt(const fs::path& folder)
{
    static constexpr std::array<std::string_view, 4> names{ "cover", "folder", "front", "albumart" };
    static constexpr std::array<std::string_view, 3> extensions{ ".jpg", ".jpeg", ".png" };
    std::optional<fs::path> best;
    std::size_t bestRank = (std::numeric_limits<std::size_t>::max)();
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || entryError) continue;
        const auto stem = asciiLowerCopy(CommonUtils::path_to_utf8(it->path().stem()));
        const auto extension = asciiLowerCopy(CommonUtils::path_to_utf8(it->path().extension()));
        const auto name = std::find(names.begin(), names.end(), stem);
        const auto kind = std::find(extensions.begin(), extensions.end(), extension);
        if (name == names.end() || kind == extensions.end()) continue;
        const auto rank = static_cast<std::size_t>(name - names.begin()) * extensions.size() +
            static_cast<std::size_t>(kind - extensions.begin());
        if (rank < bestRank || (rank == bestRank && it->path().filename() < best->filename())) {
            bestRank = rank;
            best = it->path();
        }
    }
    return best;
}

std::vector<std::string> conversionArguments(const ConversionOptions& options,
    const FFprobeOutput& metadata, const FlacTarget* flacTarget, const FolderArt* folderArt,
    std::vector<std::string>& artworkReference, std::vector<int>& resizedStreams)
{
    std::vector<std::string> arguments{ "-map", "0:a:0" };
    std::vector<std::string> pictureCodecs;
    size_t mappedPictures = 0;
    // The Ogg muxer cannot carry attached pictures; Opus pictures are written by TagLib after encoding.
    const bool mapPictures = options.target != AudioTarget::Opus;
    const bool flacOutput = options.target == AudioTarget::Flac;
    const auto& flacArtwork = options.ffmpeg.Flac.Artwork;
    const int maxArtwork = flacOutput ? flacArtwork.MaxSize
        : options.target == AudioTarget::Mp3 ? options.ffmpeg.Mp3.MaxArtworkSize : 0;
    const int jpegQuality = flacOutput ? flacArtwork.JpegQuality : options.ffmpeg.Mp3.ArtworkJpegQuality;
    // Only oversized pictures are re-encoded; the rest keep their exact payload bytes.
    const auto addPicture = [&](const std::string& input, const std::string& codec,
        std::optional<int> width, std::optional<int> height, std::optional<int> sourceIndex) {
        arguments.insert(arguments.end(), { "-map", input });
        const auto output = std::to_string(mappedPictures++);
        if (maxArtwork > 0 && width && height && (*width > maxArtwork || *height > maxArtwork)) {
            const bool png = codec == "png";
            const auto size = std::to_string(maxArtwork);
            const auto appendResize = [&](std::vector<std::string>& args, const std::string& index) {
                args.insert(args.end(), { "-c:v:" + index, png ? "png" : "mjpeg",
                    "-filter:v:" + index, "scale=w=" + size + ":h=" + size +
                    ":force_original_aspect_ratio=decrease:flags=lanczos" + (png ? "" : ",format=yuvj420p") });
                if (!png) args.insert(args.end(), { "-q:v:" + index, std::to_string(jpegQuality) });
            };
            appendResize(pictureCodecs, output);
            if (sourceIndex) {
                // Encode the same input independently of the destination muxer.
                artworkReference.insert(artworkReference.end(), { "-map", input });
                appendResize(artworkReference, std::to_string(resizedStreams.size()));
                resizedStreams.push_back(*sourceIndex);
            }
            spdlog::info("Resizing embedded picture {}x{} to fit {} px.", *width, *height, maxArtwork);
        }
        else {
            pictureCodecs.insert(pictureCodecs.end(), { "-c:v:" + output, "copy" });
        }
        return output;
    };
    const auto embeddable = [&](const Stream& stream) {
        const auto& codec = stream.codec_name;
        // The MP4 cover atom carries only JPEG, PNG and BMP.
        return codec && (*codec == "mjpeg" || *codec == "png" || *codec == "bmp" ||
            (options.target != AudioTarget::Aac && (*codec == "gif" || *codec == "tiff" ||
                *codec == "webp" || *codec == "jpegxl")));
    };
    // FrontCoverOnly keeps the picture marked as the front cover, or else the first embeddable one.
    const Stream* onlyPicture = nullptr;
    if (flacOutput && flacArtwork.FrontCoverOnly) {
        for (const auto& stream : metadata.streams) {
            if (!stream.disposition || !stream.disposition->attached_pic || !embeddable(stream) || !stream.index) continue;
            if (onlyPicture == nullptr || (isFrontCover(stream) && !isFrontCover(*onlyPicture))) onlyPicture = &stream;
        }
    }
    for (const auto& stream : metadata.streams) {
        if (!stream.disposition || !stream.disposition->attached_pic || !mapPictures) {
            continue;
        }
        if (flacOutput && flacArtwork.FrontCoverOnly && &stream != onlyPicture) {
            spdlog::info("Dropping picture stream {}: only the front cover is embedded.", stream.index.value_or(-1));
            continue;
        }
        if (embeddable(stream)) {
            if (stream.index) {
                addPicture("0:" + std::to_string(*stream.index), *stream.codec_name, stream.width, stream.height, stream.index);
            }
            else {
                spdlog::warn("Picture stream has no index and cannot be mapped; original native FLAC pictures remain in the metadata sidecar.");
            }
        }
        else {
            spdlog::warn("Picture stream {} cannot be embedded; original native FLAC pictures remain in the metadata sidecar.",
                stream.index.value_or(-1));
        }
    }
    if (flacOutput && folderArt != nullptr && mappedPictures == 0) {
        const auto output = addPicture("1:0", folderArt->codec, folderArt->width, folderArt->height, std::nullopt);
        pictureCodecs.insert(pictureCodecs.end(), { "-disposition:v:" + output, "attached_pic",
            "-metadata:s:v:" + output, "comment=Cover (front)" });
        spdlog::info("Embedding folder artwork '{}'.", CommonUtils::path_to_utf8(folderArt->path.filename()));
    }
    arguments.insert(arguments.end(), { "-map_metadata", "0", "-map_chapters", "0" });
    arguments.insert(arguments.end(), pictureCodecs.begin(), pictureCodecs.end());
    if (options.target == AudioTarget::Flac) {
        const auto& profile = options.ffmpeg.Flac;
        // One filter chain: segmentArguments prepends the cue-track trim to the single -af value.
        arguments.insert(arguments.end(), {
            "-af", flacFilter(profile, *flacTarget),
            "-c:a", "flac", "-bits_per_raw_sample:a:0", std::to_string(flacTarget->bits) });
        if (profile.CompressionLevel >= 0)
            arguments.insert(arguments.end(), { "-compression_level:a:0", std::to_string(profile.CompressionLevel) });
        if (profile.Encoder.FrameSize > 0)
            arguments.insert(arguments.end(), { "-frame_size:a:0", std::to_string(profile.Encoder.FrameSize) });
        appendEncoderOptions(arguments, profile.ExtraEncoderOptions);
        // bitexact drops the FFmpeg version from the vendor string; the encoder field is removed explicitly.
        if (profile.Tags.EncoderTag == "remove")
            arguments.insert(arguments.end(), { "-fflags", "+bitexact", "-metadata", "encoder=" });
        return arguments;
    }
    const auto audio = std::find_if(metadata.streams.begin(), metadata.streams.end(),
        [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
    const auto rate = parseInteger(audio->sample_rate);
    const int targetRate = lossyOutputRate(options, *rate);
    const char* targetName = AudioTargetName(options.target);
    if (*rate != targetRate) {
        arguments.insert(arguments.end(), {
            "-af", resamplerArguments(lossyResampler(options), targetRate), "-ar", std::to_string(targetRate) });
        spdlog::info("{} sample rate: {} Hz -> {} Hz.", targetName, *rate, targetRate);
    }
    // MP3 cannot carry more than two channels; Opus and AAC keep multichannel unless a downmix is requested.
    if (*audio->channels > 2 && (options.target == AudioTarget::Mp3 || options.downmixToStereo)) {
        arguments.insert(arguments.end(), { "-ac", "2" });
        spdlog::warn("Explicitly downmixing {} channels to stereo for {}.", *audio->channels, targetName);
    }
    if (options.target == AudioTarget::Opus) {
        const auto& opus = options.ffmpeg.Opus;
        arguments.insert(arguments.end(), { "-c:a", "libopus", "-b:a", std::to_string(targetBitrate(options)) + "k",
            "-vbr", opus.Vbr, "-compression_level:a:0", std::to_string(opus.CompressionLevel) });
        return arguments;
    }
    if (options.target == AudioTarget::Aac) {
        arguments.insert(arguments.end(), { "-c:a", "aac", "-b:a", std::to_string(targetBitrate(options)) + "k",
            "-movflags", "+faststart" });
        return arguments;
    }
    const auto& profile = options.ffmpeg.Mp3;
    arguments.insert(arguments.end(), { "-c:a", "libmp3lame", "-q:a",
        std::to_string(options.mp3Quality == -1 ? profile.VbrQuality : options.mp3Quality),
        "-id3v2_version", "4", "-write_id3v1", "0", "-write_xing", "1" });
    appendEncoderOptions(arguments, profile.ExtraEncoderOptions);
    return arguments;
}

int runFFmpeg(const std::wstring& executable, const fs::path& source, const fs::path& destination,
    bool overwrite, const std::vector<std::string>& conversion, const fs::path& diagnosticSource,
    std::optional<double> duration, const MediaConversionTask::ProgressCallback& callback,
    const fs::path& extraInput, std::vector<std::string> artworkReference, std::map<int, std::string>& pictureHashes)
{
    FFmpegProgressOutput progress(duration, callback);
    if (!artworkReference.empty()) {
        artworkReference.insert(artworkReference.end(), { "-f", "streamhash", "-hash", "sha256",
            "-format_version", "1", "pipe:1" });
    }
#ifdef _WIN32
    std::vector<std::wstring> arguments{ executable, L"-nostdin", L"-xerror", L"-i",
        PlatformUtils::WindowsLongPath(source) };
    // A single image file is read as a still, never as a numbered sequence pattern.
    if (!extraInput.empty()) arguments.insert(arguments.end(), { L"-f", L"image2", L"-pattern_type", L"none",
        L"-i", PlatformUtils::WindowsLongPath(extraInput) });
    for (const auto& argument : conversion) {
        arguments.push_back(CommonUtils::utf8ToWstring(argument));
    }
    arguments.insert(arguments.end(), { overwrite ? L"-y" : L"-n", L"-v", L"warning",
        L"-nostats", L"-stats_period", L"0.25", L"-progress", L"pipe:1",
        L"-stats_enc_post:a:0", L"pipe:1", L"-stats_enc_post_fmt:a:0", L"afc_audio_time={t}",
        PlatformUtils::WindowsLongPath(destination) });
    for (const auto& argument : artworkReference) arguments.push_back(CommonUtils::utf8ToWstring(argument));
    std::vector<std::wstring> quotedArguments;
    quotedArguments.reserve(arguments.size());
    for (const auto& argument : arguments) {
        quotedArguments.push_back(FFmpegRuntime::QuoteWindowsArgument(argument));
    }
    SECURITY_ATTRIBUTES security{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    // Parallel encodes: a child must inherit only its own pipe end, or a reader waits for EOF
    // until unrelated siblings exit. Serialize from pipe creation until the parent closes its copies.
    std::unique_lock launchLock(processLaunchMutex);
    if (!CreatePipe(&readPipe, &writePipe, &security, 0) ||
        !SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0)) {
        const auto error = GetLastError();
        if (readPipe) CloseHandle(readPipe);
        if (writePipe) CloseHandle(writePipe);
        spdlog::error("Cannot create FFmpeg diagnostic pipe: {}",
            std::system_category().message(static_cast<int>(error)));
        return -1;
    }

    HANDLE nullInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nullInput == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        CloseHandle(readPipe);
        CloseHandle(writePipe);
        spdlog::error("Cannot open null input for FFmpeg: {}",
            std::system_category().message(static_cast<int>(error)));
        return -1;
    }

    // Inherit only the child's standard handles. Other workers may hold inheritable CRT file
    // handles (temporary outputs, sidecars) that a leaked copy would lock until this child exits.
    HANDLE inheritedHandles[] = { nullInput, writePipe };
    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    std::vector<unsigned char> attributeStorage(attributeSize);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) ||
        !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inheritedHandles, sizeof(inheritedHandles), nullptr, nullptr)) {
        const auto error = GetLastError();
        CloseHandle(readPipe);
        CloseHandle(writePipe);
        CloseHandle(nullInput);
        spdlog::error("Cannot prepare FFmpeg handle inheritance: {}",
            std::system_category().message(static_cast<int>(error)));
        return -1;
    }
    STARTUPINFOEXW startupEx{};
    startupEx.StartupInfo.cb = sizeof(startupEx);
    startupEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startupEx.StartupInfo.hStdInput = nullInput;
    startupEx.StartupInfo.hStdOutput = writePipe;
    startupEx.StartupInfo.hStdError = writePipe;
    startupEx.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    std::wstring commandLine;
    for (const auto& argument : quotedArguments) {
        if (!commandLine.empty()) commandLine.push_back(L' ');
        commandLine += argument;
    }
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');
    const BOOL created = CreateProcessW(executable.c_str(), mutableCommandLine.data(),
        nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
        &startupEx.StartupInfo, &process);
    const auto createError = created ? ERROR_SUCCESS : GetLastError();
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(writePipe);
    CloseHandle(nullInput);
    launchLock.unlock();
    if (!created) {
        CloseHandle(readPipe);
        spdlog::error("Failed to launch FFmpeg: {}",
            std::system_category().message(static_cast<int>(createError)));
        return -1;
    }

    std::string pending;
    char buffer[4096];
    DWORD bytesRead = 0;
    bool captureFailed = false;
    DWORD captureError = ERROR_SUCCESS;
    for (;;) {
        if (!ReadFile(readPipe, buffer, sizeof(buffer), &bytesRead, nullptr)) {
            captureError = GetLastError();
            captureFailed = captureError != ERROR_BROKEN_PIPE;
            break;
        }
        if (bytesRead == 0) break;
        logFFmpegOutput(pending, std::string_view(buffer, bytesRead), diagnosticSource, progress, pictureHashes);
    }
    flushFFmpegOutput(pending, diagnosticSource, progress, pictureHashes);
    CloseHandle(readPipe);

    const DWORD waitResult = WaitForSingleObject(process.hProcess, INFINITE);
    const DWORD waitError = waitResult == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    DWORD exitCode = 0;
    const bool gotExitCode = GetExitCodeProcess(process.hProcess, &exitCode) != 0;
    const DWORD exitError = gotExitCode ? ERROR_SUCCESS : GetLastError();
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (waitResult != WAIT_OBJECT_0) {
        spdlog::error("Failed while waiting for FFmpeg: {}",
            std::system_category().message(static_cast<int>(waitError)));
        return -1;
    }
    if (!gotExitCode) {
        spdlog::error("Cannot read FFmpeg exit code: {}",
            std::system_category().message(static_cast<int>(exitError)));
        return -1;
    }
    if (captureFailed) {
        spdlog::error("Failed to capture FFmpeg diagnostics: {}",
            std::system_category().message(static_cast<int>(captureError)));
        return -1;
    }
    if (progress.invalidPictureHashes) pictureHashes.clear();
    return static_cast<int>(exitCode);
#else
    const std::string executableUtf8 = PlatformUtils::wstringToUtf8_ver2(executable);
    std::vector<std::string> arguments{ executableUtf8, "-nostdin", "-xerror", "-i", source.string() };
    if (!extraInput.empty()) arguments.insert(arguments.end(), { "-f", "image2", "-pattern_type", "none",
        "-i", extraInput.string() });
    arguments.insert(arguments.end(), conversion.begin(), conversion.end());
    arguments.insert(arguments.end(), {
        overwrite ? "-y" : "-n", "-v", "warning", "-nostats",
        "-stats_period", "0.25", "-progress", "pipe:1",
        "-stats_enc_post:a:0", "pipe:1", "-stats_enc_post_fmt:a:0", "afc_audio_time={t}", destination.string() });
    arguments.insert(arguments.end(), artworkReference.begin(), artworkReference.end());
    std::vector<char*> pointers;
    pointers.reserve(arguments.size() + 1);
    for (const auto& argument : arguments) {
        pointers.push_back(const_cast<char*>(argument.c_str()));
    }
    pointers.push_back(nullptr);

    int diagnosticPipe[2]{};
    // See the Windows branch: hold the lock until the parent closes its write end, and mark both
    // ends close-on-exec so concurrently started children never inherit a sibling's pipe.
    std::unique_lock launchLock(processLaunchMutex);
    if (pipe(diagnosticPipe) != 0) {
        spdlog::error("Cannot create FFmpeg diagnostic pipe: {}",
            std::system_category().message(errno));
        return -1;
    }
    if (fcntl(diagnosticPipe[0], F_SETFD, FD_CLOEXEC) == -1 ||
        fcntl(diagnosticPipe[1], F_SETFD, FD_CLOEXEC) == -1) {
        const int error = errno;
        close(diagnosticPipe[0]);
        close(diagnosticPipe[1]);
        spdlog::error("Cannot configure FFmpeg diagnostic pipe: {}", std::system_category().message(error));
        return -1;
    }
    const pid_t child = fork();
    if (child == -1) {
        close(diagnosticPipe[0]);
        close(diagnosticPipe[1]);
        spdlog::error("Failed to launch FFmpeg: {}", std::system_category().message(errno));
        return -1;
    }
    if (child == 0) {
        close(diagnosticPipe[0]);
        if (dup2(diagnosticPipe[1], STDERR_FILENO) == -1 ||
            dup2(diagnosticPipe[1], STDOUT_FILENO) == -1) {
            _exit(126);
        }
        close(diagnosticPipe[1]);
        execv(executableUtf8.c_str(), pointers.data());
        _exit(errno == ENOENT ? 127 : 126);
    }

    close(diagnosticPipe[1]);
    launchLock.unlock();
    std::string pending;
    char buffer[4096];
    ssize_t bytesRead = 0;
    bool captureFailed = false;
    int captureError = 0;
    for (;;) {
        bytesRead = read(diagnosticPipe[0], buffer, sizeof(buffer));
        if (bytesRead == -1 && errno == EINTR) continue;
        if (bytesRead == -1) {
            captureFailed = true;
            captureError = errno;
            break;
        }
        if (bytesRead == 0) break;
        logFFmpegOutput(pending, std::string_view(buffer, static_cast<std::size_t>(bytesRead)),
            diagnosticSource, progress, pictureHashes);
    }
    flushFFmpegOutput(pending, diagnosticSource, progress, pictureHashes);
    close(diagnosticPipe[0]);

    int status = 0;
    while (waitpid(child, &status, 0) == -1) {
        if (errno != EINTR) {
            spdlog::error("Failed while waiting for FFmpeg: {}", std::system_category().message(errno));
            return -1;
        }
    }
    if (WIFEXITED(status)) {
        if (progress.invalidPictureHashes) pictureHashes.clear();
        if (captureFailed) {
            spdlog::error("Failed to capture FFmpeg diagnostics: {}",
                std::system_category().message(captureError));
            return -1;
        }
        return WEXITSTATUS(status);
    }
    if (captureFailed) {
        spdlog::error("Failed to capture FFmpeg diagnostics: {}",
            std::system_category().message(captureError));
        return -1;
    }
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
#endif
}
}

bool IsLosslessAudioCodec(std::string_view codecName)
{
    static constexpr std::string_view exact[] = { "flac", "alac", "ape", "wavpack", "tta", "mlp", "truehd" };
    if (std::find(std::begin(exact), std::end(exact), codecName) != std::end(exact)) return true;
    return codecName.rfind("pcm_", 0) == 0 || codecName.rfind("dsd_", 0) == 0;
}


int MediaConversionTask::ConvertFile()
{
    if (_ffmpegExecutable.empty()) {
        const auto settings = AppSettingsJson::AppSetting();
        if (!settings || !FFmpegRuntime::ValidateLibraries() ||
            !FFmpegRuntime::ResolveEncoder(settings->FLACSettings.ffmpeg_exe_name,
                _options.target, _ffmpegExecutable)) {
            _status = -1;
            return _status;
        }
    }
    if (_progressCallback) _progressCallback(std::nullopt, "Preparing");
    const auto metadata = FFmpeg::GetFFprobeMetadataAPI(_sourcePath);
    const bool lossyTarget = IsLossyTarget(_options.target);
    const bool transcodeLossy = lossyTarget &&
        _options.lossySources == LossySourcePolicy::Transcode;
    if (!isAtLeastCDQuality(_sourcePath, metadata, transcodeLossy)) {
        _status = -1;
        return _status;
    }
    const bool parseOriginalMetadata = FlacMetadata::AppliesTo(_sourcePath, _options);
    _preserveOriginalMetadata = parseOriginalMetadata &&
        _options.sidecarFormat != MetadataSidecarFormat::None;
    if (lossyTarget) {
        const auto audio = std::find_if(metadata.streams.begin(), metadata.streams.end(),
            [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
        const bool mp3 = _options.target == AudioTarget::Mp3;
        const auto quality = _options.mp3Quality == -1 ? _options.ffmpeg.Mp3.VbrQuality : _options.mp3Quality;
        const auto bitrate = mp3 ? 0 : targetBitrate(_options);
        const bool validEncoding = mp3 ? quality >= 0 && quality <= 9
            : _options.target == AudioTarget::Opus ? bitrate >= 6 && bitrate <= 510 : bitrate >= 32 && bitrate <= 512;
        const auto extension = AudioTargetExtension(_options.target);
        // Opus and AAC carry up to 8 channels; MP3 only mono/stereo.
        const int maxChannels = mp3 && !_options.downmixToStereo ? 2 : 8;
        if (!validEncoding ||
            _targetPath.extension() != extension || _targetTMPPath.extension() != extension ||
            !audio->codec_name || (!transcodeLossy && !IsLosslessAudioCodec(*audio->codec_name)) ||
            !audio->channels || *audio->channels < 1 ||
            (*audio->channels > maxChannels && !_options.downmixToStereo)) {
            spdlog::error("{} requires lossless input (FLAC, ALAC, APE, WavPack, TTA, PCM or DSD; found '{}') "
                "unless lossy sources are transcoded, a valid {}, and {} audio "
                "(use --downmix-to-stereo to explicitly allow more channels).",
                AudioTargetName(_options.target), audio->codec_name.value_or("unknown"),
                mp3 ? "VBR quality 0..9" : "bitrate", mp3 ? "mono/stereo" : "at most 8-channel");
            _status = -1;
            return _status;
        }
    }
    {
        std::error_code pathError;
        const auto canonicalSource = fs::weakly_canonical(_sourcePath, pathError);
        if (pathError) {
            spdlog::error("Cannot resolve source path: {}", pathError.message());
            _status = -1;
            return _status;
        }
        const auto canonicalTarget = fs::weakly_canonical(_targetPath, pathError);
        if (pathError) {
            spdlog::error("Cannot resolve target path: {}", pathError.message());
            _status = -1;
            return _status;
        }
        std::vector<fs::path> destinations{ _targetPath, _targetTMPPath };
        std::vector<fs::path> temporarySidecars;
        if (_preserveOriginalMetadata) {
            for (const auto concrete : SidecarFormats(_options.sidecarFormat)) {
                destinations.insert(destinations.end(), { sidecarPath(_targetPath, concrete),
                    sidecarPath(_targetTMPPath, concrete) });
                temporarySidecars.push_back(sidecarPath(_targetTMPPath, concrete));
            }
        }
        if (parseOriginalMetadata) {
            destinations.push_back(temporaryInputPath(_targetTMPPath));
        }
        for (const auto& path : destinations) {
            const auto canonical = fs::weakly_canonical(path, pathError);
            if (pathError) {
                spdlog::error("Cannot resolve conversion destination '{}': {}",
                    CommonUtils::path_to_utf8(path), pathError.message());
                _status = -1;
                return _status;
            }
            const bool exists = fs::exists(path, pathError);
            if (pathError) {
                spdlog::error("Cannot inspect destination '{}': {}",
                    CommonUtils::path_to_utf8(path), pathError.message());
                _status = -1;
                return _status;
            }
            const bool sourceAlias = exists && fs::equivalent(path, _sourcePath, pathError);
            const bool temporary = path == _targetTMPPath || path == temporaryInputPath(_targetTMPPath) ||
                (std::find(temporarySidecars.begin(), temporarySidecars.end(), path) != temporarySidecars.end());
            if (pathError || canonical == canonicalSource || sourceAlias ||
                (temporary && exists) || (path == _targetTMPPath && canonical == canonicalTarget)) {
                spdlog::error("Unsafe conversion destination: {}", CommonUtils::path_to_utf8(path));
                _status = -1;
                return _status;
            }
        }
    }

    std::error_code ec;
    const bool destinationExists = fs::exists(_targetPath, ec);
    if (ec) {
        spdlog::error("Cannot inspect destination '{}': {}",
            CommonUtils::utf8string_to_string(_targetPath.u8string()), ec.message());
        _status = -1;
        return _status;
    }
    if (!_overwriteTarget && destinationExists) {
        spdlog::error("Destination already exists: {}", CommonUtils::utf8string_to_string(_targetPath.u8string()));
        _status = -1;
        return _status;
    }
    bool preparedInput = false;
    if (parseOriginalMetadata) {
        _failureType = "PRESERVATION";
        for (const auto concrete : SidecarFormats(_preserveOriginalMetadata ? _options.sidecarFormat
                : MetadataSidecarFormat::None)) {
            const auto sidecar = sidecarPath(_targetPath, concrete);
            const bool sidecarExists = fs::exists(sidecar, ec);
            if (ec || (!_overwriteTarget && sidecarExists)) {
                spdlog::error("Cannot use metadata destination '{}': {}",
                    CommonUtils::path_to_utf8(sidecar), ec ? ec.message() : "already exists");
                _status = -1;
                return _status;
            }
        }
        // With sidecars disabled, Save only prepares a decoder input without appended tags.
        const auto formats = _preserveOriginalMetadata ? SidecarFormats(_options.sidecarFormat)
            : std::vector<MetadataSidecarFormat>{ MetadataSidecarFormat::None };
        bool saved = true;
        for (std::size_t index = 0; saved && index < formats.size(); ++index) {
            const auto concrete = formats[index];
            const auto temporarySidecar = sidecarPath(_targetTMPPath, concrete);
            const auto readable = concrete == MetadataSidecarFormat::Json
                ? MediaTrack::toJsonString(metadata) : std::string{};
            // The decoder input is prepared once, with the first sidecar.
            bool prepared = false;
            saved = FlacMetadata::Save(_sourcePath, temporarySidecar, concrete, readable,
                index == 0 ? temporaryInputPath(_targetTMPPath) : fs::path{}, prepared) &&
                (concrete == MetadataSidecarFormat::None ||
                    FlacMetadata::Verify(_sourcePath, temporarySidecar, concrete));
            if (index == 0) preparedInput = prepared;
        }
        if (!saved) {
            if (_preserveOriginalMetadata) {
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
            }
            removeTemporary(temporaryInputPath(_targetTMPPath));
            _status = -1;
            return _status;
        }
    }

#ifdef _WIN32
    const auto executable = PlatformUtils::WindowsLongPath(_ffmpegExecutable);
#else
    const auto executable = CommonUtils::utf8ToWstring(CommonUtils::path_to_utf8(_ffmpegExecutable));
#endif

    spdlog::debug("Processing: {}", CommonUtils::path_to_utf8(_sourcePath));
    _failureType = "AUDIO";
    // Cue tracks: trim the audio (pictures keep their single frame) and drop the image's chapters.
    const auto segmentArguments = [&](std::vector<std::string> arguments) {
        if (!_segment) return arguments;
        auto trim = fmt::format("atrim=start={:.6f}", _segment->start);
        if (_segment->end) trim += fmt::format(":end={:.6f}", *_segment->end);
        trim += ",asetpts=PTS-STARTPTS";
        for (std::size_t index = 0; index + 1 < arguments.size(); ++index) {
            if (arguments[index] == "-map_chapters") arguments[index + 1] = "-1";
        }
        const auto filter = std::find(arguments.begin(), arguments.end(), "-af");
        if (filter != arguments.end() && filter + 1 != arguments.end()) *(filter + 1) = trim + "," + *(filter + 1);
        else {
            const auto codec = std::find(arguments.begin(), arguments.end(), "-c:a");
            arguments.insert(codec, { "-af", trim });
        }
        return arguments;
    };
    std::optional<FlacTarget> flacTarget;
    std::optional<FolderArt> folderArt;
    std::optional<std::string> embeddedCueText;
    bool copyExisting = false;
    if (!lossyTarget) {
        const auto sourceAudio = std::find_if(metadata.streams.begin(), metadata.streams.end(),
            [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
        std::string planError;
        flacTarget = planFlacTarget(_options.ffmpeg.Flac, *sourceAudio, planError);
        if (!flacTarget) {
            spdlog::error("Cannot convert '{}' to FLAC: {}.", CommonUtils::path_to_utf8(_sourcePath), planError);
            if (preparedInput) removeTemporary(temporaryInputPath(_targetTMPPath));
            if (_preserveOriginalMetadata) removeSidecars(_targetTMPPath, _options.sidecarFormat);
            _status = -1;
            return _status;
        }
        spdlog::info("FLAC target for '{}': {} Hz, {}-bit, {} channel(s).", CommonUtils::path_to_utf8(_sourcePath),
            flacTarget->sampleRate, flacTarget->bits, flacTarget->channels);
        copyExisting = !_segment && canCopyFlac(_options.ffmpeg.Flac, *sourceAudio, *flacTarget);
        if (!_segment && !_embeddedCue.empty()) {
            std::string text;
            if (!CueSheetParser::ReadText(_embeddedCue, text, planError)) {
                spdlog::error("Cannot embed cue sheet '{}': {}.", CommonUtils::path_to_utf8(_embeddedCue), planError);
                if (preparedInput) removeTemporary(temporaryInputPath(_targetTMPPath));
                if (_preserveOriginalMetadata) removeSidecars(_targetTMPPath, _options.sidecarFormat);
                _status = -1;
                return _status;
            }
            embeddedCueText = std::move(text);
        }
        // Folder artwork fills in only for a track that carries no picture of its own.
        if (_options.ffmpeg.Flac.Artwork.EmbedFolderArt && !hasAttachedPicture(metadata)) {
            if (const auto found = findFolderArt(_sourcePath.parent_path())) {
                std::string probeError;
                const auto probe = FFmpeg::GetFFprobeMetadataAPI(*found, &probeError);
                const auto image = std::find_if(probe.streams.begin(), probe.streams.end(),
                    [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "video"; });
                if (image != probe.streams.end() && image->codec_name &&
                    (*image->codec_name == "mjpeg" || *image->codec_name == "png")) {
                    folderArt = FolderArt{ *found, *image->codec_name, image->width, image->height };
                }
                else {
                    spdlog::warn("Folder artwork '{}' cannot be embedded{}{}.", CommonUtils::path_to_utf8(found->filename()),
                        probeError.empty() ? "" : ": ", probeError);
                }
            }
        }
    }
    std::vector<std::string> artworkReference;
    std::vector<int> resizedStreams;
    const auto arguments = segmentArguments(conversionArguments(_options, metadata,
        flacTarget ? &*flacTarget : nullptr, folderArt ? &*folderArt : nullptr, artworkReference, resizedStreams));
    // A cue track lasts until the next track's start, the last one until the end of the image.
    std::optional<double> expectedDuration = metadata.format.duration;
    if (_segment) {
        if (_segment->end) expectedDuration = *_segment->end - _segment->start;
        else if (expectedDuration) expectedDuration = *expectedDuration - _segment->start;
        if (expectedDuration && *expectedDuration <= 0) {
            spdlog::error("Cue track starts after the end of '{}'.", CommonUtils::path_to_utf8(_sourcePath));
            if (preparedInput) removeTemporary(temporaryInputPath(_targetTMPPath));
            _status = -1;
            return _status;
        }
    }
    if (_progressCallback) _progressCallback(std::nullopt, copyExisting ? "Copying FLAC" : "Starting encoder");
    int result = 0;
    std::map<int, std::string> pictureHashes;
    if (copyExisting) {
        std::error_code copyError;
        fs::copy_file(preparedInput ? temporaryInputPath(_targetTMPPath) : _sourcePath, _targetTMPPath,
            fs::copy_options::none, copyError);
        if (!copyError) {
            // A read-only source must not make the temporary (and later the installed) output read-only.
            fs::permissions(_targetTMPPath, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read |
                fs::perms::others_read, fs::perm_options::replace, copyError);
        }
        if (copyError) {
            spdlog::error("Cannot copy '{}': {}", CommonUtils::path_to_utf8(_sourcePath), copyError.message());
            result = -1;
        }
        else spdlog::info("'{}' already has the target FLAC format and is copied without re-encoding.",
            CommonUtils::path_to_utf8(_sourcePath));
    }
    else {
        result = runFFmpeg(executable, preparedInput ? temporaryInputPath(_targetTMPPath) : _sourcePath,
            _targetTMPPath, false, arguments, _sourcePath, expectedDuration, _progressCallback,
            folderArt ? folderArt->path : fs::path{}, std::move(artworkReference), pictureHashes);
    }
    if (preparedInput) {
        removeTemporary(temporaryInputPath(_targetTMPPath));
    }
    if (result != 0) {
        if (result != -1) {
            spdlog::error("FFmpeg failed with exit code {} for '{}'",
                result, CommonUtils::utf8string_to_string(_sourcePath.u8string()));
        }
        removeTemporary(_targetTMPPath);
        if (_preserveOriginalMetadata) {
            removeSidecars(_targetTMPPath, _options.sidecarFormat);
        }
        _status = -1;
        return _status;
    }
    if (_progressCallback) _progressCallback(std::nullopt, "Verifying audio");
    if (lossyTarget) {
        const auto output = FFmpeg::GetFFprobeMetadataAPI(_targetTMPPath);
        const auto audio = std::find_if(output.streams.begin(), output.streams.end(),
            [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
        const auto sourceAudio = std::find_if(metadata.streams.begin(), metadata.streams.end(),
            [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
        const auto sourceRate = parseInteger(sourceAudio->sample_rate);
        const int expectedRate = lossyOutputRate(_options, *sourceRate);
        const bool downmix = _options.target == AudioTarget::Mp3 || _options.downmixToStereo;
        const int expectedChannels = downmix ? (std::min)(*sourceAudio->channels, 2) : *sourceAudio->channels;
        if (audio == output.streams.end() || !audio->codec_name ||
            *audio->codec_name != AudioTargetCodec(_options.target) ||
            parseInteger(audio->sample_rate) != expectedRate || audio->channels != expectedChannels ||
            !output.format.duration || *output.format.duration <= 0 ||
            (expectedDuration && std::abs(*expectedDuration - *output.format.duration) > 0.15)) {
            spdlog::error("{} output verification failed for '{}'.", AudioTargetName(_options.target),
                CommonUtils::path_to_utf8(_targetTMPPath));
            removeTemporary(_targetTMPPath);
            if (_preserveOriginalMetadata) {
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
            }
            _status = -1;
            return _status;
        }
    }
    else {
        const auto output = FFmpeg::GetFFprobeMetadataAPI(_targetTMPPath);
        const auto audio = std::find_if(output.streams.begin(), output.streams.end(),
            [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
        if (audio == output.streams.end() || !audio->codec_name || *audio->codec_name != "flac" ||
            parseInteger(audio->sample_rate) != flacTarget->sampleRate ||
            audio->bits_per_sample != flacTarget->bits ||
            audio->channels != flacTarget->channels || !output.format.duration || *output.format.duration <= 0 ||
            (expectedDuration && std::abs(*expectedDuration - *output.format.duration) > 0.15)) {
            spdlog::error("FLAC output verification failed for '{}'.", CommonUtils::path_to_utf8(_targetTMPPath));
            removeTemporary(_targetTMPPath);
            if (_preserveOriginalMetadata) {
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
            }
            _status = -1;
            return _status;
        }
    }

    _failureType = "PRESERVATION";
    if (_progressCallback) _progressCallback(std::nullopt, "Verifying metadata");
    PreservationAudit::Allowances allowances;
    allowances.droppedNonFrontPictures = !lossyTarget && _options.ffmpeg.Flac.Artwork.FrontCoverOnly;
    const int auditMaxArtwork = !lossyTarget ? _options.ffmpeg.Flac.Artwork.MaxSize
        : _options.target == AudioTarget::Mp3 ? _options.ffmpeg.Mp3.MaxArtworkSize : 0;
    for (std::size_t index = 0; index < resizedStreams.size(); ++index) {
        const auto hash = pictureHashes.find(static_cast<int>(index));
        if (hash != pictureHashes.end()) allowances.resizedPictureHashes.emplace(resizedStreams[index], hash->second);
    }
    if (pictureHashes.size() != resizedStreams.size() || allowances.resizedPictureHashes.size() != resizedStreams.size()) {
        constexpr auto error = "FFmpeg did not provide a valid reference checksum for each resized picture.";
        spdlog::error("Cannot verify artwork for '{}': {}", CommonUtils::path_to_utf8(_sourcePath), error);
        _audit = { {{ PreservationAudit::Status::NotVerified, "picture-payload", "resize reference", error, true }}, false };
        removeTemporary(_targetTMPPath);
        if (_preserveOriginalMetadata) removeSidecars(_targetTMPPath, _options.sidecarFormat);
        _status = -1;
        return _status;
    }
    if (lossyTarget) {
        std::string tagError;
        if (!Mp3TagMetadata::WriteFromSource(_sourcePath, _targetTMPPath, _options.tagIssues, tagError,
                _computedReplayGain ? &_replayGainTags : nullptr)) {
            spdlog::error("Cannot write {} metadata for '{}': {}", AudioTargetName(_options.target),
                CommonUtils::path_to_utf8(_sourcePath), tagError);
            _audit = {};
            _audit.ok = false;
            _audit.entries.push_back({ PreservationAudit::Status::NotVerified, "tags", "tag writing", tagError, true });
            removeTemporary(_targetTMPPath);
            if (_preserveOriginalMetadata) {
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
            }
            _status = -1;
            return _status;
        }
        if (_segment && !Mp3TagMetadata::ApplyOverrides(_targetTMPPath, _segment->tags, tagError, !_computedReplayGain)) {
            spdlog::error("Cannot write cue track tags for '{}': {}", CommonUtils::path_to_utf8(_targetPath), tagError);
            _audit = {};
            _audit.ok = false;
            _audit.entries.push_back({ PreservationAudit::Status::NotVerified, "tags", "cue track tags", tagError, true });
            removeTemporary(_targetTMPPath);
            _status = -1;
            return _status;
        }
    }
    if (!lossyTarget) {
        const auto& tags = _options.ffmpeg.Flac.Tags;
        std::string tagError;
        if (_segment && !Mp3TagMetadata::ApplyOverrides(_targetTMPPath, _segment->tags, tagError, !_computedReplayGain)) {
            spdlog::error("Cannot write cue track tags for '{}': {}", CommonUtils::path_to_utf8(_targetPath), tagError);
            _audit = {};
            _audit.ok = false;
            _audit.entries.push_back({ PreservationAudit::Status::NotVerified, "tags", "cue track tags", tagError, true });
            removeTemporary(_targetTMPPath);
            _status = -1;
            return _status;
        }
        FlacTagEditor::Edits edits;
        edits.normalizeKeys = tags.NormalizeKeys;
        // A copied file keeps its source encoder field unless it is removed here.
        edits.removeEncoder = copyExisting && tags.EncoderTag == "remove";
        edits.replaceReplayGain = _computedReplayGain || tags.ReplayGain == "strip";
        if (_computedReplayGain) edits.replayGain = _replayGainTags;
        edits.cueSheet = embeddedCueText;
        std::vector<std::string> tagWarnings;
        if (!FlacTagEditor::Apply(_targetTMPPath, edits, tagWarnings, tagError)) {
            spdlog::error("Cannot edit FLAC tags for '{}': {}", CommonUtils::path_to_utf8(_sourcePath), tagError);
            _audit = {};
            _audit.ok = false;
            _audit.entries.push_back({ PreservationAudit::Status::NotVerified, "tags", "tag editing", tagError, true });
            removeTemporary(_targetTMPPath);
            if (_preserveOriginalMetadata) {
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
            }
            _status = -1;
            return _status;
        }
        for (const auto& warning : tagWarnings) {
            spdlog::warn("FLAC tags of '{}': {}.", CommonUtils::path_to_utf8(_sourcePath), warning);
        }
    }
    if (_segment) {
        // A cue track has its own tags by design, so the whole-image comparison does not apply;
        // the written track tags are read back instead.
        Mp3TagMetadata::TagMap written;
        std::string readError;
        _audit = {};
        if (!resizedStreams.empty()) {
            allowances.picturesOnly = true;
            _audit = PreservationAudit::Compare(_sourcePath, _targetTMPPath, _preserveOriginalMetadata,
                {}, auditMaxArtwork, false, allowances);
            if (!_audit.ok) {
                removeTemporary(_targetTMPPath);
                if (_preserveOriginalMetadata) removeSidecars(_targetTMPPath, _options.sidecarFormat);
                _status = -1;
                return _status;
            }
        }
        bool matches = Mp3TagMetadata::Read(_targetTMPPath, written, readError);
        for (const auto& [key, value] : _segment->tags) {
            if (!matches) break;
            // Containers may normalise other values (dates, genres, disc numbers); these identify the track.
            if (key != "TITLE" && key != "TRACKNUMBER") continue;
            const auto found = std::find_if(written.begin(), written.end(), [&](const auto& entry) {
                return JsonUtils::caseInsensitiveEquals(entry.first.c_str(), key.c_str());
            });
            matches = found != written.end() && !found->second.empty() && found->second.front() == value;
            if (!matches) readError = "tag " + key + " was not written";
        }
        if (!matches) {
            spdlog::error("Cue track tag verification failed for '{}': {}", CommonUtils::path_to_utf8(_targetPath), readError);
            _audit.ok = false;
            _audit.entries.push_back({ PreservationAudit::Status::NotVerified, "tags", "cue track tags", readError, true });
            removeTemporary(_targetTMPPath);
            _status = -1;
            return _status;
        }
        _audit.entries.push_back({ PreservationAudit::Status::Normalized, "tags", "cue-split",
            fmt::format("track cut from the album image at {:.2f} s using '{}'; its tags come from the cue sheet",
                _segment->start, CommonUtils::path_to_utf8(_segment->cueSheet.filename())), false });
        _status = 0;
        return _status;
    }
    bool verifiedArchive = _preserveOriginalMetadata;
    for (const auto concrete : SidecarFormats(_preserveOriginalMetadata ? _options.sidecarFormat
            : MetadataSidecarFormat::None)) {
        verifiedArchive = verifiedArchive &&
            FlacMetadata::Verify(_sourcePath, sidecarPath(_targetTMPPath, concrete), concrete);
    }
    if (_preserveOriginalMetadata && !verifiedArchive) {
        removeTemporary(_targetTMPPath);
        removeSidecars(_targetTMPPath, _options.sidecarFormat);
        _status = -1;
        return _status;
    }
    const bool replayGainReplaced = _computedReplayGain ||
        (!lossyTarget && _options.ffmpeg.Flac.Tags.ReplayGain == "strip");
    allowances.embeddedCueSheet = embeddedCueText.has_value();
    allowances.channelLayoutChanged = !lossyTarget && flacTarget && (flacTarget->downmix || !flacTarget->relabelLayout.empty());
    _audit = PreservationAudit::Compare(_sourcePath, _targetTMPPath, verifiedArchive,
        lossyTarget ? _options.tagIssues : Mp3TagIssues::Resolutions{}, auditMaxArtwork, replayGainReplaced, allowances);
    if (!_audit.ok) {
        removeTemporary(_targetTMPPath);
        if (_preserveOriginalMetadata) removeSidecars(_targetTMPPath, _options.sidecarFormat);
        _status = -1;
        return _status;
    }
    if (embeddedCueText) {
        _audit.entries.push_back({ PreservationAudit::Status::Normalized, "tags", "cue-embedded",
            fmt::format("the album's cue sheet '{}' was embedded as the CUESHEET tag",
                CommonUtils::path_to_utf8(_embeddedCue.filename())), false });
    }
    _status = 0;
    return _status;
}


int MediaConversionTask::Run() {
    if (_status != -1) {
        _status = ConvertFile();
    }

    return _status;
}


bool MediaConversionTask::InstallOutputFile(const fs::path& temporary, const fs::path& target, bool overwrite)
{
    return installFile(temporary, target, overwrite);
}


int MediaConversionTask::PostRun() {
    if (_status != -1) {
        _status = InstallTemporaryOutput();
    }

    return _status;
}

int MediaConversionTask::InstallTemporaryOutput()
{
    _failureType = "IO";
    if (_status == -1) {
        return _status;
    }

    std::error_code ec;
    if (!fs::is_regular_file(_targetTMPPath, ec) || ec) {
        spdlog::error("Converted temporary output is missing: {}", CommonUtils::utf8string_to_string(_targetTMPPath.u8string()));
        _status = -1;
        return _status;
    }
    if ((_sourceSnapshot && !matchesExpectedSnapshot(_sourcePath, *_sourceSnapshot)) ||
        (_associatedSourceSnapshot &&
            !matchesExpectedSnapshot(_associatedSourceSnapshot->first, _associatedSourceSnapshot->second))) {
        _failureType = "SOURCE_CHANGED";
        spdlog::error("Conversion source changed after planning; refusing to install output for '{}'.",
            CommonUtils::path_to_utf8(_sourcePath));
        _status = -1;
        return _status;
    }

    struct InstalledSidecar { fs::path target; fs::path backup; bool backedUp = false; };
    std::vector<InstalledSidecar> installed;
    // Restores replaced sidecars (or removes new ones) when a later install step fails.
    const auto rollBack = [&]() {
        for (const auto& sidecar : installed) {
            if (sidecar.backedUp) {
                if (!installFile(sidecar.backup, sidecar.target, true)) {
                    spdlog::error("Original metadata remains recoverable at '{}'.",
                        CommonUtils::path_to_utf8(sidecar.backup));
                }
            }
            else {
                removeTemporary(sidecar.target);
            }
        }
    };
    for (const auto concrete : SidecarFormats(_preserveOriginalMetadata ? _options.sidecarFormat
            : MetadataSidecarFormat::None)) {
        InstalledSidecar sidecar{ sidecarPath(_targetPath, concrete), sidecarPath(_targetTMPPath, concrete) };
        sidecar.backup += ".backup";
        if (_overwriteTarget && fs::exists(sidecar.target, ec)) {
            sidecar.backedUp = fs::copy_file(sidecar.target, sidecar.backup, fs::copy_options::none, ec);
            if (!sidecar.backedUp) {
                spdlog::error("Cannot back up existing metadata sidecar: {}", ec.message());
                rollBack();
                removeSidecars(_targetTMPPath, _options.sidecarFormat);
                _status = -1;
                return _status;
            }
        }
        if (ec || !installFile(sidecarPath(_targetTMPPath, concrete), sidecar.target, _overwriteTarget)) {
            if (ec) {
                spdlog::error("Cannot inspect existing metadata sidecar: {}", ec.message());
            }
            if (sidecar.backedUp) {
                removeTemporary(sidecar.backup);
            }
            rollBack();
            _status = -1;
            return _status;
        }
        installed.push_back(std::move(sidecar));
    }
    if (!installFile(_targetTMPPath, _targetPath, _overwriteTarget)) {
        spdlog::error("Converted audio remains recoverable at '{}'.", CommonUtils::path_to_utf8(_targetTMPPath));
        rollBack();
        _status = -1;
        return _status;
    }
    for (const auto& sidecar : installed) {
        if (sidecar.backedUp) removeTemporary(sidecar.backup);
        spdlog::debug("Installed audio and original-metadata sidecar: '{}', '{}'.",
            CommonUtils::path_to_utf8(_targetPath), CommonUtils::path_to_utf8(sidecar.target));
    }

    _status = 0;
    return _status;
}
