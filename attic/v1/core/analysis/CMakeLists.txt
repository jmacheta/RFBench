# Markers and measurements over the results of the engine
add_library(rfbench_analysis STATIC)
target_sources(
  rfbench_analysis
  PRIVATE markers.cpp measurements.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/markers.hpp
         include/rfbench/measurements.hpp
)
target_compile_features(rfbench_analysis PUBLIC cxx_std_26)
target_link_libraries(rfbench_analysis PUBLIC rfbench_host)
