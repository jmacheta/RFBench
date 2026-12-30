project(rfbench_host LANGUAGES CXX)

add_library(rfbench_host STATIC src/hosted.cpp src/messages.cpp src/wire.cpp)
target_include_directories(
  rfbench_host PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_host PUBLIC rfbench_device PRIVATE rfbench_transport)

add_executable(rfb-plugin-host src/main.cpp)
# Windows: the UTF-8 code page, as the server's
target_sources(rfb-plugin-host PRIVATE "${RFBench_SOURCE_DIR}/cmake/utf8.manifest")
target_include_directories(rfb-plugin-host PRIVATE src/include_private)
target_link_libraries(rfb-plugin-host PRIVATE rfbench_host)

if (RFBENCH_TESTS)
  add_subdirectory(tests)
endif ()
