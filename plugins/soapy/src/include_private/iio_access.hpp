#ifndef RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP
#define RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP

#include <memory>
#include <optional>
#include <string>

namespace rfbench::plugins::soapy {

// Only for the Ethernet transport: over USB a second context resets the pipes SoapyPlutoSDR's own context holds.
// Used from the runner's one thread.
class IioAccess {
public:
  /** Nothing when libiio cannot be loaded or `uri` cannot be opened. */
  [[nodiscard]] static std::optional<IioAccess> open(std::string const &uri);

  ~IioAccess();
  IioAccess(IioAccess const &) = delete;
  IioAccess &operator=(IioAccess const &) = delete;
  IioAccess(IioAccess &&);
  IioAccess &operator=(IioAccess &&);

  // nullopt when the attribute is absent or the read fails.
  [[nodiscard]] std::optional<std::string> device_attr_read(std::string const &device_name, std::string const &attr) const;
  [[nodiscard]] std::optional<std::string> channel_attr_read(std::string const &device_name, std::string const &channel,
                                                             std::string const &attr) const;

  bool device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) const;
  bool channel_attr_write(std::string const &device_name, std::string const &channel, std::string const &attr, std::string const &value) const;

private:
  IioAccess() = default;
  struct Impl;
  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::plugins::soapy

#endif
