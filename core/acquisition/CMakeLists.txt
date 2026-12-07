# The acquisition layer: the control thread, the epoch, the arbiter, safety
add_library(rfbench_acquisition STATIC)
target_sources(
  rfbench_acquisition PRIVATE instrument_control.cpp PUBLIC FILE_SET HEADERS BASE_DIRS include FILES include/rfbench/instrument_control.hpp
)
target_compile_features(rfbench_acquisition PUBLIC cxx_std_26)
target_link_libraries(rfbench_acquisition PUBLIC rfbench_host)
