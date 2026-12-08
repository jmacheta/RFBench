include(${PROJECT_SOURCE_DIR}/cmake/versioning.cmake)
get_version_string(RFBENCH_VERSION_STRING VERSION ${PROJECT_VERSION})

# The host side of the ABI: plugin loading and search, Instrument and its capability adapters, installation, log, version
add_library(rfbench_host STATIC)
target_sources(
  rfbench_host
  PRIVATE instrument.cpp
          result.cpp
          derived_spectrum.cpp
          installation.cpp
          plugin.cpp
          plugin_search.cpp
          library.cpp
          executable_path.cpp
          log.cpp
          version.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/derived_spectrum.hpp
         include/rfbench/instrument.hpp
         include/rfbench/installation.hpp
         include/rfbench/log.hpp
         include/rfbench/plugin_search.hpp
         include/rfbench/plugins.hpp
         include/rfbench/result.hpp
         include/rfbench/version.hpp
  PRIVATE FILE_SET
          private_headers
          TYPE
          HEADERS
          BASE_DIRS
          include_private
          FILES
          include_private/rfbench_private/executable_path.hpp
          include_private/rfbench_private/library.hpp
)
target_compile_features(rfbench_host PUBLIC cxx_std_26)
target_link_libraries(rfbench_host PUBLIC rfbench_plugin_api rfbench_sdk rfbench_dsp PRIVATE ${CMAKE_DL_LIBS} fmt::fmt)

# The plugin and GUI directories of the installation are found from the executable: bindir to libdir and datadir, as relative paths
set(libdir_from_bindir "/${CMAKE_INSTALL_LIBDIR}")
cmake_path(RELATIVE_PATH libdir_from_bindir BASE_DIRECTORY "/${CMAKE_INSTALL_BINDIR}")
set(datadir_from_bindir "/${CMAKE_INSTALL_DATADIR}")
cmake_path(RELATIVE_PATH datadir_from_bindir BASE_DIRECTORY "/${CMAKE_INSTALL_BINDIR}")
target_compile_definitions(
  rfbench_host PRIVATE RFBENCH_VERSION="${RFBENCH_VERSION_STRING}" RFBENCH_LIBDIR_FROM_BINDIR="${libdir_from_bindir}"
                       RFBENCH_DATADIR_FROM_BINDIR="${datadir_from_bindir}"
)
