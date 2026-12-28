project(nanovna LANGUAGES CXX)

add_library(rfbench_nanovna STATIC src/device.cpp src/driver.cpp src/registers.cpp src/shell.cpp)
target_include_directories(
  rfbench_nanovna PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_nanovna PUBLIC rfbench_device rfbench_transport)
set_target_properties(rfbench_nanovna PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(nanovna_state LIBRARY rfbench_nanovna INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(nanovna SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_nanovna PRIVATE rfbench_nanovna)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_nanovna tests/ut_nanovna.cpp)
  target_link_libraries(rfbench_ut_nanovna PRIVATE rfbench_nanovna rfbench_test_support GTest::gtest_main)
  target_compile_definitions(rfbench_ut_nanovna PRIVATE RFBENCH_UT_MODULE_NANOVNA="$<TARGET_FILE:rfbench_plugin_nanovna>")
  add_dependencies(rfbench_ut_nanovna rfbench_plugin_nanovna)
  gtest_discover_tests(rfbench_ut_nanovna)

  add_executable(rfbench_conformance_nanovna tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_nanovna PRIVATE rfbench_nanovna rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_nanovna PRIVATE RFBENCH_UT_MODULE_NANOVNA="$<TARGET_FILE:rfbench_plugin_nanovna>")
  add_dependencies(rfbench_conformance_nanovna rfbench_plugin_nanovna)
  gtest_discover_tests(rfbench_conformance_nanovna PROPERTIES LABELS conformance)
endif ()
