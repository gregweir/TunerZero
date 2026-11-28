// The TunerZero screen and the app object behind it. Objects are created
// once here and updated in place; nothing on the frame path is created,
// destroyed or re-labelled unless its content actually changed.
#include "ui.hpp"

#include "notes.hpp"
#include "pitch.hpp"
#include "presets.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <utility>

namespace tz::ui {
namespace {

// Palette: deep water background, muted chrome, mint accent for the live
// target, warm amber for whatever the reading currently says.
constexpr std::uint32_t kBackground = 0x10252C;
constexpr std::uint32_t kMuted = 0xb9d7d9;
constexpr std::uint32_t kBright = 0xf4f3ea;
constexpr std::uint32_t kAccent = 0x88e4c4;
constexpr std::uint32_t kAmber = 0xffdf9f;
// Verdict red: the ACTIVE FLAT/SHARP word turns this when the reading is
// farther than kVerdictCents off (the zone words keep their text; the colour
// only adds to it). Contrast against kBackground measures about 5.9:1,
// comfortably past WCAG AA for 12px text at this weight.
constexpr std::uint32_t kVerdictRed = 0xf27a6f;
// The dimmed colour the reading line, target line and meter take while a
// lost reading is being held on screen (kReadingHoldMs below); also the
// meter border chrome it was already drawn with.
constexpr std::uint32_t kDimmed = 0x5d8385;

constexpr int kScreenW = 320;
// Minimum gap when the context and a status share the top row.
constexpr int kRowGap = 8;
// A reading counts as in tune within this many cents of the target.
constexpr double kInTuneCents = 5.0;
// Farther than this many cents, the active FLAT/SHARP word drops its amber
// verdict for kVerdictRed.
constexpr double kVerdictCents = 25.0;
// Pixels from the meter centre to the +/-50 cent edges (bar x=16..304).
constexpr double kMeterHalfSpan = 144.0;
constexpr int kMeterCentre = 160;

// The verdict colour a reading earns, and the single source of truth for it:
// mint at or inside the in-tune window, amber while the drift stays small,
// verdict red once the frame is clearly off. Both the meter's active zone
// word and the big note name take this, so the two can never disagree.
std::uint32_t verdict_colour(double cents) {
    const double magnitude = std::fabs(cents);
    if (magnitude <= kInTuneCents) return kAccent;
    if (magnitude <= kVerdictCents) return kAmber;
    return kVerdictRed;
}

// The pinned two-line footer. Line 1 names the plain-letter arrow
// equivalents (the Zero's arrows are Fn+Z/C/F/X; the bare letters map onto
// the same strings/preset keys) alongside the bare-key names.
const char* const kFooter1 = "Space tone  Enter mode  Preset F/X  String Z/C";
const char* const kFooter2 = "-/= calibrate  Backsp reset  Tab octave  Esc quit";
// Tone-on status per octave; ASCII x — the built-in Montserrat fonts have no
// multiplication-sign glyph.
const char* const kToneStatus[3] = {
    "Tone playing - Space to stop",
    "Tone playing x2 - Space to stop",
    "Tone playing x4 - Space to stop",
};
const char* const kMicErrorNote = "Microphone unavailable";
const char* const kMicErrorStatus = "It may be in use by another app. Esc to exit.";
// A speaker-only init failure is not the microphone error state (capture and
// the meter are live; only the reference tone is gone), so the situation
// shows as an ordinary persistent status instead: it yields to the context
// on the top row and drops to the reading-row fallback line on a pinch.
// Hyphen, not dash: the built-in Montserrat fonts have no dash glyphs.
const char* const kSpeakerStatus = "Speaker unavailable - tone playback disabled";
// How long the navigation echo stays up in the microphone-error state. Wall
// clock (ticks_ms), not ticks: the echo is a readability aid, not timing.
constexpr std::uint32_t kNavEchoMs = 1000;

// Holds the last reading briefly after signal loss so it stays readable
// between plucks; the status line stays truthful (No signal/Unstable)
// throughout. Display-only: the tuner's core semantics and the staleness
// watchdog are untouched, and the hold runs on the UI tick's wall clock.
constexpr std::uint32_t kReadingHoldMs = 1500;

// Layout note, pinned by review: the context row (and the status that shares
// it) is Montserrat 12 even though the ruling sketched Montserrat 14 — the
// widest instrument context ("Irish Tenor Banjo ... Course 4/4 • Str 4/4")
// measures 354px at Mont 14 and cannot fit the 320px screen at all, while at
// Mont 12 the worst case is 292px. Everything else follows the pinned
// geometry, adjusted a few pixels where the measured line heights (15/16/22/
// 52 for 12/14/20/48) demand it.

// The built-in Montserrat fonts carry ASCII plus degree sign and bullet only
// (no middle dot U+00B7, no dash glyphs U+2013/U+2014), so every separator on
// screen is the in-range bullet and prose dashes are hyphens.

int text_width(const char* text, const lv_font_t* font) {
    lv_point_t size{0, 0};
    lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
}

lv_obj_t* label(lv_obj_t* parent, const lv_font_t* font, int x, int y, int w,
                std::uint32_t colour) {
    auto* item = lv_label_create(parent);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_width(item, w);
    lv_label_set_long_mode(item, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(item, font, 0);
    lv_obj_set_style_text_color(item, lv_color_hex(colour), 0);
    return item;
}

// Flat painted rectangle: no theme styles, just a solid fill.
lv_obj_t* rect(lv_obj_t* parent, int x, int y, int w, int h, std::uint32_t colour) {
    auto* item = lv_obj_create(parent);
    lv_obj_remove_style_all(item);
    lv_obj_set_size(item, w, h);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_style_bg_color(item, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
    lv_obj_remove_flag(item, LV_OBJ_FLAG_SCROLLABLE);
    return item;
}

// Band edges for analysis windows: 65..130 -> 8192, 130..260 -> 4096, above
// 260 -> 2048 (scaled to the negotiated capture rate).
double band_low_from_hz(double hz) {
    if (hz < 130.0) return 65.0;
    if (hz < 260.0) return 130.0;
    return 260.0;
}

// Milliseconds since this translation unit's first call: the staleness
// watchdog's clock.
std::uint32_t ticks_ms() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return static_cast<std::uint32_t>(
        duration_cast<milliseconds>(steady_clock::now() - start).count());
}

// The state to boot from: strictly validated defaults on any bad record, and
// a tone never survives a restart (the app would otherwise show "Tone
// playing" with nothing sounding).
State initial_state(const std::filesystem::path& file) {
    State state;
    load_state(file.string(), &state);
    state.tone_on = false;
    return state;
}

}  // namespace

bool capture_looks_stale(int ms_since_window, std::size_t window_samples,
                         int sample_rate) {
    // Three full window cadences plus half a second of slack; see the
    // declaration in ui.hpp.
    const int window_ms =
        static_cast<int>(static_cast<long long>(window_samples) * 1000 / sample_rate);
    return ms_since_window > window_ms * 3 + 500;
}

Screen::Screen() {
    auto* root = lv_screen_active();
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(kBackground), 0);

