// Preset data table tests: every course MIDI value is pinned to the octaves
// verified against published references (see the task verification notes).
#include "presets.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

using tz::kPresets;
using tz::Course;
using tz::Preset;

namespace {

// The data table itself is ordered low to high, independent of how
// string_midi() flattens it: strings within a course are stored low then
// high, and course pitches never dip across the preset. Walks raw courses[]
// so an out-of-order table row fails here even though string_midi() itself
// never reorders.
bool courses_ordered_low_to_high(const tz::Preset& preset) {
    for (int course = 0; course < preset.course_count; ++course) {
        const tz::Course& c = preset.courses[course];
        if (c.strings == 2 && c.midi[0] > c.midi[1]) return false;
        if (course > 0 && c.midi[0] < preset.courses[course - 1].midi[0]) return false;
    }
    return true;
}

bool name_is(const tz::Preset& preset, const char* instrument, const char* tuning) {
    return std::string(preset.instrument) == instrument
        && std::string(preset.tuning) == tuning;
}

// Asserts the instrument/tuning names, course count, string count and all
// course MIDI targets of a single-string-course preset.
void check_single_courses(const tz::Preset& preset, const char* instrument,
                          const char* tuning, int expected_midi[], int course_count) {
    CHECK(name_is(preset, instrument, tuning));
    CHECK(preset.course_count == course_count);
    CHECK(!preset.all_unison);
    CHECK(tz::string_count(preset) == course_count);
    for (int i = 0; i < course_count; ++i) {
        CHECK(preset.courses[i].strings == 1);
        CHECK(preset.courses[i].midi[0] == expected_midi[i]);
    }
    CHECK(courses_ordered_low_to_high(preset));
}

// Asserts a doubled-course preset (strings=2) with given pair MIDI targets.
void check_doubled_courses(const tz::Preset& preset, const char* instrument,
                           const char* tuning, int expected_pairs[][2],
                           int course_count, bool all_unison) {
    CHECK(name_is(preset, instrument, tuning));
    CHECK(preset.course_count == course_count);
    CHECK(preset.all_unison == all_unison);
    CHECK(tz::string_count(preset) == 2 * course_count);
    for (int i = 0; i < course_count; ++i) {
        CHECK(preset.courses[i].strings == 2);
        CHECK(preset.courses[i].midi[0] == expected_pairs[i][0]);
        CHECK(preset.courses[i].midi[1] == expected_pairs[i][1]);
        CHECK(tz::string_midi(preset, 2 * i) == expected_pairs[i][0]);
        CHECK(tz::string_midi(preset, 2 * i + 1) == expected_pairs[i][1]);
        if (all_unison) {
            CHECK(preset.courses[i].midi[0] == preset.courses[i].midi[1]);
        } else {
            // Octave pairs: differing octave, same pitch class.
            CHECK(preset.courses[i].midi[1] == preset.courses[i].midi[0] + 12);
        }
    }
    CHECK(courses_ordered_low_to_high(preset));
}

}  // namespace

