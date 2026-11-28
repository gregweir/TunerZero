// Reference-tone generation: the sine TunerZero plays through its speaker so
// a player can tune by ear. Pure sample math, no audio device dependency.
#ifndef TUNERZERO_TONES_HPP
#define TUNERZERO_TONES_HPP

#include <cstdint>
#include <string_view>
#include <vector>

namespace tz {

// Fixed output level: roughly -6 dBFS, loud enough for the quiet speaker but
// still clip-safe for a pure sine.
constexpr double kToneAmplitude = 0.50;

// Loudness compensation for the Cardputer Zero speaker, whose response rises
// about 10 dB per octave (measured on-device 2026-11-28 through the mic loop,
// log-linear across the fitted 165-880 Hz band): each string sounds roughly
// three times as loud as the one an octave below, so E4 and up come through
// loud while E2, A2 and D3 nearly vanish. tone_gain inverts that measured
// response as (kGainKneeHz/hz)^kGainExponent, the exponent being the measured
// dB/octave slope divided by 20, but only within physical reach: below the
// knee the boost is capped at kGainCeiling, chosen so the effective amplitude
// never exceeds 0.95 of full scale (0.95/0.5) and a pure sine still cannot
// clip, and above it the attenuation bottoms out at kGainFloor. Low strings
// are meant to be paired with the Tab octave control, which lifts them into
// the responsive band where the curve flattens the loudness across strings.
constexpr double kGainKneeHz = 330.0;  // E4 region, the speaker's even-loudness band
constexpr double kGainExponent = 0.5;  // measured +10.0 dB/oct: exponent = 10/20
constexpr double kGainCeiling = 1.9;   // boost cap: keeps amplitude at most 0.95 of full scale
constexpr double kGainFloor = 0.35;    // attenuation floor above the knee

// Loudness-compensation gain for a pitch of `hz` Hz: (kGainKneeHz/hz) raised
// to kGainExponent, capped at kGainCeiling below kGainKneeHz and floored at
// kGainFloor above it. The gain is 1.0 exactly at the knee and continuous
// across it. Precondition: hz > 0 (the caller guarantees a valid pitch,
// exactly as render_tone's callers must).
double tone_gain(double hz);

// Reference-tone buffer of `seconds` seconds at `sample_rate` for a pitch of
// `hz`. The buffer holds a whole number of cycles (seconds·hz rounded to the
// nearest integer, spread across the exact sample count), so it loops through
// playback without a phase seam at a frequency within a fraction of a Hz of
// the request. Returns an empty vector when the request is not a playable
// tone (hz <= 0, or fewer than half a cycle); the caller must not request a
// tone without a valid pitch.
std::vector<int16_t> render_tone(double hz, double seconds, int sample_rate);

// The measurement twin of render_tone: the same whole-cycle, seam-free sine
// at exactly kToneAmplitude, with tone_gain's loudness compensation bypassed.
// The --tone CLI uses it because a speaker-response measurement wants a flat
// source — the compensation is fitted FROM this measurement, so the source it
// plays must not apply it. Every buffer-length and refusal rule of render_tone
// holds identically.
std::vector<int16_t> render_raw_tone(double hz, double seconds, int sample_rate);

// Strict numeric validation for the --tone CLI's hz and seconds values. Only
// a plain decimal number is accepted: an optional leading '-', digits, and at
// most one '.', each side of which must carry at least one digit — no
// whitespace, signs beyond the leading '-', exponents or trailing characters.
// The value must be strictly greater than zero and at most `limit`. On success
// stores the parsed value in *value and returns true; anything else returns
// false with *value untouched. The CLI turns false into a usage exit, so the
// caller only needs the boolean.
bool parse_tone_number(std::string_view text, double limit, double* value);

}  // namespace tz

#endif
