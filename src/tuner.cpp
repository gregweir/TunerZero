// Tuner state machine and persistence. See tuner.hpp for the object contract.
#include "tuner.hpp"

#include "notes.hpp"
#include "pitch.hpp"
#include "presets.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace tz {
namespace {

// The 32768 full-scale RMS denominator the level gate is expressed against.
constexpr double kFullScale = 32768.0;

// A state whose fields the persistence record can faithfully round-trip:
// indices inside the preset table and its string count, A4 finite and inside
// the clamp range, tone octave inside x1..x4. Mode and tone are always in
// range by type.
bool state_in_range(const State& state) {
    if (state.preset_index < 0 || state.preset_index >= static_cast<int>(kPresetCount)) {
        return false;
    }
    const int strings = string_count(kPresets[state.preset_index]);
    if (state.string_index < 0 || state.string_index >= strings) {
        return false;
    }
    if (state.tone_octave < 0 || state.tone_octave > 2) {
        return false;
    }
    return std::isfinite(state.a4_hz) && state.a4_hz >= kA4MinHz &&
           state.a4_hz <= kA4MaxHz;
}

// Constructor-side trust boundary: an out-of-range field falls back to its
// default instead of indexing garbage later.
State sanitized(State state) {
    if (state.preset_index < 0 || state.preset_index >= static_cast<int>(kPresetCount)) {
        state.preset_index = 0;
    }
    const int strings = string_count(kPresets[state.preset_index]);
    if (state.string_index < 0 || state.string_index >= strings) {
        state.string_index = 0;
    }
    if (!std::isfinite(state.a4_hz) || state.a4_hz < kA4MinHz || state.a4_hz > kA4MaxHz) {
        state.a4_hz = kDefaultA4Hz;
    }
    if (state.tone_octave < 0) {
        state.tone_octave = 0;
    }
    if (state.tone_octave > 2) {
        state.tone_octave = 2;
    }
    return state;
}

// The level gate reads the detector's DC-removed RMS, which is in s16 counts,
// as a fraction of full scale.
double level_of(double rms) { return rms / kFullScale; }

}  // namespace

Tuner::Tuner(State initial) : state_(sanitized(initial)) {}

const State& Tuner::state() const { return state_; }

// Any state-or-audio change that could move the target drops the stability
// filter's streak: agreement between frames only ever means something when the
// frames are consecutive and nothing in between has changed the target.
void Tuner::frames_invalidated() {
    have_frame_ = false;
    last_nearest_ = -1;
    streak_ = 0;
    have_target_ = false;
    last_measured_hz_ = 0.0;
}

void Tuner::toggle_mode() {
    state_.mode = state_.mode == Mode::chromatic ? Mode::instrument : Mode::chromatic;
    frames_invalidated();
}

void Tuner::cycle_preset(int dir) {
    if (dir == 0) return;
    int next = state_.preset_index + dir;
    next %= static_cast<int>(kPresetCount);
    if (next < 0) {
        next += static_cast<int>(kPresetCount);
    }
    state_.preset_index = next;
    state_.string_index = 0;  // entering a preset selects the lowest course
    frames_invalidated();
}

void Tuner::select_string(int dir) {
    if (dir == 0) return;
    const int strings = string_count(kPresets[state_.preset_index]);
    int next = state_.string_index + dir;
    next %= strings;
    if (next < 0) {
        next += strings;
    }
    state_.string_index = next;
    frames_invalidated();
}

void Tuner::adjust_a4(double delta_hz) {
    const double adjusted = state_.a4_hz + delta_hz;
    if (!std::isfinite(adjusted)) {
        return;  // a non-finite request cannot be honoured; keep the state
    }
    double a4 = adjusted;
    if (a4 < kA4MinHz) a4 = kA4MinHz;
    if (a4 > kA4MaxHz) a4 = kA4MaxHz;
    if (a4 == state_.a4_hz) {
        return;  // clamped into the same value: nothing changed, filter runs
    }
    state_.a4_hz = a4;
    frames_invalidated();
}

void Tuner::reset_a4() {
    adjust_a4(kDefaultA4Hz - state_.a4_hz);
}

void Tuner::set_tone_on(bool on) {
    if (on == state_.tone_on) return;
    state_.tone_on = on;
    frames_invalidated();
}

void Tuner::cycle_tone_octave() {
    state_.tone_octave = (state_.tone_octave + 1) % 3;
    // Deliberately no frames_invalidated(): the octave changes what the
    // speaker sounds, never the target a reading is measured against.
}

double Tuner::tone_hz() const {
    const int target = target_midi();
    if (target < 0) {
        return 0.0;
    }
    return midi_to_hz(target, state_.a4_hz) * (1 << state_.tone_octave);
}

int Tuner::target_midi() const {
    if (state_.mode == Mode::instrument) {
        return string_midi(kPresets[state_.preset_index], state_.string_index);
    }
    // Chromatic: the target is the nearest note of the most recent frame that
    // passed both gates, recomputed from the raw measurement every call so it
    // can never lag behind a pitch that has moved.
    if (!have_target_) {
        return -1;
    }
    return nearest_midi(last_measured_hz_, state_.a4_hz);
}

