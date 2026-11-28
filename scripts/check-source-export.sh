#!/usr/bin/env bash
set -euo pipefail
cd -- "$(git rev-parse --show-toplevel)"
expected="$(printf '%s\n' \
  .gitignore CMakeLists.txt LICENSE README.md THIRD-PARTY-NOTICES.md app-builder.json \
  cmake/cardputer-package.cmake cmake/cardputerzero-aarch64.cmake docs/DEVICE-TEST.md \
  licenses/CardputerZero-Template-MIT.txt licenses/LVGL-MIT.txt licenses/Montserrat-OFL.txt licenses/miniaudio-LICENSE.txt \
  packaging/tunerzero.desktop packaging/icon.svg packaging/icon.png scripts/check-source-export.sh \
  screenshots/chromatic.png screenshots/drop-d.png screenshots/irish-tenor-banjo.png screenshots/reference-tone.png \
  src/audio.cpp src/audio.hpp src/lv_conf.h src/main.cpp src/notes.cpp src/notes.hpp \
  src/pitch.cpp src/pitch.hpp src/presets.cpp src/presets.hpp src/test_signal.hpp \
  src/tones.cpp src/tones.hpp src/tuner.cpp src/tuner.hpp src/ui.cpp src/ui.hpp \
  tests/accuracy_main.cpp tests/test_audio.cpp tests/test_notes.cpp tests/test_pitch.cpp \
  tests/test_presets.cpp tests/test_tones.cpp tests/test_tuner.cpp \
  | LC_ALL=C sort)"
actual="$(git ls-files --cached | LC_ALL=C sort)"
diff -u <(printf '%s\n' "$expected") <(printf '%s\n' "$actual")
# Keep the upstream Montserrat notice byte-for-byte, including its trailing space.
git diff --cached --check -- . ':(exclude)licenses/Montserrat-OFL.txt'
printf '%s\n' 'Exact 45-path source allowlist verified. Review file content and intended public destinations before publishing.'
