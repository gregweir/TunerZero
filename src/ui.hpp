// TunerZero UI: the screen, the app object that owns tuner + audio, and the
// key vocabulary the platform keyboards translate into. Platform backends
// (SDL desktop, framebuffer + evdev) live in main.cpp; everything here is
// platform-free.
#ifndef TUNERZERO_UI_HPP
#define TUNERZERO_UI_HPP

#include "audio.hpp"
#include "tuner.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "lvgl.h"

namespace tz::ui {

// Everything one physical key can ask the app to do. Nothing here knows how
// the request arrived: evdev and SDL both map onto these.
enum Key {
    none,
    toggle_tone,    // Space
    toggle_mode,    // Enter
    preset_up,      // Up: next preset
    preset_down,    // Down: previous preset
    string_next,    // Right: next string in course order
    string_prev,    // Left: previous string
    calibrate_up,   // '=': A4 +0.1 Hz
    calibrate_down, // '-': A4 -0.1 Hz
    reset_a4,       // Backspace/Delete: A4 back to 440.0
    tone_octave,    // Tab: cycle the tone octave x1/x2/x4
    quit,           // Esc
};

// Staleness watchdog for the capture feed: true when `ms_since_window` has
// passed since the last fully consumed analysis window and a displayed
// reading can no longer be trusted. The limit is three window lengths at the
// current band plus 500 ms of slack — wide enough for the slowest legal
// cadence (one 8192-sample window per 170 ms at 48 kHz is about 43 loop
// ticks) yet fast enough to retire a frozen reading seconds after a feed
// dies. Precondition: sample_rate > 0.
bool capture_looks_stale(int ms_since_window, std::size_t window_samples,
                         int sample_rate);

// The presenter: every object is created once in the constructor and updated
// in place by render(); nothing is ever created or destroyed per frame, and
// labels are touched only when their text actually changes.
class Screen {
public:
    Screen();

    // One render pass from the current tuner state, the latest reading and
    // the audio situation. `audio_ready` false pins the dedicated microphone
    // error state (mode/preset navigation still works; the tuner panels do
    // not show). `speaker_ok` false (capture live, playback failed) shows
    // the persistent speaker status instead of the error state. `dimmed`,
    // when given, is the last valid reading being held on screen after
    // signal loss: it drives the dimmed reading row and meter while the
    // real `reading` keeps driving the truthful status line. The hold
    // renders only while the status made the top row (see present_row): on
    // the wide presets the status wins the reading-fallback row and the
    // hold is suppressed.
    void render(const Tuner& tuner, const Reading& reading, bool audio_ready,
                bool speaker_ok, const Reading* dimmed = nullptr);

    // Microphone-error state feedback: a navigation key there changes state
    // and saves, but the priority status covers the context row, so the
    // result never reaches the screen. The next render after this call
    // flashes the fresh context into the reading-row fallback line for
    // kNavEchoMs of wall clock, then clears itself. Only the error state
    // acts on it; App only calls this there.
    void flash_context() { flash_pending_ = true; }

    // Inspectors the smoke test asserts on.
    const char* context_text() const { return context_cache_.c_str(); }
    const char* status_text() const { return status_cache_.c_str(); }
    const char* note_text() const { return note_cache_.c_str(); }
    const char* error_text() const { return error_cache_.c_str(); }
    const char* target_text() const { return target_cache_.c_str(); }
    // The pinned footer hint lines, so the smoke test can pin both their
    // wording and their on-screen width.
    const char* footer1_text() const;
    const char* footer2_text() const;
    // The transient navigation echo (see flash_context): the text the
    // reading-row fallback line carries and whether it is on screen now.
    const char* echo_text() const { return echo_cache_.c_str(); }
    bool echo_shown() const { return echo_on_; }
    // The status is visible somewhere (top row, or the reading row when the
    // context kept the top row on a pinch).
    bool status_shown() const { return status_visible_ || fallback_visible_; }
    bool status_on_top_row() const { return status_visible_; }
    // The reading row's current text and text colour, and the colour on the
    // active zone word (the muted chrome when no zone is active): the smoke
    // test pins the verdict colouring and the reading hold through them.
    const char* reading_text() const { return reading_cache_.c_str(); }
    std::uint32_t active_zone_colour() const { return zone_colour_; }
    std::uint32_t note_colour() const { return note_colour_; }
    std::uint32_t reading_colour() const { return reading_colour_; }
    std::uint32_t target_colour() const { return target_colour_; }

private:
    // Context + status share the top row when both fit with a gap; on a pinch
    // a priority status wins and the context yields, while an ordinary status
    // yields to the context and is carried instead by the reading-row
    // fallback line. Returns whether the status ended up on the top row.
    bool present_row(const std::string& context, const std::string& status,
                     bool status_priority);
    // Cached mutation: labels only re-set when the text differs, objects only
    // hide or move when their state differs.
    void set_text(lv_obj_t* label, std::string& cache, const std::string& text);
    void set_visible(lv_obj_t* object, bool& cache, bool visible);
    void set_text_colour(lv_obj_t* label, std::uint32_t& cache, std::uint32_t colour);
    void set_fill_colour(lv_obj_t* rect, std::uint32_t& cache, std::uint32_t colour);
    void set_zone(int zone, std::uint32_t verdict);  // active meter word: 0 flat, 1 in tune, 2 sharp

