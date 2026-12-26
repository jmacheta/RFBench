# GCC 16 is the first with C++26 contracts. Clang (clang-tidy, fuzzing, Mull) and MSVC build without them.
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  if (CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "RFBench needs GCC 16 or newer, for C++26 contracts; this is GCC ${CMAKE_CXX_COMPILER_VERSION}")
  endif ()
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fcontracts>)
  add_link_options($<$<LINK_LANGUAGE:CXX>:-fcontracts>)
  # A broken contract is reported and the server goes on: ending it would leave a generator's output on
  add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:-fcontract-evaluation-semantic=observe>)
endif ()
# The bounds and state checks of the standard library, in Release too
if (MSVC)
  add_compile_definitions($<$<CONFIG:Release>:_MSVC_STL_HARDENING=1>)
else ()
  add_compile_definitions($<$<CONFIG:Release>:_GLIBCXX_ASSERTIONS>)
endif ()
