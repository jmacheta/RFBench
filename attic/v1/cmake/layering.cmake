# The layering test of plan §1: it generates the target graph of the build tree with cmake --graphviz and fails on a dependency edge that
# points up or is not in the allowed list. Run as: cmake -DGRAPH_SOURCE_DIR=<build tree> -P cmake/layering.cmake

# The layers, a target and its rank; a dependency may only point to a target of a rank at most equal to its own, for rank 0 is the bottom. Plugins and
# test programs and fixtures get their rank from the rules below.
set(layer_ranks
    "rfbench_plugin_api:0"
    "rfbench_sdk:1"
    "rfbench_transport:2"
    "rfbench_dsp:2"
    "rfbench_host:3"
    "rfbench_acquisition:4"
    "rfbench_analysis:4"
    "rfbench_server:5"
    "rfb:6"
)

# The allowed edges of plan §1, one "source:destination" per line. A plugin links rfbench_plugin_api, rfbench_sdk and rfbench_transport and nothing of
# core/. rfbench_ut_<target> and rfbench_hw_<driver> link their target and its dependencies; the module and built-in plugins and the rfbench_test_
# libraries they load are their fixtures.
set(allowed_edges
    "rfbench_sdk:rfbench_plugin_api"
    "rfbench_dsp:rfbench_plugin_api"
    "rfbench_host:rfbench_plugin_api"
    "rfbench_host:rfbench_sdk"
    "rfbench_host:rfbench_dsp"
    "rfbench_acquisition:rfbench_host"
    "rfbench_analysis:rfbench_host"
    "rfbench_server:rfbench_host"
    "rfbench_server:rfbench_acquisition"
    "rfbench_server:rfbench_analysis"
    "rfb:rfbench_host"
    "rfb:rfbench_server"
    "rfbench_plugin_sim:rfbench_plugin_api"
    "rfbench_plugin_sim:rfbench_sdk"
    "rfbench_plugin_sim_builtin:rfbench_plugin_api"
    "rfbench_plugin_sim_builtin:rfbench_sdk"
    "rfbench_plugin_tinysa:rfbench_plugin_api"
    "rfbench_plugin_tinysa:rfbench_sdk"
    "rfbench_plugin_tinysa:rfbench_transport"
    "rfbench_plugin_tinysa_builtin:rfbench_plugin_api"
    "rfbench_plugin_tinysa_builtin:rfbench_sdk"
    "rfbench_plugin_tinysa_builtin:rfbench_transport"
    "rfbench_plugin_librevna:rfbench_plugin_api"
    "rfbench_plugin_librevna:rfbench_sdk"
    "rfbench_plugin_librevna:rfbench_transport"
    "rfbench_plugin_librevna_builtin:rfbench_plugin_api"
    "rfbench_plugin_librevna_builtin:rfbench_sdk"
    "rfbench_plugin_librevna_builtin:rfbench_transport"
    "rfbench_plugin_fsh:rfbench_plugin_api"
    "rfbench_plugin_fsh:rfbench_sdk"
    "rfbench_plugin_fsh:rfbench_transport"
    "rfbench_plugin_fsh_builtin:rfbench_plugin_api"
    "rfbench_plugin_fsh_builtin:rfbench_sdk"
    "rfbench_plugin_fsh_builtin:rfbench_transport"
    "rfbench_plugin_rsa:rfbench_plugin_api"
    "rfbench_plugin_rsa:rfbench_sdk"
    "rfbench_plugin_rsa_builtin:rfbench_plugin_api"
    "rfbench_plugin_rsa_builtin:rfbench_sdk"
    "rfbench_plugin_soapysdr:rfbench_plugin_api"
    "rfbench_plugin_soapysdr:rfbench_sdk"
    "rfbench_plugin_soapysdr_builtin:rfbench_plugin_api"
    "rfbench_plugin_soapysdr_builtin:rfbench_sdk"
    "rfbench_test_plugin_header:rfbench_plugin_api"
    "rfbench_test_other_abi_plugin:rfbench_plugin_api"
    "rfbench_test_other_host_plugin:rfbench_plugin_api"
    "rfbench_ut_sdk:rfbench_sdk"
    "rfbench_ut_transport:rfbench_transport"
    "rfbench_ut_dsp:rfbench_dsp"
    "rfbench_ut_host:rfbench_host"
    "rfbench_ut_host:rfbench_plugin_sim"
    "rfbench_ut_host:rfbench_plugin_sim_builtin"
    "rfbench_ut_iq:rfbench_host"
    "rfbench_ut_iq:rfbench_plugin_sim_builtin"
    "rfbench_ut_iq_spectrum:rfbench_host"
    "rfbench_ut_iq_spectrum:rfbench_plugin_sim_builtin"
    "rfbench_ut_plugin_search:rfbench_host"
    "rfbench_ut_plugin_search:rfbench_plugin_sim"
    "rfbench_ut_dynamic_plugins:rfbench_host"
    "rfbench_ut_dynamic_plugins:rfbench_plugin_sim"
    "rfbench_ut_dynamic_plugins:rfbench_test_not_a_plugin"
    "rfbench_ut_dynamic_plugins:rfbench_test_other_abi_plugin"
    "rfbench_ut_dynamic_plugins:rfbench_test_other_host_plugin"
    "rfbench_ut_builtin_plugins:rfbench_host"
    "rfbench_ut_builtin_plugins:rfbench_plugin_sim"
    "rfbench_ut_builtin_plugins:rfbench_plugin_sim_builtin"
    "rfbench_ut_acquisition:rfbench_acquisition"
    "rfbench_ut_acquisition:rfbench_host"
    "rfbench_ut_acquisition:rfbench_plugin_sim_builtin"
    "rfbench_ut_safety:rfbench_acquisition"
    "rfbench_ut_safety:rfbench_host"
    "rfbench_ut_safety:rfbench_plugin_sim_builtin"
    "rfbench_ut_lifecycle:rfbench_acquisition"
    "rfbench_ut_lifecycle:rfbench_host"
    "rfbench_ut_lifecycle:rfbench_plugin_sim_builtin"
    "rfbench_ut_sim:rfbench_acquisition"
    "rfbench_ut_sim:rfbench_host"
    "rfbench_ut_sim:rfbench_plugin_sim_builtin"
    "rfbench_ut_analysis:rfbench_analysis"
    "rfbench_ut_soapysdr:rfbench_plugin_api"
    "rfbench_ut_soapysdr:rfbench_sdk"
    "rfbench_ut_tinysa:rfbench_host"
    "rfbench_ut_tinysa:rfbench_plugin_tinysa_builtin"
    "rfbench_ut_librevna:rfbench_acquisition"
    "rfbench_ut_librevna:rfbench_host"
    "rfbench_ut_librevna:rfbench_plugin_librevna_builtin"
    "rfbench_ut_fsh:rfbench_host"
    "rfbench_ut_fsh:rfbench_plugin_fsh_builtin"
    "rfbench_ut_rsa:rfbench_host"
    "rfbench_ut_rsa:rfbench_plugin_rsa_builtin"
    "rfbench_ut_server:rfbench_server"
    "rfbench_ut_server:rfbench_host"
    "rfbench_ut_server:rfbench_plugin_sim_builtin"
    "rfbench_ut_security:rfbench_server"
    "rfbench_hw_tinysa:rfbench_host"
    "rfbench_hw_tinysa:rfbench_analysis"
    "rfbench_hw_tinysa:rfbench_transport"
    "rfbench_hw_tinysa:rfbench_plugin_tinysa_builtin"
    "rfbench_hw_soapysdr:rfbench_acquisition"
    "rfbench_hw_soapysdr:rfbench_analysis"
    "rfbench_hw_soapysdr:rfbench_plugin_soapysdr"
    "rfbench_hw_rsa:rfbench_acquisition"
    "rfbench_hw_rsa:rfbench_analysis"
    "rfbench_hw_rsa:rfbench_host"
    "rfbench_hw_rsa:rfbench_plugin_rsa_builtin"
    "rfbench_hw_librevna:rfbench_acquisition"
    "rfbench_hw_librevna:rfbench_plugin_librevna"
    "rfbench_hw_librevna:rfbench_plugin_soapysdr"
    "rfbench_hw_librevna:rfbench_plugin_tinysa"
    "rfbench_hw_fsh:rfbench_acquisition"
    "rfbench_hw_fsh:rfbench_host"
    "rfbench_hw_fsh:rfbench_plugin_fsh_builtin"
    "rfbench_hw_fsh:rfbench_transport"
)

