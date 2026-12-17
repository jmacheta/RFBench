# CPM, the language standards and the packages more than one project uses; a package one project uses is declared in
# that project's CMakeLists.txt (doc/architecture.md#project-layout).
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON: the value codec of sdk/device and the session recordings of sdk/transport
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

# FFTs of the VNA time domain (doc/measurement.md#time-domain): pocketfft's header-only C++ version (BSD-3-Clause), single-threaded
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
