# The soapy plugin: SDRs over SoapySDR, receive only (doc/plugins/soapy.md). Built only where find_package(SoapySDR) found it
# (plugins/CMakeLists.txt); CI has no SoapySDR and builds the rest without it. The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): the device and discovery seam, the §3b derivation, the schema and the values, the
# read and the write, the acquire loop and the frames, the FFT, and the SoapySDR seam.
project(soapy LANGUAGES CXX)

add_library(rfbench_soapy STATIC
  src/soapy_device.cpp
  src/derive.cpp
  src/schema.cpp
  src/read_write.cpp
  src/acquire.cpp
  src/fft.cpp
  src/soapy_sdr.cpp
  src/iio_access.cpp
)
target_include_directories(
  rfbench_soapy
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_soapy PUBLIC rfbench_device rfbench_transport SoapySDR ${CMAKE_DL_LIBS})
# the module links this library and still exports only its entry point
set_target_properties(rfbench_soapy PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(soapy SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_soapy PRIVATE rfbench_soapy)

if (UNIX)
  rfbench_add_fuzzer(soapy_strings LIBRARY rfbench_soapy INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
endif ()

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_soapy tests/ut_soapy.cpp)
  target_link_libraries(rfbench_ut_soapy PRIVATE rfbench_soapy GTest::gtest_main)
  target_compile_definitions(rfbench_ut_soapy PRIVATE RFBENCH_UT_MODULE_SOAPY="$<TARGET_FILE:rfbench_plugin_soapy>")
  # The module-load test runs a real discovery, whose first plutosdr enumeration scans USB and the network (~1.6 s).
  gtest_discover_tests(rfbench_ut_soapy PROPERTIES TIMEOUT 60)

  # the conformance suite (doc/plugin_guide.md#conformance-suite) on the offline fake, label conformance
  add_executable(rfbench_conformance_soapy tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_soapy PRIVATE rfbench_soapy rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_soapy PRIVATE RFBENCH_UT_MODULE_SOAPY="$<TARGET_FILE:rfbench_plugin_soapy>")
  add_dependencies(rfbench_conformance_soapy rfbench_plugin_soapy)
  gtest_discover_tests(rfbench_conformance_soapy PROPERTIES LABELS conformance TIMEOUT 60)

  # hardware rules of doc/development/hardware_bench.md: the label, a time limit, and hw_long on the rate-stepping
  # tests — the plutosdr ladder runs CF32 and CS16, 10 s a step (doc/plugins/soapy.md §6e); the advanced tier (plan
  # P5h2) carries hardware_rf and is registered separately below. The filters are suite-scoped (a "-" pattern is
  # excluded, no positive pattern means all) so no test is registered twice.
  add_executable(rfbench_hw_soapy tests/hw_soapy.cpp)
  target_link_libraries(rfbench_hw_soapy PRIVATE rfbench_soapy rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "SoapyHardware.*:-SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate:SoapyHardware.ALimeSdrTraceFrameAcrossTheFmBand:SoapyHardware.ALimeSdrTracesAWindowWiderThanOneCapture:SoapyHardware.ALimeSdrZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak:SoapyHardware.ALimeSdrDcOffsetModeChangesTheCentreBin"
    PROPERTIES LABELS hardware TIMEOUT 180)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 600)
  # the advanced tier (plan P5h2): the FM band measurements need the setup lime_fm_antenna and skip without it
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "SoapyHardware.ALimeSdrTraceFrameAcrossTheFmBand:SoapyHardware.ALimeSdrTracesAWindowWiderThanOneCapture:SoapyHardware.ALimeSdrZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak:SoapyHardware.ALimeSdrDcOffsetModeChangesTheCentreBin"
    PROPERTIES LABELS hardware_rf TIMEOUT 180)
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "Pluto/PlutoHardware.*:-Pluto/PlutoHardware.APlutoSdrFindsTheHighestSustainableSampleRate*:Pluto/PlutoHardware.APlutoSdrTracesAWindowWiderThanOneCapture*:Pluto/PlutoHardware.APlutoSdrZeroSpanAtAnFmStationCarriesATimeAxis*:Pluto/PlutoHardware.APlutoSdrRssiAgainstTheFftLevel*"
    PROPERTIES LABELS hardware TIMEOUT 180)
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "Pluto/PlutoHardware.APlutoSdrFindsTheHighestSustainableSampleRate*"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 900)
  # the advanced tier (plan P5h2): the seam and zero-span checks need the setup libresdr_antenna
  gtest_discover_tests(rfbench_hw_soapy
    TEST_FILTER "Pluto/PlutoHardware.APlutoSdrTracesAWindowWiderThanOneCapture*:Pluto/PlutoHardware.APlutoSdrZeroSpanAtAnFmStationCarriesATimeAxis*:Pluto/PlutoHardware.APlutoSdrRssiAgainstTheFftLevel*"
    PROPERTIES LABELS hardware_rf TIMEOUT 180)
endif ()