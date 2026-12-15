# The rsa plugin: the Tektronix RSA507A behind its vendor library (doc/plugins/rsa.md). The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): the vendor library and its status codes, the schema and the values, the read, the
# write, the acquire loop and the frames, and the device and discovery seam.
project(rsa LANGUAGES CXX)

add_library(rfbench_rsa STATIC
  src/rsa_device.cpp
  src/library.cpp
  src/schema.cpp
  src/read.cpp
  src/write.cpp
  src/acquire.cpp
  src/nmea.cpp
)
target_include_directories(
  rfbench_rsa
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_rsa PUBLIC rfbench_device rfbench_transport ${CMAKE_DL_LIBS})
# the module links this library and still exports only its entry point
set_target_properties(rfbench_rsa PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(nmea LIBRARY rfbench_rsa INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
endif ()

rfbench_add_plugin(rsa SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_rsa PRIVATE rfbench_rsa)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_rsa tests/ut_rsa.cpp)
  target_link_libraries(rfbench_ut_rsa PRIVATE rfbench_rsa GTest::gtest_main)
  target_compile_definitions(rfbench_ut_rsa PRIVATE RFBENCH_UT_MODULE_RSA="$<TARGET_FILE:rfbench_plugin_rsa>"
                             RFBENCH_RSA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  gtest_discover_tests(rfbench_ut_rsa)

  # the conformance suite (doc/plugin_guide.md#conformance-suite) on the offline fake, label conformance
  add_executable(rfbench_conformance_rsa tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_rsa PRIVATE rfbench_rsa rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_rsa PRIVATE RFBENCH_UT_MODULE_RSA="$<TARGET_FILE:rfbench_plugin_rsa>")
  add_dependencies(rfbench_conformance_rsa rfbench_plugin_rsa)
  gtest_discover_tests(rfbench_conformance_rsa PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_rsa tests/hw_rsa.cpp)
  target_link_libraries(rfbench_hw_rsa PRIVATE rfbench_rsa rfbench_test_support GTest::gtest_main)
  # hardware rules of doc/development/hardware_bench.md: the label, the time limit, and hw_long on the 60 s runner test;
  # the advanced tier (plan P5h2) carries hardware_rf and is registered separately below
  gtest_discover_tests(rfbench_hw_rsa
    TEST_FILTER "-RsaHardware.ARsaRunsInARunnerForSixtySeconds:RsaHardware.ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor:RsaHardware.ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel:RsaHardware.ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack:RsaHardware.ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached:RsaHardware.ARsaUnitsTracesAndVbwMatchTheDevice:RsaHardware.ARsaMeasuresTheFrameRate:RsaHardware.ARsaOverrangeShowsInTheStatus:RsaHardware.ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent:RsaHardware.ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel:RsaHardware.ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc:RsaHardware.ARsaIqStreamSustainsEveryRateWithoutADroppedBlock"
    PROPERTIES LABELS hardware TIMEOUT 120)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_rsa
    TEST_FILTER "RsaHardware.ARsaRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS "hardware_rf\;hw_long" TIMEOUT 120)
  gtest_discover_tests(rfbench_hw_rsa
    TEST_FILTER "RsaHardware.ARsaMeasuresTheFrameRate:RsaHardware.ARsaIqStreamSustainsEveryRateWithoutADroppedBlock"
    PROPERTIES LABELS "hardware_rf\;hw_long" TIMEOUT 300)
  # the advanced tier (plan P5h2): the noise floor and tracking measurements and the generator-switching teardown test
  # need the setup rsa_loopback_<dB>db and skip without it
  gtest_discover_tests(rfbench_hw_rsa
    TEST_FILTER "RsaHardware.ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor:RsaHardware.ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel:RsaHardware.ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack:RsaHardware.ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached:RsaHardware.ARsaUnitsTracesAndVbwMatchTheDevice:RsaHardware.ARsaOverrangeShowsInTheStatus:RsaHardware.ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent:RsaHardware.ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel:RsaHardware.ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc"
    PROPERTIES LABELS hardware_rf TIMEOUT 120)
endif ()
