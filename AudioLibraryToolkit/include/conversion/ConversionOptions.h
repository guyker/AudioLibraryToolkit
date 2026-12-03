#pragma once

#include "Mp3TagIssues.h"
#include <map>
#include <optional>
#include <string>
#include <string_view>

enum class AudioTarget { Flac, Mp3, Opus, Aac };

inline bool ParseAudioTarget(std::string_view text, AudioTarget& target)
{
    if (text == "flac") target = AudioTarget::Flac;
    else if (text == "mp3") target = AudioTarget::Mp3;
    else if (text == "opus") target = AudioTarget::Opus;
    else if (text == "aac") target = AudioTarget::Aac;
    else return false;
    return true;
}

// Lossy targets share the lossy-source policy, tag-issue resolutions and computed loudness tags.
inline bool IsLossyTarget(AudioTarget target) { return target != AudioTarget::Flac; }

inline const char* AudioTargetKey(AudioTarget target)
{
    switch (target) {
    case AudioTarget::Mp3: return "mp3";
    case AudioTarget::Opus: return "opus";
    case AudioTarget::Aac: return "aac";
    default: return "flac";
    }
}

inline const char* AudioTargetName(AudioTarget target)
{
    switch (target) {
    case AudioTarget::Mp3: return "MP3";
    case AudioTarget::Opus: return "Opus";
    case AudioTarget::Aac: return "AAC";
    default: return "FLAC";
    }
}

inline const char* AudioTargetExtension(AudioTarget target)
{
    switch (target) {
    case AudioTarget::Mp3: return ".mp3";
    case AudioTarget::Opus: return ".opus";
    case AudioTarget::Aac: return ".m4a";
    default: return ".flac";
    }
}

// FFmpeg codec name of the encoded output stream (ffprobe codec_name).
inline const char* AudioTargetCodec(AudioTarget target)
{
    switch (target) {
    case AudioTarget::Mp3: return "mp3";
    case AudioTarget::Opus: return "opus";
    case AudioTarget::Aac: return "aac";
    default: return "flac";
    }
}

// FFmpeg encoder; AAC uses FFmpeg's native encoder (libfdk_aac is not redistributable).
inline const char* AudioTargetEncoder(AudioTarget target)
{
    switch (target) {
    case AudioTarget::Mp3: return "libmp3lame";
    case AudioTarget::Opus: return "libopus";
    case AudioTarget::Aac: return "aac";
    default: return "flac";
    }
}

// Effective sidecar format for one conversion run, resolved from MetadataSidecars settings.
enum class MetadataSidecarFormat { None, Binary, Json };

// Lossy-target handling of lossy sources: skip them, copy them unchanged, or re-encode them
// (sources already in the target codec are copied rather than re-encoded).
enum class LossySourcePolicy { Skip, Copy, Transcode };

inline bool ParseLossySourcePolicy(std::string_view text, LossySourcePolicy& policy)
{
    if (text == "skip") policy = LossySourcePolicy::Skip;
    else if (text == "copy") policy = LossySourcePolicy::Copy;
    else if (text == "transcode") policy = LossySourcePolicy::Transcode;
    else return false;
    return true;
}

inline const char* LossySourcePolicyName(LossySourcePolicy policy)
{
    switch (policy) {
    case LossySourcePolicy::Copy: return "copy";
    case LossySourcePolicy::Transcode: return "transcode";
    default: return "skip";
    }
}

// ReplayGain 2.0 tags computed from the decoded source for lossy outputs: none, per track, or
// per track plus album (album = source folder).
enum class ReplayGainMode { Off, Track, Album };

inline bool ParseReplayGainMode(std::string_view text, ReplayGainMode& mode)
{
    if (text == "off") mode = ReplayGainMode::Off;
    else if (text == "track") mode = ReplayGainMode::Track;
    else if (text == "album") mode = ReplayGainMode::Album;
    else return false;
    return true;
}

inline const char* ReplayGainModeName(ReplayGainMode mode)
{
    switch (mode) {
    case ReplayGainMode::Track: return "track";
    case ReplayGainMode::Album: return "album";
    default: return "off";
    }
}

struct ResamplerSettings
{
    std::string Engine{ "swr" };
    std::string DitherMethod{ "triangular" };
    int FilterSize{ 32 };
    int PhaseShift{ 10 };
    bool LinearInterpolation{ true };
    bool ExactRational{ true };
    double Cutoff{ 0 };
    double Precision{ 20 };
};

struct FlacFormatSettings
{
    int SampleRateHz{ 44100 };
    int BitsPerSample{ 16 };
    int CompressionLevel{ -1 };
    ResamplerSettings Resampler{};
    std::map<std::string, int> ExtraEncoderOptions{};
};

struct Mp3FormatSettings
{
    int SampleRateHz{ 0 }; // Preserve a supported source rate; otherwise use the fallback.
    int FallbackSampleRateHz{ 48000 };
    int VbrQuality{ 0 };
    // Embedded pictures larger than this (either side, pixels) are scaled down; 0 keeps originals.
    int MaxArtworkSize{ 0 };
    int ArtworkJpegQuality{ 2 }; // FFmpeg mjpeg -q:v for resized JPEG artwork: 1 (best) to 31.
    ResamplerSettings Resampler{ "swr", "none" };
    std::map<std::string, int> ExtraEncoderOptions{};
};

