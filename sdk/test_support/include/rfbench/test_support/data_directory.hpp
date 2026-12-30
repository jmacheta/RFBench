#ifndef RFBENCH_TEST_SUPPORT_DATA_DIRECTORY_HPP
#define RFBENCH_TEST_SUPPORT_DATA_DIRECTORY_HPP

#include <filesystem>
#include <random>
#include <string>
#include <system_error>

#include "rfbench/test_support/posix.hpp"

namespace rfbench::test_support {

/** A temporary XDG_DATA_HOME of its own, removed at the end; make it before anything that starts a thread. */
class DataDirectory {
public:
  DataDirectory() : path(std::filesystem::temp_directory_path() / ("rfbench_data_" + std::to_string(std::random_device{}()))) {
    std::filesystem::create_directories(path);
    setenv("XDG_DATA_HOME", path.string().c_str(), 1); // NOLINT(concurrency-mt-unsafe,misc-include-cleaner): no other thread runs yet
  }
  ~DataDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
  DataDirectory(DataDirectory const &) = delete;
  DataDirectory &operator=(DataDirectory const &) = delete;
  DataDirectory(DataDirectory &&) = delete;
  DataDirectory &operator=(DataDirectory &&) = delete;

  std::filesystem::path const path;
};

} // namespace rfbench::test_support

#endif
