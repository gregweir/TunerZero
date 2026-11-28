#include "tones.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace tz {

// Shared whole-cycle sine renderer. `gain` is constant within a buffer, so the
// whole-cycle, seam-free and DC-free semantics are unchanged by it; render_tone
// passes the loudness compensation and render_raw_tone passes 1.0.
std::vector<int16_t> render_tone_at_gain(double hz, double seconds, int sample_rate, double gain) {
    std::vector<int16_t> samples;
    if (hz <= 0.0 || seconds <= 0.0 || sample_rate <= 0) {
        return samples;
    }

    // Whole cycles only, so end to start loops without a phase seam.
    const int64_t cycles = std::llround(seconds * hz);
    if (cycles < 1) {
        return samples;
    }
    const int64_t count = std::llround(static_cast<double>(cycles) * sample_rate / hz);
    if (count < 1) {
        return samples;
    }

    // Sample exactly `cycles` cycles across `count` samples. The phase of the
    // sample after the last is 2*pi*cycles, identical to that of the first, so
    // looping playback is continuous. The rendered frequency is therefore
    // cycles/sample_rate*count Hz, within a fraction of a Hz of the request.
    samples.reserve(static_cast<size_t>(count));
    const double amplitude = gain * kToneAmplitude * 32767.0;
    const double phase_step = 2.0 * 3.141592653589793 * static_cast<double>(cycles) /
                              static_cast<double>(count);
    for (int64_t i = 0; i < count; ++i) {
        samples.push_back(static_cast<int16_t>(
            std::lrint(amplitude * std::sin(phase_step * static_cast<double>(i)))));
    }
    return samples;
}

// Inverse of the measured speaker response (+10 dB/octave over the fitted
// 165-880 Hz band, exponent 10/20), applied only within physical reach: boost
// capped so the s16 sine cannot clip, attenuation floored so the high strings
// stay audible. Constant within a buffer, so the whole-cycle, seam-free and
// DC-free semantics of render_tone are unchanged.
double tone_gain(double hz) {
    const double ratio = kGainKneeHz / hz;  // precondition: hz > 0
    if (hz <= kGainKneeHz) {
        return std::min(kGainCeiling, std::pow(ratio, kGainExponent));
    }
    return std::max(kGainFloor, std::pow(ratio, kGainExponent));
}

std::vector<int16_t> render_tone(double hz, double seconds, int sample_rate) {
    return render_tone_at_gain(hz, seconds, sample_rate, tone_gain(hz));
}

std::vector<int16_t> render_raw_tone(double hz, double seconds, int sample_rate) {
    return render_tone_at_gain(hz, seconds, sample_rate, 1.0);
}

// Plain-decimal lexical check plus a strtod conversion of the checked text.
// The lexical pass keeps strtod's number-format and locale extensions
// (surrounding whitespace, exponents, hex floats, locale decimal separators)
// out of the CLI contract.
bool parse_tone_number(std::string_view text, double limit, double* value) {
    std::string_view digits = text;
    if (!digits.empty() && digits[0] == '-') {
        digits.remove_prefix(1);
    }
    const auto all_digits = [](std::string_view part) {
        return !part.empty() &&
               part.find_first_not_of("0123456789") == std::string_view::npos;
    };
    const std::size_t point = digits.find('.');
    if (point == std::string_view::npos) {
        if (!all_digits(digits)) {
            return false;
        }
    } else {
        if (digits.find('.', point + 1) != std::string_view::npos) {
            return false;  // at most one decimal point
        }
        // "5." and ".5" are malformed here: a plain decimal puts at least one
        // digit on each side of the point.
        if (!all_digits(digits.substr(0, point)) ||
            !all_digits(digits.substr(point + 1))) {
            return false;
        }
    }

    const std::string nul_terminated(text);
    errno = 0;
    char* end = nullptr;
    const double parsed = std::strtod(nul_terminated.c_str(), &end);
    if (end != nul_terminated.c_str() + nul_terminated.size() || errno == ERANGE ||
        !std::isfinite(parsed) || parsed <= 0.0 || parsed > limit) {
        return false;
    }
    *value = parsed;
    return true;
}

}  // namespace tz
