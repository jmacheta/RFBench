# The sim plugin: simulated devices that stand in for hardware (doc/plugins/sim.md). The device is a static library so the
# module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): schema, read/write, acquire/frames, the device and driver seam, and the
# network analyzer with its device under test.
project(sim LANGUAGES CXX)

add_library(rfbench_sim STATIC
  src/sim_device.cpp
  src/schema.cpp
  src/values.cpp
  src/read_write.cpp
  src/acquire.cpp
  src/vna_device.cpp
  src/vna_model.cpp
)
target_include_directories(
  rfbench_sim
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_sim PUBLIC rfbench_device)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_sim PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(sim SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_sim PRIVATE rfbench_sim)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_sim tests/ut_sim.cpp)
  # The recorder builds entries with partial designated initializers; the missing fields are the intended defaults.
  target_compile_options(rfbench_ut_sim PRIVATE -Wno-missing-field-initializers)
  target_link_libraries(rfbench_ut_sim PRIVATE rfbench_sim GTest::gtest_main)
  target_compile_definitions(rfbench_ut_sim PRIVATE RFBENCH_UT_MODULE_SIM="$<TARGET_FILE:rfbench_plugin_sim>")
  gtest_discover_tests(rfbench_ut_sim)

  # the conformance suite (doc/plugin_guide.md#conformance-suite) on the offline devices, label conformance
  add_executable(rfbench_conformance_sim tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_sim PRIVATE rfbench_sim rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_sim PRIVATE RFBENCH_UT_MODULE_SIM="$<TARGET_FILE:rfbench_plugin_sim>")
  add_dependencies(rfbench_conformance_sim rfbench_plugin_sim)
  gtest_discover_tests(rfbench_conformance_sim PROPERTIES LABELS conformance)
endif ()
