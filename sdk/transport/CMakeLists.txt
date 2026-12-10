# Byte streams for drivers: serial ports, TCP, SCPI over a stream, USB enumeration, child processes, and the recording and replay of sessions.
# Plugins may link it.
add_library(rfbench_transport STATIC)
target_sources(
  rfbench_transport
  PRIVATE recording.cpp scpi.cpp tracing.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/transport/process.hpp
         include/rfbench/transport/scpi.hpp
         include/rfbench/transport/serial_port.hpp
         include/rfbench/transport/stream.hpp
         include/rfbench/transport/tcp_socket.hpp
         include/rfbench/transport/usb_serial.hpp
)
if (UNIX)
  target_sources(rfbench_transport PRIVATE posix_io.cpp process_linux.cpp serial_port_posix.cpp tcp_socket_posix.cpp usb_serial_linux.cpp)
endif ()
target_compile_features(rfbench_transport PUBLIC cxx_std_26)
target_link_libraries(rfbench_transport PRIVATE nlohmann_json::nlohmann_json)
# plugin modules link it, and export only their entry points
set_target_properties(
  rfbench_transport PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
)

if (RFBENCH_TESTS AND UNIX)
  add_executable(rfbench_ut_transport tests/ut_transport.cpp)
  target_link_libraries(rfbench_ut_transport PRIVATE rfbench_transport GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_transport)
endif ()
