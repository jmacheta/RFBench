include(${PROJECT_SOURCE_DIR}/cmake/versioning.cmake)
get_version_string(RFBENCH_VERSION_STRING VERSION ${PROJECT_VERSION})

# The C header that plugins compile against; they link nothing of the core
add_library(rfbench_plugin_api INTERFACE)
target_sources(
  rfbench_plugin_api
  INTERFACE FILE_SET
            HEADERS
            BASE_DIRS
            include
            FILES
            include/rfbench/plugin.h
            include/rfbench/driver.hpp
)
target_compile_features(rfbench_plugin_api INTERFACE c_std_23)

add_library(rfbench_core STATIC)
target_sources(
  rfbench_core
  PRIVATE instrument.cpp
          instrument_control.cpp
          installation.cpp
          iq_spectrum.cpp
          plugin.cpp
          plugin_search.cpp
          library.cpp
          executable_path.cpp
          log.cpp
          markers.cpp
          measurements.cpp
          version.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/instrument.hpp
         include/rfbench/instrument_control.hpp
         include/rfbench/installation.hpp
         include/rfbench/iq_spectrum.hpp
         include/rfbench/log.hpp
         include/rfbench/markers.hpp
         include/rfbench/measurements.hpp
         include/rfbench/plugin_search.hpp
         include/rfbench/plugins.hpp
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
target_compile_features(rfbench_core PUBLIC cxx_std_26)
target_link_libraries(rfbench_core PUBLIC rfbench_plugin_api PRIVATE pocketfft ${CMAKE_DL_LIBS})

# The plugin and GUI directories of the installation are found from the executable: bindir to libdir and datadir, as relative paths
set(libdir_from_bindir "/${CMAKE_INSTALL_LIBDIR}")
cmake_path(RELATIVE_PATH libdir_from_bindir BASE_DIRECTORY "/${CMAKE_INSTALL_BINDIR}")
set(datadir_from_bindir "/${CMAKE_INSTALL_DATADIR}")
cmake_path(RELATIVE_PATH datadir_from_bindir BASE_DIRECTORY "/${CMAKE_INSTALL_BINDIR}")
target_compile_definitions(
  rfbench_core PRIVATE RFBENCH_VERSION="${RFBENCH_VERSION_STRING}" RFBENCH_LIBDIR_FROM_BINDIR="${libdir_from_bindir}"
                       RFBENCH_DATADIR_FROM_BINDIR="${datadir_from_bindir}"
)

add_subdirectory(transport)
if (RFBENCH_SERVER)
  add_subdirectory(server)
endif ()
add_subdirectory(rfb)
