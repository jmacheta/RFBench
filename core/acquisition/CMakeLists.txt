# The acquisition layer: the control thread, the epoch, the arbiter, safety, buffers and the distribution of results
add_library(rfbench_acquisition STATIC)
target_sources(
  rfbench_acquisition
  PRIVATE instrument_control.cpp capability_controllers.cpp instrument_lifecycle.cpp engine.cpp buffer_pool.cpp subscriber.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/buffer_pool.hpp
         include/rfbench/engine.hpp
         include/rfbench/instrument_control.hpp
         include/rfbench/instrument_lifecycle.hpp
         include/rfbench/subscriber.hpp
)
target_compile_features(rfbench_acquisition PUBLIC cxx_std_26)
target_link_libraries(rfbench_acquisition PUBLIC rfbench_host PRIVATE fmt::fmt)