# The rank of a target: the table above, then the plugin and test rules; -1 for a target the lists do not know. name out-rank
function (layer_rank name out_rank)
  foreach (entry IN LISTS layer_ranks)
    string(REPLACE ":" ";" parts "${entry}")
    list(GET parts 0 known)
    if (known STREQUAL name)
      list(GET parts 1 rank)
      set(${out_rank} "${rank}" PARENT_SCOPE)
      return()
    endif ()
  endforeach ()
  if (name MATCHES "^rfbench_plugin_")
    set(rank 2)
  elseif (name MATCHES "^rfbench_(ut_|hw_|test_)")
    set(rank 7)
  else ()
    set(rank -1)
  endif ()
  set(${out_rank} "${rank}" PARENT_SCOPE)
endfunction ()

# A name of the project: an edge is checked only when both of its ends are one.
function (is_project_target name out_value)
  if (name MATCHES "^rfbench_" OR name STREQUAL "rfb")
    set(${out_value} TRUE PARENT_SCOPE)
  else ()
    set(${out_value} FALSE PARENT_SCOPE)
  endif ()
endfunction ()

if (NOT IS_DIRECTORY "${GRAPH_SOURCE_DIR}")
  message(FATAL_ERROR "layering: GRAPH_SOURCE_DIR=${GRAPH_SOURCE_DIR} is not a build tree")
