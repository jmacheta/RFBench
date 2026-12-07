#ifndef RFBENCH_PLUGINS_HPP
#define RFBENCH_PLUGINS_HPP

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "rfbench/plugin.h"

// The engine's side of the plugin interface: loading modules, registering built-in plugins, shutting them down.

namespace rfbench {

// A registered plugin and where it came from.
struct PluginInfo {
  std::string name;
  std::string version;
  std::string origin;               // the module's path, or "built-in"
  std::vector<std::string> drivers; // the names of its drivers
};

// A registered driver; the table is owned by its plugin and valid until shutdown_plugins().
struct DriverInfo {
  std::string name;
  RfbenchDriver const *driver;
};

/**
 * Records a built-in plugin's entry point; the generated source of rfbench_link_builtin_plugins calls it before main. The plugin is
 * checked and added on the first call of any other function here.
 *
 * @param entry the plugin's entry point
 *
 * @return true, so that a static initializer can call it
 */
bool add_builtin_plugin(RfbenchPluginEntry entry) noexcept;

/**
 * Loads a plugin module: resolves its entry point for the core's ABI version, calls it and checks the description.
 *
 * @param path the module file
 *
 * @return nothing, or why the module is refused (not loadable, another ABI version, not a plugin, a bad description, a name taken)
 */
[[nodiscard]] std::expected<void, std::string> load_plugin(std::filesystem::path const &path);

/**
 * Lists the plugins.
 *
 * @return the plugins, built-in ones first, then in loading order
 */
[[nodiscard]] std::vector<PluginInfo> plugins();

/**
 * Lists the drivers of every plugin.
 *
 * @return the drivers in the order of plugins()
 */
[[nodiscard]] std::vector<DriverInfo> drivers();

/**
 * Lists every refused plugin since the program started, built-in ones included.
 *
 * @return one message per refusal, prefixed with the plugin's origin
 */
[[nodiscard]] std::vector<std::string> plugin_errors();

/**
 * Calls every plugin's shutdown, the last added first, and empties the list. The engine calls it before main returns, while every
 * module is still loaded.
 */
void shutdown_plugins();

} // namespace rfbench

#endif
