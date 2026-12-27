# rfbench_add_plugin(<name> SOURCES ... [OUTPUT_DIRECTORY <dir>] [HOSTED]): a plugin module rfbench_plugin_<name>.so, linked
# to the device and transport libraries and exportable only through its entry point. HOSTED: the empty file
# rfbench_plugin_<name>.host beside it, which makes the server run the plugin in a process of its own.
function (rfbench_add_plugin name)
  cmake_parse_arguments(ARG "HOSTED" "OUTPUT_DIRECTORY" "SOURCES" ${ARGN})
  if (ARG_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "rfbench_add_plugin(${name}): unknown arguments: ${ARG_UNPARSED_ARGUMENTS}")
  endif ()
  if (NOT ARG_SOURCES)
    message(FATAL_ERROR "rfbench_add_plugin(${name}): SOURCES are required")
  endif ()
  if (DEFINED ARG_OUTPUT_DIRECTORY AND ARG_OUTPUT_DIRECTORY STREQUAL "")
    message(FATAL_ERROR "rfbench_add_plugin(${name}): OUTPUT_DIRECTORY must not be empty (an empty one is the shared plugins dir)")
  endif ()
  if (NOT ARG_OUTPUT_DIRECTORY)
    set(ARG_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/plugins")
    set(installed ON)
  endif ()
  add_library(rfbench_plugin_${name} MODULE ${ARG_SOURCES})
  target_link_libraries(rfbench_plugin_${name} PRIVATE rfbench_device rfbench_transport)
  # plugin modules export only their entry points
  set_target_properties(
    rfbench_plugin_${name} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
                                      LIBRARY_OUTPUT_DIRECTORY "${ARG_OUTPUT_DIRECTORY}" RUNTIME_OUTPUT_DIRECTORY "${ARG_OUTPUT_DIRECTORY}"
  )
  if (ARG_HOSTED)
    file(GENERATE OUTPUT "${ARG_OUTPUT_DIRECTORY}/rfbench_plugin_${name}.host" CONTENT "")
  endif ()
  if (installed)
    set_target_properties(rfbench_plugin_${name} PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    install(TARGETS rfbench_plugin_${name} LIBRARY DESTINATION plugins COMPONENT rfbench)
    if (ARG_HOSTED)
      install(FILES "${ARG_OUTPUT_DIRECTORY}/rfbench_plugin_${name}.host" DESTINATION plugins COMPONENT rfbench)
    endif ()
  endif ()
endfunction ()