Reading Tuner::update(const int16_t* samples, size_t count, int sample_rate) {
    // While the reference tone plays, the microphone hears this app's own
    // note; nothing that frame says can be trusted, so answer the tone status
    // outright and keep the detector out of the way.
    if (state_.tone_on) {
        frames_invalidated();
        return Reading{Status::tone_playing, -1, 0.0, 0.0};
    }

    const PitchResult frame = detect_pitch(samples, count, sample_rate);

    // Level gate first: below the gate there is nothing to tune, whatever the
    // detector may think, and the filter starts fresh.
    if (level_of(frame.rms) < kRmsGate) {
        frames_invalidated();
        return Reading{Status::signal_absent, -1, 0.0, 0.0};
    }

    // Confidence gate: a below-threshold probability is an unstable frame, no
    // reading and no stale target.
    if (frame.probability < kDefaultProbabilityThreshold) {
        frames_invalidated();
        return Reading{Status::unstable, -1, 0.0, 0.0};
    }

    const int nearest = nearest_midi(frame.frequency_hz, state_.a4_hz);
    if (have_frame_ && nearest == last_nearest_) {
        ++streak_;
    } else {
        streak_ = 1;
    }
    have_frame_ = true;
    last_nearest_ = nearest;
    last_measured_hz_ = frame.frequency_hz;
    have_target_ = true;

    // In instrument mode the reading points at the selected string and cents
    // come off the measured/target ratio even when the player is near another
    // string; in chromatic mode both follow the pitch each frame.
    const int target =
        state_.mode == Mode::instrument
            ? string_midi(kPresets[state_.preset_index], state_.string_index)
            : nearest;

    if (streak_ < kStableFrames) {
        return Reading{Status::unstable, -1, 0.0, 0.0};
    }
    return Reading{
        Status::valid, target, frame.frequency_hz,
        cents_between(frame.frequency_hz, target, state_.a4_hz)};
}

bool load_state(const std::string& path, State* out) {
    if (out != nullptr) {
        *out = State{};  // every failure path answers with defaults
    }
    if (out == nullptr || path.empty()) {
        return false;
    }

    std::ifstream in(path);
    if (!in) {
        return false;
    }
    const std::string text{std::istreambuf_iterator<char>(in),
                           std::istreambuf_iterator<char>()};
    std::istringstream fields(text);

    std::string magic;
    int mode = -1;
    int preset_index = -1;
    int string_index = -1;
    double a4_hz = 0.0;
    int tone = -1;
    if (!(fields >> magic >> mode >> preset_index >> string_index >> a4_hz >> tone)) {
        return false;
    }
    // The tone-octave field is optional on disk: a record without it was
    // written before the control existed, and it means x1. Anything after it
    // remains a trailing-token rejection, as before.
    int octave = 0;
    fields >> std::ws;
    if (!fields.eof()) {
        if (!(fields >> octave)) {
            return false;
        }
    }
    std::string extra;
    if (fields >> extra) {
        return false;  // trailing tokens: not a record we wrote
    }
    if (magic != kStateMagic) {
        return false;
    }
    if (mode < 0 || mode > 1 || tone < 0 || tone > 1 || octave < 0 || octave > 2) {
        return false;
    }
    const State parsed{static_cast<Mode>(mode), preset_index, string_index, a4_hz,
                       tone != 0, octave};
    if (!state_in_range(parsed)) {
        return false;
    }
    *out = parsed;
    return true;
}

bool save_state(const std::string& path, const State& state) {
    if (path.empty() || !state_in_range(state)) {
        return false;  // never write a record load_state would reject
    }

    std::filesystem::path file(path);
    std::error_code ec;
    if (!file.parent_path().empty()) {
        std::filesystem::create_directories(file.parent_path(), ec);
        if (ec) return false;
    }

    char record[64];
    const int length =
        std::snprintf(record, sizeof record, "%s %d %d %d %.6f %d %d\n", kStateMagic,
                      static_cast<int>(state.mode), state.preset_index,
                      state.string_index, state.a4_hz, state.tone_on ? 1 : 0,
                      state.tone_octave);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof record) {
        return false;
    }

    std::string temporary = path + ".tmp.XXXXXX";
    const int fd = ::mkstemp(temporary.data());
    if (fd < 0) return false;

    std::size_t written = 0;
    while (written < static_cast<size_t>(length)) {
        const ssize_t count =
            ::write(fd, record + written, static_cast<size_t>(length) - written);
        if (count <= 0) break;
        written += static_cast<size_t>(count);
    }
    // close() runs on every path past the successful open: the previous
    // short-circuit (`written == length && fsync == 0 && close == 0`) leaked
    // the descriptor whenever the write or the fsync failed first.
    const bool all_written = written == static_cast<size_t>(length);
    const bool synced = all_written && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    const bool complete = all_written && synced && closed;

    if (complete) {
        std::filesystem::rename(temporary, file, ec);
    }
    if (!complete || ec) {
        std::error_code remove_ec;
        std::filesystem::remove(temporary, remove_ec);
        return false;
    }
    return true;
}

std::filesystem::path state_path() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME");
        xdg != nullptr && std::filesystem::path(xdg).is_absolute()) {
        return std::filesystem::path(xdg) / "tunerzero" / "state";
    }
    if (const char* home = std::getenv("HOME");
        home != nullptr && std::filesystem::path(home).is_absolute()) {
        return std::filesystem::path(home) / ".config" / "tunerzero" / "state";
    }
    return {};
}

}  // namespace tz
