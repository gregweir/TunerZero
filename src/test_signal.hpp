// Shared test-signal generation for the detector tests and the accuracy
// harness: plain sines, harmonic stacks, white noise, clipping and DC offset.
// Desktop-test-only code; not compiled into tuner-core and not shipped.
#ifndef TUNERZERO_TEST_SIGNAL_HPP
#define TUNERZERO_TEST_SIGNAL_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "pitch.hpp"

namespace tz_test {

constexpr int kDefaultSampleRate = 48000;
constexpr double kFullScale = 32767.0;

namespace detail {
constexpr double kPi = 3.14159265358979323846;
}  // namespace detail

// Buffer length for a signal of `hz`: the caller's `count`, or, when count is
// 0, the banded analysis window for that pitch at `sample_rate`. Requesting
// zero count for an unanalyseable frequency returns the minimum window.
inline size_t sample_count_for(double hz, size_t count, int sample_rate) {
    return count != 0 ? count : tz::analysis_window(sample_rate, hz);
}

// Pure sine of `hz` (or of the buffer's rendered pitch) with peak amplitude
// `amplitude`, in full-scale units. count 0 means the analysis window for hz.
inline std::vector<int16_t> make_sine(double hz, size_t count = 0,
                                      int sample_rate = kDefaultSampleRate,
                                      double amplitude = 0.4) {
    std::vector<int16_t> samples(sample_count_for(hz, count, sample_rate), 0);
    const double peak = amplitude * kFullScale;
    const double step = 2.0 * detail::kPi * hz / static_cast<double>(sample_rate);
    for (size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<int16_t>(
            std::lrint(peak * std::sin(step * static_cast<double>(i))));
    }
    return samples;
}

// Harmonic stack: amplitudes[k] weights harmonic k + 1, so index 0 is the
// fundamental. The mix is normalized so the sum of amplitudes maps onto
// `amplitude` peak, which never clips regardless of the weights given.
// count 0 means the analysis window for hz. Zero total weight yields silence.
inline std::vector<int16_t> make_harmonic(double hz,
                                          std::initializer_list<double> amplitudes,
                                          size_t count = 0,
                                          int sample_rate = kDefaultSampleRate,
                                          double amplitude = 0.4) {
    double total = 0.0;
    for (const double a : amplitudes) {
        total += std::fabs(a);
    }
    std::vector<int16_t> samples(sample_count_for(hz, count, sample_rate), 0);
    if (total <= 0.0) {
        return samples;
    }
    const double peak = amplitude * kFullScale / total;
    const double step = 2.0 * detail::kPi * hz / static_cast<double>(sample_rate);
    size_t k = 0;
    for (const double a : amplitudes) {
        const double weight = a * peak;
        const double harmonic_step = step * static_cast<double>(k + 1);
        for (size_t i = 0; i < samples.size(); ++i) {
            samples[i] = static_cast<int16_t>(samples[i] + std::lrint(
                weight * std::sin(harmonic_step * static_cast<double>(i))));
        }
        ++k;
    }
    return samples;
}

// White noise of fixed amplitude, from a deterministic 32-bit LCG so every run
// of a test sees the same samples.
inline std::vector<int16_t> make_noise(size_t count, uint32_t seed = 0x5eed1234u,
                                       double amplitude = 0.3) {
    std::vector<int16_t> samples(count, 0);
    uint32_t state = seed;
    const double peak = amplitude * kFullScale;
    for (size_t i = 0; i < samples.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        const double uniform = static_cast<double>(state >> 8) / 16777216.0;
        samples[i] = static_cast<int16_t>(std::lrint(peak * (2.0 * uniform - 1.0)));
    }
    return samples;
}

// Hard-clips every sample of `samples` to the range +/- limit (full-scale
// units, clamped into the representable int16 range).
inline void clip(std::vector<int16_t>& samples, double limit) {
    int32_t bound = static_cast<int32_t>(std::lrint(std::fabs(limit)));
    if (bound > 32767) bound = 32767;
    for (int16_t& s : samples) {
        if (s > bound) s = static_cast<int16_t>(bound);
        if (s < -bound) s = static_cast<int16_t>(-bound);
    }
}

inline int16_t clamp_to_int16(double value) {
    double v = value;
    if (v < -32768.0) v = -32768.0;
    if (v > 32767.0) v = 32767.0;
    return static_cast<int16_t>(std::lrint(v));
}

// Adds a constant DC offset to every sample, saturating at int16 limits, so
// DC-rejection behaviour can be tested against the same signal without it.
inline void add_offset(std::vector<int16_t>& samples, double offset) {
    for (int16_t& s : samples) {
        s = clamp_to_int16(static_cast<double>(s) + offset);
    }
}

}  // namespace tz_test

#endif
