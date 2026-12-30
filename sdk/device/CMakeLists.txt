project(rfbench_device LANGUAGES CXX)

add_library(
  rfbench_device STATIC
  src/call_watchdog.cpp
  src/clock.cpp
  src/codec_frame.cpp
  src/codec_schema.cpp
  src/codec_value.cpp
  src/device.cpp
  src/helpers.cpp
  src/plugin.cpp
  src/runner.cpp
  src/scan_ranges.cpp
  src/scpi_instrument.cpp
  src/segments.cpp
  src/sigmf.cpp
  src/text.cpp
  src/time_text.cpp
)
target_include_directories(
  rfbench_device PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_sources(
  rfbench_device
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         src/include
         FILES
         src/include/rfbench/device/clock.hpp
         src/include/rfbench/device/device.hpp
         src/include/rfbench/device/helpers.hpp
         src/include/rfbench/device/json.hpp
         src/include/rfbench/device/mutex.hpp
         src/include/rfbench/device/plugin.hpp
         src/include/rfbench/device/runner.hpp
         src/include/rfbench/device/scan_ranges.hpp
         src/include/rfbench/device/scpi_instrument.hpp
         src/include/rfbench/device/text.hpp
         src/include/rfbench/device/segments.hpp
         src/include/rfbench/device/sigmf.hpp
)
target_compile_features(rfbench_device PUBLIC cxx_std_26)
find_package(Threads REQUIRED)
target_link_libraries(rfbench_device PUBLIC rfbench_transport nlohmann_json::nlohmann_json PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
# plugin modules link it, and export only their entry points
set_target_properties(
  rfbench_device PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
)

if (RFBENCH_TESTS)
  add_subdirectory(tests)
endif ()
if (UNIX)
  rfbench_add_fuzzer(address LIBRARY rfbench_device)
  rfbench_add_fuzzer(frame LIBRARY rfbench_device)
  rfbench_add_fuzzer(sigmf LIBRARY rfbench_device)
endif ()
