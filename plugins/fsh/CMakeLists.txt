project(fsh LANGUAGES CXX)

add_library(
  rfbench_fsh STATIC
  src/acquire.cpp
  src/commands.cpp
  src/fsh_device.cpp
  src/markers.cpp
  src/nan_acquire.cpp
  src/read.cpp
  src/schema.cpp
  src/scpi.cpp
  src/trace_read.cpp
  src/values.cpp
  src/write.cpp
)
target_include_directories(
  rfbench_fsh PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_fsh PUBLIC rfbench_device rfbench_transport)
set_target_properties(rfbench_fsh PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(fsh_reply LIBRARY rfbench_fsh INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  rfbench_add_fuzzer(fsh_state LIBRARY rfbench_fsh INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(fsh SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_fsh PRIVATE rfbench_fsh)

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_fsh
    tests/ut_fsh.cpp
    tests/ut_fsh_markers.cpp
    tests/ut_fsh_network.cpp
    tests/ut_fsh_settings.cpp
    tests/ut_fsh_state.cpp
    tests/ut_fsh_status.cpp
    tests/ut_fsh_sweep.cpp
    tests/ut_fsh_transducers.cpp
  )
  target_include_directories(rfbench_ut_fsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_ut_fsh PRIVATE rfbench_fsh rfbench_test_support GTest::gtest_main)
  target_compile_definitions(
    rfbench_ut_fsh PRIVATE RFBENCH_UT_FSH_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data" RFBENCH_UT_MODULE_FSH="$<TARGET_FILE:rfbench_plugin_fsh>"
  )
  gtest_discover_tests(rfbench_ut_fsh)

  add_executable(rfbench_conformance_fsh tests/conformance.cpp)
  target_include_directories(rfbench_conformance_fsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(rfbench_conformance_fsh PRIVATE rfbench_fsh rfbench_conformance GTest::gtest_main)
  target_compile_definitions(
    rfbench_conformance_fsh PRIVATE RFBENCH_UT_FSH_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                    RFBENCH_UT_MODULE_FSH="$<TARGET_FILE:rfbench_plugin_fsh>"
  )
  add_dependencies(rfbench_conformance_fsh rfbench_plugin_fsh)
  gtest_discover_tests(rfbench_conformance_fsh PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_fsh tests/hw_fsh.cpp tests/hw_fsh_network.cpp tests/hw_fsh_settings.cpp)
  target_link_libraries(rfbench_hw_fsh PRIVATE rfbench_fsh rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(
    rfbench_hw_fsh TEST_FILTER
    "-FshHardware.AFshRunsInARunnerForSixtySeconds:FshHardware.AFshSweepsOnceSeesTheNoiseFloor:FshHardware.AFshMeasuresTheThruOfTheTrackingGenerator"
    PROPERTIES LABELS hardware TIMEOUT 120
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_fsh TEST_FILTER "FshHardware.AFshRunsInARunnerForSixtySeconds" PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 120)
  # needs the setup fsh_input_10db
  gtest_discover_tests(
    rfbench_hw_fsh TEST_FILTER "FshHardware.AFshSweepsOnceSeesTheNoiseFloor:FshHardware.AFshMeasuresTheThruOfTheTrackingGenerator"
    PROPERTIES LABELS hardware_rf TIMEOUT 120
  )
endif ()
