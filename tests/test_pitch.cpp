#include "pitch.hpp"
#include "test_signal.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {
bool near(double a, double b, double epsilon) { return std::fabs(a - b) < epsilon; }

// Deviation in cents of a measured frequency from an arbitrary target.
double cents(double measured, double target) {
    return 1200.0 * std::log2(measured / target);
}

tz::PitchResult detect(const std::vector<int16_t>& samples, int sample_rate) {
    return tz::detect_pitch(samples.data(), samples.size(), sample_rate);
}
}  // namespace

int main() try {
    using namespace tz;

    // Banded window table at the 48 kHz reference, edge pins exact.
    CHECK(analysis_window(48000, 65.0) == 8192);
    CHECK(analysis_window(48000, 129.0) == 8192);
    CHECK(analysis_window(48000, 130.0) == 4096);
    CHECK(analysis_window(48000, 259.0) == 4096);
    CHECK(analysis_window(48000, 260.0) == 2048);
    CHECK(analysis_window(48000, 1200.0) == 2048);
    // Below the lowest band edge stays in the largest tier.
    CHECK(analysis_window(48000, 30.0) == 8192);
    // Away from 48 kHz the window scales proportionally.
    CHECK(analysis_window(44100, 110.0) == 7526);   // round(8192 * 44100 / 48000)
    CHECK(analysis_window(8000, 65.0) == 1365);     // round(8192 * 8000 / 48000)
    CHECK(analysis_window(1000, 65.0) == kMinAnalysisWindow);
    // A non-positive rate is treated as the 48 kHz reference.
    CHECK(analysis_window(0, 65.0) == 8192);

    // A plain 110 Hz sine over its own analysis window reads the pitch to
    // well inside a cent, with a confident probability and a sane rms.
    const PitchResult r110 = detect(tz_test::make_sine(110.0), 48000);
    CHECK(near(cents(r110.frequency_hz, 110.0), 0.0, 1.0));
    CHECK(r110.probability >= kDefaultProbabilityThreshold);
    CHECK(r110.rms > 0.0);

    // Exactness grid: every clean sine on its banded window within a cent.
    const double grid[] = {65.0, 82.4, 98.0, 110.0, 146.8, 220.0,
                           261.6, 329.6, 440.0, 659.3, 987.8, 1174.7};
    for (const double hz : grid) {
        const PitchResult r = detect(tz_test::make_sine(hz), 48000);
        CHECK(near(cents(r.frequency_hz, hz), 0.0, 1.0));
        CHECK(r.probability >= kDefaultProbabilityThreshold);
        CHECK(r.rms > 0.0);
    }

    // Harmonic stack with the fundamental a few dB under strong upper
    // partials: still f0, never an octave jump.
    for (const double hz : {98.0, 196.0, 392.0}) {
        const PitchResult r = detect(tz_test::make_harmonic(hz, {1.0, 0.5, 2.0, 0.3}), 48000);
        CHECK(std::fabs(cents(r.frequency_hz, hz)) < 50.0);
        CHECK(r.probability >= kDefaultProbabilityThreshold);
    }

    // Weak fundamental, 20 dB under both the 2nd and 3rd harmonics
    // (amplitudes {0.1, 1.0, 1.0}). The tuned detector keeps the true
    // fundamental here: the odd-order harmonics make the half-period lag an
    // expensive difference, so the first dip below the threshold stays at the
    // full period. Pinning the true-f0 outcome explicitly per plan ruling.
    for (const double hz : {110.0, 440.0}) {
        const PitchResult r = detect(tz_test::make_harmonic(hz, {0.1, 1.0, 1.0}), 48000);
        CHECK(near(cents(r.frequency_hz, hz), 0.0, 50.0));
        CHECK(r.probability >= kDefaultProbabilityThreshold);
    }

    // Silence reads zero probability and no pitch, exactly.
    const std::vector<int16_t> silence(analysis_window(48000, 110.0), 0);
    const PitchResult r_silence = detect(silence, 48000);
    CHECK(r_silence.probability == 0.0);
    CHECK(r_silence.frequency_hz == 0.0);
    CHECK(r_silence.rms == 0.0);

    // White noise never produces a confident reading.
    const PitchResult r_noise =
        detect(tz_test::make_noise(analysis_window(48000, 110.0)), 48000);
    CHECK(r_noise.probability < kDefaultProbabilityThreshold);
    CHECK(r_noise.frequency_hz == 0.0);
    CHECK(r_noise.rms > 0.0);

    // A hard-clipped sine is still the same pitch: either the reading stays
    // near the true frequency or the detector declines to answer (an octave
    // reading would satisfy neither).
    auto clipped = tz_test::make_sine(220.0, 0, 48000, 0.9);
    tz_test::clip(clipped, 0.4 * tz_test::kFullScale);
    const PitchResult r_clip = detect(clipped, 48000);
    CHECK(std::fabs(cents(r_clip.frequency_hz, 220.0)) < 50.0 ||
          r_clip.probability < kDefaultProbabilityThreshold);

    // A DC offset leaves both the pitch and the DC-removed rms untouched.
    const auto clean = tz_test::make_sine(110.0);
    auto with_dc = clean;
    tz_test::add_offset(with_dc, 8000.0);
    const PitchResult r_clean = detect(clean, 48000);
    const PitchResult r_dc = detect(with_dc, 48000);
    CHECK(near(cents(r_dc.frequency_hz, r_clean.frequency_hz), 0.0, 1.0));
    CHECK(std::fabs(r_dc.rms - r_clean.rms) < 0.01 * r_clean.rms + 1e-9);
    CHECK(r_dc.probability >= kDefaultProbabilityThreshold);

    // A caller with a stricter gate gets a below-gate probability and a
    // zeroed frequency even though the default gate accepted the reading;
    // a gate at or below the probability keeps it. A noisy frame sits far
    // enough below 1.0 for both sides to be stable (deterministic noise).
    auto noisy = tz_test::make_sine(220.0);
    const auto haze = tz_test::make_noise(noisy.size(), 7u, 0.08);
    for (size_t i = 0; i < noisy.size(); ++i) {
        noisy[i] = tz_test::clamp_to_int16(noisy[i] + haze[i]);
    }
    const PitchResult r_default = detect(noisy, 48000);
    CHECK(r_default.probability >= kDefaultProbabilityThreshold);
    CHECK(near(cents(r_default.frequency_hz, 220.0), 0.0, 5.0));
    const PitchResult r_strict = tz::detect_pitch(noisy.data(), noisy.size(), 48000, 0.99);
    CHECK(r_strict.probability < 0.99);
    CHECK(r_strict.frequency_hz == 0.0);
    const PitchResult r_lenient = tz::detect_pitch(noisy.data(), noisy.size(), 48000, 0.95);
    CHECK(r_lenient.probability >= 0.95);
    CHECK(near(r_lenient.frequency_hz, r_default.frequency_hz, 1e-12));

    // Short-frame boundary: 1602 samples at 48 kHz clamps tau_max to the
    // window (w-1 = 800 = the 60 Hz period), so the valley floor lands on the
    // top lag of the search. Refinement touches brackets one lag past there,
    // which must be skipped rather than read out of the frame. Asserts the
    // reading stays correct; run this binary under ASan/UBSan to confirm no
    // over-read (see task report for the command).
    const auto boundary = tz_test::make_sine(60.0, 1602);
    const PitchResult r_boundary = detect(boundary, 48000);
    CHECK(r_boundary.probability >= kDefaultProbabilityThreshold);
    CHECK(std::fabs(cents(r_boundary.frequency_hz, 60.0)) < 50.0);

    std::cout << "YIN pitch: banded windows, exact sines, harmonic stacks, "
                 "weak fundamental, short-frame and reject paths passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
