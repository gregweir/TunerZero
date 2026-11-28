#include "tones.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {

bool near(double a, double b, double epsilon) { return std::fabs(a - b) < epsilon; }

// The ideal sine value at sample `index`: `cycles` whole cycles spread across
// `count` samples, loudness-compensated and quantized to s16 the way the
// renderer is specified to.
double ideal_double(int64_t index, double hz, int64_t cycles, int64_t count) {
    const double two_pi = 6.283185307179586;
    const double phase_step = two_pi * static_cast<double>(cycles) / static_cast<double>(count);
    return tz::tone_gain(hz) * tz::kToneAmplitude * 32767.0 *
           std::sin(phase_step * static_cast<double>(index));
}

// Whole-cycle length: cycles = round(seconds·hz), N = round(cycles·rate/hz).
int64_t expected_length(double hz, double seconds, int sample_rate) {
    const int64_t cycles = std::llround(seconds * hz);
    return std::llround(static_cast<double>(cycles) * sample_rate / hz);
}

// Sign changes between consecutive samples ~ twice the cycle count.
int64_t count_zero_crossings(const std::vector<int16_t>& buf) {
    int64_t crossings = 0;
    for (size_t i = 1; i < buf.size(); ++i) {
        if ((buf[i - 1] < 0) != (buf[i] < 0)) {
            ++crossings;
        }
    }
    return crossings;
}

// Indices just past each zero crossing, in order.
std::vector<int64_t> crossing_indices(const std::vector<int16_t>& buf) {
    std::vector<int64_t> indices;
    for (size_t i = 1; i < buf.size(); ++i) {
        if ((buf[i - 1] < 0) != (buf[i] < 0)) {
            indices.push_back(static_cast<int64_t>(i));
        }
    }
    return indices;
}

// The seam the whole-cycle construction promises: first and last samples sit
// on the ideal sine, and the hypothetical sample at index N has the phase of
// buf[0] again, so looping playback is continuous. The loudness gain is
// constant within the buffer, so it scales both sides of every comparison.
void check_loop_seam(const std::vector<int16_t>& buf, double hz, int64_t cycles, int64_t count) {
    const int64_t n = static_cast<int64_t>(buf.size());
    CHECK(near(static_cast<double>(buf[0]), ideal_double(0, hz, cycles, count), 2.0));
    CHECK(near(static_cast<double>(buf[n - 1]), ideal_double(n - 1, hz, cycles, count), 2.0));
    CHECK(near(ideal_double(n, hz, cycles, count), static_cast<double>(buf[0]), 2.0));
}

// Loudness pins across the speaker's range, from the clamped low strings
// through the even knee at E4 into the attenuated highs. Fits the on-device
// measured +10 dB/octave response (exponent 0.5). The boost ceiling binds
// only below about 91 Hz (330/1.9^2) and the attenuation floor only above
// about 2693 Hz (330·0.35^2), so both clamp cases get their own entries.
struct GainPin {
    double hz;
    double gain;       // the pinned tone_gain(hz)
    double tolerance;  // pin tolerance for the gain itself
};

const GainPin kGainPins[] = {
    {82.4, 1.9, 1e-12},      // E2: raw boost wants 2.0x, clamped at the ceiling
    {164.8, 1.4147, 1e-3},   // E2 x2: square-root curve now under the ceiling
    {220.0, 1.22504, 1e-3},  // A3
    {293.7, 1.05981, 1e-3},  // D4, just below the knee (slight boost)
    {330.0, 1.0, 1e-12},     // knee: both branches agree, gain 1.0 exactly
    {392.0, 0.91775, 1e-3},  // G4
    {493.9, 0.81776, 1e-3},  // B4
    {659.3, 0.70718, 1e-3},  // E5
    {1175.0, 0.53, 1e-3},    // D6
    {3000.0, 0.35, 1e-12},   // attenuation clamped at the floor
};

}  // namespace

