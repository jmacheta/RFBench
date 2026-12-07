include(GenerateExportHeader)
include(GNUInstallDirs)

# rfbench_plugin_exports(<target>) generates rfbench_plugin_export.h for a plugin module: RFBENCH_PLUGIN_EXPORT marks the entry points, and every
# other symbol stays hidden; on ELF a version script also hides what libstdc++ templates define with default visibility. Built-in plugins need no
# export.
function (rfbench_plugin_exports target)
  set(folder ${CMAKE_CURRENT_BINARY_DIR}/${target}_export)
  generate_export_header(
    ${target}
    BASE_NAME
    rfbench_plugin
    EXPORT_MACRO_NAME
    RFBENCH_PLUGIN_EXPORT
    EXPORT_FILE_NAME
    ${folder}/rfbench_plugin_export.h
  )
  target_include_directories(${target} PRIVATE ${folder})
  set_target_properties(${target} PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  if (UNIX AND NOT APPLE)
    target_link_options(${target} PRIVATE -Wl,--version-script=${PROJECT_SOURCE_DIR}/cmake/plugin_exports.map)
  endif ()
endfunction ()

# One output folder per configuration, so that tests find the plugin modules in the build tree
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/$<CONFIG>/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/$<CONFIG>/lib)

# rfbench_add_plugin(<name> SOURCES <file>... [LIBRARIES <target>...]) builds a plugin twice from the same sources: the loadable module
# rfbench_plugin_<name>, and the static library rfbench_plugin_<name>_builtin that rfbench_link_builtin_plugins links into a program. The libraries
# are linked into both.
function (rfbench_add_plugin name)
  cmake_parse_arguments(arg "" "" "SOURCES;LIBRARIES" ${ARGN})
  add_library(rfbench_plugin_${name} MODULE ${arg_SOURCES})
  add_library(rfbench_plugin_${name}_builtin STATIC ${arg_SOURCES})
  target_compile_definitions(rfbench_plugin_${name}_builtin PRIVATE RFBENCH_PLUGIN_BUILTIN=${name})
  rfbench_plugin_exports(rfbench_plugin_${name})
  # the build tree mirrors the installation, so that rfb finds the modules from either
  set_target_properties(
    rfbench_plugin_${name} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/$<CONFIG>/${CMAKE_INSTALL_LIBDIR}/rfbench/plugins
  )
  # the module file is rfbench_plugin_<name>.so, or .dll on Windows, on every platform; its own dependencies sit next to it
  if (WIN32)
    set_target_properties(rfbench_plugin_${name} PROPERTIES PREFIX "" SUFFIX .dll)
  else ()
    set_target_properties(rfbench_plugin_${name} PROPERTIES PREFIX "" SUFFIX .so)
  endif ()
  if (APPLE)
    set_target_properties(rfbench_plugin_${name} PROPERTIES INSTALL_RPATH "@loader_path")
  else ()
    set_target_properties(rfbench_plugin_${name} PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif ()
  set_target_properties(rfbench_plugin_${name}_builtin PROPERTIES POSITION_INDEPENDENT_CODE ON)
  foreach (target IN ITEMS rfbench_plugin_${name} rfbench_plugin_${name}_builtin)
    target_compile_features(${target} PRIVATE c_std_23 cxx_std_26)
    target_link_libraries(${target} PRIVATE rfbench_plugin_api rfbench_sdk ${arg_LIBRARIES})
  endforeach ()
endfunction ()

# rfbench_link_builtin_plugins(<target> <name>...) links the named plugins into a program, with a generated source that records each plugin's entry
# point before main.
function (rfbench_link_builtin_plugins target)
  set(source "#include \"rfbench/plugins.hpp\"\n\n")
  foreach (name IN LISTS ARGN)
    string(APPEND source "RFBENCH_PLUGIN_EXTERN_C RfbenchPlugin const *RFBENCH_BUILTIN_PLUGIN_ENTRY(${name})(RfbenchHost const *host);\n")
  endforeach ()
  string(APPEND source "\nnamespace {\n")
  foreach (name IN LISTS ARGN)
    string(APPEND source "[[maybe_unused]] bool const ${name}_added = rfbench::add_builtin_plugin(&RFBENCH_BUILTIN_PLUGIN_ENTRY(${name}));\n")
    target_link_libraries(${target} PRIVATE rfbench_plugin_${name}_builtin)
  endforeach ()
  string(APPEND source "} // namespace\n")
  set(file ${CMAKE_CURRENT_BINARY_DIR}/${target}_builtin_plugins.cpp)
  file(CONFIGURE OUTPUT ${file} CONTENT "${source}")
  target_sources(${target} PRIVATE ${file})
  target_link_libraries(${target} PRIVATE rfbench_host)
endfunction ()