    lv_obj_t *context_, *status_, *note_, *target_, *error_;
    // A status the top row could not fit ("No signal", "Unstable" on the wide
    // presets) is carried centred in the otherwise-empty reading row.
    lv_obj_t* status_fallback_;
    // Meter bar: background, fill from the centre notch toward the marker,
    // the notch itself and the deviation marker.
    lv_obj_t *meter_bg_, *meter_fill_, *meter_notch_, *marker_;
    lv_obj_t *flat_, *in_tune_, *sharp_, *reading_;

    // Per-label last-shown text: lv_label_set_text allocates, so each label
    // only updates when its content changes.
    std::string context_cache_, status_cache_, note_cache_, target_cache_,
                error_cache_, reading_cache_, fallback_cache_;
    // Per-object last-shown geometry and visibility.
    int status_span_ = -1, context_room_ = 320, fill_x_ = 160, fill_w_ = 0,
        marker_x_ = 0;
    bool status_visible_ = true, status_priority_ = false, error_visible_ = true, bg_visible_ = true,
         notch_visible_ = true, fill_visible_ = true, marker_visible_ = true,
         flat_visible_ = true, tune_visible_ = true, sharp_visible_ = true,
         fallback_visible_ = true;
    int zone_ = -1;
    // Last-colour caches for the objects whose colour a reading's verdict (or
    // the hold after signal loss) can change; zero until the first render.
    std::uint32_t zone_colour_ = 0, note_colour_ = 0, reading_colour_ = 0,
                  target_colour_ = 0, marker_colour_ = 0, fill_colour_ = 0;

    // Navigation echo state (flash_context above): one pending flag the key
    // handler sets, then start time, text and on-screen cache for the flash.
    bool flash_pending_ = false, echo_valid_ = false, echo_on_ = false;
    std::uint32_t echo_start_ms_ = 0;
    std::string echo_cache_;
};

// The app: owns the tuner state machine, the audio layer and the screen, and
// runs the per-tick capture -> analysis -> render cycle.
class App {
public:
    // `state_file` is the persistence path; `silent_test` forces the audio
    // null backend; `input_hint` names the capture input (decimal index or
    // name substring, passed straight to Audio::init); `fail_microphone` is
    // the smoke-test hook that simulates a failed Audio::init by never
    // calling init at all — an Audio that was never inited behaves exactly
    // like a failed init (drain is empty, tone_start refuses, no capture
    // rate), so the error state needs no audio-layer changes.
    explicit App(std::filesystem::path state_file, bool silent_test,
                 const char* input_hint = nullptr,
                 bool fail_microphone = false);

    // Keydown handling only (keyup and autorepeat are filtered by the
    // platform backends). State-changing keys persist immediately.
    //
    // Tone-versus-navigation contract: while the reference tone plays, the
    // instrument target is live — any target-moving key (Enter, Up/Down,
    // Left/Right) swaps the running tone for the new target's pitch at the
    // current octave. Chromatic mode is different by nature: the mic hears
    // only this app, so no chromatic target exists while the tone plays and
    // the start pitch keeps sounding frozen until Space off/on. Tab
    // transposes whichever pitch is running. A4 calibration is frozen at
    // Space-start (the tone never follows -/= or Backspace mid-play), which
    // is why the octave suffix appears on the target line only for a live
    // (instrument) target — the status text carries the octave in the
    // chromatic case.
    void key(Key key);

