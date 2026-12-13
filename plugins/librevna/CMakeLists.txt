# The librevna plugin: the LibreVNA behind the SCPI server of LibreVNA-GUI (doc/plugins/librevna.md). The device is a static library so
# the module and the tests share it; no source file is compiled into two targets. The sources are split by concern
# (doc/architecture.md#project-layout): the address and the never-send list, the GUI process, the schema and value table, the GUI's settings, the
# read and write, the window rule, the acquire loop, and the device and driver seam.
project(librevna LANGUAGES CXX)

add_library(rfbench_librevna STATIC
  src/librevna_device.cpp
  src/driver.cpp
  src/address.cpp
  src/parse.cpp
  src/gui_process.cpp
  src/schema.cpp
  src/settings.cpp
  src/window.cpp
  src/read_write.cpp
  src/acquire.cpp
)
target_include_directories(
  rfbench_librevna
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_librevna PUBLIC rfbench_device rfbench_transport)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_librevna PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(librevna SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_librevna PRIVATE rfbench_librevna)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_librevna tests/ut_pure.cpp tests/ut_open.cpp tests/ut_write.cpp tests/ut_acquire.cpp tests/ut_replay.cpp)
  target_link_libraries(rfbench_ut_librevna PRIVATE rfbench_librevna GTest::gtest_main)
  target_compile_definitions(rfbench_ut_librevna PRIVATE
    RFBENCH_UT_LIBREVNA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    RFBENCH_UT_MODULE_LIBREVNA="$<TARGET_FILE:rfbench_plugin_librevna>")
  gtest_discover_tests(rfbench_ut_librevna)

  add_executable(rfbench_hw_librevna tests/hw_librevna.cpp)
  target_include_directories(rfbench_hw_librevna PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_hw_librevna PRIVATE rfbench_librevna rfbench_test_support GTest::gtest_main)
  # hardware rules of doc/development/hardware_bench.md: the label, the time limit, hw_long on the 60 s runner test and
  # hardware_rf on the advanced tier (plan P5h2), the tests that need cabling; gtest splits the filter at the first '-':
  # everything after it is the negative list, its patterns separated by ':'
  gtest_discover_tests(rfbench_hw_librevna
    TEST_FILTER "-LibreVnaHardware.ALibreVnaRunsInARunnerForSixtySeconds:LibreVnaHardware.ALibreVnaMeasuresTheThruOfPortOneToPortTwo:LibreVnaHardware.ALibreVnaDrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose"
    PROPERTIES LABELS hardware TIMEOUT 180)
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(rfbench_hw_librevna
    TEST_FILTER "LibreVnaHardware.ALibreVnaRunsInARunnerForSixtySeconds"
    PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 180)
  gtest_discover_tests(rfbench_hw_librevna
    TEST_FILTER "LibreVnaHardware.ALibreVnaMeasuresTheThruOfPortOneToPortTwo:LibreVnaHardware.ALibreVnaDrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose"
    PROPERTIES LABELS "hardware_rf" TIMEOUT 180)
endif ()
