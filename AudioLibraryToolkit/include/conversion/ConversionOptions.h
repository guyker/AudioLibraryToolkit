#pragma once

#include "Mp3TagIssues.h"
#include <map>
#include <optional>
#include <string>
#include <string_view>

enum class AudioTarget { Flac, Mp3 };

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

struct FFmpegToolSettings
{
    std::wstring Executable{ L"bundled" };
    FlacFormatSettings Flac{};
    Mp3FormatSettings Mp3{};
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
};
