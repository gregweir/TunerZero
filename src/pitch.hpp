// YIN fundamental-frequency detection: the analysis heart of TunerZero.
// Pure sample math over a caller-provided frame: no allocation on the hot
// path (it runs on the UI thread every hop), no capture or UI coupling.
#ifndef TUNERZERO_PITCH_HPP
#define TUNERZERO_PITCH_HPP

#include <cstddef>
#include <cstdint>

namespace tz {

// One analysis frame. `frequency_hz` is only meaningful when `probability`
// reaches the threshold the caller gates on; on a reject the frequency is
// zeroed, so callers can simply test `probability >= threshold` first.
struct PitchResult {
    double frequency_hz;
    double probability;
    double rms;
};

// Default gate for `frequency_hz`: callers treat anything below it as an
// unreliable reading and show "listening" instead of a pitch.
constexpr double kDefaultProbabilityThreshold = 0.15;

// YIN absolute threshold on the cumulative-mean-normalised difference
// function. Smaller is stricter; 0.15 sits in the classic 0.10-0.15 band and
// keeps accepted candidates at probability >= 0.85, far above the default
// probability gate, so the gate only ever rejects near-threshold dips.
constexpr double kYinAbsoluteThreshold = 0.15;

// Lag search bounds: periods outside [rate/kMaxFundamentalHz, rate/
// kMinFundamentalHz] are never considered. The floor sits below the lowest
// band edge (65 Hz) with margin for sub-sample interpolation; the ceiling is
// above every instrument preset note with margin.
constexpr double kMinFundamentalHz = 60.0;
constexpr double kMaxFundamentalHz = 4000.0;

// analysis_window never returns fewer than this many samples, however small
// or invalid the sample rate; a frame this short is only enough for a rough
// reading of the highest band.
constexpr size_t kMinAnalysisWindow = 256;

// Detects the fundamental of a monophonic frame with YIN: cumulative-mean-
// normalised difference function, first lag dipping under the absolute
// threshold (descended to its valley floor), sub-sample refinement of that
// lag by minimising the interpolated difference sum, per-frame RMS. `rms` is
// DC-removed, so a DC offset neither inflates it nor changes the detected
// pitch. Runs in place over the input with no per-call allocation and no
// shared state.
// `count` should be the size returned by analysis_window for the pitch band;
// fewer samples may fall under the search floor and yield no reading.
PitchResult detect_pitch(const int16_t* samples, size_t count, int sample_rate,
                         double probability_threshold = kDefaultProbabilityThreshold);

// Analysis frame length in samples for a pitch whose band edge is
// `band_low_hz`, scaled proportionally from the 48 kHz reference table
// (65 <= band < 130 -> 8192, 130 <= band < 260 -> 4096, otherwise 2048) and
// clamped to kMinAnalysisWindow. A `band_low_hz` below 65 stays in the
// largest tier; a non-positive `sample_rate` is treated as 48000. Callers
// must pass at least the returned size to detect_pitch.
size_t analysis_window(int sample_rate, double band_low_hz);

}  // namespace tz

#endif
