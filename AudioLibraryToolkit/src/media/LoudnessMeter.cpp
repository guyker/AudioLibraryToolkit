#include "LoudnessMeter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace {

double blockLoudness(double energy)
{
    return -0.691 + 10.0 * std::log10(energy);
}

}

LoudnessMeter::LoudnessMeter(int sampleRate, std::vector<double> channelWeights)
    : _sampleRate(sampleRate), _weights(std::move(channelWeights)),
      _shelfState(_weights.size()), _highPassState(_weights.size())
{
    // K-weighting pre-filter (high shelf) and RLB high-pass, recomputed for the sample rate (as libebur128).
    const double rate = static_cast<double>(sampleRate);
    {
        const double f0 = 1681.974450955533, gain = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan(std::numbers::pi * f0 / rate);
        const double vh = std::pow(10.0, gain / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        _shelf = { (vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
            2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0 };
    }
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan(std::numbers::pi * f0 / rate);
        const double a0 = 1.0 + k / q + k * k;
        _highPass = { 1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0 };
    }
    _subBlockEnd = static_cast<std::size_t>(sampleRate) / 10;
}

double LoudnessMeter::Run(const Biquad& filter, BiquadState& state, double input)
{
    const double output = filter.b0 * input + filter.b1 * state.x1 + filter.b2 * state.x2 -
        filter.a1 * state.y1 - filter.a2 * state.y2;
    state.x2 = state.x1;
    state.x1 = input;
    state.y2 = state.y1;
    state.y1 = output;
    return output;
}

void LoudnessMeter::AddFrame(const double* samples)
{
    double energy = 0;
    for (std::size_t channel = 0; channel < _weights.size(); ++channel) {
        const double sample = samples[channel];
        const double magnitude = std::fabs(sample);
        if (magnitude > _peak && std::isfinite(magnitude)) _peak = magnitude;
        if (_weights[channel] == 0) continue;
        const double filtered = Run(_highPass, _highPassState[channel], Run(_shelf, _shelfState[channel], sample));
        energy += _weights[channel] * filtered * filtered;
    }
    _subBlockSum += energy;
    ++_subBlockCount;
    if (++_samples < _subBlockEnd) return;

    // A 400 ms block is four consecutive 100 ms sub-blocks with integer boundaries floor(k * rate / 10).
    if (_completedSubBlocks >= 3) {
        const double sum = _recentSums[0] + _recentSums[1] + _recentSums[2] + _subBlockSum;
        const auto count = _recentCounts[0] + _recentCounts[1] + _recentCounts[2] + _subBlockCount;
        _blocks.push_back(sum / static_cast<double>(count));
    }
    _recentSums = { _recentSums[1], _recentSums[2], _subBlockSum };
    _recentCounts = { _recentCounts[1], _recentCounts[2], _subBlockCount };
    ++_completedSubBlocks;
    ++_subBlockIndex;
    _subBlockEnd = (_subBlockIndex + 1) * static_cast<std::size_t>(_sampleRate) / 10;
    _subBlockSum = 0;
    _subBlockCount = 0;
}

std::optional<double> LoudnessMeter::IntegratedLoudness(const std::vector<double>& blocks)
{
    constexpr double absoluteGate = -70.0;
    double sum = 0;
    std::size_t count = 0;
    for (const double energy : blocks) {
        if (energy > 0 && blockLoudness(energy) > absoluteGate) {
            sum += energy;
            ++count;
        }
    }
    if (count == 0) return std::nullopt;
    const double relativeGate = blockLoudness(sum / static_cast<double>(count)) - 10.0;
    sum = 0;
    count = 0;
    for (const double energy : blocks) {
        if (energy <= 0) continue;
        const double loudness = blockLoudness(energy);
        if (loudness > absoluteGate && loudness > relativeGate) {
            sum += energy;
            ++count;
        }
    }
    if (count == 0) return std::nullopt;
    return blockLoudness(sum / static_cast<double>(count));
}

std::string ReplayGain::FormatGain(double lufs)
{
    char text[32];
    double gain = ReferenceLufs - lufs;
    if (std::fabs(gain) < 0.005) gain = 0; // Avoid "-0.00 dB".
    std::snprintf(text, sizeof(text), "%.2f dB", gain);
    return text;
}

std::string ReplayGain::FormatR128Gain(double lufs)
{
    const double q78 = std::round((R128ReferenceLufs - lufs) * 256.0);
    return std::to_string(static_cast<int>(std::clamp(q78, -32768.0, 32767.0)));
}

std::string ReplayGain::FormatPeak(double peak)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.6f", peak);
    return text;
}
