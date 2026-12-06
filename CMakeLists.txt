cmake_minimum_required(VERSION 3.24)
project(xfade VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

option(XFADE_BUILD_TESTS "Build unit and realtime tests" ON)
option(XFADE_BUILD_TOOLS "Build xfade_render and xfade_live" ON)
option(XFADE_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer (CI tier T2)" OFF)

if(XFADE_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# Core library: no host dependencies (Accelerate is a system framework).
add_library(xfade_core STATIC
  src/core_version.cpp
  src/dsp/true_peak.cpp
  src/dsp/true_peak_limiter.cpp
  src/mixer/mixer_core.cpp
  src/features/fft.cpp
  src/features/feature_extractor.cpp
  src/features/tempo_tracker.cpp
  src/features/tempo_tracker_v2.cpp
  src/analysis/analyzer.cpp
  src/analysis/latent_monitor.cpp
  src/fx/spectral_processor.cpp
  src/bridge/groove_timbre.cpp
  src/bridge/slice_resequencer.cpp
  src/bridge/dub_bridge.cpp
  src/bridge/tape_dub_bridge.cpp
  src/fx/tape_echo.cpp
  src/fx/controlled_space.cpp
  src/generate/echo_state.cpp
  src/generate/transition_mlp.cpp
  src/generate/continuation_model.cpp
  src/generate/continuation.cpp
  src/transition/transition_controller.cpp
  src/engine/xfade_engine.cpp
  src/latent/pca_model.cpp
  src/latent/latent_controller.cpp
  src/latent/trajectory.cpp
  src/latent/view_map.cpp
  src/latent/sensitivity_io.cpp
  src/rhythm/euclid.cpp
  src/rhythm/relationship.cpp)
target_include_directories(xfade_core PUBLIC include PRIVATE src)
target_link_libraries(xfade_core PUBLIC "-framework Accelerate")

# Effects vendored unchanged from Genesis-Evo (third_party/genesis_evo/PROVENANCE.md). Header-only.
add_library(genesis_evo INTERFACE)
target_include_directories(genesis_evo INTERFACE third_party/genesis_evo/src)
target_link_libraries(xfade_core PUBLIC genesis_evo)

if(XFADE_BUILD_TOOLS)
  find_package(SndFile CONFIG REQUIRED)

  # Shared by the offline tools: benchmark spec parsing and audio file I/O.
  add_library(xfade_tools_common STATIC
    tools/common/benchmark_spec.cpp
    tools/common/audio_file.cpp)
  target_include_directories(xfade_tools_common PUBLIC tools/common)
  target_link_libraries(xfade_tools_common PUBLIC SndFile::sndfile)

  add_executable(xfade_render
    tools/xfade_render/main.cpp
    tools/xfade_render/renders.cpp
    tools/xfade_render/continuation_render.cpp
    tools/xfade_render/render_report.cpp
    tools/xfade_render/bridge_metrics.cpp
    tools/xfade_render/latent_metrics.cpp)
  target_link_libraries(xfade_render PRIVATE xfade_core xfade_tools_common)

  # Standalone real-time host for gate G2 (PortAudio on CoreAudio).
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(PORTAUDIO REQUIRED IMPORTED_TARGET portaudio-2.0)
  add_executable(xfade_live
    tools/xfade_live/main.cpp
    tools/xfade_live/stress_session.cpp
    tools/xfade_live/overload_monitor.cpp)
  target_include_directories(xfade_live PRIVATE tools/xfade_live)
  target_compile_definitions(xfade_live PRIVATE XFADE_BUILD_TYPE="${CMAKE_BUILD_TYPE}")
  target_link_libraries(xfade_live PRIVATE xfade_core xfade_tools_common PkgConfig::PORTAUDIO "-framework CoreAudio")

  # Runs the real listener over a whole track; feeds feature validation and the offline PCA fit.
  add_executable(xfade_features tools/xfade_features/main.cpp)
  target_link_libraries(xfade_features PRIVATE xfade_core xfade_tools_common)

  # Fits the shared PCA latent space of a track pair from xfade_features output.
  add_executable(xfade_fit_pca tools/xfade_fit_pca/main.cpp)
  target_link_libraries(xfade_fit_pca PRIVATE xfade_core)

  # Set map (Sprint 7S): Live set reader, whole-set listener analysis, shared latent space and
  # playlist. Host-side only; zlib is the macOS system library.
  find_package(ZLIB REQUIRED)
  add_library(xfade_setmap_lib STATIC
    tools/setmap/xml_tree.cpp
    tools/setmap/als_reader.cpp
    tools/setmap/set_songs.cpp
    tools/setmap/track_analysis.cpp
    tools/setmap/set_map.cpp
    tools/setmap/set_map_io.cpp
    tools/setmap/lighting_score.cpp
    tools/setmap/cue_roles.cpp
    tools/setmap/cue_track.cpp)
  target_include_directories(xfade_setmap_lib PUBLIC tools/setmap)
  target_link_libraries(xfade_setmap_lib PUBLIC xfade_core xfade_tools_common ZLIB::ZLIB)
  add_executable(xfade_setmap tools/xfade_setmap/main.cpp)
  target_link_libraries(xfade_setmap PRIVATE xfade_setmap_lib)

  # Measures the sensitivity matrix J of a pair (latent calibration, offline).
  add_executable(xfade_calibrate tools/xfade_calibrate/main.cpp)
  target_link_libraries(xfade_calibrate PRIVATE xfade_core xfade_tools_common)

  # Offline DSP timing proxy for G2; synthetic audio only, so it can run on cloud CI.
  add_executable(xfade_bench tools/xfade_bench/main.cpp)
  target_include_directories(xfade_bench PRIVATE tools/xfade_live)
  target_link_libraries(xfade_bench PRIVATE xfade_core)
endif()

# Device host: the Max for Live device's logic (engine lifetime, controls, status), no Max dependency.
add_library(xfade_host STATIC integration/max/device_host.cpp integration/max/latent_view.cpp)
target_include_directories(xfade_host PUBLIC integration/max)
target_link_libraries(xfade_host PUBLIC xfade_core)

# xfade~ Max external. Needs the open-source max-sdk-base (MIT), fetched by tools/m4l/fetch_max_sdk.sh
# into the git-ignored external/ folder. Built for this Mac's architecture only.
set(XFADE_MAX_SDK_BASE "${PROJECT_SOURCE_DIR}/external/max-sdk-base" CACHE PATH "max-sdk-base checkout")
if(APPLE AND EXISTS "${XFADE_MAX_SDK_BASE}/c74support/max-includes/ext.h")
  set(C74 "${XFADE_MAX_SDK_BASE}/c74support")
  add_library(xfade_tilde MODULE integration/max/xfade_tilde.cpp)
  target_include_directories(xfade_tilde PRIVATE "${C74}" "${C74}/max-includes" "${C74}/msp-includes")
  target_link_libraries(xfade_tilde PRIVATE xfade_host "-F${C74}/msp-includes" "-framework MaxAudioAPI")
  # Max's own API symbols resolve at load time (the SDK's list of -U flags).
  file(STRINGS "${XFADE_MAX_SDK_BASE}/script/max-linker-flags.txt" XFADE_MAX_LINKER_FLAGS)
  separate_arguments(XFADE_MAX_LINKER_FLAGS UNIX_COMMAND "${XFADE_MAX_LINKER_FLAGS}")
  target_link_options(xfade_tilde PRIVATE ${XFADE_MAX_LINKER_FLAGS})
  set(PACKAGE_VERSION "0.5.0")
  set(AUTHOR_DOMAIN "org.xfade")
  set(BUNDLE_IDENTIFIER "xfade-tilde")
  set(COPYRIGHT_STRING "XFADE")
  set_target_properties(xfade_tilde PROPERTIES
    BUNDLE TRUE BUNDLE_EXTENSION mxo PREFIX "" OUTPUT_NAME "xfade~"
    MACOSX_BUNDLE_EXECUTABLE_NAME "xfade~"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.xfade.xfade-tilde"
    MACOSX_BUNDLE_INFO_PLIST "${XFADE_MAX_SDK_BASE}/script/Info.plist.in"
    CXX_VISIBILITY_PRESET hidden
    COMPILE_OPTIONS "-Wno-cast-function-type-mismatch"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/max/XFADE/externals")
  # Apple silicon refuses to load a bundle whose signature doesn't cover it as a whole (the linker's
  # ad-hoc signature covers only the binary, so Max showed xfade~ as "not found"). Sign the bundle.
  add_custom_command(TARGET xfade_tilde POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:xfade_tilde>"
    COMMENT "Ad-hoc signing xfade~.mxo")
  message(STATUS "XFADE: building xfade~ Max external")

  # xfade.latent: the latent visualiser (a UI object, no audio). Same SDK, same bundle signing.
  add_library(xfade_latent MODULE integration/max/xfade_latent.cpp)
  target_include_directories(xfade_latent PRIVATE "${C74}" "${C74}/max-includes")
  target_link_libraries(xfade_latent PRIVATE xfade_host)
  target_link_options(xfade_latent PRIVATE ${XFADE_MAX_LINKER_FLAGS})
  # Its own bundle identifier (CFBundle caches bundles by identifier): fill the SDK's @...@ fields now,
  # in a copy, so xfade~'s Info.plist keeps "xfade-tilde".
  set(BUNDLE_IDENTIFIER "xfade-latent")
  configure_file("${XFADE_MAX_SDK_BASE}/script/Info.plist.in" "${CMAKE_BINARY_DIR}/xfade_latent.Info.plist.in" @ONLY)
  set(BUNDLE_IDENTIFIER "xfade-tilde")
  set_target_properties(xfade_latent PROPERTIES
    BUNDLE TRUE BUNDLE_EXTENSION mxo PREFIX "" OUTPUT_NAME "xfade.latent"
    MACOSX_BUNDLE_EXECUTABLE_NAME "xfade.latent"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.xfade.xfade-latent"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_BINARY_DIR}/xfade_latent.Info.plist.in"
    CXX_VISIBILITY_PRESET hidden
    COMPILE_OPTIONS "-Wno-cast-function-type-mismatch"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/max/XFADE/externals")
  add_custom_command(TARGET xfade_latent POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:xfade_latent>"
    COMMENT "Ad-hoc signing xfade.latent.mxo")
  message(STATUS "XFADE: building xfade.latent Max external")
endif()

if(XFADE_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  include(GoogleTest)
  add_subdirectory(tests)

  # Genesis-Evo's own tests for the vendored modules, unchanged, with their own harness.
  add_executable(genesis_evo_tests
    third_party/genesis_evo/tests/main.cpp
    third_party/genesis_evo/tests/unit/test_fdn.cpp
    third_party/genesis_evo/tests/unit/test_space_field.cpp
    third_party/genesis_evo/tests/unit/test_filter_bank.cpp
    third_party/genesis_evo/tests/unit/test_return_eq.cpp)
  target_include_directories(genesis_evo_tests PRIVATE third_party/genesis_evo/tests)
  target_link_libraries(genesis_evo_tests PRIVATE genesis_evo)
  add_test(NAME genesis_evo_tests COMMAND genesis_evo_tests)
  set_tests_properties(genesis_evo_tests PROPERTIES LABELS "unit;genesis")
endif()
