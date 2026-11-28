#include "audio.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {

// Every method must behave before init: nothing to list, nothing drained, and
// the lifecycle calls refuse (or are harmless no-ops) rather than crash.
void check_pre_init_contract(tz::Audio& audio) {
    CHECK(audio.list_devices().empty());
    CHECK(audio.input_device_name().empty());
    CHECK(audio.actual_capture_rate() == 0);
    CHECK(audio.drain().empty());
    CHECK(!audio.start_capture());
    CHECK(!audio.tone_start(440.0));
    CHECK(audio.playing_tone_hz() == 0.0);
    audio.stop_capture();
    audio.tone_stop();
}

// Lets the silent capture stream run for a while and returns everything
// drained along the way, including whatever was buffered before the call.
std::vector<int16_t> drain_for_ms(tz::Audio& audio, int milliseconds) {
    std::vector<int16_t> collected = audio.drain();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const std::vector<int16_t> more = audio.drain();
        collected.insert(collected.end(), more.begin(), more.end());
    }
    return collected;
}

// Every sample the silent backend produces must read as silence; a capture
// path that leaks converter scratch or uninitialised memory shows up here.
void check_all_silence(const std::vector<int16_t>& frames) {
    for (const int16_t sample : frames) {
        CHECK(sample == 0);
    }
}

}  // namespace