    context_ = label(root, &lv_font_montserrat_12, 0, 0, kScreenW, kMuted);
    status_ = label(root, &lv_font_montserrat_12, 0, 0, 0, kMuted);
    // A status the top row could not fit is carried centred in the otherwise
    // empty reading row, styling matched to the status (muted, Montserrat 12).
    status_fallback_ = label(root, &lv_font_montserrat_12, 0, 124, kScreenW, kMuted);
    lv_obj_set_style_text_align(status_fallback_, LV_TEXT_ALIGN_CENTER, 0);
    note_ = label(root, &lv_font_montserrat_48, 0, 17, kScreenW, kBright);
    lv_obj_set_style_text_align(note_, LV_TEXT_ALIGN_CENTER, 0);
    // Dedicated mic-failure line in the note area (a sentence never fits the
    // 48px note font).
    error_ = label(root, &lv_font_montserrat_20, 0, 30, kScreenW, kBright);
    lv_obj_set_style_text_align(error_, LV_TEXT_ALIGN_CENTER, 0);
    target_ = label(root, &lv_font_montserrat_20, 0, 71, kScreenW, kAccent);
    lv_obj_set_style_text_align(target_, LV_TEXT_ALIGN_CENTER, 0);
    reading_ = label(root, &lv_font_montserrat_14, 0, 123, kScreenW, kBright);
    lv_obj_set_style_text_align(reading_, LV_TEXT_ALIGN_CENTER, 0);

