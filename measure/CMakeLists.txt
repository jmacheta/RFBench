# Layer 2: trace processing and markers on the frames of a trace stream, linked into the server. The sources are split
# by concern: the processing, its settings check, the markers, the measurements (power family, zero span, cable loss), the limit lines, the ripple tables,
# the VNA formats, the time domain, the input warning, the VNA calibration, the transducer chain, the port extension and fixtures with their Touchstone parser,
# and the spectrum and time views of IQ.
project(measure LANGUAGES CXX)

add_library(
  rfbench_measure STATIC
  src/cable_loss.cpp
  src/calibration.cpp
  src/deembed.cpp
  src/formats.cpp
  src/input_warning.cpp
  src/iq_demod.cpp
  src/iq_view.cpp
  src/kit.cpp
  src/level.cpp
  src/limits.cpp
  src/markers.cpp
  src/measurements.cpp
  src/measurements_burst.cpp
  src/measurements_rf.cpp
  src/processor.cpp
  src/ripple.cpp
  src/settings_check.cpp
  src/spectrum.cpp
  src/time_domain.cpp
  src/touchstone.cpp
  src/transducers.cpp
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
# pocketfft's header-only implementation trips GCC's -Wnull-dereference in its blue transform; the warning is a false positive in a header we do not
# control, so only this source file relaxes it.
if (NOT MSVC)
  set_source_files_properties(src/time_domain.cpp src/spectrum.cpp src/iq_demod.cpp PROPERTIES COMPILE_OPTIONS "-Wno-null-dereference")
endif ()

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_measure
    tests/ut_calibration.cpp
    tests/ut_deembed.cpp
    tests/ut_iq_demod.cpp
    tests/ut_iq_view.cpp
    tests/ut_level.cpp
    tests/ut_measure.cpp
    tests/ut_spectrum.cpp
  )
  target_link_libraries(rfbench_ut_measure PRIVATE rfbench_measure GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_measure)
endif ()

rfbench_add_fuzzer(touchstone LIBRARY rfbench_measure)
