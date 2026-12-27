if (NOT PROJECT_IS_TOP_LEVEL)
  return()
endif ()

# Add system include directories so clangd can find them via compile_commands.json
set(CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
set(CMAKE_C_STANDARD_INCLUDE_DIRECTORIES ${CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES})

find_program(CPPCHECK cppcheck)

if (NOT CPPCHECK)
  message(STATUS "static_analysis: skipped (cppcheck not found)")
  return()
endif ()

message(STATUS "static_analysis: 'static_analysis' target enabled (${CPPCHECK})")

set(CPPCHECK_OPTIONS
    -q
    --enable=all
    --check-level=exhaustive
    --inline-suppr
    --suppress=missingIncludeSystem
    --suppress=unusedFunction
    --suppress=missingInclude
    --project=${PROJECT_BINARY_DIR}/compile_commands.json
    --cppcheck-build-dir=${PROJECT_BINARY_DIR}/cppcheck
    -D__GNUC__
    -i${PROJECT_BINARY_DIR}
)

include(ProcessorCount)
ProcessorCount(THREAD_COUNT)

if (NOT THREAD_COUNT EQUAL 0)
  list(APPEND CPPCHECK_OPTIONS -j${THREAD_COUNT})
endif ()

add_custom_target(
  static_analysis COMMAND ${CMAKE_COMMAND} -E make_directory ${PROJECT_BINARY_DIR}/cppcheck COMMAND ${CPPCHECK} ${CPPCHECK_OPTIONS}
  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} COMMENT "Running static analysis with cppcheck"
)
