# The tinysa plugin: the tinySA Basic and Ultra behind their serial shell (doc/plugins/tinysa.md). The device is a static
# library so the module and the tests share it; no source file is compiled into two targets.
add_library(rfbench_tinysa STATIC tinysa_device.cpp)
target_include_directories(rfbench_tinysa PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rfbench_tinysa PUBLIC rfbench_device rfbench_transport)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_tinysa PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(tinysa SOURCES plugin.cpp)
target_link_libraries(rfbench_plugin_tinysa PRIVATE rfbench_tinysa)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_tinysa tests/ut_tinysa.cpp)
  target_link_libraries(rfbench_ut_tinysa PRIVATE rfbench_tinysa GTest::gtest_main)
  target_compile_definitions(rfbench_ut_tinysa PRIVATE
    RFBENCH_UT_TINYSA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_TINYSA="$<TARGET_FILE:rfbench_plugin_tinysa>")
  gtest_discover_tests(rfbench_ut_tinysa)

  add_executable(rfbench_hw_tinysa tests/hw_tinysa.cpp)
  target_link_libraries(rfbench_hw_tinysa PRIVATE rfbench_tinysa GTest::gtest_main)
  # hardware rules of doc/development/hardware_bench.md: the label, the time limit, and hw_long on the 60 s runner test
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "-TinySaHardware.ATinySaRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS hardware TIMEOUT 120)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_tinysa
    TEST_FILTER "TinySaHardware.ATinySaRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 120)
endif ()