endif ()
execute_process(
  COMMAND ${CMAKE_COMMAND} --graphviz=${GRAPH_SOURCE_DIR}/layering/dependencies.dot ${GRAPH_SOURCE_DIR} RESULT_VARIABLE status OUTPUT_QUIET
  ERROR_VARIABLE error
)
if (NOT status EQUAL 0)
  message(FATAL_ERROR "layering: cmake --graphviz failed: ${error}")
endif ()

file(READ ${GRAPH_SOURCE_DIR}/layering/dependencies.dot graph)

# an edge is a line `"node<N>" -> "node<M>" [ style = … ] // <source> -> <destination>`; the bracket is present on PRIVATE and INTERFACE links. The
# graph is checked line by line so the match cannot run across lines.
string(REPLACE "\n" ";" graph_lines "${graph}")
set(violations "")
foreach (line IN LISTS graph_lines)
  if (NOT line MATCHES "^[ ]*\"node[0-9]+\" -> \"node[0-9]+\"( +\\[[^]]*\\])? +// [^ ]+ -> [^ ]+$")
    continue()
  endif ()
  string(REGEX REPLACE ".*// ([^ ]+) -> ([^ ]+)" "\\1;\\2" ends "${line}")
  list(GET ends 0 source)
  list(GET ends 1 destination)
  if (source STREQUAL destination)
    continue()
  endif ()
  is_project_target("${source}" source_is_project)
  is_project_target("${destination}" destination_is_project)
  if (NOT source_is_project OR NOT destination_is_project)
    continue()
  endif ()
  # CMAKE_VERIFY_INTERFACE_HEADER_SETS adds a <target>_verify_interface_header_sets target per library, which includes each of its headers alone; it
  # is CMake housekeeping, not a dependency of plan §1.
  if (source MATCHES "_verify_interface_header_sets$")
    continue()
  endif ()
  if (NOT "${source}:${destination}" IN_LIST allowed_edges)
    list(APPEND violations "${source} -> ${destination}: not an allowed edge")
    continue()
  endif ()
  layer_rank("${source}" source_rank)
  layer_rank("${destination}" destination_rank)
  if (source_rank EQUAL -1)
    list(APPEND violations "${source}: no rank, add it to the layers of cmake/layering.cmake")
  elseif (destination_rank EQUAL -1)
    list(APPEND violations "${destination}: no rank, add it to the layers of cmake/layering.cmake")
  elseif (source_rank LESS destination_rank)
    list(APPEND violations "${source} -> ${destination}: points up, from layer ${source_rank} to ${destination_rank}")
  endif ()
endforeach ()

if (violations)
  list(JOIN violations "\n  " violations_text)
  message(FATAL_ERROR "layering: the target graph breaks plan §1:\n  ${violations_text}")
endif ()
message(STATUS "layering: the target graph obeys plan §1")
