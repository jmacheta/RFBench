#ifndef RFBENCH_PLUGIN_RSA_ENGINE_HPP
#define RFBENCH_PLUGIN_RSA_ENGINE_HPP

#include <optional>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace rfbench::plugins::rsa {

// What the hardware is doing. A call is made only when it changes that; a failed one leaves the state as it was.
class Engine {
public:
  [[nodiscard]] bool is_running() const { return running; }
  [[nodiscard]] bool is_streaming() const { return streaming; }
  [[nodiscard]] bool is_dpx() const { return dpx; }
  /** A preset may have switched the spectrum measurement: the next set_spectrum calls. */
  void forget_spectrum() { spectrum.reset(); }

  // The library's status. It aborts the process on IQ with the spectrum measurement on.
  [[nodiscard]] int set_spectrum(Api const &api, bool enable);
  [[nodiscard]] device::Result<void> run(Api const &api);
  /** Runs the device and starts the IQ stream, if it is not on. */
  [[nodiscard]] device::Result<void> start_stream(Api const &api);
  /** Of a configured DPX; the run is the caller's. */
  [[nodiscard]] device::Result<void> start_dpx(Api const &api);
  /** The device keeps running. */
  [[nodiscard]] device::Result<void> stop_stream(Api const &api);
  /** The DPX or the IQ stream first, then the run. */
  [[nodiscard]] device::Result<void> stop(Api const &api);
  /** For the close: every stop call, whatever fails. */
  void abandon(Api const &api) const;

private:
  std::optional<bool> spectrum; // the spectrum measurement; unknown after the open
  bool running = false;
  bool streaming = false; // the IQ stream
  bool dpx = false;
};

} // namespace rfbench::plugins::rsa

#endif
