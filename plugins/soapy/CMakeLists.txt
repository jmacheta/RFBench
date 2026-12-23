# The soapy plugin: SDRs over SoapySDR, a receiver with a generator. Built only where find_package(SoapySDR) found it
# (plugins/CMakeLists.txt); CI has no SoapySDR and builds the rest without it. The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern: the
# device and discovery seam, the derivation, the schema and the values, the read and the write, the acquire loop and the
# frames, the FFT, the generator, and the SoapySDR seam.
project(soapy LANGUAGES CXX)

add_library(
  rfbench_soapy STATIC
  src/acquire.cpp
  src/derive.cpp
  src/fft.cpp
  src/generator.cpp
  src/iio_access.cpp
  src/read_write.cpp
  src/schema.cpp
  src/soapy_device.cpp
  src/soapy_sdr.cpp
  src/stream.cpp
  src/write_receiver.cpp
  src/write_window.cpp
)
target_include_directories(
  rfbench_soapy PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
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

  # The conformance suite on the offline fake, label conformance
  add_executable(rfbench_conformance_soapy tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_soapy PRIVATE rfbench_soapy rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_soapy PRIVATE RFBENCH_UT_MODULE_SOAPY="$<TARGET_FILE:rfbench_plugin_soapy>")
  add_dependencies(rfbench_conformance_soapy rfbench_plugin_soapy)
  gtest_discover_tests(rfbench_conformance_soapy PROPERTIES LABELS conformance TIMEOUT 60)

  # The hardware rules: the label, a time limit, and hw_long on the rate-stepping tests — the plutosdr ladder runs CF32 and CS16, 10 s a step; the
  # advanced tier carries hardware_rf and is registered separately below. The filters are suite-scoped (a "-" pattern is excluded, no positive pattern
  # means all) so no test is registered twice.
  add_executable(rfbench_hw_soapy tests/hw_soapy.cpp)
  target_link_libraries(rfbench_hw_soapy PRIVATE rfbench_soapy rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "SoapyHardware.*:-SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate" PROPERTIES LABELS hardware TIMEOUT 180
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate" PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 600
  )
  # The LimeSDR's generator: nothing is cabled to its TX ports
  gtest_discover_tests(rfbench_hw_soapy TEST_FILTER "LimeTransmit.*" PROPERTIES LABELS hardware TIMEOUT 180)
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "Pluto/PlutoHardware.*:-Pluto/PlutoHardware.APlutoSdrFindsTheHighestSustainableSampleRate*" PROPERTIES LABELS
                                                                                                                                        hardware
    TIMEOUT 180
  )
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "Pluto/PlutoHardware.APlutoSdrFindsTheHighestSustainableSampleRate*" PROPERTIES LABELS "hardware\;hw_long"
    TIMEOUT 900
  )
  # The advanced tier: the generator tests transmit over the setup libresdr_loopback_<dB>db
  gtest_discover_tests(rfbench_hw_soapy TEST_FILTER "Pluto/PlutoTransmit.*" PROPERTIES LABELS hardware_rf TIMEOUT 180)
endif ()
