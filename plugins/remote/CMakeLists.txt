# The remote plugin: the devices of another RFBench server as local ones, over a WebSocket. The sources are split by
# concern: the connection, the copy of the remote device's state, the exchange of requests, the device, and the driver.
project(remote LANGUAGES CXX)

add_library(rfbench_remote STATIC src/driver.cpp src/link.cpp src/mirror.cpp src/remote_device.cpp src/session.cpp)
target_include_directories(
  rfbench_remote PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_remote PUBLIC rfbench_device rfbench_transport PRIVATE civetweb-c-library)
# the module links this library and still exports only its entry point
set_target_properties(rfbench_remote PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

rfbench_add_plugin(remote SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_remote PRIVATE rfbench_remote)
# civetweb declares its API visible; the module exports its entry point only
if (UNIX)
  target_link_options(rfbench_plugin_remote PRIVATE -Wl,--exclude-libs,ALL)
endif ()

rfbench_add_fuzzer(remote_message LIBRARY rfbench_remote INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/include_private")

if (RFBENCH_TESTS)
  # The tests run a real server in the process over the sim module and this one alone, so that its discovery never reaches an instrument.
  set(server_plugins "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/server_plugins")
  add_custom_target(
    rfbench_remote_server_plugins COMMAND ${CMAKE_COMMAND} -E make_directory "${server_plugins}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:rfbench_plugin_sim>" "$<TARGET_FILE:rfbench_plugin_remote>" "${server_plugins}"
    DEPENDS rfbench_plugin_sim rfbench_plugin_remote VERBATIM
  )
  add_executable(rfbench_ut_remote tests/ut_remote.cpp)
  target_link_libraries(rfbench_ut_remote PRIVATE rfbench_remote rfbench_server rfbench_test_support civetweb-c-library GTest::gtest_main)
  target_include_directories(rfbench_ut_remote PRIVATE src/include_private) # the Link and the Mirror by themselves
  target_compile_definitions(rfbench_ut_remote PRIVATE RFBENCH_UT_REMOTE_SERVER_PLUGINS="${server_plugins}")
  add_dependencies(rfbench_ut_remote rfbench_remote_server_plugins)
  gtest_discover_tests(rfbench_ut_remote)

  add_executable(rfbench_conformance_remote tests/conformance.cpp)
  target_link_libraries(rfbench_conformance_remote PRIVATE rfbench_remote rfbench_server rfbench_conformance GTest::gtest_main)
  target_compile_definitions(
    rfbench_conformance_remote PRIVATE RFBENCH_UT_MODULE_REMOTE="$<TARGET_FILE:rfbench_plugin_remote>"
                                       RFBENCH_UT_REMOTE_SERVER_PLUGINS="${server_plugins}"
  )
  add_dependencies(rfbench_conformance_remote rfbench_remote_server_plugins)
  gtest_discover_tests(rfbench_conformance_remote PROPERTIES LABELS conformance)
endif ()
