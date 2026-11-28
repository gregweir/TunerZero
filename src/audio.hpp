// Microphone capture and reference-tone playback over miniaudio, behind a
// pimpl so no miniaudio type ever reaches the UI. Audio exists only in
// process memory: nothing here ever touches the disk.
#ifndef TUNERZERO_AUDIO_HPP
#define TUNERZERO_AUDIO_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tz {

class Audio {
public:
    // silent_test forces the null backend so headless tests never open real
    // hardware; a normal object uses the platform backends.
    explicit Audio(bool silent_test);
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    // Opens the context, the capture device and the playback device. Capture
    // is the required half: a capture failure is described in *err (when err
    // is non-null) and leaves the object unopened. The playback (speaker)
    // half is optional: when only it fails, init still returns true with the
    // capture stream live — playback_available() answers false and
    // playback_error() holds the reason — so the tuner keeps metering and
    // only tone playback is disabled. Re-calling init after a successful one
    // stops and releases every device first, so re-init is always safe — and
    // it also discards any captured frames not yet drained.
    //
    // `with_capture = false` skips the capture half entirely: no capture
    // device is opened (the microphone is never touched), no input hint is
    // honoured, and the context carries only the tone-player. The playback
    // half then becomes the required one — its failure fails init and its
    // success is reported by playback_available(). This is the mode the
    // --tone measurement CLI uses: it plays raw tones and must not hold the
    // microphone open. Capture-side calls behave as before a successful init
    // (list_devices empty, start_capture refusing, drain empty, rate 0).
    //
    // `input_hint` picks the capture input: null or empty opens the system
    // default input; a pure-decimal string is an index into the
    // list_devices() enumeration order; anything else is a substring match
    // against enumerated device names, first match winning. An out-of-range
    // index or an unmatched name fails init with the reason in *err and
    // nothing left open.
    bool init(std::string* err, const char* input_hint = nullptr, bool with_capture = true);

    // True when a successful init also opened the playback (speaker) device;
    // false after a capture-only init (tone playback disabled). Meaningless
    // before a successful init: init itself answers false for capture
    // failures, and a failed init leaves nothing open.
    bool playback_available() const;

    // Why the playback half failed, for the caller's diagnostics. Empty when
    // playback is available (or when init was never called).
    std::string playback_error() const;

    // Names of the enumeration's input (capture) devices, in backend order.
    // Empty before a successful init or when the backend lists none.
    std::vector<std::string> list_devices() const;

    // Name of the input device actually opened — the one `input_hint`
    // resolved to, or the default input. Empty before init.
    std::string input_device_name() const;

    // The capture rate the device negotiated, in frames per second. Capture
    // is never forced to a fixed rate: whatever the device opens at is what
    // drained frames arrive at and what the detector must be parameterised
    // with. A stereo (or wider) source is downmixed to the requested mono
    // stream by miniaudio's converter on the way in, so drained frames are
    // always mono s16 at this rate. Zero before init.
    int actual_capture_rate() const;

    // Starts and stops the capture stream. Frames land in a lock-free ring
    // sized for the largest analysis window at the negotiated rate.
    // start_capture fails (staying stopped) when not inited or already
    // running; stop_capture is a safe no-op when not running.
    bool start_capture();
    void stop_capture();

    // Looping reference tone: renders a whole-cycle buffer with render_tone
    // and plays it on the default sink at the tone renderer's fixed level.
    // With loudness_compensate = false the buffer comes from render_raw_tone
    // instead: the same whole-cycle sine at exactly kToneAmplitude, with the
    // speaker-response compensation bypassed — the mode the --tone
    // measurement CLI uses, which wants a flat source rather than an already-
    // corrected one.
    // Fails when not inited or when the pitch is not a playable tone; that
    // buffer refusal happens before anything is stopped, so a refused first
    // start leaves silence and a refused swap leaves the previous buffer
    // playing. A device-start failure after the swap, however, leaves
    // silence. tone_start while playing stops the old buffer first and swaps.
    // tone_stop is a safe no-op when nothing plays. Capture and tone are
    // independent devices — either may stop while the other runs.
    bool tone_start(double hz, bool loudness_compensate = true);
    void tone_stop();

    // The pitch in Hz of the tone now playing: the hz of the last successful
    // tone_start, 0.0 when nothing plays (also zeroed by tone_stop). A
    // diagnostic; playback of the buffer itself is the tone device's job.
    double playing_tone_hz() const;

    // All captured frames since the last call, in capture order, from the
    // ring's single-consumer side. May be called at any time (empty before
    // init); frames buffered while capture runs stay here after stop until
    // drained.
    std::vector<int16_t> drain();

private:
    struct Impl;
    std::unique_ptr<Impl> self_;
};

}  // namespace tz

#endif
