// TunerZero app shell: the platform display and keyboard backends, the main
// loop and the headless smoke test. The screen object and app live in
// ui.cpp; this file only moves keys in and frames out.
#include "notes.hpp"
#include "pitch.hpp"
#include "tones.hpp"
#include "ui.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

using tz::ui::App;

#if TZ_DEVICE_BUILD
#include "src/drivers/display/fb/lv_linux_fbdev.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#else
#include <SDL.h>
#endif

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 170;

// The --tone measurement CLI's argument ranges: one pitch and one duration.
constexpr double kMaxToneHz = 20000.0;
constexpr double kMaxToneSeconds = 10.0;

std::uint32_t ticks() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now() - start).count());
}

void idle() { std::this_thread::sleep_for(std::chrono::milliseconds(4)); }

// The state file for this run, announcing the no-persistence case once. When
// the environment resolves neither XDG_CONFIG_HOME nor HOME to an absolute
// path there is nowhere to write the state record; the app still runs (and a
// run without a state file simply saves nothing), so this stderr line is the
// only record that persistence is off. Not pinnable headlessly: the smoke
// test runs in-process against explicit paths, and unsetting HOME for a
// subprocess test would need a windowed run.
std::filesystem::path state_file() {
    std::filesystem::path path = tz::state_path();
    if (path.empty()) {
        std::cerr << "state persistence disabled: no writable config path; state will not be "
                     "saved\n";
    }
    return path;
}

[[noreturn]] void usage() {
#if TZ_DEVICE_BUILD
    std::cerr << "Usage: tunerzero [--keyboard /dev/input/eventN] [--audio-device <name|index>]\n"
                 "       tunerzero --list-audio\n"
                 "       tunerzero --tone <hz> <seconds>\n";
#else
    std::cerr << "Usage: tunerzero [--audio-device <name|index>]\n"
                 "       tunerzero --list-audio\n"
                 "       tunerzero --tone <hz> <seconds>\n"
                 "       tunerzero --smoke-test <dir>\n";
#endif
    std::exit(2);
}

// Lists capture devices (their index feeds --audio-device) and exits.
int list_audio() {
    tz::Audio audio(false);
    std::string error;
    if (!audio.init(&error)) {
        std::cerr << "TunerZero: audio init failed: " << error << '\n';
        return 1;
    }
    const auto devices = audio.list_devices();
    if (devices.empty()) {
        std::cout << "No capture devices found.\n";
    } else {
        for (std::size_t i = 0; i < devices.size(); ++i) {
            std::cout << i << ": " << devices[i] << '\n';
        }
    }
    std::cout << "Using input: " << audio.input_device_name() << '\n';
    return 0;
}

// The --tone measurement mode: ONE raw reference tone at the exact hz asked
// for, then exit. Strictly headless — no LVGL, no keyboard device, no capture
// start, no persistence read or write — so a measurement session does not
// depend on a screen, keys or the microphone. The tone deliberately bypasses
// tone_gain's loudness compensation (raw kToneAmplitude at the octave-0
// pitch): the compensation constants are fitted FROM the speaker-response
// measurement this mode feeds, so its source must be flat. Duration holds
// with sleep's never-early guarantee: the tone runs at least `seconds` and is
// cut within the 5 ms wait granularity plus the scheduler's late-wake slack,
// comfortably inside the ~50 ms measurement tolerance.
int play_tone(double hz, double seconds) {
    tz::Audio audio(false);
    std::string error;
    if (!audio.init(&error, nullptr, /*with_capture=*/false)) {
        std::cerr << "TunerZero: audio init failed: " << error << '\n';
        return 1;
    }
    if (!audio.tone_start(hz, /*loudness_compensate=*/false)) {
        std::cerr << "TunerZero: cannot play " << hz << " Hz\n";
        return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    audio.tone_stop();
    return 0;
}

#if TZ_DEVICE_BUILD

// Cardputer Zero arrow convention (shared with the sibling Zero apps): the
// device's arrows live on the Fn layer as Fn+Z/Fn+C/Fn+F/Fn+X, so the plain
// Z/C/F/X letters map onto the same preset and string keys and no Fn is
// needed. The real arrow codes keep their mapping unchanged.
tz::ui::Key map_key(unsigned code) {
    using tz::ui::Key;
    switch (code) {
        case KEY_SPACE: return Key::toggle_tone;
        case KEY_ENTER: case KEY_KPENTER: return Key::toggle_mode;
        case KEY_UP: case KEY_F: return Key::preset_up;
        case KEY_DOWN: case KEY_X: return Key::preset_down;
        case KEY_LEFT: case KEY_Z: return Key::string_prev;
        case KEY_RIGHT: case KEY_C: return Key::string_next;
        case KEY_MINUS: case KEY_KPMINUS: return Key::calibrate_down;
        case KEY_EQUAL: case KEY_KPPLUS: return Key::calibrate_up;
        case KEY_BACKSPACE: case KEY_DELETE: return Key::reset_a4;
        case KEY_TAB: return Key::tone_octave;
        case KEY_ESC: return Key::quit;
        default: return Key::none;
    }
}

// Cardputer keyboard over evdev: opens the named device or scans /dev/input,
// accepting only devices that really carry the keys the app needs. Keydown
// events only, no keyup, no autorepeat storms.
class DeviceKeyboard {
public:
    explicit DeviceKeyboard(const char* named) {
        if (named != nullptr && named[0] != '\0') {
            open_candidate(named);
            return;
        }
        auto* dir = opendir("/dev/input");
        if (dir == nullptr) return;
        while (auto* entry = readdir(dir)) {
            if (std::string_view(entry->d_name).substr(0, 5) != "event") continue;
            if (open_candidate((std::string("/dev/input/") + entry->d_name).c_str())) break;
        }
        closedir(dir);
    }
    ~DeviceKeyboard() { if (fd_ >= 0) close(fd_); }
    DeviceKeyboard(const DeviceKeyboard&) = delete;
    DeviceKeyboard& operator=(const DeviceKeyboard&) = delete;

    bool valid() const { return fd_ >= 0; }

    void dispatch(tz::ui::App& app) const {
        input_event event{};
        while (::read(fd_, &event, sizeof(event)) == sizeof(event)) {
            if (event.type == EV_KEY && event.value == 1) app.key(map_key(event.code));
        }
    }

private:
    int fd_ = -1;

    bool open_candidate(const char* path) {
        const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return false;
        constexpr auto bits = sizeof(unsigned long) * 8;
        std::array<unsigned long, KEY_MAX / bits + 1> keys{};
        const auto has = [&](unsigned n) { return keys[n / bits] & (1UL << (n % bits)); };
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys.data()) < 0 ||
            !has(KEY_ESC) || !has(KEY_ENTER) || !has(KEY_SPACE) || !has(KEY_LEFT)) {
            close(fd);
            return false;
        }
        fd_ = fd;
        return true;
    }
};