int main() try {
    using namespace tz;

    // The null backend exposes exactly one capture device under a fixed name,
    // so the silent test can pin the enumeration and the active input.
    {
        Audio audio(true);
        check_pre_init_contract(audio);

        std::string err;
        CHECK(audio.init(&err));
        CHECK(audio.actual_capture_rate() > 0);

        const std::vector<std::string> devices = audio.list_devices();
        CHECK(devices.size() == 1);
        CHECK(!devices[0].empty());
        CHECK(audio.input_device_name() == devices[0]);

        // Re-init is a full stop-and-rebuild and must leave a working object.
        CHECK(audio.init(nullptr));
        CHECK(audio.actual_capture_rate() > 0);
        CHECK(audio.input_device_name() == devices[0]);
    }

    // Input hint selection: index 0 and a name substring both resolve to the
    // same device; a bad index or an unmatched name fails cleanly with a
    // reason and leaves nothing opened.
    {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        const std::vector<std::string> devices = audio.list_devices();
        CHECK(!devices.empty());

        CHECK(audio.init(nullptr, "0"));
        CHECK(audio.input_device_name() == devices[0]);

        CHECK(audio.init(nullptr, "Capture"));  // substring of the null backend's input
        CHECK(audio.input_device_name() == devices[0]);

        std::string err = "untouched";
        CHECK(!audio.init(&err, "9"));  // past the end of the list
        CHECK(err != "untouched");
        check_pre_init_contract(audio);  // a failed init closes everything
        CHECK(audio.init(nullptr));      // ...and the object recovers

        err = "untouched";
        CHECK(!audio.init(&err, "no-such-device-suffix"));
        CHECK(err != "untouched");
        check_pre_init_contract(audio);
    }

    // Capture: silence flows in, grows over real time, and survives stop and
    // restart cycles on the same object.
    {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        CHECK(audio.start_capture());
        CHECK(!audio.start_capture());  // already running

        const std::vector<int16_t> first_batch = drain_for_ms(audio, 300);
        CHECK(first_batch.size() >= 4096);
        check_all_silence(first_batch);

        audio.stop_capture();
        audio.stop_capture();  // idempotent
        // One start/stop cycle keeps the stream reusable.
        CHECK(audio.start_capture());
        const std::vector<int16_t> second_batch = drain_for_ms(audio, 100);
        CHECK(second_batch.size() >= 512);
        check_all_silence(second_batch);
        audio.stop_capture();
    }

    // Ring-full drop path: a UI thread that stops draining for longer than a
    // whole ring must not corrupt the stream. The producer keeps the oldest
    // window and drops the newest until the consumer returns; the object
    // stays composable right after (the ring is sized so a normal drain-every-
    // tick loop never gets here — this test stalls deliberately).
    {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        CHECK(audio.start_capture());
        std::this_thread::sleep_for(std::chrono::milliseconds(500));  // no drain at all
        audio.stop_capture();
        const std::vector<int16_t> backlog = audio.drain();
        CHECK(!backlog.empty());  // a stale-but-complete window is retained
        check_all_silence(backlog);

        CHECK(audio.start_capture());  // capture resumes cleanly
        const std::vector<int16_t> resumed = drain_for_ms(audio, 100);
        CHECK(resumed.size() >= 512);
        check_all_silence(resumed);
        audio.stop_capture();
    }

    // Reference tone: a valid pitch opens, runs while capture is live, swaps
    // cleanly while already playing, and stops idempotently. Capture must
    // keep draining the whole time.
    {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        CHECK(audio.start_capture());

        CHECK(audio.tone_start(440.0));
        CHECK(audio.playing_tone_hz() == 440.0);
        const std::vector<int16_t> during_tone = drain_for_ms(audio, 50);
        CHECK(during_tone.size() >= 512);

        CHECK(audio.tone_start(220.0));  // swap without a prior tone_stop
        CHECK(audio.playing_tone_hz() == 220.0);
        audio.tone_stop();
        CHECK(audio.playing_tone_hz() == 0.0);
        audio.tone_stop();  // idempotent
        CHECK(audio.playing_tone_hz() == 0.0);

        const std::vector<int16_t> after_tone_stop = drain_for_ms(audio, 50);
        CHECK(after_tone_stop.size() >= 512);
        check_all_silence(after_tone_stop);
        audio.stop_capture();
    }

    // tone_start refuses pitches render_tone cannot make a whole-cycle buffer
    // out of, and leaves the object usable afterwards.
    {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        CHECK(!audio.tone_start(0.0));
        CHECK(!audio.tone_start(-440.0));
        CHECK(!audio.tone_start(1.0));  // fewer than half a cycle fits the buffer
        CHECK(audio.playing_tone_hz() == 0.0);  // a refused start plays nothing
        CHECK(audio.tone_start(440.0));
        CHECK(audio.playing_tone_hz() == 440.0);
        audio.tone_stop();
    }

    // Capture-less init: exactly what the --tone measurement CLI uses. No
    // capture device is opened — the microphone is never touched — so every
    // capture-side surface reads as before a successful init, while the
    // playback half is a working tone player on its own. Re-init keeps the
    // capture-less contract.
    {
        Audio audio(true);
        std::string err = "untouched";
        CHECK(audio.init(&err, nullptr, false));
        CHECK(err == "untouched");
        CHECK(audio.playback_available());
        CHECK(audio.playback_error().empty());
        CHECK(audio.actual_capture_rate() == 0);
        CHECK(audio.list_devices().empty());
        CHECK(audio.input_device_name().empty());
        CHECK(!audio.start_capture());
        CHECK(audio.drain().empty());

        // The raw (uncompensated) tone run the CLI performs.
        CHECK(audio.tone_start(440.0, false));
        CHECK(audio.playing_tone_hz() == 440.0);
        audio.tone_stop();
        CHECK(audio.playing_tone_hz() == 0.0);
        audio.tone_stop();  // idempotent in this configuration too

        // Refusals behave identically in the capture-less mode.
        CHECK(!audio.tone_start(0.0, false));
        CHECK(!audio.tone_start(-440.0, false));
        CHECK(audio.playing_tone_hz() == 0.0);

        // Re-init in the same mode rebuilds playback and keeps capture off.
        CHECK(audio.init(nullptr, nullptr, false));
        CHECK(!audio.start_capture());
        CHECK(audio.actual_capture_rate() == 0);
        CHECK(audio.playback_available());
        CHECK(audio.tone_start(330.0, false));
        CHECK(audio.playing_tone_hz() == 330.0);
        audio.tone_stop();
    }

    // Lifecycle: destructor tears down running devices and the object can be
    // recreated fresh afterwards (leak and thread hygiene under ASan).
    for (int round = 0; round < 3; ++round) {
        Audio audio(true);
        CHECK(audio.init(nullptr));
        CHECK(audio.start_capture());
        CHECK(audio.tone_start(330.0));
        const std::vector<int16_t> live_batch = drain_for_ms(audio, 80);
        CHECK(live_batch.size() >= 256);
        check_all_silence(live_batch);
        // Deliberately destroyed without stop_capture/tone_stop first.
    }

    std::cout << "Audio layer: silent-init lifecycle, capture-less init, SPSC capture drain, tone playback and re-init passed\n";
    return 0;
} catch (const std::exception& err) {
    std::cerr << "FAIL: " << err.what() << '\n';
    return 1;
}
