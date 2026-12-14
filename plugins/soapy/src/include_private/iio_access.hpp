#ifndef RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP
#define RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP

#include <memory>
#include <optional>
#include <string>

// The libiio attribute access of the soapy plugin (doc/plugins/soapy.md §6f): a context the plugin owns, reached over
// dlopen/dlsym because the build machine carries no libiio development package, opened for a plutosdr device on the
// Ethernet transport only (over USB a second context resets the pipes the SoapyPlutoSDR module's own context holds).
// Created at open, then used from the plugin's one runner thread only; no locks.

namespace rfbench::plugins::soapy {

// One libiio context and the few functions the plugin needs from it; open() resolves the functions and creates it, a
// read of an absent attribute answers nullopt and a write of it false (§6f). The destructor closes the context; the
// libiio types stay behind the pimpl, so this header names none of them.
class IioAccess {
public:
  /**
   * Opens a libiio context from `uri` and resolves the libiio functions the plugin uses.
   *
   * @param uri the libiio context URI, e.g. "ip:libre.local" (§6a)
   *
   * @return the access, or nothing when libiio cannot be loaded or the context cannot be created — the libiio-backed
   * parameters are then absent from the schema, not an error (§6f)
   */
  [[nodiscard]] static std::optional<IioAccess> open(std::string const &uri);

  ~IioAccess();
  IioAccess(IioAccess const &) = delete;
  IioAccess &operator=(IioAccess const &) = delete;
  // Movable through the pimpl's unique_ptr, so the caller can hold the access in an optional (§6f); the definitions sit
  // in iio_access.cpp, where Impl is complete.
  IioAccess(IioAccess &&);
  IioAccess &operator=(IioAccess &&);

  // Reads a device or channel attribute as text; nullopt when the attribute is absent or the read fails.
  [[nodiscard]] std::optional<std::string> device_attr_read(std::string const &device_name,
                                                            std::string const &attr) const;
  [[nodiscard]] std::optional<std::string> channel_attr_read(std::string const &device_name,
                                                             std::string const &channel, std::string const &attr) const;

  // Writes a device or channel attribute; false when the attribute is absent or the write fails.
  bool device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) const;
  bool channel_attr_write(std::string const &device_name, std::string const &channel, std::string const &attr,
                          std::string const &value) const;

private:
  IioAccess() = default;
  struct Impl;                // the libiio context and the resolved functions (iio_access.cpp)
  std::unique_ptr<Impl> impl; // the pimpl hides the libiio types from this header
};

} // namespace rfbench::plugins::soapy

#endif