rfbench_add_plugin(
  sim
  SOURCES
  sim/sim_plugin.cpp
  sim/scenario.cpp
  LIBRARIES
  fmt::fmt
  nlohmann_json::nlohmann_json
)
# The simulated IQ source produces samples on the wall clock; compiled without optimization it cannot sustain the rates its cadence tests drive, and
# those tests would measure the simulator's own speed rather than the engine's. Debug gets -O2 here, the other configurations keep their own flags.
set_source_files_properties(sim/sim_plugin.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
# serial ports, sockets and child processes are implemented for POSIX only
if (UNIX)
  rfbench_add_plugin(tinysa SOURCES tinysa/tinysa_plugin.cpp LIBRARIES rfbench_transport fmt::fmt)
  rfbench_add_plugin(librevna SOURCES librevna/librevna_plugin.cpp LIBRARIES rfbench_transport fmt::fmt)
  rfbench_add_plugin(fsh SOURCES fsh/fsh_plugin.cpp LIBRARIES rfbench_transport fmt::fmt)
endif ()

# the RSA driver opens the vendor library at run time with dlopen; it needs no vendor header or library to build
if (UNIX)
  rfbench_add_plugin(
    rsa
    SOURCES
    rsa/rsa_plugin.cpp
    rsa/rsa_library.cpp
    LIBRARIES
    fmt::fmt
    ${CMAKE_DL_LIBS}
  )
endif ()

# the SoapySDR driver, when SoapySDR is installed; it finds its own module with dladdr, and its profiles in soapysdr_profiles next to it
find_package(SoapySDR CONFIG QUIET)
if (SoapySDR_FOUND AND UNIX)
  rfbench_add_plugin(
    soapysdr
    SOURCES
    soapysdr/soapysdr_plugin.cpp
    LIBRARIES
    SoapySDR
    nlohmann_json::nlohmann_json
    fmt::fmt
    ${CMAKE_DL_LIBS}
  )
  file(GLOB profiles CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/soapysdr/profiles/*.json)
  foreach (profile IN LISTS profiles)
    cmake_path(GET profile FILENAME name)
    set(copy ${PROJECT_BINARY_DIR}/$<CONFIG>/${CMAKE_INSTALL_LIBDIR}/rfbench/plugins/soapysdr_profiles/${name})
    add_custom_command(OUTPUT ${copy} COMMAND ${CMAKE_COMMAND} -E copy ${profile} ${copy} DEPENDS ${profile})
    list(APPEND profile_copies ${copy})
  endforeach ()
  add_custom_target(rfbench_soapysdr_profiles ALL DEPENDS ${profile_copies})
  add_dependencies(rfbench_plugin_soapysdr rfbench_soapysdr_profiles)
else ()
  message(STATUS "The SoapySDR plugin is left out: SoapySDR was not found")
endif ()
