# CPM, the language standards and the packages more than one project uses; a package one project uses is declared in
# that project's CMakeLists.txt.
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
# MSVC has no /std:c++26 and CMake therefore knows no cxx_std_26 for it: its newest mode is /std:c++latest
if (MSVC)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>)
  list(APPEND CMAKE_CXX_COMPILE_FEATURES cxx_std_26)
  # windows.h without its min/max macros and rarely used parts; std::getenv and the POSIX names are not deprecated here
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
endif ()

# JSON: the value codec of sdk/device and the session recordings of sdk/transport
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

# civetweb: the server's HTTP and WebSocket layer and the remote plugin's WebSocket client. v1.16 asks for CMake 3.3, which CMake 4 refuses; this
# variable raises the floor for it.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
CPMAddPackage(
  NAME civetweb GITHUB_REPOSITORY civetweb/civetweb GIT_TAG v1.16 SYSTEM YES
  OPTIONS "CIVETWEB_ENABLE_WEBSOCKETS ON" "CIVETWEB_ENABLE_SSL OFF" "CIVETWEB_BUILD_TESTING OFF" "CIVETWEB_ENABLE_SERVER_EXECUTABLE OFF"
          "CIVETWEB_ENABLE_ASAN OFF" "BUILD_SHARED_LIBS OFF"
)
unset(CMAKE_POLICY_VERSION_MINIMUM)
# civetweb only checks its stop flag between poll waits of SOCKET_TIMEOUT_QUANTUM (2000 ms by default, civetweb.c), so mg_stop and a client's close
# would outlast the 2 s they must stay within; a 100 ms quantum keeps them prompt.
target_compile_definitions(civetweb-c-library PRIVATE SOCKET_TIMEOUT_QUANTUM=100)
if (NOT WIN32)
  # else its threads share one static time buffer
  target_compile_definitions(civetweb-c-library PRIVATE REENTRANT_TIME)
endif ()
# a plugin module links it too
set_target_properties(civetweb-c-library PROPERTIES POSITION_INDEPENDENT_CODE ON)

# FFTs of the VNA time domain: pocketfft's header-only C++ version (BSD-3-Clause), single-threaded
CPMAddPackage(
  NAME pocketfft URL https://github.com/mreineck/pocketfft/archive/4d865cba24359b05b37da4e75aee24498c3b78e7.tar.gz
  URL_HASH SHA256=db236e44b1020dd0b415e5040ce10d8be604fefb7ce83ec0b32bc0f78975aa2f DOWNLOAD_ONLY YES
)
add_library(pocketfft INTERFACE)
# SYSTEM: a header-only package has no CPM target to mark, and its header's own warnings are not ours.
target_include_directories(pocketfft SYSTEM INTERFACE ${pocketfft_SOURCE_DIR})
target_compile_definitions(pocketfft INTERFACE POCKETFFT_NO_MULTITHREADING)

if (RFBENCH_TESTS)
  CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest VERSION 1.17.0 SYSTEM YES OPTIONS "gtest_force_shared_crt ON" "INSTALL_GTEST OFF")
endif ()
