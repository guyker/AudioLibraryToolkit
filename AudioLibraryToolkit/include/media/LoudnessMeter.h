#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

// ITU-R BS.1770-4 / EBU R128 integrated loudness with sample peak, used for ReplayGain 2.0.
// Gating blocks are kept so an album value can be gated over the blocks of all its tracks.
class LoudnessMeter
{
public:
    // channelWeights: one BS.1770 weight per channel (1.0 front, 1.41 surround, 0 LFE).
    LoudnessMeter(int sampleRate, std::vector<double> channelWeights);

    // One sample per channel, nominally in [-1, 1].
    void AddFrame(const double* samples);

    // Mean-square energies of the 400 ms gating blocks (75% overlap) completed so far.
    const std::vector<double>& Blocks() const { return _blocks; }
    std::vector<double> TakeBlocks() { return std::move(_blocks); }
    double SamplePeak() const { return _peak; }

    // Gated integrated loudness in LUFS; empty when no block passes the absolute gate (silence or < 400 ms).
    static std::optional<double> IntegratedLoudness(const std::vector<double>& blocks);

private:
    struct Biquad
    {
        double b0, b1, b2, a1, a2;
    };
    struct BiquadState
    {
        double x1{ 0 }, x2{ 0 }, y1{ 0 }, y2{ 0 };
    };
    static double Run(const Biquad& filter, BiquadState& state, double input);

    int _sampleRate;
    std::vector<double> _weights;
    Biquad _shelf{};
    Biquad _highPass{};
    std::vector<BiquadState> _shelfState;
    std::vector<BiquadState> _highPassState;
    std::size_t _subBlockIndex{ 0 };
    std::size_t _subBlockEnd{ 0 };
    std::size_t _samples{ 0 };
    double _subBlockSum{ 0 };
    std::size_t _subBlockCount{ 0 };
    // The last three completed 100 ms sub-blocks (energy sum and sample count).
    std::array<double, 3> _recentSums{};
    std::array<std::size_t, 3> _recentCounts{};
    std::size_t _completedSubBlocks{ 0 };
    std::vector<double> _blocks;
    double _peak{ 0 };
};

// A measured source: its gating blocks (needed only for album gain) and sample peak.
struct LoudnessMeasurement
{
    std::vector<double> blocks;
    double peak{ 0 };
};

namespace ReplayGain
{
// ReplayGain 2.0 reference level (LUFS).
inline constexpr double ReferenceLufs = -18.0;
// "-6.52 dB" and "0.988553" as written to REPLAYGAIN_* tags.
std::string FormatGain(double lufs);
std::string FormatPeak(double peak);
// RFC 7845 R128_*_GAIN: Q7.8 integer gain to the EBU R128 reference (-23 LUFS), e.g. "-1290".
inline constexpr double R128ReferenceLufs = -23.0;
std::string FormatR128Gain(double lufs);
}
