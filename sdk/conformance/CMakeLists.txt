# The plugin conformance suite (doc/plugin_guide.md#conformance-suite): eight checks of the device model, run on the device a
# plugin opens offline. A static library; each plugin's tests/conformance.cpp expands the suite. The sources are split by
# concern (doc/architecture.md#project-layout): the run and the opt-outs, the session with the probe, the schema check, the
# call checks (open and close, read, write, errors) and the stream checks (acquire and stop).
project(rfbench_conformance LANGUAGES CXX)

add_library(rfbench_conformance STATIC
  src/run.cpp
  src/session.cpp
  src/schema_check.cpp
  src/call_checks.cpp
  src/stream_checks.cpp
)
target_include_directories(
  rfbench_conformance
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_sources(
  rfbench_conformance
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         src/include
         FILES
         src/include/rfbench/conformance/suite.hpp
)
target_compile_features(rfbench_conformance PUBLIC cxx_std_26)
target_link_libraries(rfbench_conformance PUBLIC rfbench_device GTest::gtest PRIVATE rfbench_test_support)
