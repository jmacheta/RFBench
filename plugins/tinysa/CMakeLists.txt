# The tinysa plugin: the tinySA Basic and Ultra behind their serial shell (doc/plugins/tinysa.md). The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): the shell protocol, the schema and value table, the read, the window, the
# write and action, the scan and acquire loop, and the device and discovery seam.
project(tinysa LANGUAGES CXX)

add_library(rfbench_tinysa STATIC
  src/tinysa_device.cpp
  src/schema.cpp
  src/shell.cpp
  src/read.cpp
  src/window.cpp
  src/write.cpp
  src/acquire.cpp
)
target_include_directories(
  rfbench_tinysa
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_tinysa PUBLIC rfbench_device rfbench_transport)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_tinysa PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(tinysa_reply LIBRARY rfbench_tinysa INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
  rfbench_add_fuzzer(tinysa_state LIBRARY rfbench_tinysa INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(tinysa SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_tinysa PRIVATE rfbench_tinysa)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_tinysa tests/ut_tinysa.cpp)
  target_link_libraries(rfbench_ut_tinysa PRIVATE rfbench_tinysa GTest::gtest_main)
  target_compile_definitions(rfbench_ut_tinysa PRIVATE
    RFBENCH_UT_TINYSA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_TINYSA="$<TARGET_FILE:rfbench_plugin_tinysa>")
  gtest_discover_tests(rfbench_ut_tinysa)

  # the conformance suite (doc/plugin_guide.md#conformance-suite) on the replayed sessions, label conformance
  add_executable(rfbench_conformance_tinysa tests/conformance.cpp)
  target_include_directories(rfbench_conformance_tinysa PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(rfbench_conformance_tinysa PRIVATE rfbench_tinysa rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_tinysa PRIVATE
    RFBENCH_UT_TINYSA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_TINYSA="$<TARGET_FILE:rfbench_plugin_tinysa>")
  add_dependencies(rfbench_conformance_tinysa rfbench_plugin_tinysa)
  gtest_discover_tests(rfbench_conformance_tinysa PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_tinysa tests/hw_tinysa.cpp)
  target_link_libraries(rfbench_hw_tinysa PRIVATE rfbench_tinysa rfbench_test_support GTest::gtest_main)
  # hardware rules of doc/development/hardware_bench.md: the label, the time limit, and hw_long on the 60 s runner test;
  # the advanced tier (plan P5h2) carries hardware_rf and is registered separately below
  # gtest splits the filter at the first '-': everything after it is the negative list, its patterns separated by ':'
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "-TinySaHardware.ATinySaRunsInARunnerForSixtySeconds:TinySaHardware.ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime:TinySaHardware.ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen:TinySaHardware.ATinySaSweepsTheFmBand:TinySaHardware.ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak:TinySaHardware.ATinySaZeroSpanVideoTriggerFiresBelowAStationLevel"
    PROPERTIES LABELS hardware TIMEOUT 120)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "TinySaHardware.ATinySaRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 120)
  # the P5x coupled read-back test stays well inside a minute: three writes and their read-backs, no scan
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "TinySaHardware.ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime"
    PROPERTIES LABELS hardware TIMEOUT 60)
  # the P5y keep-settings test stays well inside a minute: two writes, a close and an open, no scan
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "TinySaHardware.ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen"
    PROPERTIES LABELS hardware TIMEOUT 60)
  # the advanced tier (plan P5h2): the FM band measurements need the setup tinysa_antenna and skips without it
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "TinySaHardware.ATinySaSweepsTheFmBand:TinySaHardware.ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak:TinySaHardware.ATinySaZeroSpanVideoTriggerFiresBelowAStationLevel"
    PROPERTIES LABELS hardware_rf TIMEOUT 120)
endif ()