#ifndef RFBENCH_PLUGIN_SIM_DEVICE_HPP
#define RFBENCH_PLUGIN_SIM_DEVICE_HPP

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

// The simulated analyzer, generator and IQ receiver, and the simulated network analyzer, of doc/plugins/sim.md. It stands in for hardware in the tests of the
// server and the web UI: long sweeps, busy periods, mode changes and coerced values all behave as an instrument's would.
// The device itself is private to the plugin's sources; tests reach it through make_sim_analyzer and the Device interface.

namespace rfbench::plugins::sim {

// The address options of the simulated device (doc/plugins/sim.md).
struct SimOptions {
  std::uint64_t seed = 1;              // seed of the random source
  double speed = 1;                    // time runs this many times faster than the clock
  std::uint64_t disconnect_after = 0;  // after this many sweeps or blocks acquire returns disconnected; 0 never
  bool fail_open = false;              // the first read returns Error{Code::io_error}
  bool calibrated = false;             // sim:vna only: calibration.active is SOLT instead of None
};

/**
 * Creates the simulated device the server and the tests drive through a DeviceRunner.
 *
 * @param clock the time source for sweep and action waits; must outlive the device
 * @param options the address options of sim.md
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_analyzer(device::Clock const &clock, SimOptions const &options);

/**
 * Creates the simulated network analyzer sim:vna; only speed, seed and calibrated of the options apply.
 *
 * @param clock the time source for sweeps; must outlive the device
 * @param options the address options of sim.md
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_vna(device::Clock const &clock, SimOptions const &options);

// The driver of the sim plugin: name "sim", discover lists sim:analyzer and sim:vna, open parses the address options.
class SimDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>>
  open(std::string_view address, device::Host &host, device::Progress &progress) override;

private:
  device::SteadyClock clock; // the driver outlives its devices
};

} // namespace rfbench::plugins::sim

#endif
