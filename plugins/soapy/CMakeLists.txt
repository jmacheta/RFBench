project(soapy LANGUAGES CXX)

add_library(
  rfbench_soapy STATIC
  src/acquire.cpp
  src/derive.cpp
  src/drivers.cpp
  src/fft.cpp
  src/generator.cpp
  src/iio_access.cpp
  src/points.cpp
  src/read_write.cpp
  src/receive_stream.cpp
  src/schema.cpp
  src/soapy_device.cpp
  src/soapy_sdr.cpp
  src/stream.cpp
  src/waveform.cpp
  src/write_receiver.cpp
  src/write_window.cpp
)
target_include_directories(
  rfbench_soapy PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_soapy PUBLIC rfbench_device rfbench_transport SoapySDR ${CMAKE_DL_LIBS})
set_target_properties(rfbench_soapy PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(soapy SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_soapy PRIVATE rfbench_soapy)

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_soapy
    tests/ut_points.cpp
    tests/ut_soapy.cpp
    tests/ut_soapy_generator.cpp
    tests/ut_soapy_mimo.cpp
    tests/ut_soapy_pluto.cpp
    tests/ut_soapy_settings.cpp
    tests/ut_soapy_stream.cpp
    tests/ut_soapy_sweep.cpp
    tests/ut_soapy_trace.cpp
    tests/ut_soapy_tracking.cpp
    tests/ut_waveform.cpp
  )
  target_include_directories(rfbench_ut_soapy PRIVATE src/include_private)
  target_link_libraries(rfbench_ut_soapy PRIVATE rfbench_soapy rfbench_test_support GTest::gtest_main)
  target_compile_definitions(rfbench_ut_soapy PRIVATE RFBENCH_UT_MODULE_SOAPY="$<TARGET_FILE:rfbench_plugin_soapy>")
  # The module-load test runs a real discovery, whose first plutosdr enumeration scans USB and the network (~1.6 s).
  gtest_discover_tests(rfbench_ut_soapy PROPERTIES TIMEOUT 60)

  if (UNIX)
    add_library(rfbench_fake_iio MODULE tests/fake_iio.cpp)
    target_compile_features(rfbench_fake_iio PRIVATE cxx_std_26)
    target_link_options(rfbench_fake_iio PRIVATE -Wl,-soname,libiio.so.0)
    add_executable(rfbench_ut_soapy_iio tests/ut_soapy_iio.cpp)
    target_include_directories(rfbench_ut_soapy_iio PRIVATE src/include_private)
    target_link_libraries(rfbench_ut_soapy_iio PRIVATE rfbench_soapy GTest::gtest_main)
    target_compile_definitions(rfbench_ut_soapy_iio PRIVATE RFBENCH_UT_FAKE_IIO="$<TARGET_FILE:rfbench_fake_iio>")
    add_dependencies(rfbench_ut_soapy_iio rfbench_fake_iio)
    gtest_discover_tests(rfbench_ut_soapy_iio)
  endif ()

  add_executable(rfbench_conformance_soapy tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_soapy PRIVATE rfbench_soapy rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_soapy PRIVATE RFBENCH_UT_MODULE_SOAPY="$<TARGET_FILE:rfbench_plugin_soapy>")
  add_dependencies(rfbench_conformance_soapy rfbench_plugin_soapy)
  gtest_discover_tests(rfbench_conformance_soapy PROPERTIES LABELS conformance TIMEOUT 60)

  # The filters are suite-scoped so that no test is registered twice; the plutosdr ladder runs CF32 and CS16, 10 s a step.
  add_executable(rfbench_hw_soapy tests/hw_soapy.cpp tests/hw_soapy_pluto.cpp tests/hw_soapy_transmit.cpp)
  target_link_libraries(rfbench_hw_soapy PRIVATE rfbench_soapy rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "SoapyHardware.*:-SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate" PROPERTIES LABELS hardware TIMEOUT 180
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(
    rfbench_hw_soapy TEST_FILTER "SoapyHardware.ALimeSdrFindsTheHighestSustainableSampleRate" PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 600
  )
  # nothing is cabled to the TX ports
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
  # needs the setup libresdr_loopback_<dB>db
  gtest_discover_tests(rfbench_hw_soapy TEST_FILTER "Pluto/PlutoTransmit.*" PROPERTIES LABELS hardware_rf TIMEOUT 180)
endif ()
