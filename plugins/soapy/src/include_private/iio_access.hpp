#ifndef RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP
#define RFBENCH_PLUGIN_SOAPY_IIO_ACCESS_HPP

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

// Samples of the AD9361's converters over libiio, for the channel the SoapyPlutoSDR module does not know. It must end before
// the IioAccess it came from.
class IioStream {
public:
  struct Impl;
  explicit IioStream(std::unique_ptr<Impl> impl);
  ~IioStream();
  IioStream(IioStream const &) = delete;
  IioStream &operator=(IioStream const &) = delete;
  IioStream(IioStream &&) = delete;
  IioStream &operator=(IioStream &&) = delete;

  /** Starts anew with buffers of this many samples; false when the device refuses. */
  [[nodiscard]] bool start(std::size_t samples) RFBENCH_PRE(samples > 0);
  void stop();
  [[nodiscard]] bool running() const;

  /**
   * One buffer per channel, CF32 with full scale 1.0 or CS16 with full scale 2048.
   *
   * @return the samples moved, or the negative errno of libiio
   */
  [[nodiscard]] long read(void *const *channels, std::size_t samples, bool cs16) RFBENCH_PRE(channels != nullptr);
  /** CF32 with full scale 1.0. */
  [[nodiscard]] long write(void const *const *channels, std::size_t samples) RFBENCH_PRE(channels != nullptr);

private:
  std::unique_ptr<Impl> impl;
};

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
  [[nodiscard]] std::optional<std::string> channel_attr_read(std::string const &device_name, std::string const &channel, std::string const &attr,
                                                             bool output = false) const;

  [[nodiscard]] bool has_channel(std::string const &device_name, std::string const &channel, bool output) const;
  // `receivers` and transmitters count from 0. Nothing when the device lacks a channel.
  [[nodiscard]] std::unique_ptr<IioStream> stream(bool output, std::vector<std::size_t> const &numbers) const;

  [[nodiscard]] bool device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) const;
  [[nodiscard]] bool channel_attr_write(std::string const &device_name, std::string const &channel, std::string const &attr, std::string const &value,
                                        bool output = false) const;

private:
  IioAccess() = default;
  struct Impl;
  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::plugins::soapy

#endif
