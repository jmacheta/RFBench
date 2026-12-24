# The file plugin: every IQ recording of the data directory is a device that plays it back. The device is a static library
# so the module and the tests share it.
project(file_plugin LANGUAGES CXX)

add_library(rfbench_file STATIC src/device.cpp src/driver.cpp)
target_include_directories(
  rfbench_file PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_file PUBLIC rfbench_device)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_file PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(file SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_file PRIVATE rfbench_file)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_file tests/ut_file.cpp)
  target_link_libraries(rfbench_ut_file PRIVATE rfbench_file GTest::gtest_main)
  target_compile_definitions(rfbench_ut_file PRIVATE RFBENCH_UT_MODULE_FILE="$<TARGET_FILE:rfbench_plugin_file>")
  add_dependencies(rfbench_ut_file rfbench_plugin_file)
  gtest_discover_tests(rfbench_ut_file)

  # The conformance suite on a small recording the fixture writes, label conformance
  add_executable(rfbench_conformance_file tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_file PRIVATE rfbench_file rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_file PRIVATE RFBENCH_UT_MODULE_FILE="$<TARGET_FILE:rfbench_plugin_file>")
  add_dependencies(rfbench_conformance_file rfbench_plugin_file)
  gtest_discover_tests(rfbench_conformance_file PROPERTIES LABELS conformance)
endif ()
