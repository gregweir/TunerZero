// Note math for equal temperament tuning: the pure, UI-free core of TunerZero.
#ifndef TUNERZERO_NOTES_HPP
#define TUNERZERO_NOTES_HPP

namespace tz {

constexpr double kDefaultA4Hz = 440.0;

// Frequency in Hz of the equal-tempered MIDI note `midi`, given the tuning
// reference A4. MIDI 69 is A4.
double midi_to_hz(int midi, double a4_hz);

// Nearest equal-tempered MIDI note (with rounding) to a measured frequency.
int nearest_midi(double hz, double a4_hz);

// Deviation in cents of a measured frequency from the target MIDI note:
// 1200 * log2(measured / target).
double cents_between(double measured_hz, int target_midi, double a4_hz);

// Scientific octave name, e.g. "A4" for MIDI 69 and "F#5" for MIDI 78.
const char* note_name(int midi);

}  // namespace tz

#endif
