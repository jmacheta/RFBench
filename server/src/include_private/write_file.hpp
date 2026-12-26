#ifndef RFBENCH_SERVER_WRITE_FILE_HPP
#define RFBENCH_SERVER_WRITE_FILE_HPP

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>

namespace rfbench::server {

// Written beside and renamed over: after a failure the old file is still there.
[[nodiscard]] inline bool write_file(std::filesystem::path const &path, std::string const &text) {
  auto beside = path;
  beside += ".tmp";
  std::error_code failed;
  {
    std::ofstream file{beside, std::ios::binary | std::ios::trunc};
    file << text;
    file.close();
    if(file.fail()) {
      std::filesystem::remove(beside, failed);
      return false;
    }
  }
  std::filesystem::rename(beside, path, failed);
  return !failed;
}

} // namespace rfbench::server

#endif
