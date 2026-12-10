# The device model: types, interfaces, addresses, the plugin module loader and the DeviceRunner. The server and every plugin
# link it.
add_library(rfbench_device STATIC)
target_sources(
  rfbench_device
  PRIVATE device.cpp json.cpp plugin.cpp clock.cpp runner.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/device/clock.hpp
         include/rfbench/device/device.hpp
         include/rfbench/device/json.hpp
         include/rfbench/device/plugin.hpp
         include/rfbench/device/runner.hpp
)
target_compile_features(rfbench_device PUBLIC cxx_std_26)
find_package(Threads REQUIRED)
target_link_libraries(rfbench_device PUBLIC rfbench_transport nlohmann_json::nlohmann_json PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
# plugin modules link it, and export only their entry points
set_target_properties(
  rfbench_device PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
)

if (RFBENCH_TESTS AND UNIX)
  add_subdirectory(tests)
endif ()
