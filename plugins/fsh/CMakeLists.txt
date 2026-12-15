# The fsh plugin: the R&S FSH4, FSH8, FSH13 and FSH20 in spectrum mode over SCPI (doc/plugins/fsh.md). The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): the SCPI layer and the reply parsers, the schema, the read, the write, the acquire
# loops and frames, and the device and discovery seam.
project(fsh LANGUAGES CXX)

add_library(rfbench_fsh STATIC
  src/fsh_device.cpp
  src/scpi.cpp
  src/schema.cpp
  src/read.cpp
  src/write.cpp
  src/acquire.cpp
)
target_include_directories(
  rfbench_fsh
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_fsh PUBLIC rfbench_device rfbench_transport)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_fsh PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(fsh_reply LIBRARY rfbench_fsh)
  rfbench_add_fuzzer(fsh_state LIBRARY rfbench_fsh INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(fsh SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_fsh PRIVATE rfbench_fsh)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_fsh tests/ut_fsh.cpp)
  target_link_libraries(rfbench_ut_fsh PRIVATE rfbench_fsh GTest::gtest_main)
  target_compile_definitions(rfbench_ut_fsh PRIVATE
    RFBENCH_UT_FSH_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_FSH="$<TARGET_FILE:rfbench_plugin_fsh>")
  gtest_discover_tests(rfbench_ut_fsh)

  # the conformance suite (doc/plugin_guide.md#conformance-suite) on the replayed sessions, label conformance
  add_executable(rfbench_conformance_fsh tests/conformance.cpp)
  target_include_directories(rfbench_conformance_fsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(rfbench_conformance_fsh PRIVATE rfbench_fsh rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_fsh PRIVATE
    RFBENCH_UT_FSH_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_FSH="$<TARGET_FILE:rfbench_plugin_fsh>")
  add_dependencies(rfbench_conformance_fsh rfbench_plugin_fsh)
  gtest_discover_tests(rfbench_conformance_fsh PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_fsh tests/hw_fsh.cpp)
  target_link_libraries(rfbench_hw_fsh PRIVATE rfbench_fsh rfbench_test_support GTest::gtest_main)
  # hardware rules of doc/development/hardware_bench.md: the label, the time limit, and hw_long on the 60 s runner test;
  # the advanced tier (plan P5h2) carries hardware_rf and is registered separately below
  gtest_discover_tests(rfbench_hw_fsh
    TEST_FILTER "-FshHardware.AFshRunsInARunnerForSixtySeconds:FshHardware.AFshKeepsTheRbwAndAttenuationAcrossACloseAndOpen:FshHardware.AFshSweepsOnceSeesTheNoiseFloor:FshHardware.AFshMeasuresTheThruOfTheTrackingGenerator"
    PROPERTIES LABELS hardware TIMEOUT 120)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_fsh
    TEST_FILTER "FshHardware.AFshRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 120)
  # the P5y keep-settings test stays well inside a minute: two writes, a close and an open, no sweep
  gtest_discover_tests(rfbench_hw_fsh
    TEST_FILTER "FshHardware.AFshKeepsTheRbwAndAttenuationAcrossACloseAndOpen"
    PROPERTIES LABELS hardware TIMEOUT 60)
  # the advanced tier (plan P5h2, P7b): the noise floor and the tracking generator's thru need the setup fsh_input_10db and skip without it
  gtest_discover_tests(rfbench_hw_fsh
    TEST_FILTER "FshHardware.AFshSweepsOnceSeesTheNoiseFloor:FshHardware.AFshMeasuresTheThruOfTheTrackingGenerator"
    PROPERTIES LABELS hardware_rf TIMEOUT 120)
endif ()