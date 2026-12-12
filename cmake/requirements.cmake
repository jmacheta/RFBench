# CPM, the language standards and the packages more than one project uses; a package one project uses is declared in
# that project's CMakeLists.txt (doc/architecture.md#project-layout).
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON: the value codec of sdk/device and the session recordings of sdk/transport
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

if (RFBENCH_TESTS)
  CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest VERSION 1.17.0 SYSTEM YES OPTIONS "gtest_force_shared_crt ON" "INSTALL_GTEST OFF")
endif ()
