project(siglent LANGUAGES CXX)

add_library(
  rfbench_siglent STATIC
  src/acquire.cpp
  src/exchange.cpp
  src/schema.cpp
  src/settings.cpp
  src/siglent_device.cpp
  src/state.cpp
  src/write.cpp
)
target_include_directories(
  rfbench_siglent PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_siglent PUBLIC rfbench_device rfbench_transport)
set_target_properties(rfbench_siglent PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(siglent_reply LIBRARY rfbench_siglent INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")
  rfbench_add_fuzzer(siglent_state LIBRARY rfbench_siglent INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

rfbench_add_plugin(siglent SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_siglent PRIVATE rfbench_siglent)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_siglent tests/ut_siglent.cpp tests/ut_siglent_failures.cpp)
  target_link_libraries(rfbench_ut_siglent PRIVATE rfbench_siglent rfbench_test_support GTest::gtest_main)
  target_include_directories(rfbench_ut_siglent PRIVATE src/include_private)
  gtest_discover_tests(rfbench_ut_siglent)

  add_executable(rfbench_conformance_siglent tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_siglent PRIVATE rfbench_siglent rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_siglent PRIVATE RFBENCH_UT_MODULE_SIGLENT="$<TARGET_FILE:rfbench_plugin_siglent>")
  add_dependencies(rfbench_conformance_siglent rfbench_plugin_siglent)
  gtest_discover_tests(rfbench_conformance_siglent PROPERTIES LABELS conformance)
endif ()
