cmake_minimum_required(VERSION 3.25)
project(tunerzero VERSION 0.1.0 LANGUAGES C CXX)
include(CTest)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TZ_BUILD_UI "Build the audio/UI target pieces" ON)
option(TZ_CARDPUTER_ZERO "Build for Cardputer Zero Linux aarch64 (not the ESP32 Cardputer)" OFF)
set(TZ_MINIAUDIO_SOURCE "" CACHE PATH "Optional pre-fetched miniaudio 0.11.25")
set(TZ_LVGL_SOURCE "" CACHE PATH "Optional pre-fetched LVGL v9.5.0")

add_library(tuner-core STATIC src/notes.cpp src/presets.cpp src/tones.cpp src/pitch.cpp src/tuner.cpp)
target_include_directories(tuner-core PUBLIC src)
target_compile_options(tuner-core PRIVATE -Wall -Wextra -Wpedantic)

if(TZ_BUILD_UI)
  include(FetchContent)
  if(TZ_MINIAUDIO_SOURCE)
    set(FETCHCONTENT_SOURCE_DIR_MINIAUDIO "${TZ_MINIAUDIO_SOURCE}")
  endif()
  FetchContent_Declare(miniaudio GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 9634bedb5b5a2ca38c1ee7108a9358a4e233f14d SOURCE_SUBDIR cmake-not-needed)
  FetchContent_MakeAvailable(miniaudio)

  # LVGL, pinned to v9.5.0, configured by src/lv_conf.h exactly as the
  # Cardputer Zero app template does it.
  set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
  set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
  set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/lv_conf.h" CACHE FILEPATH "" FORCE)
  if(TZ_LVGL_SOURCE)
    set(FETCHCONTENT_SOURCE_DIR_LVGL "${TZ_LVGL_SOURCE}")
  endif()
  FetchContent_Declare(lvgl GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG 85aa60d18b3d5e5588d7b247abf90198f07c8a63)
  FetchContent_MakeAvailable(lvgl)
  target_compile_definitions(lvgl PUBLIC "TZ_CARDPUTER_ZERO=$<BOOL:${TZ_CARDPUTER_ZERO}>")

  find_package(Threads REQUIRED)
  # The audio layer lives outside tuner-core: only the UI target links it.
  add_library(tunerzero-audio STATIC src/audio.cpp)
  target_include_directories(tunerzero-audio PUBLIC src "${miniaudio_SOURCE_DIR}")
  target_compile_definitions(tunerzero-audio PUBLIC
    "TZ_CARDPUTER_ZERO=$<BOOL:${TZ_CARDPUTER_ZERO}>")
  target_compile_options(tunerzero-audio PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(tunerzero-audio PUBLIC tuner-core Threads::Threads ${CMAKE_DL_LIBS} m)

  # The `tunerzero` UI executable: LVGL screen, keyboard dispatch, the audio
  # tick loop and the smoke-test workflow.
  add_executable(tunerzero src/main.cpp src/ui.cpp)
  target_compile_options(tunerzero PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(tunerzero PRIVATE tunerzero-audio lvgl::lvgl Threads::Threads
    ${CMAKE_DL_LIBS} m)
  if(TZ_CARDPUTER_ZERO)
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
      message(FATAL_ERROR "TZ_CARDPUTER_ZERO requires an ARM64 Linux target or the official BSP cross-toolchain.")
    endif()
    include(cmake/cardputer-package.cmake)
    # Device build: LVGL renders to /dev/fb0, the Cardputer keyboard is read
    # through evdev; no SDL.
    target_compile_definitions(tunerzero PRIVATE TZ_DEVICE_BUILD=1)
  else()
    find_package(SDL2 CONFIG REQUIRED)
    target_link_libraries(tunerzero PRIVATE SDL2::SDL2)
    target_compile_definitions(tunerzero PRIVATE TZ_DEVICE_BUILD=0)
    if(BUILD_TESTING)
      # SDL's D-Bus startup internals leak by its own design and would trip
      # LeakSanitizer; scope the suppression to that third-party symbol so
      # the app's own allocations stay covered.
      file(WRITE "${CMAKE_BINARY_DIR}/lsan-sdl.supp" "leak:SDL_DBus_Init\n")
      add_test(NAME tunerzero-smoke COMMAND tunerzero --smoke-test "${CMAKE_BINARY_DIR}/smoke")
      set_tests_properties(tunerzero-smoke PROPERTIES ENVIRONMENT
        "SDL_VIDEODRIVER=dummy;LSAN_OPTIONS=suppressions=${CMAKE_BINARY_DIR}/lsan-sdl.supp"
        TIMEOUT 60)
      # The --tone CLI's malformed-argument shapes, pinned as exact exit 2.
      # Every case below exits before any audio or display work, so the test
      # runs headlessly; the accepted-value and duration paths need real
      # playback and stay manual (DEVICE-TEST.md's measurement section).
      add_test(NAME tuner-tone-cli COMMAND /bin/sh -c [[
        t="$1"
        expect2() {
          "$t" "$@" >/dev/null 2>&1
          if [ "$?" -ne 2 ]; then exit 1; fi
        }
        expect2 --tone 0 3
        expect2 --tone -5 3
        expect2 --tone abc 3
        expect2 --tone 20001 3
        expect2 --tone 440 10.5
        expect2 --tone
        expect2 --tone 440
        expect2 --tone 440 2 extra
        expect2 --tone 440 3 --list-audio
        expect2 --tone 440 3 --audio-device 0
      ]] _ "$<TARGET_FILE:tunerzero>")
    endif()
  endif()
endif()

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
  add_executable(tuner-tests tests/test_notes.cpp)
  target_link_libraries(tuner-tests PRIVATE tuner-core)
  target_compile_options(tuner-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-core COMMAND tuner-tests)

  add_executable(presets-tests tests/test_presets.cpp)
  target_link_libraries(presets-tests PRIVATE tuner-core)
  target_compile_options(presets-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-presets COMMAND presets-tests)

  add_executable(tones-tests tests/test_tones.cpp)
  target_link_libraries(tones-tests PRIVATE tuner-core)
  target_compile_options(tones-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-tones COMMAND tones-tests)

  add_executable(pitch-tests tests/test_pitch.cpp)
  target_link_libraries(pitch-tests PRIVATE tuner-core)
  target_compile_options(pitch-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-pitch COMMAND pitch-tests)

  add_executable(state-tests tests/test_tuner.cpp)
  target_link_libraries(state-tests PRIVATE tuner-core)
  target_compile_options(state-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-state COMMAND state-tests)

  add_executable(tuner-accuracy tests/accuracy_main.cpp)
  target_link_libraries(tuner-accuracy PRIVATE tuner-core)
  target_compile_options(tuner-accuracy PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-accuracy-gates COMMAND tuner-accuracy)
  set_tests_properties(tuner-accuracy-gates PROPERTIES TIMEOUT 600)

  add_executable(audio-tests tests/test_audio.cpp)
  target_link_libraries(audio-tests PRIVATE tunerzero-audio)
  target_compile_options(audio-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tuner-audio COMMAND audio-tests)
  set_tests_properties(tuner-audio PROPERTIES TIMEOUT 30)
endif()
