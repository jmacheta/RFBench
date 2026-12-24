#ifndef RFBENCH_PLUGIN_FILE_TEST_RECORDING_DIR_HPP
#define RFBENCH_PLUGIN_FILE_TEST_RECORDING_DIR_HPP

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

// A directory of hand-written recordings for the tests, removed with the object.
class RecordingDir {
public:
  RecordingDir()
      : path(std::filesystem::temp_directory_path() /
             ("rfbench-ut-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    std::filesystem::create_directories(path);
  }
  ~RecordingDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
  RecordingDir(RecordingDir const &) = delete;
  RecordingDir &operator=(RecordingDir const &) = delete;

  void write(std::string const &name, std::string const &meta, std::string const &data) const {
    std::ofstream{path / (name + ".sigmf-meta"), std::ios::binary} << meta;
    std::ofstream{path / (name + ".sigmf-data"), std::ios::binary} << data;
  }

  std::filesystem::path path;
};

// The bytes of values as they lie in memory, little endian.
template <class T> std::string bytes_of(std::vector<T> const &values) {
  std::string bytes(values.size() * sizeof(T), '\0');
  std::memcpy(bytes.data(), values.data(), bytes.size());
  return bytes;
}

#endif
