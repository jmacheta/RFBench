add_executable(rfb capture.cpp main.cpp serve.cpp sweep.cpp token.cpp trace_output.cpp)
target_link_libraries(rfb PRIVATE rfbench_server)
# the build tree mirrors the installation: the executable is in bindir, next to libdir
set_target_properties(rfb PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/$<CONFIG>/${CMAKE_INSTALL_BINDIR})
