include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON of the session recordings, of the SoapySDR profiles and, with RFBENCH_SERVER=ON, of the API
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

# Formatting of messages: fmt, compiled (one library, hidden in every binary that links it); it makes the format-heavy translation units several times
# faster to compile than the standard library formatting headers are. The static library is position independent so that plugin modules can link it.
CPMAddPackage(
  NAME fmt URL https://github.com/fmtlib/fmt/archive/refs/tags/11.2.0.tar.gz VERSION 11.2.0 SYSTEM YES OPTIONS "FMT_INSTALL OFF"
                                                                                                               "CMAKE_POSITION_INDEPENDENT_CODE ON"
)

# the frozen server and its GUI: configured only when RFBENCH_SERVER is ON
if (RFBENCH_SERVER)
  # WebSocket and HTTP of the API server: Boost.Beast over Boost.Asio, header-only; only Beast and what it needs are configured
  CPMAddPackage(
    NAME Boost VERSION 1.92.0 URL https://github.com/boostorg/boost/releases/download/boost-1.92.0/boost-1.92.0-cmake.tar.xz
    OPTIONS "BOOST_INCLUDE_LIBRARIES beast" "BOOST_CONTAINER_HEADER_ONLY ON" "BOOST_SKIP_INSTALL_RULES ON" SYSTEM YES EXCLUDE_FROM_ALL YES
  )

  # TLS of the API server and the hashes of its token store; without OpenSSL, rfb serve listens on the loopback interface only
  find_package(OpenSSL 3)
  if (NOT OpenSSL_FOUND)
    message(STATUS "OpenSSL is not found: rfb serve listens on the loopback interface only, and rfb token is unavailable")
  endif ()
endif ()

# FFTs of the spectrum from IQ: pocketfft's header-only C++ version (BSD-3-Clause), single-threaded
CPMAddPackage(
  NAME pocketfft URL https://github.com/mreineck/pocketfft/archive/4d865cba24359b05b37da4e75aee24498c3b78e7.tar.gz
  URL_HASH SHA256=db236e44b1020dd0b415e5040ce10d8be604fefb7ce83ec0b32bc0f78975aa2f DOWNLOAD_ONLY YES
)
add_library(pocketfft INTERFACE)
target_sources(pocketfft INTERFACE FILE_SET HEADERS BASE_DIRS ${pocketfft_SOURCE_DIR} FILES ${pocketfft_SOURCE_DIR}/pocketfft_hdronly.h)
target_compile_definitions(pocketfft INTERFACE POCKETFFT_NO_MULTITHREADING)
set_target_properties(pocketfft PROPERTIES SYSTEM YES)

if (RFBENCH_TESTS)
  # the dynamic CRT on MSVC: the tests pass std types across the core DLL
  CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest VERSION 1.17.0 SYSTEM YES OPTIONS "gtest_force_shared_crt ON" "INSTALL_GTEST OFF")
endif ()
