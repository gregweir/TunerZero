// Tuner state machine and persistence: the UI-free object the screen drives.
// Owns mode/preset/string/A4/tone state, feeds the detector each frame, and
// applies the level, confidence and stability gates before any reading leaves.
#ifndef TUNERZERO_TUNER_HPP
#define TUNERZERO_TUNER_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace tz {

enum class Mode { chromatic, instrument };
enum class Status { valid, unstable, signal_absent, tone_playing };

// Everything the tuner remembers between runs: mode, preset and string
// selection, A4 calibration and the tone preference. `tone_octave` is the
// log2 multiplier the reference tone plays at (0/1/2 = x1/x2/x4); it changes
// only what the speaker sounds, never the tuning target.
struct State {
    Mode mode{Mode::chromatic};
    int preset_index{0};
    int string_index{0};
    double a4_hz{440.0};
    bool tone_on{false};
    int tone_octave{0};
};

// One frame's answer. `midi` is the nearest note in chromatic mode or the
// selected string's fixed target in instrument mode, and -1 with everything
// else zeroed whenever the frame does not read valid (the status line replaces
// the reading, so nothing stale can linger on screen).
struct Reading {
    Status status;
    int midi;
    double measured_hz;
    double cents;
};

// Consecutive agreeing frames before a reading counts as valid.
constexpr int kStableFrames = 2;

// Level gate: frames whose DC-removed RMS falls below this fraction of the
// 32768 full-scale amplitude read as signal_absent. Second on-device step of
// 2026-11-28: an external D3 sine registers at the microphone at RMS 20.3
// (0.00062 of scale), so the gate sits at 0.0006 (RMS 19.7, about 4.4x over
// the measured idle noise floor of RMS 4.5). Noise protection stays layered:
// frames above the gate that are not confident pitch still answer the honest
// Unstable state, and the pitch-confidence gate plus the stability filter
// guard against in-tune flashes.
constexpr double kRmsGate = 0.0006;

// A4 calibration clamp range.
constexpr double kA4MinHz = 415.0;
constexpr double kA4MaxHz = 466.0;

class Tuner {
public:
    // The initial state is sanitized (indices into range, A4 clamped in).
    explicit Tuner(State initial = {});

    const State& state() const;

    void toggle_mode();
    // Cycles one preset in `dir` and reselects the lowest string.
    void cycle_preset(int dir);
    // Moves one string within the preset's course order, wrapping both ends.
    void select_string(int dir);
    // Adds `delta_hz` to the A4 calibration, clamped to kA4MinHz..kA4MaxHz.
    // A non-finite delta is ignored; a no-op change leaves the stability
    // filter running.
    void adjust_a4(double delta_hz);
    void reset_a4();
    void set_tone_on(bool on);

    // Steps the tone octave 0 -> 1 -> 2 -> 0 (x1/x2/x4). This moves only what
    // the speaker will sound: the target, the stability filter and all frame
    // state stay exactly as they are.
    void cycle_tone_octave();

    // The pitch the reference tone should play right now: the current
    // target's frequency (target_midi() resolution, see below) times the
    // octave multiplier. 0.0 when there is no target (chromatic mode before
    // any gate-passing frame): the caller must not request a tone without a
    // valid pitch.
    double tone_hz() const;

    // The target the current state points at: the selected string's MIDI note
    // in instrument mode, or in chromatic mode the nearest note of the most
    // recent gate-passing frame (-1 before any frame, and -1 whenever that
    // frame was silence, noise or tone-blocked: the target never lags behind
    // the audio).
    int target_midi() const;

    // One analysis frame in, one Reading out. `samples`/`count` is a frame
    // sized by tz::analysis_window; the detector runs in place and no
    // allocation happens on this path.
    Reading update(const int16_t* samples, size_t count, int sample_rate);

private:
    void frames_invalidated();

    State state_;
    // Stability filter: the previous gate-passing frame's nearest note and the
    // run of consecutive agreeing frames so far.
    bool have_frame_{false};
    int last_nearest_{-1};
    int streak_{0};
    // Most recent gate-passing frame, for the chromatic target readout.
    bool have_target_{false};
    double last_measured_hz_{0.0};
};

// Persistence record magic, as a text field at the head of the state file.
inline constexpr const char* kStateMagic = "TZ1";

// Loads and strictly validates the state record at `path` into `out`: any
// missing, truncated, corrupt or out-of-range record leaves `out` as the
// defaults and returns false. True only for a fully valid record.
bool load_state(const std::string& path, State* out);

// Writes the state atomically (mkstemp + fsync + rename) as one text record.
// Refuses out-of-range state rather than saving something load_state would
// reject, and returns false without touching the destination on any failure.
bool save_state(const std::string& path, const State& state);

// Default state file location: $XDG_CONFIG_HOME/tunerzero/state, else
// $HOME/.config/tunerzero/state (only when the environment value is an
// absolute path); an empty path when neither resolves — the caller decides.
std::filesystem::path state_path();

}  // namespace tz

#endif
