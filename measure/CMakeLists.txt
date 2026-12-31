project(measure LANGUAGES CXX)

add_library(
  rfbench_measure STATIC
  src/cable_loss.cpp
  src/calibration.cpp
  src/compression.cpp
  src/deembed.cpp
  src/filter.cpp
  src/formats.cpp
  src/input_warning.cpp
  src/iq_demod.cpp
  src/iq_view.cpp
  src/kit.cpp
  src/level.cpp
  src/levels.cpp
  src/limits.cpp
  src/markers.cpp
  src/measurements.cpp
  src/measurements_burst.cpp
  src/measurements_rf.cpp
  src/methods.cpp
  src/monitor.cpp
  src/processor.cpp
  src/ripple.cpp
  src/run_judge.cpp
  src/run_plan.cpp
  src/run_profile.cpp
  src/run_result.cpp
  src/run_times.cpp
  src/run_trace.cpp
  src/settings_check.cpp
  src/spectrum.cpp
  src/time_domain.cpp
  src/touchstone.cpp
  src/transducers.cpp
  src/trl.cpp
)
target_include_directories(
  rfbench_measure PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_compile_features(rfbench_measure PUBLIC cxx_std_26)
target_link_libraries(rfbench_measure PUBLIC rfbench_device PRIVATE pocketfft)
# The loops over every IQ sample vectorize only when the compiler may skip errno, traps, signed zeros and non-finite values.
set_source_files_properties(
  src/iq_view.cpp PROPERTIES COMPILE_OPTIONS
                             "$<$<CXX_COMPILER_ID:GNU,Clang>:-fno-math-errno;-fno-trapping-math;-fno-signed-zeros;-ffinite-math-only>"
)
# pocketfft's header trips GCC's -Wnull-dereference in its blue transform, a false positive
if (NOT MSVC)
  set_source_files_properties(src/time_domain.cpp src/spectrum.cpp src/iq_demod.cpp PROPERTIES COMPILE_OPTIONS "-Wno-null-dereference")
endif ()

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_measure
    tests/ut_burst.cpp
    tests/ut_calibration.cpp
    tests/ut_deembed.cpp
    tests/ut_iq_demod.cpp
    tests/ut_iq_view.cpp
    tests/ut_level.cpp
    tests/ut_levels.cpp
    tests/ut_limits.cpp
    tests/ut_markers.cpp
    tests/ut_measurements.cpp
    tests/ut_monitor.cpp
    tests/ut_phase_noise.cpp
    tests/ut_run.cpp
    tests/ut_spectrum.cpp
    tests/ut_spectrum_measurements.cpp
    tests/ut_spectrum_tones.cpp
    tests/ut_time_domain.cpp
    tests/ut_traces.cpp
    tests/ut_transducers.cpp
    tests/ut_verdicts.cpp
    tests/ut_vna.cpp
  )
  target_link_libraries(rfbench_ut_measure PRIVATE rfbench_measure rfbench_test_support GTest::gtest_main)
  target_include_directories(rfbench_ut_measure PRIVATE src/include_private) # level_k
  gtest_discover_tests(rfbench_ut_measure)
endif ()

rfbench_add_fuzzer(touchstone LIBRARY rfbench_measure)
