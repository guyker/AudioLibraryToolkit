#pragma once

#include "LoudnessMeter.h"
#include "MediaRecord.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

struct RepairPcmProof
{
    bool clean = false;
    std::uint64_t samples = 0;
    int bits = 0;
    std::string format, pcmSha256, flacMd5, error;
    bool invalidBitstream = false;
    // Verified source range of a rejected packet, not necessarily the offending byte.
    // Both are absent when no exact packet is attributable (including drain errors).
    std::optional<std::uint64_t> errorOffset, errorPacketSize;
};

class DecodeAnalyzer
{
public:
    static void Analyze(const std::filesystem::path& filePath, MediaRecord& record,
        bool includeSignalAnalysis);
    static RepairPcmProof Prove(const std::filesystem::path& path, bool flac,
        std::optional<std::uint64_t> frameOffset = {}, bool retainPartialPcm = false);
    static std::optional<std::string> FileSha256(const std::filesystem::path& path);
    static std::optional<std::string> BytesSha256(std::string_view bytes);
    // Decodes the best audio stream and measures BS.1770 loudness blocks and sample peak.
    static bool MeasureLoudness(const std::filesystem::path& path, LoudnessMeasurement& measurement,
        std::string& error);

    // While alive, Prove on this thread reports its input byte fraction (0..1), throttled.
    class ScopedProgress
    {
    public:
        explicit ScopedProgress(std::function<void(double)> callback);
        ~ScopedProgress();
        ScopedProgress(const ScopedProgress&) = delete;
        ScopedProgress& operator=(const ScopedProgress&) = delete;

    private:
        std::function<void(double)> _previous;
    };
};
