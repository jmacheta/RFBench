#include "rfbench/device/plugin.hpp"

#ifdef _WIN32
#  include <windows.h>

#  include <system_error>
#else
#  include <dlfcn.h>
#endif

namespace rfbench::device {
namespace {

using Entry = PluginRecord const *(*)();

constexpr std::uint32_t host_glibcxx_release = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_RELEASE);
constexpr std::uint32_t host_glibcxx_cxx11_abi = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI);
constexpr std::uint32_t host_glibcxx_debug = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_DEBUG);
constexpr std::uint64_t host_cplusplus = static_cast<std::uint64_t>(__cplusplus);

Error unsupported(std::filesystem::path const &path, std::string message) {
  return Error{.code = Code::unsupported, .message = path.string() + ": " + std::move(message), .id = ""};
}

// A refusal naming a record field and both values, as the checks require.
Error mismatch(std::filesystem::path const &path, std::string_view field, std::uint64_t plugin_value, std::uint64_t host_value) {
  return unsupported(path, std::string(field) + ": plugin " + std::to_string(plugin_value) + ", server " + std::to_string(host_value));
}

// The module's entry point; the module stays mapped.
Result<std::pair<void *, Entry>> open_module(std::filesystem::path const &path) {
#ifdef _WIN32
  // the module's own directory and the default ones hold the libraries it needs
  HMODULE const handle = LoadLibraryExW(std::filesystem::absolute(path).c_str(), nullptr,
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (handle == nullptr) {
    return std::unexpected(unsupported(path, std::system_category().message(static_cast<int>(GetLastError()))));
  }
  auto const entry = reinterpret_cast<Entry>(GetProcAddress(handle, "rfbench_plugin_entry")); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns FARPROC
#else
  void *const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the loader keeps dlerror's text per thread, and no other thread loads here yet
    char const *const reason = dlerror(); // reading clears it: read once
    return std::unexpected(unsupported(path, reason != nullptr ? reason : "dlopen failed"));
  }
  auto const entry = reinterpret_cast<Entry>(dlsym(handle, "rfbench_plugin_entry")); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): dlsym returns void *, the entry point is a function
#endif
  if (entry == nullptr) {
    return std::unexpected(unsupported(path, "no rfbench_plugin_entry"));
  }
  return std::pair{static_cast<void *>(handle), entry};
}

} // namespace

Result<std::shared_ptr<PluginLibrary>> PluginLibrary::load(std::filesystem::path const &path) {
  auto const module = open_module(path);
  if (!module.has_value()) {
    return std::unexpected(module.error());
  }
  auto const [handle, entry] = *module;
  PluginRecord const *const record = entry();
  if (record == nullptr) {
    return std::unexpected(unsupported(path, "rfbench_plugin_entry returned no record"));
  }
  // A refused module stays mapped too: a load never unloads.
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

std::shared_ptr<PluginLibrary> PluginLibrary::adopt(std::unique_ptr<Driver> driver) {
  return std::shared_ptr<PluginLibrary>(
      new PluginLibrary(nullptr, driver.release(), [](Driver *owned) { delete owned; })); // NOLINT(cppcoreguidelines-owning-memory): the pair of the release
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