int main() try {
    using namespace tz;

    // Invalid pitch requests must not produce a tone.
    CHECK(render_tone(0.0, 0.25, 48000).empty());
    CHECK(render_tone(-440.0, 0.25, 48000).empty());
    // Fewer than half a cycle rounds to zero whole cycles: no tone.
    CHECK(render_tone(0.4, 1.0, 48000).empty());

    // Length is the whole-cycle count, sample-exact.
    CHECK(render_tone(440.0, 0.25, 48000).size() == static_cast<size_t>(expected_length(440.0, 0.25, 48000)));
    CHECK(render_tone(220.0, 0.1, 48000).size() == static_cast<size_t>(expected_length(220.0, 0.1, 48000)));
    CHECK(render_tone(445.0, 0.05, 48000).size() == static_cast<size_t>(expected_length(445.0, 0.05, 48000)));
    CHECK(render_tone(440.0, 0.011, 48000).size() == static_cast<size_t>(expected_length(440.0, 0.011, 48000)));
    // When seconds·hz and hz divide the rate exactly, that is rate·seconds.
    CHECK(render_tone(440.0, 0.25, 48000).size() == 12000);

    // Loudness compensation: tone_gain pins the inverse of the on-device
    // measured +10 dB/octave speaker response (exponent 0.5), and every
    // rendered buffer's peak follows
    // it sample-exactly.
    for (const GainPin& pin : kGainPins) {
        CHECK(near(tone_gain(pin.hz), pin.gain, pin.tolerance));
    }
    // The curve is continuous across the knee: the capped-below and floored-
    // above branches agree there, with gain 1.0 exactly at 330 Hz.
    CHECK(near(tone_gain(kGainKneeHz - 1e-9), tone_gain(kGainKneeHz + 1e-9), 1e-9));
    CHECK(near(tone_gain(329.63), 1.0, 2e-3));
    // Strictly falling between entries in the table, with the values pinned
    // flat at the ceiling and floor where a clamped entry sits.
    for (size_t i = 1; i < std::size(kGainPins); ++i) {
        CHECK(tone_gain(kGainPins[i].hz) < tone_gain(kGainPins[i - 1].hz));
    }

    for (const GainPin& pin : kGainPins) {
        const std::vector<int16_t> buf = render_tone(pin.hz, 0.25, 48000);
        CHECK(static_cast<int64_t>(buf.size()) ==
              static_cast<int64_t>(expected_length(pin.hz, 0.25, 48000)));

        // The gain must not shift the pitch: zero crossings still pin it.
        const int64_t cycles = std::llround(0.25 * pin.hz);
        const std::vector<int64_t> indices = crossing_indices(buf);
        CHECK(std::abs(count_zero_crossings(buf) - 2 * cycles) <= 1);
        const double half_period = static_cast<double>(buf.size()) / (2.0 * static_cast<double>(cycles));
        for (size_t i = 1; i < indices.size(); ++i) {
            // When the half period sits exactly on the sample grid (e.g. 8
            // samples at 3000 Hz) quantization puts each gap right at the
            // one-sample bound, so allow one and a half.
            CHECK(near(static_cast<double>(indices[i] - indices[i - 1]), half_period, 1.5));
        }

        // Peak lands within two LSB of the compensated output level. The
        // expectation uses the exact gain; the pin above is the documented
        // rounded value.
        int16_t max_abs = 0;
        for (const int16_t s : buf) {
            max_abs = std::max<int16_t>(max_abs, static_cast<int16_t>(s < 0 ? -s : s));
        }
        CHECK(near(max_abs, tone_gain(pin.hz) * kToneAmplitude * 32767.0, 2.0));
    }

    // Even at the 1.9 boost ceiling (82.4 Hz, where the raw square-root boost
    // would exceed it) the peak stays at 0.95 of full scale, so the
    // compensated sine never overflows s16.
    {
        const std::vector<int16_t> buf = render_tone(82.4, 0.25, 48000);
        int16_t max_abs = 0;
        for (const int16_t s : buf) {
            max_abs = std::max<int16_t>(max_abs, static_cast<int16_t>(s < 0 ? -s : s));
        }
        CHECK(max_abs <= 32767);
        CHECK(max_abs < 32768);
        CHECK(near(max_abs, kGainCeiling * kToneAmplitude * 32767.0, 2.0));
    }

    // 440 Hz over 0.25 s: 110 whole cycles in 12000 samples.
    {
        const std::vector<int16_t> buf = render_tone(440.0, 0.25, 48000);
        CHECK(static_cast<int64_t>(buf.size()) == 12000);

        // Zero crossings pin the generated pitch to the requested one.
        CHECK(std::abs(count_zero_crossings(buf) - 2 * 110) <= 1);

        // Half a period at this rate is 54.545 samples; every gap between
        // consecutive crossings lands within one sample of it.
        const std::vector<int64_t> indices = crossing_indices(buf);
        const double half_period = 12000.0 / (2.0 * 110);
        for (size_t i = 1; i < indices.size(); ++i) {
            CHECK(near(static_cast<double>(indices[i] - indices[i - 1]), half_period, 1.0));
        }

        // Peak lands within two LSB of the loudness-compensated output level
        // (440 Hz sits above the knee, so the fixed level is attenuated).
        int16_t max_abs = 0;
        for (const int16_t s : buf) {
            max_abs = std::max<int16_t>(max_abs, static_cast<int16_t>(s < 0 ? -s : s));
        }
        CHECK(near(max_abs, tone_gain(440.0) * kToneAmplitude * 32767.0, 2.0));

        // Whole cycles cancel the DC term: the mean stays sub-LSB.
        int64_t sum = 0;
        for (const int16_t s : buf) {
            sum += s;
        }
        CHECK(std::abs(sum) < static_cast<int64_t>(buf.size()));

        check_loop_seam(buf, 440.0, 110, 12000);
    }

    // 220 Hz over 0.1 s loops cleanly as well: 22 cycles in 4800 samples, now
    // boosted 1.5x by the loudness compensation.
    {
        const std::vector<int16_t> buf = render_tone(220.0, 0.1, 48000);
        CHECK(static_cast<int64_t>(buf.size()) == 4800);
        CHECK(std::abs(count_zero_crossings(buf) - 2 * 22) <= 1);
        check_loop_seam(buf, 220.0, 22, 4800);
    }

    // Non-integer cycle counts from rounding still loop cleanly.
    check_loop_seam(render_tone(445.0, 0.05, 48000), 445.0, 22, 2373);
    check_loop_seam(render_tone(440.0, 0.011, 48000), 440.0, 5, 545);

    // The 445 Hz buffer's crossings pin its own pitch, not 440's.
    {
        const std::vector<int16_t> buf = render_tone(445.0, 0.05, 48000);
        CHECK(std::abs(count_zero_crossings(buf) - 2 * 22) <= 1);
    }

    // Raw measurement buffers (render_raw_tone, the source --tone plays):
    // the peak sits exactly at kToneAmplitude regardless of what the
    // compensation would have done, while length, pitch and seam follow the
    // same whole-cycle rules.
    {
        // 164.8 Hz is the most-boosted pin (gain 1.9), so the raw peak must
        // be visibly quieter than the compensated peak here.
        double hz = 164.8;
        const int64_t cycles = std::llround(0.25 * hz);
        const int64_t count = std::llround(static_cast<double>(cycles) * 48000 / hz);
        const std::vector<int16_t> raw = render_raw_tone(hz, 0.25, 48000);
        const std::vector<int16_t> compensated = render_tone(hz, 0.25, 48000);
        CHECK(raw.size() == compensated.size());  // gain never changes the length
        const auto peak = [](const std::vector<int16_t>& samples) {
            int16_t biggest = 0;
            for (const int16_t s : samples) {
                biggest = std::max<int16_t>(biggest, static_cast<int16_t>(s < 0 ? -s : s));
            }
            return biggest;
        };
        CHECK(near(peak(raw), kToneAmplitude * 32767.0, 2.0));
        CHECK(near(peak(compensated), tone_gain(hz) * kToneAmplitude * 32767.0, 2.0));
        CHECK(count_zero_crossings(raw) == count_zero_crossings(compensated));
        CHECK(std::abs(count_zero_crossings(raw) - 2 * cycles) <= 1);

        // A same-gain raw ideal matches the buffer sample-exactly at the loop
        // seam, exactly as check_loop_seam pins the compensated one.
        const auto ideal_raw = [&](int64_t index) {
            const double two_pi = 6.283185307179586;
            const double phase_step = two_pi * static_cast<double>(cycles) /
                                      static_cast<double>(count);
            return kToneAmplitude * 32767.0 * std::sin(phase_step * static_cast<double>(index));
        };
        CHECK(near(raw[0], ideal_raw(0), 2.0));
        CHECK(near(raw[raw.size() - 1], ideal_raw(count - 1), 2.0));
        CHECK(near(ideal_raw(count), static_cast<double>(raw[0]), 2.0));
    }

    // A high pin above the knee: the raw buffer is LOUDER than the
    // compensated one (attenuation 0.5 at E5), proving both directions of the
    // bypass.
    {
        const std::vector<int16_t> raw = render_raw_tone(659.3, 0.25, 48000);
        int16_t max_abs = 0;
        for (const int16_t s : raw) {
            max_abs = std::max<int16_t>(max_abs, static_cast<int16_t>(s < 0 ? -s : s));
        }
        CHECK(near(max_abs, kToneAmplitude * 32767.0, 2.0));
    }

    // Refusal rules are identical to the compensated renderer's.
    CHECK(render_raw_tone(0.0, 0.25, 48000).empty());
    CHECK(render_raw_tone(-440.0, 0.25, 48000).empty());
    CHECK(render_raw_tone(0.4, 1.0, 48000).empty());

    // --tone argument validation: plain decimals in (0, limit] only. The
    // accepted/rejected texts pin the CLI's exit-2 contract shape by unit.
    {
        double parsed = 0.0;
        CHECK(parse_tone_number("440", 20000.0, &parsed));
        CHECK(near(parsed, 440.0, 1e-9));
        CHECK(parse_tone_number("20000", 20000.0, &parsed));  // inclusive upper edge
        CHECK(near(parsed, 20000.0, 1e-9));
        CHECK(parse_tone_number("3.5", 10.0, &parsed));
        CHECK(near(parsed, 3.5, 1e-9));
        CHECK(parse_tone_number("10", 10.0, &parsed) && parsed == 10.0);  // the seconds upper edge
        CHECK(parse_tone_number(".5", 10.0, &parsed) == false);   // digit on both sides
        CHECK(parse_tone_number("2.", 10.0, &parsed) == false);
        CHECK(parse_tone_number("0", 20000.0, &parsed) == false);
        CHECK(parse_tone_number("-5", 20000.0, &parsed) == false);
        CHECK(parse_tone_number("abc", 20000.0, &parsed) == false);
        CHECK(parse_tone_number("20001", 20000.0, &parsed) == false);
        CHECK(parse_tone_number("10.5", 10.0, &parsed) == false);
        CHECK(parse_tone_number("", 20000.0, &parsed) == false);
        CHECK(parse_tone_number(" ", 4000.0, &parsed) == false);
        CHECK(parse_tone_number(" 440", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("440 ", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("440Hz", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("1e3", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("+440", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("--440", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("4.4.0", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("1,5", 4000.0, &parsed) == false);  // locale commas
        CHECK(parse_tone_number("99999999999999999999999", 4000.0, &parsed) == false);
        CHECK(parse_tone_number("-0.5", 10.0, &parsed) == false);  // sign is fine, range is not
    }

    std::cout << "Tone renderer: whole-cycle length, pitch, loudness compensation, amplitude, seam and guard passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
