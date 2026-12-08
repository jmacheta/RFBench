# The C contract a plugin compiles against; it has no dependency of its own
add_library(rfbench_plugin_api INTERFACE)
target_sources(rfbench_plugin_api INTERFACE FILE_SET HEADERS BASE_DIRS include FILES include/rfbench/plugin.h)
target_compile_features(rfbench_plugin_api INTERFACE c_std_23)

# The C++ helpers for a driver: concepts, guard, operation tables, AbortGate; header-only
add_library(rfbench_sdk INTERFACE)
target_sources(rfbench_sdk INTERFACE FILE_SET HEADERS BASE_DIRS include FILES include/rfbench/driver.hpp)
target_compile_features(rfbench_sdk INTERFACE cxx_std_26)
target_link_libraries(rfbench_sdk INTERFACE rfbench_plugin_api)

add_subdirectory(transport)
