# the two test modules stay in this directory so that rfb never loads them
rfbench_add_plugin(abi_ok SOURCES module_abi_ok.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
rfbench_add_plugin(abi_wrong SOURCES module_abi_wrong.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

add_executable(rfbench_ut_device ut_device.cpp)
target_link_libraries(rfbench_ut_device PRIVATE rfbench_device GTest::gtest_main)
target_compile_definitions(
  rfbench_ut_device PRIVATE RFBENCH_UT_MODULE_OK="$<TARGET_FILE:rfbench_plugin_abi_ok>"
                            RFBENCH_UT_MODULE_WRONG="$<TARGET_FILE:rfbench_plugin_abi_wrong>"
)
gtest_discover_tests(rfbench_ut_device)

add_executable(rfbench_ut_codec ut_codec.cpp)
target_link_libraries(rfbench_ut_codec PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_codec)

add_executable(rfbench_ut_helpers ut_helpers.cpp)
target_link_libraries(rfbench_ut_helpers PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_helpers)

add_executable(rfbench_ut_sigmf ut_sigmf.cpp)
target_link_libraries(rfbench_ut_sigmf PRIVATE rfbench_device rfbench_test_support GTest::gtest_main)
gtest_discover_tests(rfbench_ut_sigmf)

add_executable(rfbench_ut_segments ut_segments.cpp)
target_link_libraries(rfbench_ut_segments PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_segments)

add_executable(rfbench_ut_scan_ranges ut_scan_ranges.cpp)
target_link_libraries(rfbench_ut_scan_ranges PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_scan_ranges)

add_executable(rfbench_ut_runner ut_runner.cpp)
# The recorder builds entries with partial designated initializers; the missing fields are the intended defaults.
target_compile_options(rfbench_ut_runner PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wno-missing-field-initializers>)
target_link_libraries(rfbench_ut_runner PRIVATE rfbench_device rfbench_test_support GTest::gtest_main)
gtest_discover_tests(rfbench_ut_runner)

add_executable(rfbench_ut_scpi_instrument ut_scpi_instrument.cpp)
target_link_libraries(rfbench_ut_scpi_instrument PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_scpi_instrument)
