#include "notes.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {
bool near(double a, double b, double epsilon) { return std::fabs(a - b) < epsilon; }
}

int main() try {
    using namespace tz;

    // Equal temperament reference pitches (A4 = 440 Hz).
    CHECK(midi_to_hz(69, 440.0) == 440.0);
    CHECK(near(midi_to_hz(60, 440.0), 261.6255653, 1e-7));
    CHECK(near(midi_to_hz(40, 440.0), 82.40688923, 1e-7));
    CHECK(near(midi_to_hz(74, 440.0), 587.3295359, 1e-7));

    // An octave up is exactly double, for any tuning reference.
    CHECK(near(midi_to_hz(69 + 12, 440.0), 2.0 * 440.0, 1e-9));
    CHECK(near(midi_to_hz(69 + 12, 432.0), 2.0 * 432.0, 1e-9));

    // Tuning reference transposes every note.
    CHECK(near(midi_to_hz(69, 442.0), 442.0, 1e-9));

    // Nearest MIDI note to a measured frequency.
    CHECK(nearest_midi(425.0, 440.0) == 68);
    CHECK(nearest_midi(445.0, 440.0) == 69);
    CHECK(nearest_midi(74.0, 440.0) == 38);
    CHECK(nearest_midi(880.0, 440.0) == 81);

    // Cents offset recovers exactly the offset used to detune the note.
    for (const double offset : {-45.0, -25.0, -10.0, -3.0, 3.0, 10.0, 25.0, 45.0}) {
        const double hz = 440.0 * std::pow(2.0, offset / 1200.0);
        CHECK(near(cents_between(hz, 69, 440.0), offset, 1e-9));
    }
    // A note played in tune reads zero cents; a semitone off reads 100 cents.
    CHECK(near(cents_between(midi_to_hz(60, 440.0), 60, 440.0), 0.0, 1e-9));
    CHECK(near(cents_between(midi_to_hz(61, 440.0), 60, 440.0), 100.0, 1e-9));

    // Scientific octave naming (MIDI 69 = A4), sharps spelled with '#'.
    CHECK(std::string(note_name(69)) == "A4");
    CHECK(std::string(note_name(61)) == "C#4");
    CHECK(std::string(note_name(67)) == "G4");
    CHECK(std::string(note_name(38)) == "D2");
    CHECK(std::string(note_name(78)) == "F#5");
    // Scientific range floor and ceiling, clamped from any int input.
    CHECK(std::string(note_name(0)) == "C-1");
    CHECK(std::string(note_name(-1000)) == "C-1");
    CHECK(std::string(note_name(131)) == "B9");
    CHECK(std::string(note_name(1000)) == "B9");

    std::cout << "Note math: equal temperament, nearest note, cents offset and naming passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