#else  // desktop

namespace tzui = tz::ui;

// Desktop SDL key map. Beyond SDL's real arrow keys, the plain Z/C/F/X
// letters mirror the Cardputer Zero's Fn-layer arrows (Fn+Z=Left, Fn+C=Right,
// Fn+F=Up, Fn+X=Down), so simulator practice matches the device without Fn.
tz::ui::Key map_key(SDL_Keycode key) {
    using tz::ui::Key;
    switch (key) {
        case SDLK_SPACE: return Key::toggle_tone;
        case SDLK_RETURN: case SDLK_KP_ENTER: return Key::toggle_mode;
        case SDLK_UP: case SDLK_f: return Key::preset_up;
        case SDLK_DOWN: case SDLK_x: return Key::preset_down;
        case SDLK_LEFT: case SDLK_z: return Key::string_prev;
        case SDLK_RIGHT: case SDLK_c: return Key::string_next;
        case SDLK_MINUS: case SDLK_KP_MINUS: return Key::calibrate_down;
        case SDLK_EQUALS: case SDLK_KP_PLUS: return Key::calibrate_up;
        case SDLK_BACKSPACE: case SDLK_DELETE: return Key::reset_a4;
        case SDLK_TAB: return Key::tone_octave;
        case SDLK_ESCAPE: return Key::quit;
        default: return Key::none;
    }
}

// SDL desktop simulator: a 2x window over the 320 x 170 logical screen, LVGL
// rendering into an RGB565 texture the flush callback presents.
class Desktop {
public:
    explicit Desktop(bool hidden) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) fail();
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
        window_ = SDL_CreateWindow("TunerZero (320 x 170 simulator)",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            kWidth * 2, kHeight * 2, hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN);
        if (window_ == nullptr) fail();
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
        if (renderer_ == nullptr) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
        if (renderer_ == nullptr) fail();
        SDL_RenderSetLogicalSize(renderer_, kWidth, kHeight);
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGB565,
                                     SDL_TEXTUREACCESS_STREAMING, kWidth, kHeight);
        if (texture_ == nullptr) fail();
        display_ = lv_display_create(kWidth, kHeight);
        if (display_ == nullptr) throw std::runtime_error("LVGL display creation failed");
        lv_display_set_color_format(display_, LV_COLOR_FORMAT_RGB565);
        lv_display_set_user_data(display_, this);
        lv_display_set_buffers(display_, buffer_.data(), nullptr, sizeof(buffer_),
                               LV_DISPLAY_RENDER_MODE_FULL);
        lv_display_set_flush_cb(display_, [](lv_display_t* display, const lv_area_t*,
                                             std::uint8_t* px) {
            auto& ui = *static_cast<Desktop*>(lv_display_get_user_data(display));
            SDL_UpdateTexture(ui.texture_, nullptr, px, kWidth * 2);
            SDL_RenderClear(ui.renderer_);
            SDL_RenderCopy(ui.renderer_, ui.texture_, nullptr, nullptr);
            SDL_RenderPresent(ui.renderer_);
            lv_display_flush_ready(display);
        });
    }

    ~Desktop() {
        if (display_ != nullptr) lv_display_delete(display_);
        if (texture_ != nullptr) SDL_DestroyTexture(texture_);
        if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        SDL_Quit();
    }

    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;

    void dispatch(tz::ui::App& app) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) app.key(tz::ui::quit);
            if (event.type == SDL_KEYDOWN && !event.key.repeat) app.key(map_key(event.key.keysym.sym));
        }
    }

    void screenshot(const std::filesystem::path& path) {
        lv_refr_now(display_);
        auto* rgb = SDL_CreateRGBSurfaceWithFormatFrom(buffer_.data(), kWidth, kHeight, 16,
                                                       kWidth * 2, SDL_PIXELFORMAT_RGB565);
        if (rgb == nullptr) fail();
        const int result = SDL_SaveBMP(rgb, path.c_str());
        SDL_FreeSurface(rgb);
        if (result != 0) fail();
    }

