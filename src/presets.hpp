// Instrument and tuning preset data: the heart of Instrument mode.
// Every course's octave placement is pinned to published references; changes
// are data rows, never code (adding an instrument is one more table entry).
#ifndef TUNERZERO_PRESETS_HPP
#define TUNERZERO_PRESETS_HPP

#include <array>
#include <cstddef>

namespace tz {

// One course of strings. midi[0] is the course pitch; for a doubled course
// (strings == 2) midi[1] is the second string, an equal pitch (unison, the
// mandolin) or the course pitch an octave up (octave pair, the bouzouki).
// For a single string course (strings == 1) midi[1] is unused and 0.
struct Course {
  int midi[2];
  int strings;
};

// One selectable preset: an instrument tuning, courses ordered low to high.
// For the 5-string banjo the fifth (drone) string is the LAST course, so it
// is also the last flattened string and Left/Right navigation wraps onto it.
struct Preset {
  const char* instrument;   // e.g. "Guitar"
  const char* tuning;       // e.g. "Drop D"
  Course courses[6];
  int course_count;
  bool all_unison;          // mandolin-style doubled unison courses
};

inline constexpr std::size_t kPresetCount = 12;

// Selectable presets, low-to-high display order: guitar tunings, violin,
// mandolin, 5-string banjo (open G, double C), Irish tenor banjo,
// Irish bouzouki (GDAD, GDAE).
extern const std::array<Preset, kPresetCount> kPresets;

// Number of physical strings, counting both strings of every course
// (guitar 6, violin 4, mandolin 8, banjo 5, tenor banjo 4, bouzouki 8).
int string_count(const Preset& preset);

// The `index`-th string of the preset, flattened in COURSE order: courses are
// stored low to high, each doubled course its lower string first. This is the
// left-to-right navigation order; for the banjo the fifth (drone) string is
// the last course, so the walk ends on it and navigation wraps.
// Precondition: 0 <= index < string_count(preset).
int string_midi(const Preset& preset, int index);

}  // namespace tz

#endif
