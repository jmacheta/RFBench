#include "rfbench/plugin_search.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <tuple>

#include "rfbench/log.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench_private/executable_path.hpp"
#include "rfbench_private/library.hpp"

namespace rfbench {

namespace {

constexpr std::string_view module_prefix = "rfbench_plugin_";
constexpr std::string_view module_suffix = ".so";

/**
 * Reads an environment variable.
 *
 * @param name the variable
 *
 * @return its value, empty when it is unset
 */
[[nodiscard]] std::string environment(char const *name) {
  char const *const value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): the engine does not change its environment
  return value == nullptr ? std::string{} : std::string{value};
}

} // namespace

void load_plugins(std::span<std::filesystem::path const> directories) {
  for(std::filesystem::path const &directory : directories) {
    log(RFBENCH_LOG_DEBUG, "searching for plugins in " + to_utf8(directory));
    std::vector<std::filesystem::path> modules;
    std::error_code error;
    for(std::filesystem::directory_iterator entry{directory, error}; !error && entry != std::filesystem::directory_iterator{};
        entry.increment(error)) {
      std::string const name = to_utf8(entry->path().filename());
      if(name.starts_with(module_prefix) && name.ends_with(module_suffix) && entry->is_regular_file(error)) {
        modules.push_back(entry->path());
      }
    }
    std::ranges::sort(modules);
    for(std::filesystem::path const &module : modules) {
      std::ignore = load_plugin(module); // a refusal is recorded in plugin_errors
    }
  }
}

std::vector<std::filesystem::path> default_plugin_directories() {
  std::vector<std::filesystem::path> directories;
  if(auto const executable = executable_path(); executable.has_value()) {
    directories.push_back((executable->parent_path() / RFBENCH_LIBDIR_FROM_BINDIR / "rfbench" / "plugins").lexically_normal());
  } else {
    log(RFBENCH_LOG_WARNING, "the installation's plugin directory is not searched: " + executable.error());
  }
  if(std::filesystem::path const data{environment("XDG_DATA_HOME")}; data.is_absolute()) {
    directories.push_back(data / "rfbench" / "plugins");
  } else if(std::string const home = environment("HOME"); !home.empty()) {
    directories.push_back(std::filesystem::path{home} / ".local" / "share" / "rfbench" / "plugins");
  }
  return directories;
}

} // namespace rfbench
