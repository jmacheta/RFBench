# The plugin conformance suite: eight checks of the device model, run on the device a plugin opens offline. A static
# library; each plugin's tests/conformance.cpp expands the suite. The sources are split by concern: the run and the
# opt-outs, the session with the probe, the schema check, the call checks (open and close, read, write, errors) and the
# stream checks (acquire and stop).
project(rfbench_conformance LANGUAGES CXX)

add_library(rfbench_conformance STATIC src/call_checks.cpp src/golden.cpp src/run.cpp src/schema_check.cpp src/session.cpp src/stream_checks.cpp)
target_include_directories(
  rfbench_conformance PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_sources(
  rfbench_conformance
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         src/include
         FILES
         src/include/rfbench/conformance/golden.hpp
         src/include/rfbench/conformance/suite.hpp
)
target_compile_features(rfbench_conformance PUBLIC cxx_std_26)
# The golden schemas and protocol names that the web UI's coverage test reads.
target_compile_definitions(rfbench_conformance PRIVATE RFBENCH_GOLDEN_DIR="${PROJECT_SOURCE_DIR}/../../webui/src/lib/fixtures")
target_link_libraries(rfbench_conformance PUBLIC rfbench_device GTest::gtest nlohmann_json::nlohmann_json PRIVATE rfbench_test_support)
if (RFBENCH_TESTS)
  add_executable(rfbench_ut_conformance tests/ut_conformance.cpp)
  target_link_libraries(rfbench_ut_conformance PRIVATE rfbench_conformance GTest::gtest_main)
  # The two module_abi cases load the device tests' modules.
  target_compile_definitions(
    rfbench_ut_conformance PRIVATE RFBENCH_UT_MODULE_OK="$<TARGET_FILE:rfbench_plugin_abi_ok>"
                                   RFBENCH_UT_MODULE_WRONG="$<TARGET_FILE:rfbench_plugin_abi_wrong>"
  )
  add_dependencies(rfbench_ut_conformance rfbench_plugin_abi_ok rfbench_plugin_abi_wrong)
  gtest_discover_tests(rfbench_ut_conformance)
endif ()