private:
    [[noreturn]] static void fail() { throw std::runtime_error(SDL_GetError()); }
    alignas(64) std::array<std::uint16_t, kWidth * kHeight> buffer_{};
    SDL_Window* window_{};
    SDL_Renderer* renderer_{};
    SDL_Texture* texture_{};
    lv_display_t* display_{};
};

void require(bool valid, std::string_view description) {
    if (!valid) throw std::runtime_error(std::string(description));
}

// The headless smoke test: real key events through the real dispatch path,
// silent-test audio, numbered screenshots, strict assertions. Exits 0 only
// when every workflow above is true, including quitting during playback
// (Review Focus 5) and the microphone-failure state (Review Focus 6).
int smoke(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    // Hermetic start: seed each scenario's state file so a rerun never
    // inherits the previous run's mode and string selection.
    require(tz::save_state((directory / "state").string(), {}), "Isolated test storage");
    require(tz::save_state((directory / "state-wide-preset").string(),
                           tz::State{tz::Mode::instrument, 9, 0, 440.0, false}),
            "Isolated test storage");
    require(tz::save_state((directory / "state-mic-fail").string(), {}),
            "Isolated test storage");
    Desktop desktop(true);
    const auto key = [&](tz::ui::App& app, SDL_Keycode k) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = k;
        require(SDL_PushEvent(&event) == 1, "SDL event queue");
        desktop.dispatch(app);
        app.tick();
        lv_timer_handler();
    };
    // Ticks until the deadline; the silent null backend delivers samples in
    // real time, so a slow host still gets its full analysis window.
    const auto wait_window = [&](tz::ui::App& app) {
        const auto deadline = ticks() + 5000;
        while (app.windows_consumed() == 0 && ticks() < deadline) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
        }
        require(app.windows_consumed() > 0, "Silent capture filled an analysis window");
    };
    const auto run_until = [&](tz::ui::App& app, bool ready, std::uint32_t ms) {
        const auto deadline = ticks() + ms;
        while (app.capture_stale() != ready && ticks() < deadline) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
        }
        require(ready == app.capture_stale(), "Staleness watchdog flipped as expected");
    };

    {
        App app(directory / "state", true);
        require(std::string(app.screen().context_text()) == "Chromatic",
                "Starts in chromatic mode");
        wait_window(app);
        require(std::string(app.screen().status_text()) == "No signal",
                "Silent audio reads as no signal");
        require(app.screen().status_shown() && app.screen().status_on_top_row(),
                "No signal status is visible on the top row");
        require(std::string(app.screen().note_text()) == "-",
                "No note before any reading");
        desktop.screenshot(directory / "01-chromatic.bmp");

        // Staleness watchdog: the threshold math, then a real stalled feed.
        require(!tz::ui::capture_looks_stale(100, 8192, 48000),
                "A fresh low-band window is never stale");
        require(tz::ui::capture_looks_stale(1200, 8192, 48000),
                "A long low-band stall is stale");
        require(!tz::ui::capture_looks_stale(600, 2048, 48000),
                "A quick high-band cadence is not stale");
        require(tz::ui::capture_looks_stale(700, 2048, 48000),
                "A long high-band stall is stale");
        app.suppress_drain(true);
        run_until(app, true, 2000);
        require(std::string(app.screen().status_text()) == "No signal",
                "A stalled feed keeps the screen honest");
        app.suppress_drain(false);
        run_until(app, false, 3000);

        // Chromatic tone end to end: synthetic gate-passing frames through
        // the real capture-to-analysis path give the tone a target, then Tab
        // steps the octave of the frozen start pitch (the chromatic target
        // is unreachable while the tone blocks the mic) and the target line
        // stays honest - the transposition lives in the status text alone.
        {
            const int rate = app.capture_rate();
            const std::size_t window = tz::analysis_window(rate, 130.0);
            std::vector<int16_t> frames(3 * window, 0);
            const double step = 2.0 * 3.141592653589793 * 440.0 / rate;
            const double peak = 0.4 * 32767.0;
            for (std::size_t i = 0; i < frames.size(); ++i) {
                frames[i] = static_cast<int16_t>(
                    std::lrint(peak * std::sin(step * static_cast<double>(i))));
            }
            app.inject_samples(frames);
            const auto seen = [&]() {
                const auto deadline = ticks() + 5000;
                while (ticks() < deadline) {
                    desktop.dispatch(app);
                    app.tick();
                    lv_timer_handler();
                    idle();
                    if (std::string(app.screen().note_text()) == "A4") return true;
                }
                return false;
            }();
            require(seen, "Synthetic 440 Hz reads as a valid chromatic A4");
            key(app, SDLK_SPACE);
            require(app.tuner().state().tone_on, "Chromatic tone starts on a live reading");
            require(std::abs(app.playing_tone_hz() - 440.0) < 0.5,
                    "The chromatic tone plays the reading pitch");
            key(app, SDLK_TAB);
            require(std::string(app.screen().status_text()) ==
                        "Tone playing x2 - Space to stop",
                    "Chromatic Tab names the octave in the status text");
            require(std::string(app.screen().target_text()).find("(x") ==
                        std::string::npos,
                    "The chromatic target line carries no octave suffix");
            require(std::abs(app.playing_tone_hz() - 880.0) < 0.5,
                    "The chromatic octave applies to the frozen start pitch");
            key(app, SDLK_SPACE);
            require(!app.tuner().state().tone_on, "Space stops the chromatic tone");
            key(app, SDLK_TAB);
            key(app, SDLK_TAB);
            require(app.tuner().state().tone_octave == 0,
                    "The octave cycles back to x1 with the tone off");
        }

        key(app, SDLK_SPACE);  // the target was retired with the tone off
        require(!app.tuner().state().tone_on, "Chromatic tone needs a reading");

        key(app, SDLK_RETURN);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 1/6 • Str 1/1",
                "Enter switches to instrument mode");
        require(std::string(app.screen().note_text()) == "E2",
                "Instrument note follows the selected string");
        desktop.screenshot(directory / "02-instrument.bmp");

        key(app, SDLK_UP);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Drop D • Course 1/6 • Str 1/1",
                "Up cycles presets");
        desktop.screenshot(directory / "03-preset.bmp");
        key(app, SDLK_DOWN);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 1/6 • Str 1/1",
                "Down cycles back");

        // Plain-letter arrows: the Zero's arrows are Fn+Z/C/F/X, so the bare
        // letters do the same preset and string work without Fn.
        key(app, SDLK_f);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Drop D • Course 1/6 • Str 1/1",
                "Plain F cycles presets like Up");
        key(app, SDLK_x);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 1/6 • Str 1/1",
                "Plain X cycles presets like Down");
        key(app, SDLK_c);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 2/6 • Str 1/1",
                "Plain C moves to the next string like Right");
        key(app, SDLK_z);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 1/6 • Str 1/1",
                "Plain Z moves back a string like Left");

        key(app, SDLK_RIGHT);
        require(std::string(app.screen().context_text()) ==
                    "Guitar • Standard • Course 2/6 • Str 1/1",
                "Right moves one string");
        {
            tz::State saved;
            require(tz::load_state((directory / "state").string(), &saved) &&
                        saved.mode == tz::Mode::instrument && saved.string_index == 1 &&
                        std::abs(saved.a4_hz - 440.0) < 1e-9,
                    "State changes persist to disk");
        }
        key(app, SDLK_LEFT);

        key(app, SDLK_MINUS);
        require(std::abs(app.tuner().state().a4_hz - 439.9) < 1e-6, "Minus lowers A4");
        key(app, SDLK_EQUALS);
        key(app, SDLK_EQUALS);
        require(std::abs(app.tuner().state().a4_hz - 440.1) < 1e-6, "Equals raises A4");
        key(app, SDLK_BACKSPACE);
        require(app.tuner().state().a4_hz == 440.0, "Backspace resets A4");

        // A4 display pin: the spec's '-/=' calibration shows on the target
        // line as 'A4=442.0 Hz' while the calibration is off the default,
        // and the default screen carries no calibration text at all.
        key(app, SDLK_MINUS);
        require(std::abs(app.tuner().state().a4_hz - 439.9) < 1e-6, "Minus lowers A4");
        require(std::string(app.screen().target_text()).find("A4=439.9 Hz") !=
                    std::string::npos,
                "A4 calibration shows on the target line while it is off 440");
        desktop.screenshot(directory / "07-a4-offset.bmp");
        key(app, SDLK_BACKSPACE);
        require(app.tuner().state().a4_hz == 440.0, "Backspace resets A4 again");
        require(std::string(app.screen().target_text()).find("A4=") ==
                    std::string::npos,
                "The default screen carries no A4 calibration text");

        key(app, SDLK_SPACE);
        require(app.tuner().state().tone_on, "Space starts the string tone");
        require(std::string(app.screen().status_text()) == "Tone playing - Space to stop",
                "Tone status shows while playing");
        require(app.screen().status_shown() && app.screen().status_on_top_row(),
                "Tone status is visible on the top row");
        desktop.screenshot(directory / "04-tone.bmp");

        // Tone octave: Tab cycles x1 -> x2 -> x4 -> x1 while the tone keeps
        // playing. The status names the octave, the target line admits the
        // transposition, and the octave itself persists (it is a saved
        // preference, unlike the tone that never survives a restart).
        require(std::string(app.screen().footer2_text()) ==
                    "-/= calibrate  Backsp reset  Tab octave  Esc quit",
                "The footer hints the Tab octave control");
        require(std::string(app.screen().footer1_text()) ==
                    "Space tone  Enter mode  Preset F/X  String Z/C",
                "The footer names the plain-letter arrow keys");
        for (const char* line :
             {app.screen().footer1_text(), app.screen().footer2_text()}) {
            lv_point_t size{0, 0};
            lv_text_get_size(&size, line, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX,
                             LV_TEXT_FLAG_NONE);
            require(size.x <= 280, "The footer holds its measured 280px width");
        }
        key(app, SDLK_TAB);
        require(app.tuner().state().tone_octave == 1, "Tab raises the tone octave");
        require(std::string(app.screen().status_text()) ==
                    "Tone playing x2 - Space to stop",
                "The tone status names the x2 octave");
        require(std::string(app.screen().target_text()).find(" (x2)") !=
                    std::string::npos,
                "The target line admits the transposed tone");
        {
            tz::State saved;
            require(tz::load_state((directory / "state").string(), &saved) &&
                        saved.tone_octave == 1,
                    "The tone octave persists to disk");
        }
        desktop.screenshot(directory / "08-tone-octave.bmp");

        // The tone follows the live instrument target: string navigation and
        // mode toggles while playing swap the running tone for the new
        // target at the current octave, and the target line's octave marker
        // always names what the speaker actually sounds.
        key(app, SDLK_RIGHT);
        require(std::string(app.screen().target_text()).find("A2 • 110.0 Hz (x2)") !=
                    std::string::npos,
                "The target line follows the new string and keeps the marker");
        require(std::abs(app.playing_tone_hz() - 220.0) < 0.5,
                "The tone swaps to the new string at the current octave");
        key(app, SDLK_LEFT);
        require(std::abs(app.playing_tone_hz() - tz::midi_to_hz(40, 440.0) * 2.0) < 0.5,
                "String navigation back retunes the running tone again");
        key(app, SDLK_RETURN);
        require(std::string(app.screen().status_text()) ==
                    "Tone playing x2 - Space to stop",
                "The status keeps naming the octave across a mode toggle");
        require(std::string(app.screen().target_text()).find("(x") ==
                    std::string::npos,
                "Chromatic mode suppresses the target-line octave marker");
        require(std::abs(app.playing_tone_hz() - tz::midi_to_hz(40, 440.0) * 2.0) < 0.5,
                "Chromatic keeps the frozen start pitch across the toggle");
        key(app, SDLK_RETURN);
        require(std::abs(app.playing_tone_hz() - tz::midi_to_hz(40, 440.0) * 2.0) < 0.5,
                "Returning to instrument mode retunes to the live target");
        require(std::string(app.screen().target_text()).find("(x2)") !=
                    std::string::npos,
                "The instrument target line names the transposition again");
        key(app, SDLK_TAB);
        require(std::string(app.screen().status_text()) ==
                    "Tone playing x4 - Space to stop",
                "Second Tab reaches x4");
        require(std::string(app.screen().target_text()).find(" (x4)") !=
                    std::string::npos,
                "The target line names the x4 octave");
        key(app, SDLK_TAB);
        require(std::string(app.screen().status_text()) ==
                    "Tone playing - Space to stop",
                "Third Tab returns to the untransposed tone");
        require(std::string(app.screen().target_text()).find(" (x") ==
                    std::string::npos,
                "The octave suffix leaves the target line at x1");

        // Review Focus 5: quitting during playback must be clean.
        key(app, SDLK_ESCAPE);
        require(!app.running, "Esc during playback quits");
        app.finish();
        tz::State final_state;
        require(tz::load_state((directory / "state").string(), &final_state) &&
                    !final_state.tone_on,
                "The tone does not survive the restart");
    }
    // The next scenarios need blank screens: each scenario's objects are
    // scene-graph children of the active screen, so clean removes them all.
    lv_obj_clean(lv_screen_active());
    {
        // Wide-preset scenario: the tenor banjo context leaves no room beside
        // "No signal" on the top row, so the covered-microphone status moves
        // to the reading row instead of disappearing.
        App app(directory / "state-wide-preset", true);
        require(std::string(app.screen().context_text()) ==
                    "Irish Tenor Banjo • Standard • Course 1/4 • Str 1/1",
                "Seeded wide preset loads");
        wait_window(app);
        require(std::string(app.screen().status_text()) == "No signal",
                "Covered-mic status text survives the pinch");
        require(app.screen().status_shown() && !app.screen().status_on_top_row(),
                "Covered-mic status is visible in the reading row");
        desktop.screenshot(directory / "06-wide-preset.bmp");

        // Regression pin for the reading hold on the wide presets: when the
        // status cannot make the top row, the hold is suppressed and the
        // status keeps the reading-fallback row for the whole hold, exactly
        // as it did before the round. A live reading first, then silence.
        const int rate = app.capture_rate();
        const std::size_t window = tz::analysis_window(rate, 130.0);
        {
            std::vector<int16_t> frames(3 * window, 0);
            const double step = 2.0 * 3.141592653589793 * 440.0 / rate;
            const double peak = 0.4 * 32767.0;
            for (std::size_t i = 0; i < frames.size(); ++i) {
                frames[i] = static_cast<int16_t>(
                    std::lrint(peak * std::sin(step * static_cast<double>(i))));
            }
            app.inject_samples(frames);
            const auto deadline = ticks() + 5000;
            while (ticks() < deadline) {
                desktop.dispatch(app);
                app.tick();
                lv_timer_handler();
                idle();
                if (*app.screen().reading_text() != '\0' &&
                    *app.screen().status_text() == '\0') {
                    break;
                }
            }
            require(*app.screen().reading_text() != '\0' &&
                        *app.screen().status_text() == '\0',
                    "The wide preset shows a live reading");
        }
        app.inject_samples(std::vector<int16_t>(window, 0));
        const auto loss = ticks() + 3000;
        while (ticks() < loss) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
            if (std::string(app.screen().status_text()) == "No signal") break;
        }
        // Through the full hold and past its expiry: status visible in the
        // fallback row, no dimmed held reading anywhere.
        const auto expiry = ticks() + 1800;
        while (ticks() < expiry) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
            require(std::string(app.screen().status_text()) == "No signal" &&
                        app.screen().status_shown() &&
                        !app.screen().status_on_top_row() &&
                        *app.screen().reading_text() == '\0',
                    "The pinch status keeps its row through the hold");
        }
        key(app, SDLK_ESCAPE);
        require(!app.running, "Esc exits the wide-preset screen");
        app.finish();
    }
    lv_obj_clean(lv_screen_active());
    {
        // Verdict colours and the reading hold: deterministic synthetic
        // frames through the real capture-to-analysis path. Colour only ever
        // adds to the zone words' text, and the hold is display-only — the
        // status line stays truthful through every step here.
        App app(directory / "state-verdicts", true);
        wait_window(app);
        const int rate = app.capture_rate();
        const std::size_t window = tz::analysis_window(rate, 130.0);
        const auto sine = [&](double hz) {
            std::vector<int16_t> frames(3 * window, 0);
            const double step = 2.0 * 3.141592653589793 * hz / rate;
            const double peak = 0.4 * 32767.0;
            for (std::size_t i = 0; i < frames.size(); ++i) {
                frames[i] = static_cast<int16_t>(
                    std::lrint(peak * std::sin(step * static_cast<double>(i))));
            }
            return frames;
        };
        // One injection, then ticks until the frame reads valid (reading on
        // the row, status row empty again).
        const auto settle = [&](double hz) {
            app.inject_samples(sine(hz));
            const auto deadline = ticks() + 5000;
            while (ticks() < deadline) {
                desktop.dispatch(app);
                app.tick();
                lv_timer_handler();
                idle();
                if (*app.screen().reading_text() != '\0' &&
                    *app.screen().status_text() == '\0') {
                    break;
                }
            }
            require(*app.screen().reading_text() != '\0' &&
                        *app.screen().status_text() == '\0',
                    "Synthetic frames read as a valid reading");
        };
        // Silence the feed and wait for the reading's loss to register.
        const auto lose_signal = [&]() {
            app.inject_samples(std::vector<int16_t>(window, 0));
            const auto deadline = ticks() + 3000;
            while (ticks() < deadline) {
                desktop.dispatch(app);
                app.tick();
                lv_timer_handler();
                idle();
                if (std::string(app.screen().status_text()) == "No signal") {
                    return true;
                }
            }
            return false;
        };

        // |cents| <= 5: IN TUNE picks up the mint accent, and the big note
        // name carries the same verdict colour from the same helper.
        require(app.screen().note_colour() == 0xf4f3ea,
                "With no reading the note name keeps its bright chrome");
        settle(440.0);
        require(std::string(app.screen().note_text()) == "A4", "440 Hz reads as A4");
        require(app.screen().active_zone_colour() == 0x88e4c4,
                "An in-tune reading marks IN TUNE mint");
        require(app.screen().note_colour() == 0x88e4c4,
                "The in-tune verdict colours the note name mint");
        // 5 < |cents| <= 25: the FLAT/SHARP word stays amber.
        settle(436.0);
        require(app.screen().active_zone_colour() == 0xffdf9f,
                "A ~16-cent flat reading marks FLAT amber");
        require(app.screen().note_colour() == 0xffdf9f,
                "The amber verdict colours the note name too");
        // |cents| > 25: the SHARP word turns verdict red.
        settle(424.0);
        require(app.screen().active_zone_colour() == 0xf27a6f,
                "A ~36-cent sharp reading marks SHARP red");
        require(app.screen().note_colour() == 0xf27a6f,
                "The red verdict colours the note name too");
        desktop.screenshot(directory / "09-verdicts.bmp");

        // Reading hold: silence the feed. The reading stays on the row
        // dimmed and the meter goes muted while the status line reads No
        // signal; the label text never changes.
        const std::string held_text(app.screen().reading_text());
        require(lose_signal(), "Silent frames retire the live reading");
        require(std::string(app.screen().reading_text()) == held_text &&
                    app.screen().reading_colour() == 0x5d8385 &&
                    app.screen().target_colour() == 0x5d8385 &&
                    app.screen().note_colour() == 0x5d8385,
                "The lost reading stays visible dimmed during the hold");
        require(app.screen().active_zone_colour() == 0xb9d7d9,
                "No signal drops the zone words back to muted");
        desktop.screenshot(directory / "10-hold.bmp");

        // A fresh valid reading mid-hold replaces the dimmed one instantly,
        // at full colour.
        settle(440.0);
        require(app.screen().reading_colour() == 0xf4f3ea &&
                    app.screen().target_colour() == 0x88e4c4 &&
                    app.screen().note_colour() == 0x88e4c4,
                "A new reading replaces the hold at full colour");
        require(app.screen().active_zone_colour() == 0x88e4c4,
                "The replacement reads in tune again");

        // And the hold itself times out back to today's cleared screen.
        require(lose_signal(), "The feed goes quiet again");
        const auto expiry = ticks() + 1800;
        while (ticks() < expiry) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
        }
        require(*app.screen().reading_text() == '\0',
                "The held reading clears once the hold has passed");
        require(std::string(app.screen().status_text()) == "No signal",
                "The status keeps reading No signal after the hold clears");
        require(app.screen().active_zone_colour() == 0xb9d7d9,
                "The zone words stay muted after the hold clears");
        require(app.screen().note_colour() == 0xf4f3ea,
                "The note name returns to bright chrome after the hold clears");
        desktop.screenshot(directory / "11-hold-expired.bmp");
        key(app, SDLK_ESCAPE);
        require(!app.running, "Esc exits the verdict-colour screen");
        app.finish();
    }
    lv_obj_clean(lv_screen_active());
    {
        App app(directory / "state-mic-fail", true, nullptr, true);
        require(std::string(app.screen().error_text()) == "Microphone unavailable",
                "Microphone error note shows");
        require(std::string(app.screen().status_text()) ==
                    "It may be in use by another app. Esc to exit.",
                "Microphone error status shows");
        require(app.screen().status_shown() && app.screen().status_on_top_row(),
                "Microphone error status is visible on the top row");
        key(app, SDLK_SPACE);
        require(!app.tuner().state().tone_on, "No tone without a microphone");
        // Error-state navigation pin: the priority status covers the context
        // row here, so each navigation key flashes the fresh context into
        // the reading row instead of mutating silently.
        key(app, SDLK_RETURN);
        require(app.screen().echo_shown() &&
                    std::string(app.screen().echo_text()).find("Guitar • Standard") !=
                        std::string::npos,
                "Nav keys flash their context in the error state");
        key(app, SDLK_UP);
        require(std::string(app.screen().echo_text()).find("Drop D") !=
                    std::string::npos,
                "The nav echo follows the preset change");
        key(app, SDLK_RIGHT);
        require(app.tuner().state().string_index == 1, "String keys still navigate");
        require(app.screen().echo_shown() &&
                    std::string(app.screen().echo_text()).find("Course 2/6") !=
                        std::string::npos,
                "The nav echo follows the string change");
        desktop.screenshot(directory / "05-mic-fail.bmp");
        key(app, SDLK_ESCAPE);
        require(!app.running, "Esc exits the error state");
        app.finish();
    }
    for (const char* name : {"01-chromatic.bmp", "02-instrument.bmp", "03-preset.bmp",
                             "04-tone.bmp", "06-wide-preset.bmp", "05-mic-fail.bmp",
                             "07-a4-offset.bmp", "08-tone-octave.bmp", "09-verdicts.bmp",
                             "10-hold.bmp", "11-hold-expired.bmp"}) {
        const auto path = directory / name;
        require(std::filesystem::exists(path) && std::filesystem::file_size(path) > 1000,
                std::string(name) + " written");
    }
    std::cout << "TunerZero smoke: keyboard, modes, presets, calibration, tone and microphone-failure flows passed. Audio backend: silent test.\n";
    return 0;
}

