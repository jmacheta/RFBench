# The spectrum from IQ as pure functions: the FFT powers, the segment plan and the trace detector
add_library(rfbench_dsp STATIC)
target_sources(rfbench_dsp PRIVATE iq_spectrum.cpp PUBLIC FILE_SET HEADERS BASE_DIRS include FILES include/rfbench/iq_spectrum.hpp)
target_compile_features(rfbench_dsp PUBLIC cxx_std_26)
target_link_libraries(rfbench_dsp PUBLIC rfbench_plugin_api PRIVATE pocketfft)