// Opus always encodes at 48 kHz; other source rates are resampled.
struct OpusFormatSettings
{
    int BitrateKbps{ 160 };
    std::string Vbr{ "on" }; // on | constrained | off
    int CompressionLevel{ 10 };
    ResamplerSettings Resampler{ "swr", "none" };
};

struct AacFormatSettings
{
    int BitrateKbps{ 256 };
    int SampleRateHz{ 0 }; // Preserve a supported source rate; otherwise use the fallback.
    int FallbackSampleRateHz{ 48000 };
    ResamplerSettings Resampler{ "swr", "none" };
};

struct FFmpegToolSettings
{
    std::wstring Executable{ L"bundled" };
    FlacFormatSettings Flac{};
    Mp3FormatSettings Mp3{};
    OpusFormatSettings Opus{};
    AacFormatSettings Aac{};
    int ProbeSizeBytes{ 10 * 1024 * 1024 };
    int ProbeAnalyzeDurationMicroseconds{ 5000000 };
    bool AnalysisTruePeak{ true };
    double AnalysisSilenceThresholdDbfs{ -60 };
};

struct ConversionOptions
{
    AudioTarget target{ AudioTarget::Flac };
    int mp3Quality{ -1 }; // Omitted runtime override: use the configured VBR quality.
    bool downmixToStereo{ false };
    MetadataSidecarFormat sidecarFormat{ MetadataSidecarFormat::Binary };
    // MP3 only; chosen before execution from the plan's detected tag issues.
    Mp3TagIssues::Resolutions tagIssues{};
    FFmpegToolSettings ffmpeg{};
    // Skip destinations that are up to date with their source and replace outdated ones.
    bool updateExisting{ false };
    // Unset runtime choices use Conversion.ContinueOnError / Conversion.ParallelJobs.
    std::optional<bool> continueOnError{};
    int jobs{ -1 }; // -1 configured; 0 automatic; otherwise 1-16 parallel audio encodes.
    // Unset uses Conversion.Playlists: write an .m3u8 per output folder containing audio.
    std::optional<bool> playlists{};
    // Unset uses Conversion.LossySources; resolved by PrepareConversion. Applies to lossy targets only.
    std::optional<LossySourcePolicy> lossySources{};
    // Unset uses Tools.FFmpeg.Mp3.MaxArtworkSize; resolved into ffmpeg.Mp3 by PrepareConversion.
    std::optional<int> maxArtworkSize{};
    // Unset uses Conversion.ReplayGain; resolved by PrepareConversion. Applies to lossy targets only.
    std::optional<ReplayGainMode> replayGain{};
    // Opus/AAC kbps; -1 uses the target profile's BitrateKbps (resolved by PrepareConversion).
    // Kept last so positional initializers of the leading members stay valid.
    int bitrate{ -1 };
    // Conversion.Presets entry to apply; empty for none. targetSpecified is false when the run
    // left the target to the preset (CLI without --to, worker without target).
    std::string preset{};
    bool targetSpecified{ true };
    // Unset uses Conversion.SplitCueSheets: split single-file cue images into tracks (lossy targets only).
    std::optional<bool> splitCueSheets{};
};

// Named run defaults from Conversion.Presets. Unset members leave the configured defaults in place.
struct ConversionPreset
{
    std::string Name;
    AudioTarget Target{ AudioTarget::Flac };
    std::optional<int> Mp3Quality{};
    std::optional<int> BitrateKbps{};
    std::optional<int> MaxArtworkSize{};
    std::optional<bool> DownmixToStereo{};
    std::optional<ReplayGainMode> ReplayGain{};
    std::optional<LossySourcePolicy> LossySources{};
};

// Fills the run choices the caller left unset from the preset; explicit choices win. A run that
// names a different target than the preset is rejected rather than silently mixing settings.
inline bool ApplyConversionPreset(const ConversionPreset& preset, ConversionOptions& options, std::string& error)
{
    if (options.targetSpecified && options.target != preset.Target) {
        error = "Preset '" + preset.Name + "' converts to " + AudioTargetKey(preset.Target) +
            "; omit the target or choose " + AudioTargetKey(preset.Target) + ".";
        return false;
    }
    options.target = preset.Target;
    options.targetSpecified = true;
    if (options.mp3Quality == -1 && preset.Mp3Quality) options.mp3Quality = *preset.Mp3Quality;
    if (options.bitrate == -1 && preset.BitrateKbps) options.bitrate = *preset.BitrateKbps;
    if (!options.maxArtworkSize && preset.MaxArtworkSize) options.maxArtworkSize = preset.MaxArtworkSize;
    if (!options.replayGain && preset.ReplayGain) options.replayGain = preset.ReplayGain;
    if (!options.lossySources && preset.LossySources) options.lossySources = preset.LossySources;
    if (preset.DownmixToStereo.value_or(false)) options.downmixToStereo = true;
    if (options.mp3Quality != -1 && options.target != AudioTarget::Mp3) {
        error = "An MP3 quality applies only to MP3 output.";
        return false;
    }
    if (options.downmixToStereo && !IsLossyTarget(options.target)) {
        error = "Downmixing to stereo applies only to lossy targets.";
        return false;
    }
    if (options.replayGain.value_or(ReplayGainMode::Off) != ReplayGainMode::Off && !IsLossyTarget(options.target)) {
        error = "ReplayGain tagging applies only to lossy targets.";
        return false;
    }
    return true;
}
