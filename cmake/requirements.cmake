include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON: the session recordings of the transport
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

if (RFBENCH_TESTS)
  CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest VERSION 1.17.0 SYSTEM YES OPTIONS "gtest_force_shared_crt ON" "INSTALL_GTEST OFF")
endif ()
