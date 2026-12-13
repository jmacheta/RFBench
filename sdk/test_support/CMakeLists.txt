# The test support shared by the plugins' hardware tests (doc/development/hardware_bench.md): the tier and RF-setup
# checks of plan P5h2. A header-only interface library; its own unit tests exercise the environment parsing.
project(rfbench_test_support LANGUAGES CXX)

add_library(rfbench_test_support INTERFACE)
target_include_directories(rfbench_test_support INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(rfbench_test_support INTERFACE cxx_std_26)

if (RFBENCH_TESTS AND UNIX)
  add_executable(rfbench_ut_hw_tiers tests/ut_hw_tiers.cpp)
  target_link_libraries(rfbench_ut_hw_tiers PRIVATE rfbench_test_support GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_hw_tiers)
endif ()