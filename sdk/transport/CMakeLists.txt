# The transport SDK: byte streams for drivers — serial ports, TCP, SCPI over a stream, USB enumeration, child processes,
# and the recording and replay of sessions. Plugins may link it. The sources are split by concern: the POSIX seam the
# streams share, each stream, the SCPI layer, and the recording and tracing.
project(rfbench_transport LANGUAGES CXX)

add_library(rfbench_transport STATIC src/announce.cpp src/recording.cpp src/scpi.cpp src/tracing.cpp)
if (UNIX)
  target_sources(
    rfbench_transport PRIVATE src/posix_io.cpp src/process_linux.cpp src/serial_port_posix.cpp src/tcp_socket_posix.cpp src/udp_socket_posix.cpp
                              src/usb_serial_linux.cpp
  )
elseif (WIN32)
  target_sources(
    rfbench_transport PRIVATE src/win32_io.cpp src/process_win32.cpp src/serial_port_win32.cpp src/tcp_socket_win32.cpp src/udp_socket_win32.cpp
                              src/usb_serial_win32.cpp
  )
  target_link_libraries(rfbench_transport PRIVATE ws2_32 iphlpapi setupapi cfgmgr32 advapi32)
endif ()
target_include_directories(
  rfbench_transport PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_sources(
  rfbench_transport
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         src/include
         FILES
         src/include/rfbench/transport/announce.hpp
         src/include/rfbench/transport/process.hpp
         src/include/rfbench/transport/scpi.hpp
         src/include/rfbench/transport/serial_port.hpp
         src/include/rfbench/transport/stream.hpp
         src/include/rfbench/transport/tcp_socket.hpp
         src/include/rfbench/transport/udp_socket.hpp
         src/include/rfbench/transport/usb_serial.hpp
)
target_compile_features(rfbench_transport PUBLIC cxx_std_26)
target_link_libraries(rfbench_transport PRIVATE nlohmann_json::nlohmann_json)
# plugin modules link it, and export only their entry points
set_target_properties(
  rfbench_transport PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
)

if (UNIX)
  rfbench_add_fuzzer(announce LIBRARY rfbench_transport)
  rfbench_add_fuzzer(scpi LIBRARY rfbench_transport INCLUDE "${RFBench_SOURCE_DIR}/sdk/test_support/include")
endif ()

if (RFBENCH_TESTS)
  add_executable(rfbench_ut_transport tests/ut_transport.cpp)
  target_link_libraries(rfbench_ut_transport PRIVATE rfbench_transport rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_transport)
endif ()
