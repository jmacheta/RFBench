# The borders between the components. Run by ctest: cmake -DROOT=<repository> -P check_layers.cmake

set(problems "")

# Lines of the sources under `directory` that match `pattern` and none of the patterns in ARGN.
function (forbid directory pattern reason)
  file(GLOB_RECURSE sources RELATIVE "${ROOT}" "${ROOT}/${directory}/*.cpp" "${ROOT}/${directory}/*.hpp")
  foreach (source IN LISTS sources)
    if (source MATCHES "/tests/|/fuzz/")
      continue()
    endif ()
    file(STRINGS "${ROOT}/${source}" lines REGEX "${pattern}")
    foreach (line IN LISTS lines)
      set(allowed FALSE)
      foreach (exception IN LISTS ARGN)
        if ("${source}: ${line}" MATCHES "${exception}")
          set(allowed TRUE)
        endif ()
      endforeach ()
      if (NOT allowed)
        string(APPEND problems "${source}: ${reason}\n  ${line}\n")
      endif ()
    endforeach ()
  endforeach ()
  set(problems "${problems}" PARENT_SCOPE)
endfunction ()

forbid(sdk "#include .rfbench/(measure|server)/" "sdk knows neither measure nor server")
forbid(plugins "#include .rfbench/(measure|server)/" "a plugin knows sdk only")
forbid(measure "#include .rfbench/(host|server|transport)/" "measure knows sdk/device only" "transport/contract.hpp")
# Rounding of numbers for the protocol; the loss of a cable from its S21.
forbid(server "log10|pow\\(10" "levels are computed in measure" "measure_header.cpp" "level_sequence.cpp")
forbid(server "find_parameter\\([^)]*, \"" "a setting is found by its tag")

if (problems)
  message(FATAL_ERROR "${problems}")
endif ()
