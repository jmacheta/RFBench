# rfbench_add_fuzzer(<name> LIBRARY <target> [INCLUDE <dir>...] [DEPENDS <target>...] [DEFINITIONS <def>...]): the fuzz
# target fuzz/fuzz_<name>.cpp of the current directory, linked to <target>. INCLUDE adds a library's private include
# directories for its internal headers; DEPENDS and DEFINITIONS serve the targets that load a plugin module.
# Every preset builds the replay executable rfbench_fuzz_replay_<name>, which runs fuzz/corpus/<name> and
# fuzz/regressions/<name> through the target (ctest label fuzz_replay). With RFBENCH_FUZZ (preset native-linux-fuzz) it
# also builds the libFuzzer executable rfbench_fuzzer_<name> (doc/development/building_and_testing.md#fuzzing).
function(rfbench_add_fuzzer name)
  cmake_parse_arguments(ARG "" "LIBRARY" "INCLUDE;DEPENDS;DEFINITIONS" ${ARGN})
  if (ARG_UNPARSED_ARGUMENTS OR NOT ARG_LIBRARY)
    message(FATAL_ERROR "rfbench_add_fuzzer(${name}): LIBRARY is required, no other arguments")
  endif ()
  set(source "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/fuzz_${name}.cpp")
  if (RFBENCH_TESTS)
    add_executable(rfbench_fuzz_replay_${name} "${source}" "${RFBench_SOURCE_DIR}/sdk/test_support/src/fuzz_replay.cpp")
    target_link_libraries(rfbench_fuzz_replay_${name} PRIVATE ${ARG_LIBRARY})
    target_include_directories(rfbench_fuzz_replay_${name} PRIVATE ${ARG_INCLUDE})
    target_compile_definitions(rfbench_fuzz_replay_${name} PRIVATE ${ARG_DEFINITIONS})
    add_dependencies(rfbench_fuzz_replay_${name} ${ARG_DEPENDS})
    add_test(
      NAME fuzz_replay_${name}
      COMMAND rfbench_fuzz_replay_${name} "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${name}"
              "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/regressions/${name}"
    )
    set_tests_properties(fuzz_replay_${name} PROPERTIES LABELS fuzz_replay)
  endif ()
  if (RFBENCH_FUZZ)
    add_executable(rfbench_fuzzer_${name} "${source}")
    target_link_libraries(rfbench_fuzzer_${name} PRIVATE ${ARG_LIBRARY})
    target_include_directories(rfbench_fuzzer_${name} PRIVATE ${ARG_INCLUDE})
    target_compile_definitions(rfbench_fuzzer_${name} PRIVATE ${ARG_DEFINITIONS})
    add_dependencies(rfbench_fuzzer_${name} ${ARG_DEPENDS})
    target_link_options(rfbench_fuzzer_${name} PRIVATE -fsanitize=fuzzer)
  endif ()
endfunction()
