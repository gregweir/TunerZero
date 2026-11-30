# TunerZero

[![Latest release](https://img.shields.io/github/v/release/gregweir/TunerZero?label=release)](https://github.com/gregweir/TunerZero/releases/latest) [![MIT licence](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Developed for Tartanleaf.com by Greg Weir VA1GW

Offline instrument tuner for **M5Stack Cardputer Zero** (Linux/aarch64, Raspberry Pi CM0). This is not firmware for the ESP32 Cardputer or Cardputer ADV.

Play one string at a time into the built-in microphone. **Chromatic** mode shows the nearest note and its octave, the measured frequency in Hz, and the difference in cents. **Instrument** mode locks the target to the string or course you select. The large note name, meter and text tell you whether to tune up or down.

The 12 presets cover standard guitar, Drop D, DADGAD, Open G and Open D; standard violin and mandolin; five-string banjo in Open G and Double C; Irish tenor banjo in GDAE; and Irish bouzouki in GDAD and GDAE. Both Irish bouzouki presets tune each pair in unison. If your instrument is strung for octave pairs on the two bass courses, use Chromatic mode with the pitches specified by your instrument or string maker. See [McNeela’s Irish bouzouki tuning tables](https://blog.mcneelamusic.com/learn-how-to-tune-your-irish-bouzouki/).

Press Space for a reference tone. The small speaker can be hard to hear on low strings, so Tab raises the tone by one or two octaves without changing the meter’s tuning target. Set A4 between 415 and 466 Hz in 0.1 Hz steps. Backspace resets it to 440 Hz. The app remembers your settings in `$XDG_CONFIG_HOME/tunerzero/state` (default: `~/.config/tunerzero/state`).

Audio is processed locally in memory; TunerZero never records, transmits or stores audio. There is no networking, no telemetry and no background service.

## Install on Cardputer Zero

Download the ARM64 `.deb` and `SHA256SUMS` from the [latest GitHub release](https://github.com/gregweir/TunerZero/releases/latest).
On the Cardputer Zero, put both files in the same directory and run
`sha256sum -c SHA256SUMS`. If the checksum passes, install the downloaded file
with `sudo apt install ./<filename>.deb`, replacing `<filename>.deb` with the
actual filename. Open **TunerZero** from APPLaunch. The GitHub download does not
require the Cardputer Zero Store.

## Controls

| Key | Action |
| --- | --- |
| Space | Play or stop the reference tone for the selected string |
| Enter | Switch between Chromatic and Instrument mode |
| Up / Down | Change instrument preset (or plain F / X) |
| Left / Right | Previous/next string (or plain Z / C; on Cardputer Zero the arrows are Fn+Z / Fn+C, so the bare letters work without Fn) |
| - / = | Lower/raise A4 calibration by 0.1 Hz |
| Backspace | Reset A4 to 440.0 Hz |
| Tab | Cycle the tone octave x1/x2/x4 |
| Esc | Quit |

## Build and run the Linux simulator

Dependencies: C++17, CMake 3.25 or newer, SDL2 development files and a CMake build generator. The LVGL and miniaudio source commits are pinned by CMake. The first configure fetches them unless given their matching pre-fetched source trees. Running the app needs no downloads.

```sh
cmake -S . -B build/desktop -DCMAKE_BUILD_TYPE=Release
cmake --build build/desktop --parallel
ctest --test-dir build/desktop --output-on-failure
./build/desktop/tunerzero
```

If needed, set `-DSDL2_DIR=/path/to/SDL2/cmake`, `-DTZ_LVGL_SOURCE=/path/to/lvgl` and `-DTZ_MINIAUDIO_SOURCE=/path/to/miniaudio`. Use a Linux graphical session and a microphone (or an audio loopback) for the visible simulator; pick an input with `--audio-device <name|index>` and list candidates with `--list-audio`. For diagnostics, `tunerzero --tone <hz> <seconds>` plays one raw reference tone with the loudness compensation bypassed, then exits; [docs/DEVICE-TEST.md](docs/DEVICE-TEST.md) fits the speaker-response curve from it. CTest can run without a screen or a microphone: the simulator smoke test uses SDL's dummy video driver and an explicitly silent miniaudio test backend.

The SDL simulator uses the same LVGL UI at exactly 320 × 170, scaled up for review.

## Screenshots

These 320 × 170 captures are from the simulator and use test input.

| Chromatic meter | Drop D preset |
| --- | --- |
| ![Chromatic meter showing G sharp 4, cents and Hz](screenshots/chromatic.png) | ![Drop D preset with D2 target](screenshots/drop-d.png) |

## Cardputer Zero build

See [device validation and packaging](docs/DEVICE-TEST.md) for the ARM64 build, launcher package and hardware test checklist. Desktop pitch tests do not establish absolute microphone accuracy on the device.

Project source is MIT-licensed; preserve the notices when sharing or adapting it. See [LICENSE](LICENSE) and [third-party notices](THIRD-PARTY-NOTICES.md).
