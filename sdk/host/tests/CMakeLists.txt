# a directory of their own, so that rfb never loads them
set(hosted "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/plugins")
# HOSTED: its marker file puts it in a host, the sim module goes there by the tests' override
rfbench_add_plugin(hostile SOURCES hostile_plugin.cpp OUTPUT_DIRECTORY "${hosted}" HOSTED)
# its schema names only the fields a test reads
target_compile_options(rfbench_plugin_hostile PRIVATE $<$<CXX_COMPILER_ID:GNU>:-Wno-missing-field-initializers>)
add_custom_target(
  rfbench_host_test_plugins COMMAND ${CMAKE_COMMAND} -E make_directory "${hosted}" COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                                                                           "$<TARGET_FILE:rfbench_plugin_sim>" "${hosted}"
  DEPENDS rfbench_plugin_sim rfbench_plugin_hostile VERBATIM
)

add_executable(rfbench_ut_host ut_host.cpp)
# Windows: the UTF-8 code page, as rfb and the host have
target_sources(rfbench_ut_host PRIVATE "${RFBench_SOURCE_DIR}/cmake/utf8.manifest")
target_include_directories(rfbench_ut_host PRIVATE ../src/include_private)
target_link_libraries(rfbench_ut_host PRIVATE rfbench_host rfbench_transport rfbench_server rfbench_test_support GTest::gtest_main)
target_compile_definitions(
  rfbench_ut_host PRIVATE RFBENCH_UT_HOST_PROGRAM="$<TARGET_FILE:rfb-plugin-host>" RFBENCH_UT_MODULE_HOSTILE="$<TARGET_FILE:rfbench_plugin_hostile>"
                          RFBENCH_UT_MODULE_SIM="$<TARGET_FILE:rfbench_plugin_sim>" RFBENCH_UT_HOST_PLUGINS="${hosted}"
)
add_dependencies(rfbench_ut_host rfb-plugin-host rfbench_host_test_plugins)
gtest_discover_tests(rfbench_ut_host PROPERTIES TIMEOUT 60)

add_executable(rfbench_conformance_host conformance.cpp)
target_link_libraries(rfbench_conformance_host PRIVATE rfbench_host rfbench_conformance GTest::gtest_main)
target_include_directories(rfbench_conformance_host PRIVATE ${PROJECT_SOURCE_DIR}/../../plugins/sim/tests) # the sim fixtures
target_compile_definitions(
  rfbench_conformance_host PRIVATE RFBENCH_UT_HOST_PROGRAM="$<TARGET_FILE:rfb-plugin-host>" RFBENCH_UT_MODULE_SIM="$<TARGET_FILE:rfbench_plugin_sim>"
)
add_dependencies(rfbench_conformance_host rfb-plugin-host rfbench_plugin_sim)
gtest_discover_tests(rfbench_conformance_host PROPERTIES LABELS conformance)
