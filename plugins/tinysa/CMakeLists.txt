project(tinysa LANGUAGES CXX)

add_library(
  rfbench_tinysa STATIC
  src/acquire.cpp
  src/png.cpp
  src/read.cpp
  src/schema.cpp
  src/settings.cpp
  src/shell.cpp
  src/tinysa_device.cpp
  src/window.cpp
  src/write.cpp
)
target_include_directories(
  rfbench_tinysa PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_tinysa PUBLIC rfbench_device rfbench_transport)
set_target_properties(rfbench_tinysa PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(tinysa_reply LIBRARY rfbench_tinysa INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
  rfbench_add_fuzzer(tinysa_state LIBRARY rfbench_tinysa INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
endif ()

rfbench_add_plugin(tinysa SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_tinysa PRIVATE rfbench_tinysa)

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_tinysa tests/ut_tinysa.cpp tests/ut_tinysa_generator.cpp tests/ut_tinysa_modes.cpp tests/ut_tinysa_scan.cpp
                      tests/ut_tinysa_settings.cpp
  )
  target_link_libraries(rfbench_ut_tinysa PRIVATE rfbench_tinysa rfbench_test_support GTest::gtest_main)
  target_include_directories(rfbench_ut_tinysa PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_compile_definitions(
    rfbench_ut_tinysa PRIVATE RFBENCH_UT_TINYSA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                              RFBENCH_UT_MODULE_TINYSA="$<TARGET_FILE:rfbench_plugin_tinysa>"
  )
  gtest_discover_tests(rfbench_ut_tinysa)

  add_executable(rfbench_conformance_tinysa tests/conformance.cpp)
  target_include_directories(rfbench_conformance_tinysa PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(rfbench_conformance_tinysa PRIVATE rfbench_tinysa rfbench_conformance GTest::gtest_main)
  target_compile_definitions(
    rfbench_conformance_tinysa PRIVATE RFBENCH_UT_TINYSA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                       RFBENCH_UT_MODULE_TINYSA="$<TARGET_FILE:rfbench_plugin_tinysa>"
  )
  add_dependencies(rfbench_conformance_tinysa rfbench_plugin_tinysa)
  gtest_discover_tests(rfbench_conformance_tinysa PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_tinysa tests/hw_tinysa.cpp tests/hw_tinysa_scan.cpp)
  target_link_libraries(rfbench_hw_tinysa PRIVATE rfbench_tinysa rfbench_test_support GTest::gtest_main)
  # gtest splits a filter at the first "-": what follows is the negative list
  gtest_discover_tests(
    rfbench_hw_tinysa
    TEST_FILTER
    "-TinySaHardware.ATinySaRunsInARunnerForSixtySeconds:TinySaHardware.ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime:TinySaHardware.ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen:TinySaHardware.ATinySaSweepsTheFmBand:TinySaHardware.ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak"
    PROPERTIES LABELS hardware
    TIMEOUT 120
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(
    rfbench_hw_tinysa TEST_FILTER "TinySaHardware.ATinySaRunsInARunnerForSixtySeconds" PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 120
  )
  gtest_discover_tests(
    rfbench_hw_tinysa TEST_FILTER "TinySaHardware.ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime" PROPERTIES LABELS hardware TIMEOUT 60
  )
  gtest_discover_tests(
    rfbench_hw_tinysa TEST_FILTER "TinySaHardware.ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen" PROPERTIES LABELS hardware TIMEOUT 60
  )
  # needs the setup tinysa_antenna
  gtest_discover_tests(
    rfbench_hw_tinysa TEST_FILTER "TinySaHardware.ATinySaSweepsTheFmBand:TinySaHardware.ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak"
    PROPERTIES LABELS hardware_rf TIMEOUT 120
  )
endif ()
