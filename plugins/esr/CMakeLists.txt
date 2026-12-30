project(esr LANGUAGES CXX)

add_library(
  rfbench_esr STATIC
  src/acquire.cpp
  src/esr_device.cpp
  src/exchange.cpp
  src/schema.cpp
  src/settings.cpp
  src/state.cpp
  src/write.cpp
)
target_include_directories(
  rfbench_esr PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_esr PUBLIC rfbench_device rfbench_transport)
set_target_properties(rfbench_esr PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(esr_reply LIBRARY rfbench_esr INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  rfbench_add_fuzzer(esr_state LIBRARY rfbench_esr INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(esr SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_esr PRIVATE rfbench_esr)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_esr tests/ut_esr.cpp)
  target_include_directories(rfbench_ut_esr PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_ut_esr PRIVATE rfbench_esr rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_esr)

  add_executable(rfbench_conformance_esr tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_esr PRIVATE rfbench_esr rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_esr PRIVATE RFBENCH_UT_MODULE_ESR="$<TARGET_FILE:rfbench_plugin_esr>")
  add_dependencies(rfbench_conformance_esr rfbench_plugin_esr)
  gtest_discover_tests(rfbench_conformance_esr PROPERTIES LABELS conformance)
endif ()
