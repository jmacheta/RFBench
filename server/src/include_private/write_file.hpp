#ifndef RFBENCH_SERVER_WRITE_FILE_HPP
#define RFBENCH_SERVER_WRITE_FILE_HPP

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>

namespace rfbench::server {

// A letter or digit of ASCII, '-' or '_': the same in a file name of every system and in a device id.
[[nodiscard]] inline bool is_plain(char byte) {
  return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-' || byte == '_';
}

// Every other byte as `otherwise`.
[[nodiscard]] inline std::string file_safe(std::string_view text, char otherwise) {
  std::string safe{text};
  std::ranges::replace_if(safe, [](char byte) { return !is_plain(byte); }, otherwise);
  return safe;
}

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
