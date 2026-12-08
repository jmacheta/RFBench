# The spectrum from IQ as pure functions: the FFT powers, the segment plan and the trace detector
add_library(rfbench_dsp STATIC)
target_sources(rfbench_dsp PRIVATE iq_spectrum.cpp PUBLIC FILE_SET HEADERS BASE_DIRS include FILES include/rfbench/iq_spectrum.hpp)
target_compile_features(rfbench_dsp PUBLIC cxx_std_26)
target_link_libraries(rfbench_dsp PUBLIC rfbench_plugin_api PRIVATE pocketfft)
# The FFT batch of one trace covers 1/30 s of samples; compiled without optimization it takes longer than that and the derived spectrum falls behind
# its pace, which the cadence tests of Debug builds would then fail: Debug gets -O2 here, the other configurations keep their own flags.
set_source_files_properties(iq_spectrum.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
