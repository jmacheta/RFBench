#ifndef RFBENCH_PLUGIN_SEARCH_HPP
#define RFBENCH_PLUGIN_SEARCH_HPP

#include <filesystem>
#include <span>
#include <vector>

// Where plugin modules are looked for.

namespace rfbench {

/**
 * Loads every regular file named rfbench_plugin_*.so in each directory, sorted by name within a directory, directories in
 * the given order. A missing directory is skipped; a refused module is listed by plugin_errors().
 *
 * @param directories the directories to search
 */
void load_plugins(std::span<std::filesystem::path const> directories);

/**
 * Lists the directories the engine searches: the installation's, found relative to the running executable, then the user's.
 *
 * @return the installation's plugin directory (left out when the executable's path is unknown), then
 * $XDG_DATA_HOME/rfbench/plugins, or ~/.local/share/rfbench/plugins when XDG_DATA_HOME is unset or not absolute
 */
[[nodiscard]] std::vector<std::filesystem::path> default_plugin_directories();

} // namespace rfbench

#endif
