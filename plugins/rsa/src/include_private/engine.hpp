#ifndef RFBENCH_PLUGIN_RSA_ENGINE_HPP
#define RFBENCH_PLUGIN_RSA_ENGINE_HPP

#include <optional>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace rfbench::plugins::rsa {

// What the hardware is doing. A call is made only when it changes that; a failed one leaves the state as it was.
struct Engine {
  std::optional<bool> spectrum; // the spectrum measurement; unknown after the open
  bool running = false;
  bool streaming = false; // the IQ stream
  bool dpx = false;

  // The library's status. It aborts the process on IQ with the spectrum measurement on.
  [[nodiscard]] int set_spectrum(Api const &api, bool enable);
  [[nodiscard]] device::Result<void> run(Api const &api);
  /** The device keeps running. */
  [[nodiscard]] device::Result<void> stop_stream(Api const &api);
  /** The DPX or the IQ stream first, then the run; `armed` stops it for a pending acquisition. */
  [[nodiscard]] device::Result<void> stop(Api const &api, bool armed);
  /** For the close: every stop call, whatever fails. */
  void abandon(Api const &api) const;
};

} // namespace rfbench::plugins::rsa

#endif
