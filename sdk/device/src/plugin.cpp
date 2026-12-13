#include "rfbench/device/plugin.hpp"

#include <dlfcn.h>

namespace rfbench::device {
namespace {

using Entry = PluginRecord const *(*)();

constexpr std::uint32_t host_glibcxx_release = static_cast<std::uint32_t>(_GLIBCXX_RELEASE);
constexpr std::uint32_t host_glibcxx_cxx11_abi = static_cast<std::uint32_t>(_GLIBCXX_USE_CXX11_ABI);
#ifdef _GLIBCXX_DEBUG
constexpr std::uint32_t host_glibcxx_debug = 1;
#else
constexpr std::uint32_t host_glibcxx_debug = 0;
#endif
constexpr std::uint64_t host_cplusplus = static_cast<std::uint64_t>(__cplusplus);

Error unsupported(std::filesystem::path const &path, std::string message) {
  return Error{.code = Code::unsupported, .message = path.string() + ": " + std::move(message), .id = ""};
}

// A refusal naming a record field and both values, as the checks of §9 require.
Error mismatch(std::filesystem::path const &path, std::string_view field, std::uint64_t plugin_value, std::uint64_t host_value) {
  return unsupported(path, std::string(field) + ": plugin " + std::to_string(plugin_value) + ", server " + std::to_string(host_value));
}

} // namespace

Result<std::shared_ptr<PluginLibrary>> PluginLibrary::load(std::filesystem::path const &path) {
  void *const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the loader keeps dlerror's text per thread, and no other thread loads here yet
    char const *const reason = dlerror(); // reading clears it: read once
    return std::unexpected(unsupported(path, reason != nullptr ? reason : "dlopen failed"));
  }
  auto const entry = reinterpret_cast<Entry>(dlsym(handle, "rfbench_plugin_entry")); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): dlsym returns void *, the entry point is a function
  if (entry == nullptr) {
    return std::unexpected(unsupported(path, "no rfbench_plugin_entry"));
  }
  PluginRecord const *const record = entry();
  if (record == nullptr) {
    return std::unexpected(unsupported(path, "rfbench_plugin_entry returned no record"));
  }
  // A refused module stays mapped too: a load never unloads (device_model.md §9).
  auto refuse = [&path](std::string_view field, std::uint64_t plugin_value, std::uint64_t host_value) {
    return Result<std::shared_ptr<PluginLibrary>>(std::unexpected(mismatch(path, field, plugin_value, host_value)));
  };
  if (record->abi_version != abi_version) {
    return refuse("abi_version", record->abi_version, abi_version);
  }
  if (record->glibcxx_release > host_glibcxx_release) {
    return refuse("glibcxx_release", record->glibcxx_release, host_glibcxx_release);
  }
  if (record->glibcxx_cxx11_abi != host_glibcxx_cxx11_abi) {
    return refuse("glibcxx_cxx11_abi", record->glibcxx_cxx11_abi, host_glibcxx_cxx11_abi);
  }
  if (record->glibcxx_debug != host_glibcxx_debug) {
    return refuse("glibcxx_debug", record->glibcxx_debug, host_glibcxx_debug);
  }
  if (record->cplusplus != host_cplusplus) {
    return refuse("cplusplus", record->cplusplus, host_cplusplus);
  }
  if (record->create == nullptr || record->destroy == nullptr) {
    return std::unexpected(unsupported(path, "the record has no create or destroy"));
  }
  Driver *const driver = record->create();
  if (driver == nullptr) {
    return std::unexpected(unsupported(path, "create returned no driver"));
  }
  return std::shared_ptr<PluginLibrary>(new PluginLibrary(handle, driver, record->destroy));
}

PluginLibrary::PluginLibrary(void *handle, Driver *driver, void (*destroy)(Driver *))
    : handle(handle), plugin_driver(driver, destroy) {}

PluginLibrary::~PluginLibrary() {
  plugin_driver.reset(); // the module's own destroy(); handle is never dlclose'd: the code must outlive what it made
}

Driver &PluginLibrary::driver() const {
  return *plugin_driver;
}

} // namespace rfbench::device
