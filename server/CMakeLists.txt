# The server core (doc/server.md): the device manager, the protocol and the HTTP/WebSocket server. P4c adds the rfb
# command line.
add_library(rfbench_server STATIC device_manager.cpp http_server.cpp)
target_sources(
  rfbench_server
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/server/device_manager.hpp
         include/rfbench/server/http_server.hpp
)
target_compile_features(rfbench_server PUBLIC cxx_std_26)
target_link_libraries(rfbench_server PUBLIC rfbench_device PRIVATE civetweb-c-library)
target_compile_definitions(rfbench_server PRIVATE RFBENCH_VERSION="${PROJECT_VERSION}")

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_server tests/ut_server.cpp)
  target_link_libraries(rfbench_ut_server PRIVATE rfbench_server GTest::gtest_main)
  # The tests reach the sim plugin the way the server does: a module in a plugin directory, never a linked device.
  target_compile_definitions(rfbench_ut_server PRIVATE RFBENCH_UT_SERVER_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>")
  add_dependencies(rfbench_ut_server rfbench_plugin_sim)
  gtest_discover_tests(rfbench_ut_server)

  add_executable(rfbench_ut_http tests/ut_http.cpp)
  # The tests speak civetweb's client API, so they include and link civetweb themselves.
  target_link_libraries(rfbench_ut_http PRIVATE rfbench_server GTest::gtest_main civetweb-c-library)
  target_compile_definitions(rfbench_ut_http PRIVATE RFBENCH_UT_HTTP_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>")
  add_dependencies(rfbench_ut_http rfbench_plugin_sim)
  gtest_discover_tests(rfbench_ut_http)
endif ()