    meter_bg_ = rect(root, 16, 94, 288, 14, 0x18353e);
    lv_obj_set_style_border_width(meter_bg_, 1, 0);
    lv_obj_set_style_border_color(meter_bg_, lv_color_hex(kDimmed), 0);
    meter_fill_ = rect(root, kMeterCentre, 95, 0, 12, kAccent);
    meter_notch_ = rect(root, kMeterCentre - 1, 95, 2, 12, kBright);
    marker_ = rect(root, kMeterCentre - 2, 95, 5, 12, kAmber);

    flat_ = label(root, &lv_font_montserrat_12, 16, 108, 40, kMuted);
    lv_label_set_text(flat_, "FLAT");
    in_tune_ = label(root, &lv_font_montserrat_12, 0, 108, kScreenW, kMuted);
    lv_obj_set_style_text_align(in_tune_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(in_tune_, "IN TUNE");
    sharp_ = label(root, &lv_font_montserrat_12, 260, 108, 44, kMuted);
    lv_obj_set_style_text_align(sharp_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(sharp_, "SHARP");

    auto* footer1 = label(root, &lv_font_montserrat_12, 10, 139, 303, kMuted);
    lv_label_set_text(footer1, kFooter1);
    auto* footer2 = label(root, &lv_font_montserrat_12, 10, 154, 303, kMuted);
    lv_label_set_text(footer2, kFooter2);

    // Panels start hidden; the first render pass turns on what applies. Every
    // label's factory text ("Text") goes too: a cached "" would otherwise
    // skip the first set and the placeholder would linger.
    lv_obj_add_flag(status_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(error_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(status_fallback_, LV_OBJ_FLAG_HIDDEN);
    for (lv_obj_t* item : {meter_bg_, meter_fill_, meter_notch_, marker_}) {
        lv_obj_add_flag(item, LV_OBJ_FLAG_HIDDEN);
    }
    for (lv_obj_t* item : {context_, status_, status_fallback_, note_, error_,
                           target_, reading_}) {
        lv_label_set_text(item, "");
    }
    // (zone labels start visible in the tuner, so their cache stays true)
    status_visible_ = error_visible_ = bg_visible_ = notch_visible_ =
        fill_visible_ = marker_visible_ = fallback_visible_ = false;
}

void Screen::set_text(lv_obj_t* item, std::string& cache, const std::string& text) {
    if (cache == text) return;
    cache = text;
    lv_label_set_text(item, text.c_str());
}

void Screen::set_visible(lv_obj_t* object, bool& cache, bool visible) {
    if (cache == visible) return;
    cache = visible;
    if (visible) {
        lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
}

void Screen::set_text_colour(lv_obj_t* item, std::uint32_t& cache, std::uint32_t colour) {
    if (cache == colour) return;
    cache = colour;
    lv_obj_set_style_text_color(item, lv_color_hex(colour), 0);
}

void Screen::set_fill_colour(lv_obj_t* item, std::uint32_t& cache, std::uint32_t colour) {
    if (cache == colour) return;
    cache = colour;
    lv_obj_set_style_bg_color(item, lv_color_hex(colour), 0);
}

void Screen::set_zone(int zone, std::uint32_t verdict) {
    if (zone_ == zone && zone_colour_ == verdict) return;
    zone_ = zone;
    zone_colour_ = verdict;
    // The ACTIVE zone word carries the verdict colour (muted when no zone is
    // active); the inactive words stay muted chrome. Text never changes — the
    // colour only adds to what the word already says.
    lv_obj_set_style_text_color(flat_, lv_color_hex(zone == 0 ? verdict : kMuted), 0);
    lv_obj_set_style_text_color(in_tune_, lv_color_hex(zone == 1 ? verdict : kMuted), 0);
    lv_obj_set_style_text_color(sharp_, lv_color_hex(zone == 2 ? verdict : kMuted), 0);
}

bool Screen::present_row(const std::string& context, const std::string& status,
                         bool status_priority) {
    if (context == context_cache_ && status == status_cache_ &&
        status_priority == status_priority_) {
        return status_visible_;
    }
    const bool has_status = !status.empty();
    const int status_w = has_status ? text_width(status.c_str(), &lv_font_montserrat_12) : 0;
    const int context_w = context.empty() ? 0 : text_width(context.c_str(), &lv_font_montserrat_12);
    // Both share the row only when they fit with a gap between them. On a
    // pinch a priority status (tone playing, microphone failure) wins,
    // because nothing else on screen carries it; an ordinary status (No
    // signal / Unstable) yields, because the dark meter and dash placeholders
    // already carry that state — and the context is the only string
    // navigation feedback during a long silence on the wide presets.
    const bool share = has_status && kRowGap + status_w + context_w <= kScreenW;
    int room = kScreenW;
    bool show_status = has_status;
    if (has_status && !share) {
        if (status_priority) {
            room = 0;
        } else {
            show_status = false;
        }
    }
    if (room != context_room_) {
        context_room_ = room;
        lv_obj_set_width(context_, room);
    }
    if (status_w != status_span_) {
        status_span_ = status_w;
        lv_obj_set_width(status_, status_w);
        lv_obj_set_x(status_, kScreenW - status_w);
    }
    status_cache_ = status;
    lv_label_set_text(status_, status_cache_.c_str());
    set_visible(status_, status_visible_, show_status);
    status_priority_ = status_priority;
    context_cache_ = context;
    lv_label_set_text(context_, context_cache_.c_str());
    return show_status;
}

void Screen::render(const Tuner& tuner, const Reading& reading, bool audio_ready,
                    bool speaker_ok, const Reading* dimmed) {
    const State& state = tuner.state();

    // --- context row --------------------------------------------------------
    std::string context;
    if (state.mode == Mode::instrument) {
        const Preset& preset = kPresets[state.preset_index];
        int remaining = state.string_index;
        int course = 0;
        int course_strings = 1;
        for (; course < preset.course_count; ++course) {
            course_strings = preset.courses[course].strings;
            if (remaining < course_strings) break;
            remaining -= course_strings;
        }
        remaining = std::min(remaining, course_strings - 1);
        char line[96];
        if (preset.course_count == 5 && course == preset.course_count - 1) {
            // The banjo's fifth (drone) string: the last course of the preset.
            std::snprintf(line, sizeof line, "%s • %s • Course %d (5th) • Str %d/1",
                          preset.instrument, preset.tuning, course + 1, remaining + 1);
        } else {
            std::snprintf(line, sizeof line, "%s • %s • Course %d/%d • Str %d/%d",
                          preset.instrument, preset.tuning, course + 1,
                          preset.course_count, remaining + 1, course_strings);
        }
        context = line;
    } else {
        context = "Chromatic";
    }

    // The navigation echo picks up the context after it was rebuilt from the
    // state the key produced, so the flash shows the result of the key.
    if (flash_pending_) {
        flash_pending_ = false;
        echo_valid_ = true;
        echo_start_ms_ = ticks_ms();
        echo_cache_ = context;
    }

    std::string status;
    bool status_priority = false;  // a status nothing else carries must show
    if (!audio_ready) {
        status = kMicErrorStatus;
        status_priority = true;
    } else if (state.tone_on) {
        status = kToneStatus[state.tone_octave];
        status_priority = true;
    } else if (!speaker_ok) {
        // Persistent, ordinary priority: the context keeps the top row on a
        // pinch and the speaker note drops to the reading-row fallback line,
        // because a "Speaker unavailable" session is not an error state, and
        // the context is navigation feedback the player still needs.
        status = kSpeakerStatus;
    } else if (reading.status == Status::unstable) {
        status = "Unstable";
    } else if (reading.status != Status::valid) {
        status = "No signal";
    }
    const bool status_on_top = present_row(context, status, status_priority);

    // The held reading (if any) renders dimmed — but only while the status
    // made the top row. When the context squeezed the status down to the
    // reading-fallback row (the wide presets), the status wins that row and
    // the hold is suppressed entirely: the display contract that the state
    // never disappears from the screen outranks the hold.
    const Reading* held =
        dimmed != nullptr && !state.tone_on && status_on_top ? dimmed : nullptr;

    // --- panels -------------------------------------------------------------
    const bool visible = audio_ready;
    set_visible(error_, error_visible_, !visible);
    if (!visible) {
        set_text(error_, error_cache_, kMicErrorNote);
    }
    set_visible(meter_bg_, bg_visible_, visible);
    set_visible(meter_notch_, notch_visible_, visible);
    set_visible(flat_, flat_visible_, visible);
    set_visible(in_tune_, tune_visible_, visible);
    set_visible(sharp_, sharp_visible_, visible);
    if (!visible) {
        // Microphone error state: the error label carries the headline, the
        // status row carries the hint and the priority status covers the
        // context row, so the tuner panels go dark and the last navigation
        // key's result only reaches the screen through the transient echo
        // below.
        set_text(note_, note_cache_, "");
        set_text(target_, target_cache_, "");
        set_text(reading_, reading_cache_, "");
        const bool echo_now =
            echo_valid_ && ticks_ms() - echo_start_ms_ < kNavEchoMs;
        set_text(status_fallback_, fallback_cache_,
                 echo_now ? echo_cache_ : std::string());
        set_visible(status_fallback_, fallback_visible_, echo_now);
        echo_on_ = echo_now;
        set_visible(meter_fill_, fill_visible_, false);
        set_visible(marker_, marker_visible_, false);
        set_zone(-1, kMuted);
        return;
    }

    // Note and target come from the state, not the reading: the instrument
    // string is fixed, and a chromatic target exists only after a frame that
    // passed both gates.
    const int target = tuner.target_midi();
    std::string note_text = "-";
    std::string target_text = "-";
    if (target >= 0) {
        char line[64];
        int written = std::snprintf(line, sizeof line, "%s • %.1f Hz",
                                    note_name(target), midi_to_hz(target, state.a4_hz));
        // A4 calibration is shown only when it leaves the 440.0 default, so
        // the default screen keeps its pinned layout; the spec's "-/=
        // calibrate" footer needs a visible answer, and the spec pins the
        // form ("A4=442.0 Hz"). The '=' glyph is plain ASCII, in font.
        if (written > 0 && written < static_cast<int>(sizeof line) - 1 &&
            state.a4_hz != kDefaultA4Hz) {
            std::snprintf(line + written, sizeof line - static_cast<size_t>(written),
                          " • A4=%.1f Hz", state.a4_hz);
        }
        note_text = note_name(target);
        target_text = line;
    }
    // The octave control transposes only what the speaker plays, never the
    // target the meter tunes against; while a transposed tone sounds over a
    // live (instrument) target, the target line admits the transposition.
    // The suffix is suppressed without a target — in chromatic mode the tone
    // blocks the mic, so the "- " placeholder stays and the status text
    // alone carries the octave. ASCII x: the fonts have no multiplication
    // sign.
    if (state.tone_on && state.tone_octave > 0 && target >= 0) {
        char suffix[8];
        std::snprintf(suffix, sizeof suffix, " (x%d)", 1 << state.tone_octave);
        target_text += suffix;
    }
    set_text(note_, note_cache_, note_text);
    set_text(target_, target_cache_, target_text);

    // The reading row only carries a frame that is both valid and not tone-
    // blocked; the tone owns the row instead. A reading lost to silence or
    // instability is held dimmed (see above and App::render) until a fresh
    // reading replaces it or the hold times out.
    const bool valid = reading.status == Status::valid && !state.tone_on;
    const Reading& source = valid ? reading : (held != nullptr ? *held : reading);
    std::string reading_text;
    if (valid || held != nullptr) {
        char line[48];
        const int written = std::snprintf(line, sizeof line, "%+.1f cents • %.1f Hz",
                                          source.cents, source.measured_hz);
        if (written > 0) reading_text = line;
    }
    set_text(reading_, reading_cache_, reading_text);

    // Colours: while a valid reading is live, the big note name takes the
    // verdict colour from the SAME helper as the meter's active zone word, so
    // the two can never disagree. While a reading is being held, the whole
    // reading view — note row, target line and reading line — dims together
    // for one uniform dimmed appearance (including the chromatic "-"
    // placeholders). With no valid reading the note row keeps today's bright
    // chrome (the idle instrument target name, the chromatic "-").
    set_text_colour(note_, note_colour_,
                    held != nullptr ? kDimmed
                                    : valid ? verdict_colour(source.cents) : kBright);
    set_text_colour(reading_, reading_colour_, held != nullptr ? kDimmed : kBright);
    set_text_colour(target_, target_colour_, held != nullptr ? kDimmed : kAccent);

    // A status the top row could not fit ("No signal" / "Unstable" on the
    // wide presets, where the context won the row) is carried centred in the
    // otherwise-empty reading row, so the state never disappears entirely.
    // The reading owns that row: a status only falls to it when no reading
    // is showing (the persistent speaker status would otherwise sit on top
    // of the live reading's cents line).
    const std::string fallback_text =
        (!status.empty() && !status_on_top && reading_text.empty()) ? status
                                                                    : std::string();
    set_text(status_fallback_, fallback_cache_, fallback_text);
    set_visible(status_fallback_, fallback_visible_, !fallback_text.empty());

    // Meter: the fill runs from the centre notch toward the marker; between
    // the marker position and the active zone word, colour never carries the
    // signal alone.
    const auto position_meter = [&](double cents) {
        const double clamped = std::clamp(cents, -50.0, 50.0);
        const int marker = kMeterCentre +
            static_cast<int>(std::lround(clamped / 50.0 * kMeterHalfSpan));
        const int rect_x = std::clamp(marker - 2, 16, 299);
        if (rect_x != marker_x_) {
            marker_x_ = rect_x;
            lv_obj_set_x(marker_, rect_x);
        }
        const int fill_x = marker >= kMeterCentre ? kMeterCentre : marker;
        const int fill_w = std::abs(marker - kMeterCentre);
        if (fill_x != fill_x_) {
            fill_x_ = fill_x;
            lv_obj_set_x(meter_fill_, fill_x);
        }
        if (fill_w != fill_w_) {
            fill_w_ = fill_w;
            lv_obj_set_width(meter_fill_, fill_w);
        }
    };
    if (valid) {
        position_meter(reading.cents);
        set_visible(meter_fill_, fill_visible_, true);
        set_visible(marker_, marker_visible_, true);
        set_fill_colour(meter_fill_, fill_colour_, kAccent);
        set_fill_colour(marker_, marker_colour_, kAmber);
        // Verdict colour on the ACTIVE zone word and the note name: mint
        // within the in-tune window, amber while the drift is still small,
        // red once it is clear the frame is far off. The words keep their
        // text; the colour only adds to it.
        set_zone(reading.cents < -kInTuneCents ? 0
                 : reading.cents > kInTuneCents ? 2 : 1,
                 verdict_colour(reading.cents));
    } else if (held != nullptr) {
        // Held reading after signal loss: the last frame's geometry stays up,
        // everything drawn in the dimmed chrome, and the zone words drop back
        // to muted — the status line carries the truthful No signal/Unstable.
        position_meter(held->cents);
        set_visible(meter_fill_, fill_visible_, true);
        set_visible(marker_, marker_visible_, true);
        set_fill_colour(meter_fill_, fill_colour_, kDimmed);
        set_fill_colour(marker_, marker_colour_, kDimmed);
        set_zone(-1, kMuted);
    } else {
        set_visible(meter_fill_, fill_visible_, false);
        set_visible(marker_, marker_visible_, false);
        set_zone(-1, kMuted);
    }
}

App::App(std::filesystem::path state_file, bool silent_test, const char* input_hint,
         bool fail_microphone)
    : state_file_(std::move(state_file)),
      tuner_(initial_state(state_file_)),
      audio_(silent_test) {
    if (fail_microphone) {
        // Smoke-test hook: the audio layer is never inited, which is exactly
        // the failed-init situation the error state exists for.
        audio_ready_ = false;
    } else {
        std::string error;
        if (audio_.init(&error, input_hint)) {
            if (!audio_.playback_available()) {
                // Speaker-only failure: capture and the meter keep running,
                // so this is a status on the live screen, not the error
                // state. Space stays a no-op (tone_start refuses); the
                // persistent status row explains why.
                std::cerr << "TunerZero: speaker unavailable: " << audio_.playback_error()
                          << "; tone playback disabled\n";
                speaker_ok_ = false;
            }
            // A capture stream that refuses to start is the same user-facing
            // situation as a failed init — one dedicated error state instead
            // of a normal-looking screen with a dead meter. The microphone
            // error state covers the capture half only; the playback half's
            // failure above is reported separately and keeps the meter.
            if (audio_.start_capture()) {
                audio_ready_ = true;
                capture_running_ = true;
                capture_rate_ = audio_.actual_capture_rate();
            } else {
                std::cerr << "TunerZero: microphone unavailable: capture could not be started\n";
                audio_ready_ = false;
            }
        } else {
            std::cerr << "TunerZero: microphone unavailable: " << error << '\n';
        }
    }
    render();
}

bool App::tone_on() {
    if (!audio_ready_) return false;  // the error state starts nothing
    if (tuner_.state().tone_on) {
        tuner_.set_tone_on(false);
        audio_.tone_stop();
        return true;
    }
    // Chromatic mode before any gate-passing frame has no target at all, so
    // the tone simply does not start (Space stays a no-op until a reading
    // lands).
    if (tuner_.tone_hz() <= 0.0) return false;
    if (!play_tone(tuner_.tone_hz() / (1 << tuner_.state().tone_octave))) {
        return false;
    }
    tuner_.set_tone_on(true);
    return true;
}

bool App::play_tone(double untransposed_hz) {
    if (untransposed_hz <= 0.0) return false;
    if (!audio_.tone_start(untransposed_hz * (1 << tuner_.state().tone_octave))) {
        return false;
    }
    tone_base_hz_ = untransposed_hz;
    return true;
}

void App::retune_playing_tone() {
    if (!tuner_.state().tone_on) return;
    const double hz = tuner_.tone_hz();
    if (hz <= 0.0) return;  // chromatic: the start pitch stays frozen
    (void)play_tone(hz / (1 << tuner_.state().tone_octave));
}

void App::key(Key key) {
    if (!running) return;
    if (key == quit) {
        running = false;
        return;
    }
    bool changed = true;
    // A target- or audio-state change retires the on-screen reading; keys the
    // state machine deliberately does not invalidate for (the octave) set
    // this false so the reading survives the keypress.
    bool flush_reading = true;
    bool navigation = false;  // a key whose result the error-state echo shows
    switch (key) {
        case toggle_tone:
            changed = tone_on();
            break;
        case toggle_mode:
            tuner_.toggle_mode();
            navigation = true;
            retune_playing_tone();
            break;
        case preset_up:
            tuner_.cycle_preset(1);
            navigation = true;
            retune_playing_tone();
            break;
        case preset_down:
            tuner_.cycle_preset(-1);
            navigation = true;
            retune_playing_tone();
            break;
        case string_next:
            tuner_.select_string(1);
            navigation = true;
            retune_playing_tone();
            break;
        case string_prev:
            tuner_.select_string(-1);
            navigation = true;
            retune_playing_tone();
            break;
        case calibrate_up: {
            const double before = tuner_.state().a4_hz;
            tuner_.adjust_a4(0.1);
            changed = tuner_.state().a4_hz != before;
            break;
        }
        case calibrate_down: {
            const double before = tuner_.state().a4_hz;
            tuner_.adjust_a4(-0.1);
            changed = tuner_.state().a4_hz != before;
            break;
        }
        case reset_a4:
            changed = tuner_.state().a4_hz != kDefaultA4Hz;
            tuner_.reset_a4();
            break;
        case tone_octave:
            flush_reading = false;  // the state machine keeps its reading
            tuner_.cycle_tone_octave();
            if (tuner_.state().tone_on) {
                // Instrument mode: the live target's pitch at the new octave.
                // Chromatic mode: the target is unreachable while the tone
                // blocks the mic (tone_hz() is 0.0), so the new octave
                // multiplies the frozen start pitch.
                const double hz = tuner_.tone_hz();
                (void)play_tone(hz > 0.0 ? hz / (1 << tuner_.state().tone_octave)
                                         : tone_base_hz_);
            }
            break;
        default:
            changed = false;
            break;
    }
    if (changed) {
        // Most state changes invalidate the stability filter's streak — show
        // nothing from the old frame until a fresh window lands (a stale
        // reading must never linger on screen). The octave key is the
        // exception above: cycle_tone_octave touches neither target nor
        // filter, so the reading stays.
        if (flush_reading) {
            reading_ = Reading{Status::signal_absent, -1, 0.0, 0.0};
            // A deliberate state change retires the hold too: the reading it
            // held was measured against a target the key just moved.
            reading_hold_ = false;
        }
        save();
        // In the microphone-error state the priority status covers the
        // context row, so a navigation key there would change state and save
        // with nothing on screen to show for it; the echo flashes the fresh
        // context instead. Calibration keys are excluded: their footer hint
        // is pinned and their result is not a context change.
        if (!audio_ready_ && navigation) {
            screen_.flash_context();
        }
        render();
    }
}

void App::tick() {
    const Reading previous = reading_;  // for the reading hold below
    const bool feed = audio_ready_ && capture_running_ && !tuner_.state().tone_on;
    bool consumed = false;
    if (feed && !suppress_drain_) {
        const std::vector<int16_t> chunk = audio_.drain();
        pending_.insert(pending_.end(), chunk.begin(), chunk.end());
        if (capture_rate_ > 0) {
            const std::size_t window = analysis_window(capture_rate_, band_low_hz_);
            while (pending_.size() >= window) {
                reading_ = tuner_.update(pending_.data(), window, capture_rate_);
                ++windows_consumed_;
                consumed = true;
                pending_.erase(pending_.begin(),
                               pending_.begin() + static_cast<std::ptrdiff_t>(window));
                if (reading_.status == Status::valid) {
                    const double band = band_low_from_hz(reading_.measured_hz);
                    if (band != band_low_hz_) {
                        band_low_hz_ = band;  // switch bands and re-fill
                        pending_.clear();
                        break;
                    }
                }
            }
        }
    } else if (audio_ready_ && capture_running_ && tuner_.state().tone_on) {
        // While the tone plays the mic only hears this app's own note; drain
        // to keep the ring from overrunning and analyse nothing.
        (void)audio_.drain();
    }

    // Staleness watchdog: once a reading has landed, a capture feed that
    // stops delivering (device unplugged, stream wedged) must not leave the
    // last reading frozen on screen. The verdict is recomputed from wall
    // clock each tick and cleared by the next consumed window.
    if (feed && windows_consumed_ > 0) {
        if (consumed) {
            last_window_ms_ = ticks_ms();
            if (capture_stale_) capture_stale_ = false;
        } else if (capture_looks_stale(
                       static_cast<int>(ticks_ms() - last_window_ms_),
                       analysis_window(capture_rate_, band_low_hz_), capture_rate_)) {
            capture_stale_ = true;
            if (reading_.status == Status::valid || reading_.status == Status::unstable) {
                reading_ = Reading{Status::signal_absent, -1, 0.0, 0.0};
            }
        }
    }

    // Reading hold (display-only, kReadingHoldMs): a valid reading lost to
    // silence or instability is remembered so the screen can keep it dimmed
    // between plucks; a fresh valid reading replaces the hold immediately,
    // and the hold also times out back to today's cleared screen. Core
    // semantics — the status line, the staleness watchdog, the saved state —
    // all keep running off the real reading.
    if (reading_.status == Status::valid) {
        reading_hold_ = false;
    } else if (previous.status == Status::valid) {
        reading_hold_ = true;
        hold_start_ms_ = ticks_ms();
        held_reading_ = previous;
    } else if (reading_hold_ && ticks_ms() - hold_start_ms_ >= kReadingHoldMs) {
        reading_hold_ = false;
    }
    render();
}

void App::finish() {
    if (tuner_.state().tone_on) {
        tuner_.set_tone_on(false);
        audio_.tone_stop();
    }
    audio_.stop_capture();
    save();
}

bool App::save() const { return save_state(state_file_.string(), tuner_.state()); }

const char* Screen::footer1_text() const { return kFooter1; }

const char* Screen::footer2_text() const { return kFooter2; }

void App::render() {
    // While a lost reading is being held, the screen renders that held frame
    // dimmed; the real reading still drives the truthful status line. The
    // tone owns the reading row, so the hold yields to it.
    const Reading* held =
        reading_hold_ && reading_.status != Status::valid && !tuner_.state().tone_on
            ? &held_reading_
            : nullptr;
    screen_.render(tuner_, reading_, audio_ready_, speaker_ok_, held);
}

}  // namespace tz::ui
