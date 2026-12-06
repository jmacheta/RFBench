#include "rfbench/installation.hpp"

#include "rfbench_private/executable_path.hpp"

namespace rfbench {

std::expected<std::filesystem::path, std::string> gui_directory() {
  return executable_path().transform([](std::filesystem::path const &executable) {
    return (executable.parent_path() / RFBENCH_DATADIR_FROM_BINDIR / "rfbench" / "gui").lexically_normal();
  });
}

} // namespace rfbench
