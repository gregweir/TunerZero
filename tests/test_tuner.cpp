// Tuner state machine and persistence tests: synthetic frames through a real
// detector, plus a mkdtemp-backed check of the load/save record.
#include "tuner.hpp"

#include "notes.hpp"
#include "pitch.hpp"
#include "presets.hpp"
#include "test_signal.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {
bool near(double a, double b, double epsilon) { return std::fabs(a - b) < epsilon; }

// Reads a file back verbatim, for building corrupt state records on disk.
std::string slurp(const std::filesystem::path& file) {
    std::ifstream in(file);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Repeats an update with one fixed frame: the stability filter wants several
// consecutive agreeing frames, and the same buffer is the simplest way.
tz::Reading update_n(tz::Tuner& tuner, const std::vector<int16_t>& frame, int times) {
    tz::Reading reading{tz::Status::signal_absent, -1, 0.0, 0.0};
    for (int i = 0; i < times; ++i) {
        reading = tuner.update(frame.data(), frame.size(), tz_test::kDefaultSampleRate);
    }
    return reading;
}
}  // namespace

int main() try {
    using namespace tz;
    using tz_test::make_noise;
    using tz_test::make_sine;

    // State defaults, exactly the brief's tuple.
    const Tuner fresh{};
    CHECK(fresh.state().mode == Mode::chromatic);
    CHECK(fresh.state().preset_index == 0);
    CHECK(fresh.state().string_index == 0);
    CHECK(fresh.state().a4_hz == 440.0);
    CHECK(fresh.state().tone_on == false);
    CHECK(fresh.state().tone_octave == 0);

    // A4 calibration clamps into 415.0-466.0 and resets back to A4.
    Tuner cal{};
    cal.adjust_a4(100.0);
    CHECK(cal.state().a4_hz == 466.0);
    cal.adjust_a4(-100.0);
    CHECK(cal.state().a4_hz == 415.0);
    cal.adjust_a4(22.1);
    CHECK(near(cal.state().a4_hz, 437.1, 1e-9));
    cal.reset_a4();
    CHECK(cal.state().a4_hz == kDefaultA4Hz);

    // Mode toggles both ways.
    Tuner modes{};
    modes.toggle_mode();
    CHECK(modes.state().mode == Mode::instrument);
    modes.toggle_mode();
    CHECK(modes.state().mode == Mode::chromatic);

    // Preset cycling wraps over all 12 entries, and entering a preset always
    // selects its lowest string again.
    Tuner preset_walk{};
    preset_walk.cycle_preset(-1);
    CHECK(preset_walk.state().preset_index == static_cast<int>(kPresetCount) - 1);
    CHECK(preset_walk.state().string_index == 0);
    preset_walk.cycle_preset(1);
    CHECK(preset_walk.state().preset_index == 0);
    preset_walk.select_string(2);
    CHECK(preset_walk.state().string_index == 2);
    preset_walk.cycle_preset(1);
    CHECK(preset_walk.state().preset_index == 1);
    CHECK(preset_walk.state().string_index == 0);

    // String selection wraps per preset: the guitar ends on its sixth string,
    // the banjo's walk ends on the fifth (drone) string.
    Tuner guitar{State{Mode::chromatic, 0, 5, 440.0, false}};
    guitar.select_string(1);
    CHECK(guitar.state().string_index == 0);
    guitar.select_string(-1);
    CHECK(guitar.state().string_index == 5);
    Tuner banjo{State{Mode::chromatic, 7, 4, 440.0, false}};
    banjo.select_string(1);
    CHECK(banjo.state().string_index == 0);
    banjo.select_string(-1);
    CHECK(banjo.state().string_index == 4);
    CHECK(string_midi(kPresets[7], 4) == 67);  // the drone string is last

    // target_midi in instrument mode follows the selected string.
    Tuner inst{State{Mode::instrument, 0, 0, 440.0, false}};
    CHECK(inst.target_midi() == 40);   // guitar standard E2
    inst.select_string(1);
    CHECK(inst.target_midi() == 45);
    Tuner inst5{State{Mode::instrument, 7, 4, 440.0, false}};
    CHECK(inst5.target_midi() == 67);
    // Chromatic has no fixed target before any frame: -1, not a frozen note.
    CHECK(inst5.state().mode == Mode::instrument);
    Tuner chrom_target{};
    CHECK(chrom_target.target_midi() == -1);

    // Chromatic 440: the first frame is inside the two-frame stability filter,
    // the second agrees and the reading goes valid at the nearest note.
    Tuner chrom{};
    const auto sine440 = make_sine(440.0);
    const Reading first = chrom.update(sine440.data(), sine440.size(), 48000);
    CHECK(first.status == Status::unstable);
    CHECK(first.midi == -1 && first.measured_hz == 0.0 && first.cents == 0.0);
    const Reading valid = chrom.update(sine440.data(), sine440.size(), 48000);
    CHECK(valid.status == Status::valid);
    CHECK(valid.midi == 69);
    CHECK(near(valid.measured_hz, 440.0, 1.0));
    CHECK(near(valid.cents, 0.0, 3.0));
    // The chromatic target follows the most recent accepted frame.
    CHECK(chrom.target_midi() == 69);

    // The pitch moves into the G#4 zone: the first differing frame resets the
    // filter, then the reading follows the new pitch - never a frozen note.
    const auto gsharp = make_sine(410.0);
    CHECK(chrom.update(gsharp.data(), gsharp.size(), 48000).status == Status::unstable);
    const Reading moved = chrom.update(gsharp.data(), gsharp.size(), 48000);
    CHECK(moved.status == Status::valid);
    CHECK(moved.midi == 68);
    CHECK(near(moved.cents, 1200.0 * std::log2(410.0 / midi_to_hz(68, kDefaultA4Hz)), 3.0));
    CHECK(near(moved.measured_hz, 410.0, 1.0));
    CHECK(chrom.target_midi() == 68);

    // Instrument mode: the target is the selected string, fixed, while the
    // input drifts 30 cents flat.
    Tuner string0{State{Mode::instrument, 0, 0, 440.0, false}};
    const double flat = midi_to_hz(40, kDefaultA4Hz) * std::pow(2.0, -30.0 / 1200.0);
    const auto flat_frame = make_sine(flat);
    CHECK(string0.update(flat_frame.data(), flat_frame.size(), 48000).status ==
          Status::unstable);
    const Reading fixed = string0.update(flat_frame.data(), flat_frame.size(), 48000);
    CHECK(fixed.status == Status::valid);
    CHECK(fixed.midi == 40);
    CHECK(near(fixed.cents, -30.0, 3.0));
    CHECK(near(fixed.measured_hz, flat, 0.5));
    CHECK(string0.target_midi() == 40);

    // Noise stays above the level gate but the detector declines: unstable on
    // every frame, and no stale chromatic target lingers.
    Tuner noisy{};
    const auto noise = make_noise(analysis_window(48000, 110.0));
    for (int i = 0; i < 3; ++i) {
        CHECK(noisy.update(noise.data(), noise.size(), 48000).status == Status::unstable);
    }
    CHECK(noisy.target_midi() == -1);

    // Silence and below-gate level: signal_absent, and the stability filter is
    // fresh afterwards (one frame of a good tone cannot read valid yet).
    Tuner silent{};
    const std::vector<int16_t> silence(analysis_window(48000, 440.0), 0);
    CHECK(silent.update(silence.data(), silence.size(), 48000).status == Status::signal_absent);
    // 0.0008 peak amplitude sits just under the 0.0006 gate (level 0.00057).
    const auto faint = make_sine(440.0, 0, 48000, 0.0008);
    CHECK(silent.update(faint.data(), faint.size(), 48000).status == Status::signal_absent);
    CHECK(silent.target_midi() == -1);
    CHECK(silent.update(sine440.data(), sine440.size(), 48000).status == Status::unstable);

    // Just above the level gate the reading flow survives: two frames of a
    // deliberately quiet sine read valid.
    Tuner quiet{};
    const auto quiet_frame = make_sine(440.0, 0, 48000, 0.004);
    const Reading quiet_first = quiet.update(quiet_frame.data(), quiet_frame.size(), 48000);
    CHECK(quiet_first.status == Status::unstable);
    const Reading quiet_second = quiet.update(quiet_frame.data(), quiet_frame.size(), 48000);
    CHECK(quiet_second.status == Status::valid);
    CHECK(quiet_second.midi == 69);

    // Gate boundary, from the second on-device step of 2026-11-28: the gate
    // sits at 0.0006 (RMS 19.7), just under the external D3 sine measured at
    // mic RMS 20.3. A peak-amplitude-A sine gives level A/sqrt(2), so 0.0008
    // stays below while 0.0009, 0.001 and 0.0015 all cross and read valid
    // after two agreeing frames.
    Tuner boundary_absent{};
    const auto just_below = make_sine(440.0, 0, 48000, 0.0008);
    CHECK(boundary_absent.update(just_below.data(), just_below.size(), 48000).status ==
          Status::signal_absent);
    Tuner boundary_first{};
    const auto just_above = make_sine(440.0, 0, 48000, 0.0009);
    CHECK(boundary_first.update(just_above.data(), just_above.size(), 48000).status ==
          Status::unstable);
    CHECK(boundary_first.update(just_above.data(), just_above.size(), 48000).status ==
          Status::valid);
    Tuner crossing_old_pin{};
    const auto relocated = make_sine(440.0, 0, 48000, 0.001);
    CHECK(crossing_old_pin.update(relocated.data(), relocated.size(), 48000).status ==
          Status::unstable);
    CHECK(crossing_old_pin.update(relocated.data(), relocated.size(), 48000).status ==
          Status::valid);
    Tuner boundary_mid{};
    const auto mid_pin = make_sine(440.0, 0, 48000, 0.0015);
    CHECK(boundary_mid.update(mid_pin.data(), mid_pin.size(), 48000).status ==
          Status::unstable);
    CHECK(boundary_mid.update(mid_pin.data(), mid_pin.size(), 48000).status ==
          Status::valid);
    Tuner boundary_high{};
    const auto high_pin = make_sine(440.0, 0, 48000, 0.0018);
    CHECK(boundary_high.update(high_pin.data(), high_pin.size(), 48000).status ==
          Status::unstable);
    CHECK(boundary_high.update(high_pin.data(), high_pin.size(), 48000).status ==
          Status::valid);

    // Tone octave: the cycle is 0 -> 1 -> 2 -> 0 (x1/x2/x4). It changes only
    // what the speaker plays, so it must not touch the stability filter: a
    // reading that was valid stays on the same agreement streak across the
    // cycle, exactly like the clamped no-op calibration above.
    Tuner octaves{};
    CHECK(octaves.state().tone_octave == 0);
    octaves.cycle_tone_octave();
    CHECK(octaves.state().tone_octave == 1);
    octaves.cycle_tone_octave();
    CHECK(octaves.state().tone_octave == 2);
    octaves.cycle_tone_octave();
    CHECK(octaves.state().tone_octave == 0);
    Tuner keep_valid{State{Mode::chromatic, 0, 5, 466.0, false}};
    CHECK(update_n(keep_valid, sine440, 2).status == Status::valid);
    keep_valid.cycle_tone_octave();
    CHECK(keep_valid.state().tone_octave == 1);
    CHECK(update_n(keep_valid, sine440, 1).status == Status::valid);

    // Out-of-range octave state is clamped into x1..x4 instead of trusted;
    // x0 would mean silence and past x4 nothing is gained.
    const Tuner oct_high{State{Mode::chromatic, 0, 0, 440.0, false, 9}};
    CHECK(oct_high.state().tone_octave == 2);
    const Tuner oct_low{State{Mode::chromatic, 0, 0, 440.0, false, -2}};
    CHECK(oct_low.state().tone_octave == 0);

    // tone_hz() follows the same target_midi() resolution as the screen: the
    // selected string in instrument mode, and 0.0 in chromatic mode before
    // any gate-passing frame. The x2/x4 multipliers are exact powers of two.
    Tuner inst_tone{State{Mode::instrument, 0, 0, 440.0, false}};
    CHECK(inst_tone.tone_hz() == midi_to_hz(40, inst_tone.state().a4_hz));
    inst_tone.cycle_tone_octave();
    CHECK(inst_tone.tone_hz() == midi_to_hz(40, inst_tone.state().a4_hz) * 2.0);
    inst_tone.cycle_tone_octave();
    CHECK(inst_tone.tone_hz() == midi_to_hz(40, inst_tone.state().a4_hz) * 4.0);
    Tuner chrom_tone{};
    CHECK(chrom_tone.tone_hz() == 0.0);  // no reading yet: nothing can play
    Tuner inst_tone5{State{Mode::instrument, 7, 4, 442.0, false, 2}};
    CHECK(inst_tone5.tone_hz() == midi_to_hz(67, 442.0) * 4.0);

    // Tone preference: update answers tone_playing regardless of input, and
    // switching the tone off restores the reading flow from a fresh filter.
    Tuner toned{State{Mode::chromatic, 0, 0, 440.0, false}};
    toned.set_tone_on(true);
    CHECK(toned.state().tone_on);
    const Reading tone_silence = toned.update(silence.data(), silence.size(), 48000);
    CHECK(tone_silence.status == Status::tone_playing);
    CHECK(tone_silence.midi == -1 && tone_silence.measured_hz == 0.0 && tone_silence.cents == 0.0);
    const Reading tone_signal = toned.update(sine440.data(), sine440.size(), 48000);
    CHECK(tone_signal.status == Status::tone_playing);
    CHECK(toned.target_midi() == -1);
    toned.set_tone_on(false);
    CHECK(toned.state().tone_on == false);
    CHECK(toned.update(sine440.data(), sine440.size(), 48000).status == Status::unstable);
    CHECK(toned.update(sine440.data(), sine440.size(), 48000).status == Status::valid);

    // A state change invalidates the stability filter; a no-op adjustment
    // (already clamped at the limit, same string) leaves the filter running.
    Tuner steady{State{Mode::chromatic, 0, 5, 466.0, false}};
    CHECK(update_n(steady, sine440, 2).status == Status::valid);
    steady.adjust_a4(100.0);  // clamped: 466.0 stays 466.0
    CHECK(steady.state().a4_hz == 466.0);
    CHECK(update_n(steady, sine440, 1).status == Status::valid);
    steady.select_string(1);  // real change: the filter resets
    CHECK(steady.state().string_index == 0);
    CHECK(steady.update(sine440.data(), sine440.size(), 48000).status == Status::unstable);
    CHECK(steady.update(sine440.data(), sine440.size(), 48000).status == Status::valid);

    // Instrument target changes also reset the filter, so an old string's
    // agreement count can never bless the new target.
    Tuner switcher{State{Mode::instrument, 0, 0, 440.0, false}};
    CHECK(update_n(switcher, sine440, 2).status == Status::valid);
    switcher.select_string(1);
    CHECK(switcher.update(sine440.data(), sine440.size(), 48000).status == Status::unstable);
    const Reading retarget = switcher.update(sine440.data(), sine440.size(), 48000);
    CHECK(retarget.status == Status::valid);
    CHECK(retarget.midi == 45);  // reading follows the new fixed target

    // Out-of-range constructor state is sanitized instead of trusted.
    const Tuner odd{State{Mode::instrument, 11, 3, 440.0, false}};
    CHECK(odd.state().string_index == 3);  // bouzouki GDAE has 8 strings
    const Tuner over{State{Mode::instrument, 11, 99, 440.0, false}};
    CHECK(over.state().string_index == 0);
    const Tuner back{State{Mode::instrument, -1, 0, 700.0, false}};
    CHECK(back.state().preset_index == 0);
    CHECK(back.state().a4_hz == 440.0);

    // ------------------------------------------------------------------
    // Persistence: roundtrip, strict validation, atomic save, path helper.
    // ------------------------------------------------------------------
    std::string scratch = "/tmp/tunerzero-test-XXXXXX";
    CHECK(mkdtemp(scratch.data()) != nullptr);
    const std::filesystem::path dir = scratch;
    const auto path = (dir / "state").string();

    const State custom{Mode::instrument, 7, 4, 442.0, true};
    CHECK(save_state(path, custom));
    State loaded{Mode::chromatic, 3, 2, 431.0, false};
    CHECK(load_state(path, &loaded));
    CHECK(loaded.mode == Mode::instrument);
    CHECK(loaded.preset_index == 7 && loaded.string_index == 4);
    CHECK(loaded.a4_hz == 442.0);
    CHECK(loaded.tone_on);
    CHECK(loaded.tone_octave == 0);

    // The octave field persists in the record: a saved x4 octave reads back.
    const State transposed{Mode::instrument, 7, 4, 442.0, true, 2};
    CHECK(save_state(path, transposed));
    State reloaded{Mode::chromatic, 3, 2, 431.0, false};
    CHECK(load_state(path, &reloaded));
    CHECK(reloaded.tone_on && reloaded.tone_octave == 2);

    // Legacy pre-octave records (magic + five fields) still load, with the
    // octave defaulting to 0: an app update must not lose a saved state.
    std::ofstream(path) << "TZ1 1 7 4 442.000000 1\n";
    State legacy{Mode::chromatic, 3, 2, 431.0, false};
    CHECK(load_state(path, &legacy));
    CHECK(legacy.mode == Mode::instrument && legacy.preset_index == 7 &&
          legacy.string_index == 4 && legacy.a4_hz == 442.0);
    CHECK(legacy.tone_on && legacy.tone_octave == 0);
    std::ofstream(path) << "TZ1 0 11 7 466.000000 0\n";
    State legacy_quiet{};
    CHECK(load_state(path, &legacy_quiet));
    CHECK(legacy_quiet.mode == Mode::chromatic && legacy_quiet.tone_on == false &&
          legacy_quiet.tone_octave == 0);

    // A missing file is not an error worth distinguishing: defaults, false.
    State missing{Mode::instrument, 3, 2, 431.0, true};
    CHECK(load_state((dir / "absent-state").string(), &missing) == false);
    CHECK(missing.mode == Mode::chromatic);
    CHECK(missing.preset_index == 0 && missing.string_index == 0);
    CHECK(missing.a4_hz == 440.0 && missing.tone_on == false);

    // Every malformed record loads back as defaults. The full default tuple is
    // pinned each time: strict validation, no partial salvage.
    const auto reject = [&](const std::string& record) {
        std::ofstream(path) << record;
        State out{Mode::instrument, 3, 2, 431.0, true};
        CHECK(load_state(path, &out) == false);
        CHECK(out.mode == Mode::chromatic);
        CHECK(out.preset_index == 0 && out.string_index == 0);
        CHECK(out.a4_hz == 440.0 && out.tone_on == false);
        CHECK(out.tone_octave == 0);
    };
    reject("TZ1 1 2 3\n");                // truncated
    reject("TZ1 1 2 3 442.0\n");          // truncated again (no tone field)
    reject("hello world\n");              // garbage
    reject("\n");                         // empty
    reject("TZ0 1 0 0 440.0 0\n");        // wrong magic
    reject("TZ1 2 0 0 440.0 0\n");        // mode token out of range
    reject("TZ1 -1 0 0 440.0 0\n");       // negative mode token
    reject("TZ1 1 12 0 440.0 0\n");       // preset index past the table
    reject("TZ1 0 0 12 440.0 0\n");       // string index past the guitar
    reject("TZ1 1 0 6 440.0 0\n");        // guitar has no seventh string
    reject("TZ1 0 0 0 500.0 0\n");        // A4 above the clamp range
    reject("TZ1 0 0 0 414.0 0\n");        // A4 below the clamp range
    reject("TZ1 1 0 0 440.0 7\n");        // tone token out of range
    reject("TZ1 1 0 0 440.0 0 junk\n");   // trailing tokens
    reject("TZ1 0 0 0 440.0 0 3\n");      // octave past x4
    reject("TZ1 0 0 0 440.0 0 9\n");      // octave well out of range
    reject("TZ1 0 0 0 440.0 0 -1\n");     // negative octave token
    reject("TZ1 0 0 0 440.0 0 x\n");      // non-numeric octave token
    reject("TZ1 0 0 0 440.0 0 0 junk\n"); // trailing tokens after the octave
    reject("TZ1 0 0 0 440.0 0 2 2\n");    // duplicated octave

    // The text on disk is exactly what save wrote: one record line, octave
    // appended after the tone field.
    CHECK(save_state(path, custom));
    CHECK(slurp(path).rfind("TZ1 1 7 4 442.000000 1 0\n", 0) == 0);
    CHECK(slurp(path).size() == std::string("TZ1 1 7 4 442.000000 1 0\n").size());
    CHECK(save_state(path, transposed));
    CHECK(slurp(path).rfind("TZ1 1 7 4 442.000000 1 2\n", 0) == 0);
    CHECK(slurp(path).size() == std::string("TZ1 1 7 4 442.000000 1 2\n").size());

    // Clamp boundaries are valid state, not corruption.
    std::ofstream(path) << "TZ1 1 0 0 415.0 1\n";
    State low{};
    CHECK(load_state(path, &low));
    CHECK(low.mode == Mode::instrument && low.preset_index == 0);
    CHECK(low.string_index == 0 && low.tone_on);
    CHECK(low.a4_hz == 415.0);
    std::ofstream(path) << "TZ1 0 11 7 466.0 0\n";
    State high{};
    CHECK(load_state(path, &high));
    CHECK(high.mode == Mode::chromatic && high.preset_index == 11);
    CHECK(high.string_index == 7 && high.tone_on == false);
    CHECK(high.a4_hz == 466.0);
    std::ofstream(path) << "TZ1 1 0 0 415.0 1 2\n";
    State transposed_low{};
    CHECK(load_state(path, &transposed_low));
    CHECK(transposed_low.a4_hz == 415.0 && transposed_low.tone_on);
    CHECK(transposed_low.tone_octave == 2);

    // save_state refuses to write a record load_state would reject, and the
    // previous good file is left untouched by every refusal.
    CHECK(save_state(path, custom));
    CHECK(load_state(path, &loaded) && loaded.preset_index == 7);
    CHECK(save_state(path, State{Mode::instrument, 12, 0, 440.0, false}) == false);
    CHECK(save_state(path, State{Mode::instrument, 11, 8, 440.0, false}) == false);
    CHECK(save_state(path, State{Mode::chromatic, 0, 99, 440.0, false}) == false);
    CHECK(save_state(path, State{Mode::chromatic, 0, 0, 700.0, false}) == false);
    CHECK(save_state(path, State{Mode::chromatic, 0, 0, 400.0, false}) == false);
    CHECK(save_state(path, State{Mode::chromatic, 0, 0, 440.0, false, 3}) == false);
    CHECK(save_state(path, State{Mode::chromatic, 0, 0, 440.0, false, -1}) == false);
    CHECK(load_state(path, &loaded) && loaded.preset_index == 7 && loaded.a4_hz == 442.0);

    // Atomic save: the record lands and no temp file is left behind.
    int temp_files = 0;
    bool saw_state = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().filename().string().find(".tmp") != std::string::npos) ++temp_files;
        if (entry.path().filename() == "state") saw_state = true;
    }
    CHECK(saw_state);
    CHECK(temp_files == 0);

    // Failure paths: the parent directory cannot be created (it is a file),
    // and an empty path is refused outright.
    std::ofstream(dir / "not-a-dir") << "occupied\n";
    CHECK(save_state((dir / "not-a-dir" / "state").string(), custom) == false);
    CHECK(save_state("", custom) == false);

    // state_path follows the XDG_CONFIG_HOME / HOME conventions; a relative
    // XDG value is ignored, and no environment at all resolves to nothing.
    const auto env_of = [](const char* name) {
        const char* value = std::getenv(name);
        return value != nullptr ? std::string(value) : std::string();
    };
    const std::string saved_xdg = env_of("XDG_CONFIG_HOME");
    const std::string saved_home = env_of("HOME");
    const auto restore_env = [&]() {
        if (saved_xdg.empty()) ::unsetenv("XDG_CONFIG_HOME");
        else ::setenv("XDG_CONFIG_HOME", saved_xdg.c_str(), 1);
        if (saved_home.empty()) ::unsetenv("HOME");
        else ::setenv("HOME", saved_home.c_str(), 1);
    };
    try {
        ::unsetenv("XDG_CONFIG_HOME");
        CHECK(state_path() == std::filesystem::path(saved_home) / ".config" / "tunerzero" / "state");
        ::setenv("XDG_CONFIG_HOME", "/xdg/root", 1);
        CHECK(state_path() == std::filesystem::path("/xdg/root") / "tunerzero" / "state");
        ::setenv("XDG_CONFIG_HOME", "relative/xdg", 1);
        CHECK(state_path() == std::filesystem::path(saved_home) / ".config" / "tunerzero" / "state");
        ::unsetenv("XDG_CONFIG_HOME");
        ::unsetenv("HOME");
        CHECK(state_path().empty());
    } catch (...) {
        restore_env();
        throw;
    }
    restore_env();

    std::filesystem::remove_all(dir);

    std::cout << "Tuner states, gates, stability filter, calibration, wrap navigation and persistence passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
