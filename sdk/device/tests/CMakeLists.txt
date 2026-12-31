# the two test modules stay in this directory so that rfb never loads them
rfbench_add_plugin(abi_ok SOURCES module_abi_ok.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
rfbench_add_plugin(abi_wrong SOURCES module_abi_wrong.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

add_executable(rfbench_ut_device ut_device.cpp)
target_link_libraries(rfbench_ut_device PRIVATE rfbench_device GTest::gtest_main)
target_compile_definitions(rfbench_ut_device PRIVATE RFBENCH_UT_MODULE_OK="$<TARGET_FILE:rfbench_plugin_abi_ok>")

set(wrong_debug WRONG_DEBUG=1)
set(wrong_cplusplus WRONG_CPLUSPLUS=1)
set(wrong_create WRONG_NO_CREATE)
set(wrong_entry rfbench_plugin_entry=rfbench_other_entry)
target_compile_definitions(rfbench_plugin_abi_wrong PRIVATE WRONG_ABI=1)
target_compile_definitions(rfbench_ut_device PRIVATE RFBENCH_UT_MODULE_WRONG_ABI="$<TARGET_FILE:rfbench_plugin_abi_wrong>")
foreach (field IN ITEMS debug cplusplus create entry)
  rfbench_add_plugin(wrong_${field} SOURCES module_abi_wrong.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  target_compile_definitions(rfbench_plugin_wrong_${field} PRIVATE ${wrong_${field}})
  add_dependencies(rfbench_ut_device rfbench_plugin_wrong_${field})
  string(TOUPPER ${field} name)
  target_compile_definitions(rfbench_ut_device PRIVATE RFBENCH_UT_MODULE_WRONG_${name}="$<TARGET_FILE:rfbench_plugin_wrong_${field}>")
endforeach ()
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

add_executable(rfbench_ut_runner ut_acquire_schedule.cpp ut_frame_check.cpp ut_runner.cpp)
# The recorder builds entries with partial designated initializers; the missing fields are the intended defaults.
target_compile_options(rfbench_ut_runner PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wno-missing-field-initializers>)
target_link_libraries(rfbench_ut_runner PRIVATE rfbench_device rfbench_test_support GTest::gtest_main)
target_include_directories(rfbench_ut_runner PRIVATE ../src/include_private)
gtest_discover_tests(rfbench_ut_runner)

add_executable(rfbench_ut_scpi_instrument ut_scpi_instrument.cpp)
target_link_libraries(rfbench_ut_scpi_instrument PRIVATE rfbench_device GTest::gtest_main)
gtest_discover_tests(rfbench_ut_scpi_instrument)
