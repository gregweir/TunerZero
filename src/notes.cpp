#include "notes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tz {
namespace {

constexpr int kNoteCount = 12;

// Single caller at a time is fine for the tuner UI thread; the buffer is
// written before every read, never accumulated.
constexpr int kNameBufferSize = 5;

}  // namespace

double midi_to_hz(int midi, double a4_hz) {
    return a4_hz * std::pow(2.0, static_cast<double>(midi - 69) / 12.0);
}

int nearest_midi(double hz, double a4_hz) {
    return static_cast<int>(std::lround(69.0 + 12.0 * std::log2(hz / a4_hz)));
}

double cents_between(double measured_hz, int target_midi, double a4_hz) {
    return 1200.0 * std::log2(measured_hz / midi_to_hz(target_midi, a4_hz));
}

const char* note_name(int midi) {
    static constexpr char kNames[kNoteCount][4] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    // Scientific octave names run from C-1 (MIDI 0) to B9 (MIDI 131); clamp so
    // every int input names a real note and always fits the buffer.
    midi = std::clamp(midi, 0, 131);
    static char name[kNameBufferSize] = {};
    const int index = midi % kNoteCount;
    const int octave = midi / kNoteCount - 1;
    char* out = name;
    *out++ = kNames[index][0];
    if (kNames[index][1] == '#') *out++ = '#';
    if (octave < 0) *out++ = '-';
    *out++ = static_cast<char>('0' + std::abs(octave));
    *out = '\0';
    return name;
}

}  // namespace tz