#endif  // desktop

}  // namespace

int main(int argc, char** argv) try {
    bool list = false;
    bool have_hint = false;
    std::string audio_hint;
    bool have_tone = false;
    double tone_hz = 0.0, tone_seconds = 0.0;
#if TZ_DEVICE_BUILD
    bool have_keyboard = false;
    std::string keyboard_path;
#else
    bool have_smoke = false;
    std::string smoke_dir;
#endif
    // Value-taking options reject another flag (or nothing) as their value,
    // so `--audio-device --list-audio` cannot quietly eat the flag.
    const auto take_value = [&](int& i) -> const char* {
        if (i + 1 >= argc) usage();
        const std::string_view value = argv[i + 1];
        if (value.empty() || value.substr(0, 2) == "--") usage();
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--list-audio") {
            if (list || have_hint) usage();
            list = true;
        } else if (arg == "--audio-device") {
            if (have_hint) usage();
            audio_hint = take_value(i);
            have_hint = true;
        } else if (arg == "--tone") {
            // Two strictly validated plain-decimal values: 0 < hz <= 20000,
            // 0 < seconds <= 10. Anything else (missing, non-numeric, out of
            // range, or "--"-flagged) is malformed CLI input, exit 2.
            if (have_tone) usage();
            if (i + 2 >= argc) usage();
            if (!tz::parse_tone_number(argv[i + 1], kMaxToneHz, &tone_hz) ||
                !tz::parse_tone_number(argv[i + 2], kMaxToneSeconds, &tone_seconds)) {
                usage();
            }
            have_tone = true;
            i += 2;
        }
#if TZ_DEVICE_BUILD
        else if (arg == "--keyboard") {
            if (have_keyboard) usage();
            keyboard_path = take_value(i);
            have_keyboard = true;
        }
#else
        else if (arg == "--smoke-test") {
            if (have_smoke) usage();
            smoke_dir = take_value(i);
            have_smoke = true;
        }
#endif
        else {
            usage();
        }
    }
