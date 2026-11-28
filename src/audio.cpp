#include "audio.hpp"

#include "pitch.hpp"
#include "tones.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string_view>

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

namespace tz {
namespace {

// Tone sink rate: render_tone needs a fixed rate to render at and 48 kHz is
// the reference rate of every detector band; the sink resamples if it runs at
// another rate. Capture, by contrast, keeps its native negotiated rate.
constexpr int kPlaybackRate = 48000;
constexpr double kToneSeconds = 0.25;
constexpr int kPeriodSizeMs = 10;

// A hint of digits selects an input by index; anything else is a name
// substring. Non-empty is enforced by the callers.
bool hint_is_index(std::string_view hint) {
    for (const char c : hint) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// Single-producer single-consumer ring of mono s16 samples. The producer is
// precisely the capture callback on the miniaudio audio thread; the consumer
// is precisely the UI thread through drain(). init/teardown also touch the
// ring from the UI thread, but only while both devices are stopped, so the
// pairing above always holds. That single-writer-per-counter property is what
// makes the atomics below sufficient: head is written only by the producer,
// tail only by the consumer, and each side reads the peer's last published
// value to compute occupancy. No locks, no allocation in the callback path.
struct Ring {
    std::vector<int16_t> storage;
    std::size_t mask = 0;  // capacity - 1; capacity is a power of two
    std::atomic<std::size_t> head{0};
    std::atomic<std::size_t> tail{0};

    void reset(std::size_t samples) {
        std::size_t capacity = 1024;
        while (capacity < samples) {
            capacity <<= 1;
        }
        storage.assign(capacity, int16_t{0});
        mask = capacity - 1;
        head.store(0, std::memory_order_relaxed);
        tail.store(0, std::memory_order_relaxed);
    }

    void clear() {
        storage.clear();
        storage.shrink_to_fit();
        mask = 0;
        head.store(0, std::memory_order_relaxed);
        tail.store(0, std::memory_order_relaxed);
    }

    // Producer side. Accepts as much of the incoming block as fits and drops
    // the rest of the block: overload keeps the OLDEST audio (whatever the
    // consumer has not drained) and discards the newest. That is the honest
    // trade-off of a ring whose producer cannot touch the consumer's counter:
    // keeping the newest would need the producer to move tail, breaking the
    // single-writer-per-counter property the lock-free contract rests on. The
    // path is unreachable in normal operation — the ring holds a full
    // analysis window plus slack, and the UI drains every tick — so the only
    // caller that pays is a UI thread stalled for a whole window, which drain
    // answers with one stale-but-complete window; stale frames are precisely
    // what the tuner's level and confidence gates reject before anything
    // reaches the screen.
    void push(const int16_t* src, std::size_t count) {
        const std::size_t capacity = mask + 1;
        const std::size_t h = head.load(std::memory_order_relaxed);
        const std::size_t t = tail.load(std::memory_order_acquire);
        std::size_t count_in = capacity - (h - t);
        if (count_in > count) {
            count_in = count;
        }
        if (count_in == 0) {
            return;
        }
        const std::size_t at = h & mask;
        const std::size_t contiguous = capacity - at;
        const std::size_t first = count_in < contiguous ? count_in : contiguous;
        std::memcpy(storage.data() + at, src, first * sizeof(*src));
        std::memcpy(storage.data(), src + first, (count_in - first) * sizeof(*src));
        head.store(h + count_in, std::memory_order_release);
    }

    // Consumer side: moves every buffered sample into *dst, in capture order.
    void pop_all(std::vector<int16_t>* dst) {
        const std::size_t capacity = mask + 1;
        const std::size_t h = head.load(std::memory_order_acquire);
        const std::size_t t = tail.load(std::memory_order_relaxed);
        const std::size_t count = h - t;
        dst->resize(count);
        if (count == 0) {
            return;
        }
        const std::size_t at = t & mask;
        const std::size_t contiguous = capacity - at;
        const std::size_t first = count < contiguous ? count : contiguous;
        std::memcpy(dst->data(), storage.data() + at, first * sizeof(int16_t));
        std::memcpy(dst->data() + first, storage.data(), (count - first) * sizeof(int16_t));
        tail.store(t + count, std::memory_order_release);
    }
};

}  // namespace

struct Audio::Impl {
    explicit Impl(bool silent) : silent_test(silent) {}
    ~Impl();

