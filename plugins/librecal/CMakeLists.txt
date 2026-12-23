# The librecal plugin: the LibreCAL electronic calibration module behind its serial SCPI port. The device is a static
# library so the module and the tests share it.
project(librecal LANGUAGES CXX)

add_library(rfbench_librecal STATIC src/coefficients.cpp src/device.cpp src/driver.cpp src/schema.cpp)
target_include_directories(
  rfbench_librecal PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_librecal PUBLIC rfbench_device rfbench_transport)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_librecal PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(librecal_coefficients LIBRARY rfbench_librecal)
endif ()

rfbench_add_plugin(librecal SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_librecal PRIVATE rfbench_librecal)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_librecal tests/ut_librecal.cpp)
  target_link_libraries(rfbench_ut_librecal PRIVATE rfbench_librecal GTest::gtest_main)
  target_compile_definitions(
    rfbench_ut_librecal PRIVATE RFBENCH_UT_LIBRECAL_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                RFBENCH_UT_MODULE_LIBRECAL="$<TARGET_FILE:rfbench_plugin_librecal>"
  )
  add_dependencies(rfbench_ut_librecal rfbench_plugin_librecal)
  gtest_discover_tests(rfbench_ut_librecal)

  # The conformance suite on the replayed sessions, label conformance
  add_executable(rfbench_conformance_librecal tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_librecal PRIVATE rfbench_librecal rfbench_conformance GTest::gtest_main)
  target_compile_definitions(
    rfbench_conformance_librecal PRIVATE RFBENCH_UT_LIBRECAL_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                         RFBENCH_UT_MODULE_LIBRECAL="$<TARGET_FILE:rfbench_plugin_librecal>"
  )
  add_dependencies(rfbench_conformance_librecal rfbench_plugin_librecal)
  gtest_discover_tests(rfbench_conformance_librecal PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_librecal tests/hw_librecal.cpp)
  target_link_libraries(rfbench_hw_librecal PRIVATE rfbench_librecal rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(rfbench_hw_librecal PROPERTIES LABELS hardware TIMEOUT 60)
endif ()
