# The device model: values, addresses, error mapping and the plugin module loader. The two test modules stay in this
# directory (OUTPUT_DIRECTORY) so that rfb never loads them.
rfbench_add_plugin(abi_ok SOURCES module_abi_ok.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
rfbench_add_plugin(abi_wrong SOURCES module_abi_wrong.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

add_executable(rfbench_ut_device ut_device.cpp)
target_link_libraries(rfbench_ut_device PRIVATE rfbench_device GTest::gtest_main)
target_compile_definitions(
  rfbench_ut_device
  PRIVATE RFBENCH_UT_MODULE_OK="$<TARGET_FILE:rfbench_plugin_abi_ok>" RFBENCH_UT_MODULE_WRONG="$<TARGET_FILE:rfbench_plugin_abi_wrong>"
)
gtest_discover_tests(rfbench_ut_device)