    // One loop tick: drain the capture ring, stitch frames into the current
    // band's analysis window when enough audio is buffered, then render.
    void tick();

    // Clean shutdown from the main loop's exit path: stops tone and capture
    // and saves the state (the tone never survives a restart).
    void finish();

    const Tuner& tuner() const { return tuner_; }
    const Screen& screen() const { return screen_; }
    // Analysis windows fully consumed since startup; the smoke test waits on
    // this to prove the audio tick actually ran.
    int windows_consumed() const { return windows_consumed_; }
    // The staleness watchdog's verdict: true while the capture feed has gone
    // quiet long enough that any displayed reading was retired as "No
    // signal". Cleared by the next consumed window.
    bool capture_stale() const { return capture_stale_; }
    // Smoke-test hook: stops delivering captured frames to the analysis loop,
    // simulating a stalled or unplugged capture feed without touching the
    // audio layer.
    void suppress_drain(bool on) { suppress_drain_ = on; }
    // Smoke-test hook: discards anything buffered in the analysis pipeline
    // and queues exactly `samples`, as if capture had delivered them, so the
    // next full windows analysed are pure injected signal.
    void inject_samples(const std::vector<int16_t>& samples) {
        pending_ = samples;
        band_low_hz_ = 130.0;  // the injection is sized for the starting band
    }
    // Smoke-test inspectors: the negotiated capture rate (sizing injected
    // windows) and the pitch of the tone now playing.
    int capture_rate() const { return capture_rate_; }
    double playing_tone_hz() const { return audio_.playing_tone_hz(); }
    bool running = true;

private:
    // Starts the reference tone on the state's current target (stops it when
    // it already plays); false when nothing changed — chromatic mode before
    // any valid reading, the error state, or a refused playback request.
    bool tone_on();
    // Starts (or swaps) the running tone at `untransposed_hz` times the
    // state's current octave, caching that base pitch. False when playback
    // refused; a refusal after the swap-in-flight leaves silence (see
    // Audio::tone_start), never a stale buffer.
    bool play_tone(double untransposed_hz);
    // Navigation aftermath while the tone plays: follows the live instrument
    // target (its pitch at the current octave); does nothing in chromatic
    // mode, where the start pitch stays frozen (tone_hz() answers 0.0).
    void retune_playing_tone();
    // The octave-0 pitch of the tone playing right now. Only meaningful
    // while tone_on: rewritten on every Space-start and on every restart
    // (navigation retune, Tab); stale when the tone is off.
    double tone_base_hz_ = 0.0;
    bool save() const;
    void render();

    std::filesystem::path state_file_;
    Tuner tuner_;
    Audio audio_;
    Screen screen_;
    Reading reading_{Status::signal_absent, -1, 0.0, 0.0};

    bool audio_ready_ = false;   // Audio::init succeeded (or the hook tripped)
    // False when Audio::init succeeded for capture but not for the speaker:
    // the meter keeps running (the error state is not required) and the
    // status row carries "Speaker unavailable - tone playback disabled".
    bool speaker_ok_ = true;
    bool capture_running_ = false;
    int capture_rate_ = 0;
    int windows_consumed_ = 0;
    bool suppress_drain_ = false;
    bool capture_stale_ = false;
    std::uint32_t last_window_ms_ = 0;  // ticks() at the last consumed window

    // Reading hold (see kReadingHoldMs in ui.cpp): display-only state that
    // keeps the last valid reading on screen, dimmed, for a moment after
    // signal loss. The status line and the staleness watchdog stay driven by
    // the real reading; a fresh valid reading replaces the hold immediately.
    bool reading_hold_ = false;
    std::uint32_t hold_start_ms_ = 0;
    Reading held_reading_{Status::signal_absent, -1, 0.0, 0.0};

    // Frame stitching: captured samples accumulate in `pending_`, consumed
    // one analysis window at a time. `band_low_hz_` picks the window length
    // (the last valid reading's band; the mid band before any reading), and a
    // band change drops the buffer so the next window re-fills cleanly.
    std::vector<int16_t> pending_;
    double band_low_hz_ = 130.0;
};

}  // namespace tz::ui

#endif