#if !TZ_DEVICE_BUILD
    if (have_smoke && have_hint) usage();  // the capture hint never reaches a smoke run
#endif
    // The tone measurement mode composes with nothing: it is strictly
    // headless, so capture hints, keyboard paths and smoke directories are
    // all out of place beside it.
    if (have_tone) {
        if (list || have_hint
#if !TZ_DEVICE_BUILD
            || have_smoke
#endif
        ) {
            usage();
        }
        return play_tone(tone_hz, tone_seconds);
    }
    if (list) return list_audio();

    lv_init();
    lv_tick_set_cb(ticks);
#if TZ_DEVICE_BUILD
    auto* display = lv_linux_fbdev_create();
    if (display == nullptr || lv_linux_fbdev_set_file(display, "/dev/fb0") != LV_RESULT_OK ||
        lv_display_get_horizontal_resolution(display) != kWidth ||
        lv_display_get_vertical_resolution(display) != kHeight) {
        std::cerr << "TunerZero needs the 320 x 170 Cardputer Zero framebuffer.\n";
        return 1;
    }
    DeviceKeyboard keyboard(have_keyboard ? keyboard_path.c_str() : "");
    if (!keyboard.valid()) {
        std::cerr << "TunerZero: no readable Cardputer keyboard with Esc, Enter, Space and Left. Check the launcher session.\n";
        return 1;
    }
    {
        App app(state_file(), false, have_hint ? audio_hint.c_str() : nullptr);
        while (app.running) {
            keyboard.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
        }
        app.finish();
    }
    lv_display_delete(display);
#else
    if (have_smoke) return smoke(smoke_dir);
    {
        Desktop desktop(false);
        App app(state_file(), false, have_hint ? audio_hint.c_str() : nullptr);
        while (app.running) {
            desktop.dispatch(app);
            app.tick();
            lv_timer_handler();
            idle();
        }
        app.finish();
    }
#endif
    lv_deinit();
    return 0;
} catch (const std::exception& err) {
    std::cerr << "TunerZero: " << err.what() << '\n';
    return 1;
}
