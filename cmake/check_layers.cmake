# The borders between the components (doc/architecture.md). Run by ctest: cmake -DROOT=<repository> -P check_layers.cmake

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

# Every source of the server has its row in the table of doc/server.md.
file(STRINGS "${ROOT}/doc/server.md" rows REGEX "^\\| `[a-z_*]+\\.cpp`")
# cspell:ignore MATCHALL
string(REGEX MATCHALL "[a-z_*]+\\.cpp" listed "${rows}")
list(TRANSFORM listed REPLACE "\\*" "[a-z_]*")
list(JOIN listed "|" listed)
file(GLOB sources RELATIVE "${ROOT}/server/src" "${ROOT}/server/src/*.cpp")
foreach (source IN LISTS sources)
  if (NOT source MATCHES "^(main\\.cpp|${listed})$")
    string(APPEND problems "server/src/${source}: not in the table of doc/server.md\n")
  endif ()
endforeach ()

if (problems)
  message(FATAL_ERROR "${problems}")
endif ()
