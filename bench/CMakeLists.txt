# The data path benchmark: `cmake --build ... --target rfbench_bench`. Not part of ALL and not a test.
project(bench LANGUAGES CXX)

# The replay device stays in this directory, so `rfb` never loads it.
rfbench_add_plugin(bench SOURCES replay_plugin.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>)

add_executable(rfbench_bench bench.cpp)
target_link_libraries(rfbench_bench PRIVATE rfbench_server rfbench_host rfbench_measure civetweb-c-library)
# The plugin modules must see the replaced operator new, or their allocations are not counted.
set_target_properties(rfbench_bench PROPERTIES ENABLE_EXPORTS ON)
target_compile_definitions(rfbench_bench PRIVATE RFBENCH_BENCH_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_bench>"
                           RFBENCH_BENCH_HOST="$<TARGET_FILE:rfb-plugin-host>")
add_dependencies(rfbench_bench rfbench_plugin_bench rfb-plugin-host)
