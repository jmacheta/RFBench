project(rsa LANGUAGES CXX)

add_library(
  rfbench_rsa STATIC
  src/acquire.cpp
  src/dpx.cpp
  src/engine.cpp
  src/library.cpp
  src/nmea.cpp
  src/read.cpp
  src/rsa_device.cpp
  src/schema.cpp
  src/values.cpp
  src/write.cpp
  src/write_entries.cpp
)
target_include_directories(
  rfbench_rsa PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_rsa PUBLIC rfbench_device rfbench_transport ${CMAKE_DL_LIBS})
set_target_properties(rfbench_rsa PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(nmea LIBRARY rfbench_rsa INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
endif ()

rfbench_add_plugin(rsa SOURCES src/plugin.cpp HOSTED)
target_link_libraries(rfbench_plugin_rsa PRIVATE rfbench_rsa)

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_rsa tests/ut_rsa.cpp tests/ut_rsa_write.cpp tests/ut_rsa_acquire.cpp tests/ut_rsa_reference.cpp tests/ut_rsa_iq.cpp
                   tests/ut_rsa_dpx.cpp
  )
  target_link_libraries(rfbench_ut_rsa PRIVATE rfbench_rsa rfbench_test_support GTest::gtest_main)
  target_compile_definitions(
    rfbench_ut_rsa PRIVATE RFBENCH_UT_MODULE_RSA="$<TARGET_FILE:rfbench_plugin_rsa>" RFBENCH_RSA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
  )
  gtest_discover_tests(rfbench_ut_rsa)

  add_executable(rfbench_conformance_rsa tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_rsa PRIVATE rfbench_rsa rfbench_conformance GTest::gtest_main)
  target_compile_definitions(
    rfbench_conformance_rsa PRIVATE RFBENCH_UT_MODULE_RSA="$<TARGET_FILE:rfbench_plugin_rsa>"
                                    RFBENCH_RSA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
  )
  add_dependencies(rfbench_conformance_rsa rfbench_plugin_rsa)
  gtest_discover_tests(rfbench_conformance_rsa PROPERTIES LABELS conformance)

  rfbench_add_plugin(rsafake SOURCES tests/fake_plugin.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>)
  target_link_libraries(rfbench_plugin_rsafake PRIVATE rfbench_rsa)
  target_compile_definitions(rfbench_plugin_rsafake PRIVATE RFBENCH_RSA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  add_executable(rfbench_ut_rsa_hosted tests/ut_hosted.cpp)
  target_link_libraries(rfbench_ut_rsa_hosted PRIVATE rfbench_host GTest::gtest_main)
  target_compile_definitions(
    rfbench_ut_rsa_hosted PRIVATE RFBENCH_UT_MODULE_RSAFAKE="$<TARGET_FILE:rfbench_plugin_rsafake>"
                                  RFBENCH_UT_HOST_PROGRAM="$<TARGET_FILE:rfb-plugin-host>"
  )
  add_dependencies(rfbench_ut_rsa_hosted rfbench_plugin_rsafake rfb-plugin-host)
  gtest_discover_tests(rfbench_ut_rsa_hosted)

  add_executable(rfbench_hw_rsa tests/hw_rsa.cpp)
  target_link_libraries(rfbench_hw_rsa PRIVATE rfbench_rsa rfbench_test_support GTest::gtest_main)
  # gtest splits a filter at the first "-": what follows is the negative list
  gtest_discover_tests(
    rfbench_hw_rsa
    TEST_FILTER
    "-RsaHardware.ARsaRunsInARunnerForSixtySeconds:RsaHardware.ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor:RsaHardware.ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel:RsaHardware.ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack:RsaHardware.ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached:RsaHardware.ARsaUnitsTracesAndVbwMatchTheDevice:RsaHardware.ARsaMeasuresTheFrameRate:RsaHardware.ARsaOverrangeShowsInTheStatus:RsaHardware.ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent:RsaHardware.ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel:RsaHardware.ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc:RsaHardware.ARsaIqStreamSustainsEveryRateWithoutADroppedBlock:RsaHardware.ARsaDpxOfTheTrackingToneIsAtItsLevelAtTheCenter"
    PROPERTIES LABELS hardware
    TIMEOUT 120
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_rsa TEST_FILTER "RsaHardware.ARsaRunsInARunnerForSixtySeconds" PROPERTIES LABELS "hardware_rf\;hw_long" TIMEOUT 120)
  gtest_discover_tests(
    rfbench_hw_rsa TEST_FILTER "RsaHardware.ARsaMeasuresTheFrameRate:RsaHardware.ARsaIqStreamSustainsEveryRateWithoutADroppedBlock"
    PROPERTIES LABELS "hardware_rf\;hw_long" TIMEOUT 300
  )
  # needs the setup rsa_loopback_<dB>db
  gtest_discover_tests(
    rfbench_hw_rsa
    TEST_FILTER
    "RsaHardware.ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor:RsaHardware.ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel:RsaHardware.ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack:RsaHardware.ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached:RsaHardware.ARsaUnitsTracesAndVbwMatchTheDevice:RsaHardware.ARsaOverrangeShowsInTheStatus:RsaHardware.ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent:RsaHardware.ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel:RsaHardware.ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc:RsaHardware.ARsaDpxOfTheTrackingToneIsAtItsLevelAtTheCenter"
    PROPERTIES LABELS hardware_rf
    TIMEOUT 120
  )
endif ()