int main() try {
    using namespace tz;

    CHECK(kPresetCount == 12);

    // Guitar: five single-string-course tunings, low to high display order.
    {
        int midi[] = {40, 45, 50, 55, 59, 64};  // E2 A2 D3 G3 B3 E4
        check_single_courses(kPresets[0], "Guitar", "Standard", midi, 6);
    }
    {
        int midi[] = {38, 45, 50, 55, 59, 64};  // D2 A2 D3 G3 B3 E4
        check_single_courses(kPresets[1], "Guitar", "Drop D", midi, 6);
    }
    {
        int midi[] = {38, 45, 50, 55, 57, 62};  // D2 A2 D3 G3 A3 D4
        check_single_courses(kPresets[2], "Guitar", "DADGAD", midi, 6);
    }
    {
        int midi[] = {38, 43, 50, 55, 59, 62};  // D2 G2 D3 G3 B3 D4
        check_single_courses(kPresets[3], "Guitar", "Open G", midi, 6);
    }
    {
        int midi[] = {38, 45, 50, 54, 57, 62};  // D2 A2 D3 F#3 A3 D4
        check_single_courses(kPresets[4], "Guitar", "Open D", midi, 6);
    }

    // Violin: single strings G3 D4 A4 E5.
    {
        int midi[] = {55, 62, 69, 76};
        check_single_courses(kPresets[5], "Violin", "Standard", midi, 4);
    }

    // Mandolin: violin pitches as doubled UNISON courses.
    {
        int pairs[][2] = {{55, 55}, {62, 62}, {69, 69}, {76, 76}};
        check_doubled_courses(kPresets[6], "Mandolin", "Standard", pairs, 4, true);
    }

    // 5-string banjo: four fretted courses plus the fifth (drone) string as a
    // separate last course, a HIGH G4 (MIDI 67), never folded into a low G.
    {
        int midi[] = {50, 55, 59, 62, 67};  // D3 G3 B3 D4 + g4
        check_single_courses(kPresets[7], "5-String Banjo", "Open G", midi, 5);
    }
    {
        int midi[] = {48, 55, 60, 62, 67};  // C3 G3 C4 D4 + g4
        check_single_courses(kPresets[8], "5-String Banjo", "Double C", midi, 5);
    }

    // Navigation order is the course-order walk: the fifth string is the LAST
    // course, so the walk reaches it at index 4 and Left/Right navigation at
    // position 4 wraps; index 3 is the first string D4.
    CHECK(string_midi(kPresets[7], 4) == 67);
    CHECK(string_midi(kPresets[7], 3) == 62);
    CHECK(string_midi(kPresets[8], 4) == 67);

    // Out-of-range flattened reads get the documented sentinel, never garbage.
    CHECK(string_midi(kPresets[0], -1) == 0);
    CHECK(string_midi(kPresets[0], 6) == 0);

    // Irish tenor banjo: GDAE an octave below mandolin/violin.
    {
        int midi[] = {43, 50, 57, 64};  // G2 D3 A3 E4
        check_single_courses(kPresets[9], "Irish Tenor Banjo", "Standard", midi, 4);
    }

    // Irish bouzouki: eight targets in all-unison GDAD and GDAE.
    {
        int pairs[][2] = {{43, 43}, {50, 50}, {57, 57}, {62, 62}};
        check_doubled_courses(kPresets[10], "Irish Bouzouki", "GDAD", pairs, 4, true);
    }
    {
        int pairs[][2] = {{43, 43}, {50, 50}, {57, 57}, {64, 64}};
        check_doubled_courses(kPresets[11], "Irish Bouzouki", "GDAE", pairs, 4, true);
    }

    // The two GDAE-family entries are distinct presets (different instruments,
    // different stringing and course layout), not duplicate rows.
    CHECK(std::string(kPresets[9].instrument) != std::string(kPresets[11].instrument));
    CHECK(string_count(kPresets[9]) == 4);
    CHECK(string_count(kPresets[11]) == 8);

    // Flattened string counts as pinned by the plan.
    CHECK(string_count(kPresets[0]) == 6);   // guitar
    CHECK(string_count(kPresets[5]) == 4);   // violin
    CHECK(string_count(kPresets[6]) == 8);   // mandolin: 4 courses x 2
    CHECK(string_count(kPresets[7]) == 5);   // banjo
    CHECK(string_count(kPresets[8]) == 5);
    CHECK(string_count(kPresets[9]) == 4);   // tenor banjo
    CHECK(string_count(kPresets[10]) == 8);  // bouzouki: 4 courses x 2
    CHECK(string_count(kPresets[11]) == 8);

    // The data table of every preset is ordered low to high: strings within a
    // course low then high, course pitches never dipping across the preset.
    for (int i = 0; i < static_cast<int>(kPresetCount); ++i) {
        CHECK(courses_ordered_low_to_high(kPresets[i]));
    }

    std::cout << "Instrument presets: 12 tunings with verified octaves passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
