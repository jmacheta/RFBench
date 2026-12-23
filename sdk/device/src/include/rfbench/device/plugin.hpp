#ifndef RFBENCH_DEVICE_PLUGIN_HPP
#define RFBENCH_DEVICE_PLUGIN_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "rfbench/device/device.hpp"

// The plugin module interface: a shared library rfbench_plugin_<name>.so (.dll) with one exported entry point, checked against
// the server before its driver is used.

namespace rfbench::device {

// The version of these types; the server refuses a module built against another one.
inline constexpr std::uint32_t abi_version = 1;

// The standard library a module and the server are built with, and the export of the module's entry point.
#ifdef _MSVC_STL_VERSION
#  define RFBENCH_PLUGIN_GLIBCXX_RELEASE _MSVC_STL_VERSION
#  define RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI 0
#  define RFBENCH_PLUGIN_GLIBCXX_DEBUG _ITERATOR_DEBUG_LEVEL
#  define RFBENCH_PLUGIN_EXPORT __declspec(dllexport)
#else
#  define RFBENCH_PLUGIN_GLIBCXX_RELEASE _GLIBCXX_RELEASE
#  define RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI _GLIBCXX_USE_CXX11_ABI
#  ifdef _GLIBCXX_DEBUG
#    define RFBENCH_PLUGIN_GLIBCXX_DEBUG 1
#  else
#    define RFBENCH_PLUGIN_GLIBCXX_DEBUG 0
#  endif
#  define RFBENCH_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

// What rfbench_plugin_entry() returns; fields are only appended, abi_version stays first. With MSVC's library the
// glibcxx fields carry _MSVC_STL_VERSION, 0 and _ITERATOR_DEBUG_LEVEL.
struct PluginRecord {
  std::uint32_t abi_version;       // rfbench::device::abi_version
  std::uint32_t glibcxx_release;   // _GLIBCXX_RELEASE
  std::uint32_t glibcxx_cxx11_abi; // _GLIBCXX_USE_CXX11_ABI
  std::uint32_t glibcxx_debug;     // 1 when _GLIBCXX_DEBUG is defined
  std::uint64_t cplusplus;         // __cplusplus
  Driver *(*create)();             // new driver; the server owns it
  void (*destroy)(Driver *);       // deletes a driver made by create
};

// Defines rfbench_plugin_entry() in one source file of the plugin, with the record of DriverType.
#define RFBENCH_PLUGIN(DriverType)                                                                                              \
  extern "C" RFBENCH_PLUGIN_EXPORT ::rfbench::device::PluginRecord const *rfbench_plugin_entry()                                \
  {                                                                                                                             \
    static ::rfbench::device::PluginRecord const record{                                                                        \
        ::rfbench::device::abi_version,                                                                                         \
        static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_RELEASE),                                                             \
        static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI),                                                           \
        static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_DEBUG),                                                               \
        static_cast<std::uint64_t>(__cplusplus),                                                                                \
        +[]() -> ::rfbench::device::Driver * { return new DriverType; },                                                        \
        +[](::rfbench::device::Driver *driver) { delete driver; }};                                                             \
    return &record;                                                                                                             \
  }

// A loaded plugin module and its driver. The module is never unloaded: every object it made may outlive the loader that
// opened it, and this keeps its code alive.
class PluginLibrary {
public:
  /**
   * Loads a module with dlopen(RTLD_NOW | RTLD_LOCAL), on Windows LoadLibraryExW, and checks its record: abi_version equal, glibcxx_release not newer
   * than the server's, glibcxx_cxx11_abi, glibcxx_debug and cplusplus equal, then creates its driver once.
   *
   * @param path the module file, e.g. ".../plugins/rfbench_plugin_tinysa.so"
   *
   * @return the library, or Code::unsupported naming the refused field and both values
   */
  [[nodiscard]] static Result<std::shared_ptr<PluginLibrary>> load(std::filesystem::path const &path);

  /**
   * A library around a driver that no module was loaded for: one that runs its module in another process.
   *
   * @param driver the driver
   *
   * @return the library that owns it
   */
  [[nodiscard]] static std::shared_ptr<PluginLibrary> adopt(std::unique_ptr<Driver> driver);

  // The driver, created when the module loaded and destroyed with this object.
  [[nodiscard]] Driver &driver() const;

  PluginLibrary(PluginLibrary const &) = delete;
  PluginLibrary &operator=(PluginLibrary const &) = delete;
  PluginLibrary(PluginLibrary &&) = delete;
  PluginLibrary &operator=(PluginLibrary &&) = delete;
  ~PluginLibrary();

private:
  PluginLibrary(void *handle, Driver *driver, void (*destroy)(Driver *));

  void *handle; // kept until the process ends; never dlclose'd
  std::unique_ptr<Driver, void (*)(Driver *)> plugin_driver;
};

} // namespace rfbench::device

#endif
