#include "rfbench_private/executable_path.hpp"

#include <system_error>

namespace rfbench {

std::expected<std::filesystem::path, std::string> executable_path() {
  std::error_code error;
  std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", error);
  if(error) {
    return std::unexpected("/proc/self/exe: " + error.message());
  }
  return path;
}

} // namespace rfbench
