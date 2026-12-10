include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# ISO C23 and C++26 without compiler extensions; target_compile_features gives each target its standard
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON: the session recordings of the transport
CPMAddPackage(NAME nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz VERSION 3.12.0 SYSTEM YES)

if (RFBENCH_TESTS)
  CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest VERSION 1.17.0 SYSTEM YES OPTIONS "gtest_force_shared_crt ON" "INSTALL_GTEST OFF")
endif ()

# argparse: the rfb command line (doc/server.md#command-line)
CPMAddPackage(NAME argparse GITHUB_REPOSITORY p-ranav/argparse GIT_TAG v3.2 SYSTEM YES)

# spdlog: the server's logging (doc/server.md#logging). The std::format backend keeps the project free of fmt.
CPMAddPackage(NAME spdlog GITHUB_REPOSITORY gabime/spdlog GIT_TAG v1.15.3 SYSTEM YES
  OPTIONS "SPDLOG_USE_STD_FORMAT ON" "SPDLOG_BUILD_SHARED OFF")

# civetweb: the server's HTTP and WebSocket layer (doc/server.md#civetweb). civetweb v1.16 asks for CMake 3.3, which
# CMake 4 refuses; this variable raises the floor for it.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
CPMAddPackage(NAME civetweb GITHUB_REPOSITORY civetweb/civetweb GIT_TAG v1.16 SYSTEM YES
  OPTIONS "CIVETWEB_ENABLE_WEBSOCKETS ON" "CIVETWEB_ENABLE_SSL OFF" "CIVETWEB_BUILD_TESTING OFF"
          "CIVETWEB_ENABLE_SERVER_EXECUTABLE OFF" "CIVETWEB_ENABLE_ASAN OFF" "BUILD_SHARED_LIBS OFF")
unset(CMAKE_POLICY_VERSION_MINIMUM)
