# Each test target is labelled unit / realtime / benchmark so gates can run subsets:
#   ctest --test-dir build -L unit
function(xfade_add_test name label)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE xfade_core GTest::gtest_main)
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
  gtest_discover_tests(${name} PROPERTIES LABELS ${label})
endfunction()

xfade_add_test(test_scaffold unit unit/test_scaffold.cpp)
xfade_add_test(test_signal_stats unit unit/test_signal_stats.cpp)
xfade_add_test(test_true_peak_limiter unit unit/test_true_peak_limiter.cpp)
xfade_add_test(test_virtual_vca unit unit/test_virtual_vca.cpp)
xfade_add_test(test_fader_curves unit unit/test_fader_curves.cpp)
xfade_add_test(test_spsc_ring unit unit/test_spsc_ring.cpp)
xfade_add_test(test_callback_timer unit unit/test_callback_timer.cpp)
xfade_add_test(test_fader_gesture unit unit/test_fader_gesture.cpp)
xfade_add_test(test_mixer_core unit unit/test_mixer_core.cpp)
xfade_add_test(test_ingest unit unit/test_ingest.cpp)
xfade_add_test(test_features unit unit/test_features.cpp)
xfade_add_test(test_tempo_v2 unit unit/test_tempo_v2.cpp)
xfade_add_test(test_analysis unit unit/test_analysis.cpp)
xfade_add_test(test_spectral_processor unit unit/test_spectral_processor.cpp)
xfade_add_test(test_edge_tracker unit unit/test_edge_tracker.cpp)
xfade_add_test(test_bridge unit unit/test_bridge.cpp)
xfade_add_test(test_transition unit unit/test_transition.cpp)
xfade_add_test(test_pca unit unit/test_pca.cpp)
xfade_add_test(test_latent_controller unit unit/test_latent_controller.cpp)
xfade_add_test(test_dub unit unit/test_dub.cpp)
xfade_add_test(test_continuation unit unit/test_continuation.cpp)
xfade_add_test(test_symmetry unit unit/test_symmetry.cpp)
xfade_add_test(test_latent_visualiser unit unit/test_latent_visualiser.cpp)
xfade_add_test(test_device_host unit unit/test_device_host.cpp)
target_link_libraries(test_device_host PRIVATE xfade_host)
xfade_add_test(test_latent_view unit unit/test_latent_view.cpp)
target_link_libraries(test_latent_view PRIVATE xfade_host)

# The Live device is generated: building it checks the audio path and the latent panel wiring.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME m4l_device_wiring
           COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/m4l/build_devices.py ${PROJECT_BINARY_DIR}/max/devices-check)
  set_tests_properties(m4l_device_wiring PROPERTIES LABELS unit)
endif()

# Realtime tests link rt_guard.cpp, which replaces global operator new/delete to count allocations.
xfade_add_test(test_realtime realtime realtime/test_realtime.cpp realtime/rt_guard.cpp)
target_link_libraries(test_realtime PRIVATE xfade_host)
if(XFADE_BUILD_TOOLS)
  xfade_add_test(test_benchmark_spec unit unit/test_benchmark_spec.cpp)
  target_link_libraries(test_benchmark_spec PRIVATE xfade_tools_common)
  xfade_add_test(test_fader_script unit unit/test_fader_script.cpp)
  target_include_directories(test_fader_script PRIVATE ${PROJECT_SOURCE_DIR}/tools/xfade_live)
endif()

# Benchmark-label checks need the local Material/ audio and Vamp plugins. That audio never
# leaves this machine, so on cloud CI (no Material/) these tests are not registered at all.
if(EXISTS ${PROJECT_SOURCE_DIR}/Material)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME vamp_reference_csvs_valid
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/sonic-annotator/validate_csv.py
                     ${PROJECT_SOURCE_DIR}/benchmarks/reference)
    set_tests_properties(vamp_reference_csvs_valid PROPERTIES LABELS benchmark)
  endif()
  if(XFADE_BUILD_TOOLS)
    add_test(NAME baseline_renders_reproducible
             COMMAND ${PROJECT_SOURCE_DIR}/tools/benchmarks/render_baselines.sh ${PROJECT_BINARY_DIR})
    set_tests_properties(baseline_renders_reproducible PROPERTIES LABELS benchmark TIMEOUT 600)
  endif()
else()
  message(STATUS "Material/ not present: benchmark-label tests skipped (expected on cloud CI)")
endif()
