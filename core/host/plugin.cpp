#include "rfbench/plugins.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include "rfbench/log.hpp"
#include "rfbench_private/library.hpp"

namespace rfbench {

namespace {

constexpr std::string_view built_in = "built-in";

// The fields of RfbenchPlugin this core reads: a plugin's struct_size must cover them.
constexpr std::size_t known_plugin_size = offsetof(RfbenchPlugin, shutdown) + sizeof(RfbenchPlugin::shutdown);

// The fields of RfbenchDriver this core reads: a driver's struct_size must cover them.
constexpr std::size_t known_driver_size = offsetof(RfbenchDriver, open) + sizeof(RfbenchDriver::open);

struct Entry {
  std::string name;
  std::string origin;
  RfbenchPlugin const *plugin;
};

struct Registry {
  std::mutex load_mutex; // serializes loads and plugin entry points; the entry points run under it and outside mutex
  std::mutex mutex;
  std::vector<RfbenchPluginEntry> builtin;
  std::vector<Entry> entries;
  std::vector<std::string> errors;
};

/**
 * Returns the process-wide registry, created on first use because built-in plugins are recorded before main. It is never destroyed, so
 * that static destructors cannot reach plugins of unloaded modules.
 *
 * @return the registry
 */
[[nodiscard]] Registry &registry() {
  static auto *const instance = new Registry; // NOLINT(cppcoreguidelines-owning-memory): deliberately never deleted
  return *instance;
}

// What an entry point returned and the last error or warning it logged.
struct EntryResult {
  RfbenchPlugin const *plugin;
  std::string problem;
};

// What the host of an entry point needs: where the plugin comes from, and the last error or warning it logged. A plugin may log from
// several threads during its entry point.
struct HostContext {
  std::string const &origin;
  std::mutex mutex;
  std::string problem;
};

/**
 * Calls a plugin's entry point with a host that forwards every message to the core's logger, prefixed with the origin, and keeps
 * the last error or warning.
 *
 * @param entry the entry point
 * @param origin the module's path, or "built-in"
 *
 * @return the description it returned and the last message it logged at error or warning level
 */
EntryResult call_entry(RfbenchPluginEntry entry, std::string const &origin) {
  HostContext context{.origin = origin, .mutex = {}, .problem = {}};
  RfbenchHost const host{.struct_size = sizeof(RfbenchHost),
                         .reserved0 = 0,
                         .context = &context,
                         .log =
                             [](void *self, RfbenchLogLevel level, char const *message) noexcept {
                               try { // a C caller must not see an exception
                                 auto &host_context = *static_cast<HostContext *>(self);
                                 if(message == nullptr) {
                                   return;
                                 }
                                 log(level, host_context.origin + ": " + message);
                                 if(level >= RFBENCH_LOG_WARNING) {
                                   std::scoped_lock const lock{host_context.mutex};
                                   host_context.problem.assign(message);
                                 }
                               } catch(...) {
                               }
                             },
                         .event = nullptr};
  RfbenchPlugin const *const plugin = entry(&host);
  std::scoped_lock const lock{context.mutex};
  return {plugin, std::move(context.problem)};
}

/**
 * Checks a plugin's drivers against the registered ones and each other.
 *
 * @param reg the registry
 * @param plugin the description, whose header fields are already checked
 *
 * @return why the drivers are refused, or an empty string
 */
std::string check_drivers(Registry const &reg, RfbenchPlugin const &plugin) {
  if(plugin.driver_count > 0 && plugin.drivers == nullptr) {
    return "the description has a driver count but no drivers";
  }
  auto taken = [&](std::string_view name, std::size_t before) {
    for(Entry const &entry : reg.entries) {
      for(std::uint32_t i = 0; i < entry.plugin->driver_count; ++i) {
        if(name == entry.plugin->drivers[i]->name) {
          return true;
        }
      }
    }
    return std::ranges::any_of(std::span{plugin.drivers, before}, [&](RfbenchDriver const *other) { return name == other->name; });
  };
  for(std::uint32_t i = 0; i < plugin.driver_count; ++i) {
    RfbenchDriver const *const driver = plugin.drivers[i];
    if(driver == nullptr || driver->struct_size < known_driver_size) {
      return "driver " + std::to_string(i) + " is missing or too small";
    }
    std::string_view const name = driver->name == nullptr ? std::string_view{} : std::string_view{driver->name};
    if(name.empty() || name.contains(':')) {
      return "driver " + std::to_string(i) + " has no name or a name with ':'";
    }
    if(constexpr std::uint32_t known_flags = RFBENCH_DRIVER_ISOLATE | RFBENCH_DRIVER_ONE_DEVICE_PER_PROCESS; (driver->flags & ~known_flags) != 0) {
      return "driver " + std::string{name} + " has flags this core does not know";
    }
    if(driver->discover == nullptr || driver->open == nullptr) {
      return "driver " + std::string{name} + " lacks discover or open";
    }
    if(taken(name, i)) {
      return "driver " + std::string{name} + " is already registered";
    }
  }
  return {};
}

/**
 * Checks a plugin's description and adds it, or records why it is refused. The caller holds mutex.
 *
 * @param reg the registry
 * @param result what the entry point returned and logged
 * @param origin the module's path, or "built-in"
 *
 * @return nothing, or the refusal, which is also recorded
 */
std::expected<void, std::string> add(Registry &reg, EntryResult const &result, std::string const &origin) {
  RfbenchPlugin const *const plugin = result.plugin;
  std::string error;
  if(plugin == nullptr) {
    error = "the entry point returned no description";
    if(!result.problem.empty()) {
      error += ": " + result.problem;
    }
  } else if(plugin->abi_version != RFBENCH_PLUGIN_ABI_VERSION) {
    error =
        "the description is for plugin ABI " + std::to_string(plugin->abi_version) + ", the core is " + std::to_string(RFBENCH_PLUGIN_ABI_VERSION);
  } else if(plugin->struct_size < known_plugin_size) {
    error = "the description is too small (" + std::to_string(plugin->struct_size) + " bytes)";
  } else if(plugin->name == nullptr || *plugin->name == '\0' || plugin->version == nullptr) {
    error = "the description has no name or no version";
  } else if(auto const same = std::ranges::find(reg.entries, std::string_view{plugin->name}, &Entry::name); same != reg.entries.end()) {
    error = "plugin " + same->name + " is already registered by " + same->origin;
  } else {
    error = check_drivers(reg, *plugin);
  }
  if(!error.empty()) {
    reg.errors.push_back(origin + ": " + error);
    return std::unexpected(reg.errors.back());
  }
  reg.entries.push_back({.name = plugin->name, .origin = origin, .plugin = plugin});
  return {};
}

/**
 * Adds a plugin under the registry's mutex, and when its description is refused, calls its shutdown outside the mutex if the description is
 * of this core's ABI and large enough to have one. The caller holds load_mutex.
 *
 * @param reg the registry
 * @param result what the entry point returned and logged
 * @param origin the module's path, or "built-in"
 *
 * @return nothing, or the refusal, which is also recorded
 */
std::expected<void, std::string> add_and_clean_up(Registry &reg, EntryResult const &result, std::string const &origin) {
  std::expected<void, std::string> added;
  {
    std::scoped_lock const lock{reg.mutex};
    added = add(reg, result, origin);
  }
  RfbenchPlugin const *const plugin = result.plugin;
  if(!added.has_value() && plugin != nullptr && plugin->abi_version == RFBENCH_PLUGIN_ABI_VERSION && plugin->struct_size >= known_plugin_size &&
     plugin->shutdown != nullptr) {
    plugin->shutdown();
  }
  return added;
}

/**
 * Adds the built-in plugins recorded so far. The caller holds load_mutex and not mutex: the entry points run unlocked.
 *
 * @param reg the registry
 */
void add_builtins(Registry &reg) {
  std::vector<RfbenchPluginEntry> entries;
  {
    std::scoped_lock const lock{reg.mutex};
    entries.swap(reg.builtin);
  }
  for(RfbenchPluginEntry const entry : entries) {
    EntryResult const result = call_entry(entry, std::string{built_in});
    std::ignore = add_and_clean_up(reg, result, std::string{built_in}); // a refusal is recorded in errors
  }
}

} // namespace

bool add_builtin_plugin(RfbenchPluginEntry entry) noexcept {
  try { // this runs in a static initializer, where an exception would end the program
    Registry &reg = registry();
    std::scoped_lock const lock{reg.mutex};
    reg.builtin.push_back(entry);
  } catch(...) { // out of memory before main: the plugin is not recorded
  }
  return true;
}

std::expected<void, std::string> load_plugin(std::filesystem::path const &path) {
  Registry &reg = registry();
  std::scoped_lock const load_lock{reg.load_mutex};
  add_builtins(reg); // built-in plugins come first
  std::string const origin = to_utf8(path);
  auto refuse = [&](std::string const &error) -> std::expected<void, std::string> {
    std::scoped_lock const lock{reg.mutex};
    reg.errors.push_back(origin + ": " + error);
    return std::unexpected(reg.errors.back());
  };
  std::expected<LibraryHandle, std::string> const handle = open_library(path);
  if(!handle.has_value()) {
    return refuse(handle.error());
  }
  auto const entry = reinterpret_cast<RfbenchPluginEntry>(find_symbol(handle.value(), RFBENCH_PLUGIN_ENTRY_NAME));
  if(entry == nullptr) {
    using AbiVersion = std::uint32_t (*)();
    auto const abi_version = reinterpret_cast<AbiVersion>(find_symbol(handle.value(), RFBENCH_PLUGIN_ABI_VERSION_NAME));
    if(abi_version == nullptr) {
      return refuse("not an RFBench plugin");
    }
    return refuse("built for plugin ABI " + std::to_string(abi_version()) + ", the core is " + std::to_string(RFBENCH_PLUGIN_ABI_VERSION));
  }
  EntryResult const result = call_entry(entry, origin);
  return add_and_clean_up(reg, result, origin);
}

std::vector<PluginInfo> plugins() {
  Registry &reg = registry();
  std::scoped_lock const load_lock{reg.load_mutex};
  add_builtins(reg);
  std::scoped_lock const lock{reg.mutex};
  std::vector<PluginInfo> infos;
  for(Entry const &entry : reg.entries) {
    PluginInfo info{.name = entry.name, .version = entry.plugin->version, .origin = entry.origin, .drivers = {}};
    for(std::uint32_t i = 0; i < entry.plugin->driver_count; ++i) {
      info.drivers.emplace_back(entry.plugin->drivers[i]->name);
    }
    infos.push_back(std::move(info));
  }
  return infos;
}

std::vector<DriverInfo> drivers() {
  Registry &reg = registry();
  std::scoped_lock const load_lock{reg.load_mutex};
  add_builtins(reg);
  std::scoped_lock const lock{reg.mutex};
  std::vector<DriverInfo> infos;
  for(Entry const &entry : reg.entries) {
    for(std::uint32_t i = 0; i < entry.plugin->driver_count; ++i) {
      infos.push_back({.name = entry.plugin->drivers[i]->name, .driver = entry.plugin->drivers[i]});
    }
  }
  return infos;
}

std::vector<std::string> plugin_errors() {
  Registry &reg = registry();
  std::scoped_lock const load_lock{reg.load_mutex};
  add_builtins(reg);
  std::scoped_lock const lock{reg.mutex};
  return reg.errors;
}

void shutdown_plugins() {
  Registry &reg = registry();
  std::scoped_lock const load_lock{reg.load_mutex};
  std::vector<Entry> entries;
  {
    std::scoped_lock const lock{reg.mutex};
    entries.swap(reg.entries);
  }
  for(auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
    if(entry->plugin->shutdown != nullptr) {
      entry->plugin->shutdown();
    }
  }
}

} // namespace rfbench
