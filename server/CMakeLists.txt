# The server core (doc/server.md): the device manager, the protocol and the HTTP/WebSocket server, and the rfb command
# line (doc/server.md#command-line).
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

add_executable(rfb main.cpp)
target_link_libraries(rfb PRIVATE rfbench_server)

# civetweb only checks its stop flag between poll waits of SOCKET_TIMEOUT_QUANTUM (2000 ms by default, civetweb.c),
# so mg_stop would outlast the 2 s the SIGINT shutdown must stay within; a 100 ms quantum keeps shutdown prompt.
target_compile_definitions(civetweb-c-library PRIVATE SOCKET_TIMEOUT_QUANTUM=100)

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_server tests/ut_server.cpp tests/ut_rfb.cpp)
  target_link_libraries(rfbench_ut_server PRIVATE rfbench_server GTest::gtest_main civetweb-c-library)
  # The tests reach the sim plugin the way the server does: a module in a plugin directory, never a linked device. The
  # Rfb suite runs the rfb binary as a child process.
  target_compile_definitions(
    rfbench_ut_server
    PRIVATE
      RFBENCH_UT_SERVER_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>"
      RFBENCH_RFB="$<TARGET_FILE:rfb>"
  )
  add_dependencies(rfbench_ut_server rfbench_plugin_sim rfb)
  gtest_discover_tests(rfbench_ut_server)

  add_executable(rfbench_ut_http tests/ut_http.cpp)
  # The tests speak civetweb's client API, so they include and link civetweb themselves.
  target_link_libraries(rfbench_ut_http PRIVATE rfbench_server GTest::gtest_main civetweb-c-library)
  target_compile_definitions(rfbench_ut_http PRIVATE RFBENCH_UT_HTTP_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>")
  add_dependencies(rfbench_ut_http rfbench_plugin_sim)
  gtest_discover_tests(rfbench_ut_http)
endif ()