    bool init(std::string* err, const char* input_hint, bool with_capture);
    // Capture-less mode flag: init opens no capture device, and every
    // capture-side surface reads as before init while it holds.
    bool capture_off = false;
    void teardown();

    static void capture_callback(ma_device* device, void* output, const void* input,
                                 ma_uint32 frames);
    static void playback_callback(ma_device* device, void* output, const void* input,
                                  ma_uint32 frames);

    // Capture-side enumeration as id+name pairs, in backend order. Empty
    // when the context is not open or the backend lists nothing.
    std::vector<ma_device_info> capture_inputs() const;

    const bool silent_test;
    ma_context context{};
    ma_device capture_device{};
    ma_device playback_device{};
    // These flags are read and written by the UI thread alone; the callbacks
    // never look at them. The application is single-threaded apart from the
    // miniaudio callback threads.
    bool context_ready = false, capture_ready = false, playback_ready = false;
    std::string playback_error_text;
    bool capture_running = false, tone_playing = false;
    // The hz of the running tone buffer, for playing_tone_hz(); UI-thread
    // only, like the flags above. Zero when nothing plays.
    double tone_hz_value = 0.0;
    int capture_rate = 0;
    Ring ring;
    std::vector<int16_t> tone_pcm;
    std::atomic<std::size_t> tone_cursor{0};
};

Audio::Impl::~Impl() { teardown(); }

void Audio::Impl::teardown() {
    // Stop before uninit; ma_device_stop is synchronous, so once these return
    // no capture or playback callback can still be touching the ring or the
    // tone buffer.
    if (capture_running) {
        capture_running = false;
        ma_device_stop(&capture_device);
    }
    if (tone_playing) {
        tone_playing = false;
        ma_device_stop(&playback_device);
    }
    if (capture_ready) {
        capture_ready = false;
        ma_device_uninit(&capture_device);
    }
    if (playback_ready) {
        playback_ready = false;
        ma_device_uninit(&playback_device);
    }
    if (context_ready) {
        context_ready = false;
        ma_context_uninit(&context);
    }
    capture_rate = 0;
    capture_off = false;
    playback_error_text.clear();
    ring.clear();
    tone_pcm.clear();
    tone_pcm.shrink_to_fit();
    tone_cursor.store(0, std::memory_order_relaxed);
}

void Audio::Impl::capture_callback(ma_device* device, void*, const void* input,
                                   ma_uint32 frames) {
    auto& audio = *static_cast<Impl*>(device->pUserData);
    // miniaudio has already converted to the requested mono s16 client
    // format, so `input` is exactly the samples the detector consumes. This
    // callback only writes the ring: no locks, no allocation, no detector.
    const auto* samples = static_cast<const int16_t*>(input);
    audio.ring.push(samples, frames * static_cast<std::size_t>(device->capture.channels));
}

void Audio::Impl::playback_callback(ma_device* device, void* output, const void*,
                                    ma_uint32 frames) {
    auto& audio = *static_cast<Impl*>(device->pUserData);
    auto* dst = static_cast<int16_t*>(output);
    const std::size_t length = audio.tone_pcm.size();
    if (length == 0) {  // unreachable in practice; started devices always have a buffer
        std::fill_n(dst, frames, int16_t{0});
        return;
    }
    // The buffer holds whole cycles and loops seamlessly, so playback just
    // wraps through it forever until tone_stop.
    std::size_t at = audio.tone_cursor.load(std::memory_order_relaxed) % length;
    std::size_t remaining = frames;
    while (remaining > 0) {
        const std::size_t n = std::min(remaining, length - at);
        std::memcpy(dst, audio.tone_pcm.data() + at, n * sizeof(int16_t));
        dst += n;
        remaining -= n;
        at = (at + n) % length;
    }
    audio.tone_cursor.store(at, std::memory_order_release);
}

bool Audio::Impl::init(std::string* err, const char* input_hint, bool with_capture) {
    // Device lifecycle discipline: anything running is stopped and released
    // before the context is rebuilt. Any failure below unwinds to the state
    // init found, described in *err.
    teardown();
    const auto fail = [err](ma_result result) {
        if (err) {
            *err = ma_result_description(result);
        }
        return false;
    };

    const ma_backend null_backend = ma_backend_null;
#if TZ_CARDPUTER_ZERO
    const ma_backend device_backends[] = {ma_backend_pulseaudio};
#else
    const ma_backend device_backends[] = {ma_backend_pulseaudio, ma_backend_alsa};
#endif
    ma_result result =
        ma_context_init(silent_test ? &null_backend : device_backends,
                        silent_test ? 1 : sizeof(device_backends) / sizeof(*device_backends),
                        nullptr, &context);
    if (result != MA_SUCCESS) {
        return fail(result);
    }
    context_ready = true;
    capture_off = !with_capture;

    // Resolve the requested input, if any, against what the open context
    // enumerates. A zeroed id means "system default". A hint that resolves
    // to nothing fails init outright rather than silently falling back. The
    // capture-less mode opens no capture device and never resolves a hint.
    ma_device_id input_id{};
    bool have_input_id = false;
    if (with_capture && input_hint != nullptr && input_hint[0] != '\0') {
        const std::vector<ma_device_info> inputs = capture_inputs();
        const std::string_view hint(input_hint);
        if (hint_is_index(hint)) {
            std::size_t index = 0;
            bool out_of_range = false;
            for (const char c : hint) {
                index = index * 10 + static_cast<std::size_t>(c - '0');
                // No valid index can pass the device count; stop before overflow.
                if (index >= inputs.size()) {
                    out_of_range = true;
                    break;
                }
            }
            if (out_of_range) {
                teardown();
                if (err) {
                    *err = "audio input index " + std::string(hint) + " out of range: " +
                           std::to_string(inputs.size()) + " capture device(s) enumerated";
                }
                return false;
            }
            input_id = inputs[index].id;
            have_input_id = true;
        } else {
            for (const ma_device_info& info : inputs) {
                if (std::string_view(info.name).find(hint) != std::string_view::npos) {
                    input_id = info.id;
                    have_input_id = true;
                    break;  // first match wins
                }
            }
            if (!have_input_id) {
                teardown();
                if (err) {
                    *err = "no audio input device matching '" + std::string(hint) + "'";
                }
                return false;
            }
        }
    }

    if (with_capture) {
        auto capture_cfg = ma_device_config_init(ma_device_type_capture);
        capture_cfg.capture.format = ma_format_s16;  // Pulse/PipeWire converts for us
        capture_cfg.capture.channels = 1;            // mono preferred; a converter bridges the rest
        capture_cfg.sampleRate = 0;                  // native rate retained, never forced to 48k
        capture_cfg.capture.pDeviceID = have_input_id ? &input_id : nullptr;
        capture_cfg.periodSizeInMilliseconds = kPeriodSizeMs;
        capture_cfg.dataCallback = capture_callback;
        capture_cfg.pUserData = this;
        result = ma_device_init(&context, &capture_cfg, &capture_device);
        if (result != MA_SUCCESS) {
            teardown();
            return fail(result);
        }
        capture_ready = true;
        capture_rate = static_cast<int>(capture_device.sampleRate);
        // One full analysis window at the negotiated rate plus four capture
        // periods of slack, so a late UI tick never loses frames.
        const std::size_t wanted =
            analysis_window(capture_rate, 0.0) +
            std::max<std::size_t>(static_cast<std::size_t>(capture_rate) / 25, 1024);
        ring.reset(wanted);
    }

    auto tone_cfg = ma_device_config_init(ma_device_type_playback);
    tone_cfg.playback.format = ma_format_s16;
    tone_cfg.playback.channels = 1;
    tone_cfg.sampleRate = kPlaybackRate;
    tone_cfg.periodSizeInMilliseconds = kPeriodSizeMs;
    tone_cfg.dataCallback = playback_callback;
    tone_cfg.pUserData = this;
    result = ma_device_init(&context, &tone_cfg, &playback_device);
    if (result != MA_SUCCESS) {
        // Without capture the speaker is the required half: it is the whole
        // object, so its failure fails init like a capture failure would.
        if (!with_capture) {
            teardown();
            return fail(result);
        }
        // Otherwise the speaker is the optional half: capture stays live so
        // the tuner keeps metering, and only tone playback is off (the UI
        // reports it through playback_available/playback_error). Nothing was
        // created for the failed device, so there is nothing to unwind here —
        // this is deliberately not the teardown path a capture failure takes.
        playback_error_text = ma_result_description(result);
        return true;
    }
    playback_ready = true;
    return true;
}

std::vector<ma_device_info> Audio::Impl::capture_inputs() const {
    std::vector<ma_device_info> inputs;
    if (!context_ready || capture_off) {
        return inputs;
    }
    const auto collect = [](ma_context*, ma_device_type type, const ma_device_info* info,
                            void* user) -> ma_bool32 {
        if (type == ma_device_type_capture) {
            static_cast<std::vector<ma_device_info>*>(user)->push_back(*info);
        }
        return MA_TRUE;
    };
    // A failed enumeration just leaves the list empty; nothing actionable.
    // miniaudio's C API takes a non-const context even for enumeration.
    ma_context_enumerate_devices(const_cast<ma_context*>(&context), collect, &inputs);
    return inputs;
}

Audio::Audio(bool silent_test) : self_(std::make_unique<Impl>(silent_test)) {}
Audio::~Audio() = default;

bool Audio::init(std::string* err, const char* input_hint, bool with_capture) {
    return self_->init(err, input_hint, with_capture);
}

std::vector<std::string> Audio::list_devices() const {
    std::vector<std::string> names;
    for (const ma_device_info& info : self_->capture_inputs()) {
        names.push_back(info.name);
    }
    return names;
}

std::string Audio::input_device_name() const {
    if (!self_->capture_ready) {
        return std::string();
    }
    return std::string(self_->capture_device.capture.name);
}

int Audio::actual_capture_rate() const { return self_->capture_rate; }

bool Audio::playback_available() const { return self_->playback_ready; }

std::string Audio::playback_error() const { return self_->playback_error_text; }

bool Audio::start_capture() {
    if (!self_->capture_ready || self_->capture_running) {
        return false;
    }
    const ma_result result = ma_device_start(&self_->capture_device);
    if (result != MA_SUCCESS) {
        return false;
    }
    self_->capture_running = true;
    return true;
}

void Audio::stop_capture() {
    if (!self_->capture_running) {
        return;
    }
    self_->capture_running = false;
    ma_device_stop(&self_->capture_device);
}

bool Audio::tone_start(double hz, bool loudness_compensate) {
    if (!self_->playback_ready) {
        return false;
    }
    const std::vector<int16_t> pcm =
        loudness_compensate ? render_tone(hz, kToneSeconds, kPlaybackRate)
                            : render_raw_tone(hz, kToneSeconds, kPlaybackRate);
    if (pcm.empty()) {
        return false;
    }
    // Swap under a stopped device: tone_start while playing stops first, so
    // the playback thread is gone before the buffer is replaced.
    if (self_->tone_playing) {
        self_->tone_playing = false;
        ma_device_stop(&self_->playback_device);
    }
    self_->tone_pcm = std::move(pcm);
    self_->tone_cursor.store(0, std::memory_order_relaxed);
    const ma_result result = ma_device_start(&self_->playback_device);
    if (result != MA_SUCCESS) {
        self_->tone_hz_value = 0.0;
        return false;
    }
    self_->tone_playing = true;
    self_->tone_hz_value = hz;
    return true;
}

void Audio::tone_stop() {
    if (!self_->tone_playing) {
        return;
    }
    self_->tone_playing = false;
    self_->tone_hz_value = 0.0;
    ma_device_stop(&self_->playback_device);
}

double Audio::playing_tone_hz() const { return self_->tone_hz_value; }

std::vector<int16_t> Audio::drain() {
    std::vector<int16_t> frames;
    self_->ring.pop_all(&frames);
    return frames;
}

}  // namespace tz
