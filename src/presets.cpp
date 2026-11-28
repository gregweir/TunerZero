// The preset data table. Octave placements here were verified against
// published references before encoding (guitar SPN tables; violin/mandolin
// G3-D4-A4-E5; banjo gDGBD and gCGCD with a HIGH G4 fifth string; Irish tenor
// banjo G2-D3-A3-E4; Irish bouzouki GDAD/GDAE course bases). Doubled courses:
// mandolin and the included Irish bouzouki setups use unison pairs.
#include "presets.hpp"

namespace tz {

const std::array<Preset, kPresetCount> kPresets = {{
    // Guitar, single strings, low to high display order.
    {"Guitar", "Standard",
     {{{40, 0}, 1},   // E2
      {{45, 0}, 1},   // A2
      {{50, 0}, 1},   // D3
      {{55, 0}, 1},   // G3
      {{59, 0}, 1},   // B3
      {{64, 0}, 1}},  // E4
     6, false},
    {"Guitar", "Drop D",
     {{{38, 0}, 1},   // D2
      {{45, 0}, 1},   // A2
      {{50, 0}, 1},   // D3
      {{55, 0}, 1},   // G3
      {{59, 0}, 1},   // B3
      {{64, 0}, 1}},  // E4
     6, false},
    {"Guitar", "DADGAD",
     {{{38, 0}, 1},   // D2
      {{45, 0}, 1},   // A2
      {{50, 0}, 1},   // D3
      {{55, 0}, 1},   // G3
      {{57, 0}, 1},   // A3
      {{62, 0}, 1}},  // D4
     6, false},
    {"Guitar", "Open G",
     {{{38, 0}, 1},   // D2
      {{43, 0}, 1},   // G2
      {{50, 0}, 1},   // D3
      {{55, 0}, 1},   // G3
      {{59, 0}, 1},   // B3
      {{62, 0}, 1}},  // D4
     6, false},
    {"Guitar", "Open D",
     {{{38, 0}, 1},   // D2
      {{45, 0}, 1},   // A2
      {{50, 0}, 1},   // D3
      {{54, 0}, 1},   // F#3
      {{57, 0}, 1},   // A3
      {{62, 0}, 1}},  // D4
     6, false},

    // Violin: single strings, the same pitches as the mandolin.
    {"Violin", "Standard",
     {{{55, 0}, 1},   // G3
      {{62, 0}, 1},   // D4
      {{69, 0}, 1},   // A4
      {{76, 0}, 1}},  // E5
     4, false},

    // Mandolin: violin pitches, doubled in UNISON courses.
    {"Mandolin", "Standard",
     {{{55, 55}, 2},  // G3 G3
      {{62, 62}, 2},  // D4 D4
      {{69, 69}, 2},  // A4 A4
      {{76, 76}, 2}}, // E5 E5
     4, true},

    // 5-string banjo: fretted strings then the fifth (drone) string as the
    // LAST course — a HIGH G4, so the lowest-to-highest string scan ends on it.
    {"5-String Banjo", "Open G",
     {{{50, 0}, 1},   // D3
      {{55, 0}, 1},   // G3
      {{59, 0}, 1},   // B3
      {{62, 0}, 1},   // D4
      {{67, 0}, 1}},  // g4 (fifth string)
     5, false},
    {"5-String Banjo", "Double C",
     {{{48, 0}, 1},   // C3
      {{55, 0}, 1},   // G3
      {{60, 0}, 1},   // C4
      {{62, 0}, 1},   // D4
      {{67, 0}, 1}},  // g4 (fifth string)
     5, false},

    // Irish tenor banjo: GDAE an octave below the mandolin/violin.
    {"Irish Tenor Banjo", "Standard",
     {{{43, 0}, 1},   // G2
      {{50, 0}, 1},   // D3
      {{57, 0}, 1},   // A3
      {{64, 0}, 1}},  // E4
     4, false},

    // Irish bouzouki: all-unison GDAD and GDAE. Some instruments use
    // strings gauged for octaves on the two bass courses; use Chromatic
    // with the maker's pitches for those setups.
    {"Irish Bouzouki", "GDAD",
     {{{43, 43}, 2},  // G2 + G2
      {{50, 50}, 2},  // D3 + D3
      {{57, 57}, 2},  // A3 + A3
      {{62, 62}, 2}}, // D4 + D4
     4, true},
    {"Irish Bouzouki", "GDAE",
     {{{43, 43}, 2},  // G2 + G2
      {{50, 50}, 2},  // D3 + D3
      {{57, 57}, 2},  // A3 + A3
      {{64, 64}, 2}}, // E4 + E4
     4, true},
}};

namespace {

// Largest flattened string count: 6 courses x 2 strings.
constexpr int kMaxStrings = 12;

}  // namespace

int string_count(const Preset& preset) {
  int count = 0;
  for (int course = 0; course < preset.course_count; ++course) {
    count += preset.courses[course].strings;
  }
  return count;
}

int string_midi(const Preset& preset, int index) {
  // Flatten the strings in course order — courses are stored low to high,
  // each doubled course low string then high string. No sorting: the walk
  // follows the data table exactly, so out-of-order table rows show up in
  // this walk (and the preset tests reject them) instead of being masked.
  int midi[kMaxStrings] = {};
  int count = 0;
  for (int course = 0; course < preset.course_count; ++course) {
    const Course& c = preset.courses[course];
    for (int string = 0; string < c.strings && count < kMaxStrings; ++string) {
      midi[count++] = c.midi[string];
    }
  }
  if (index < 0 || index >= count) {
    return 0;  // Out-of-range reads get a safe sentinel, never garbage.
  }
  return midi[index];
}

}  // namespace tz
