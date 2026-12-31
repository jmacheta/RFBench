#ifndef RFBENCH_PLUGIN_SIM_DEVICE_HPP
#define RFBENCH_PLUGIN_SIM_DEVICE_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

// The simulated analyzer, generator and IQ receiver, and the simulated network analyzer. It stands in for hardware in
// the tests of the server and the web UI: long sweeps, busy periods, mode changes and coerced values all behave as an
// instrument's would. The device itself is private to the plugin's sources; tests reach it through make_sim_analyzer
// and the Device interface.

namespace rfbench::plugins::sim {

// The address options of the simulated device.
struct SimOptions {
  std::uint64_t seed = 1;             // seed of the random source
  double speed = 1;                   // time runs this many times faster than the clock
  std::uint64_t disconnect_after = 0; // after this many sweeps or blocks acquire returns disconnected; 0 never
  bool fail_open = false;             // the first read returns Error{Code::io_error}
  bool calibrated = false;            // sim:vna only: calibration.active is SOLT instead of None
  // sim:vna only: the sim:ecal port each VNA port is cabled to through an error box, one digit per VNA port, 0: none.
  // Without it the VNA sees the filter directly.
  std::string ecal;
  bool incomplete = false;        // sim:vna only: every frame says complete false
  double clock_offset_s = 0;      // sim:vna only: the frame times are this far off, as another machine's clock
  bool unstable = false;          // sim:ecal only: the temperature is not stable
  std::uint64_t fail_write = 0;   // sim:ecal only: this write (from 1) returns Error{Code::io_error}; 0 never
  std::uint64_t reject_write = 0; // sim:analyzer only: every entry of this write (from 1) is rejected; 0 never
  // sim:analyzer only: the iq mode receives what a sim:analyzer in generator mode sends, through 20 dB of cable, and
  // has an antenna choice and gains.
  bool cable = false;
  // sim:analyzer only: closing it leaves its generator's signal on the cable, as an instrument would.
  bool keep_output = false;
  // sim:ecal only: the standards also have `zero<port>`, a through of no length, and `line<port>`, one of 100 ps.
  bool line = false;
  bool two_receivers = false; // sim:analyzer only: the IQ stream carries two channels, the second 6 dB weaker
};

/**
 * Creates the simulated device the server and the tests drive through a DeviceRunner.
 *
 * @param clock the time source for sweep and action waits; must outlive the device
 * @param options the address options of the simulated device
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_analyzer(device::Clock const &clock, SimOptions const &options);

/**
 * Creates the simulated electronic calibration module sim:ecal, four ports. Its switches are one state for the whole
 * process, which a sim:vna with the `ecal` option measures through its error box; with every cabled port `none` that VNA
 * measures the filter.
 *
 * @param options the address options of the simulated device
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_ecal(SimOptions const &options);

/**
 * Creates the simulated network analyzer sim:vna; speed, seed, calibrated, ecal, incomplete and disconnect_after apply.
 *
 * @param clock the time source for sweeps; must outlive the device
 * @param options the address options of the simulated device
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_vna(device::Clock const &clock, SimOptions const &options);

/**
 * Creates the simulated measuring receiver sim:receiver; speed and seed apply.
 *
 * @param clock the time source for scans and readings; must outlive the device
 * @param options the address options of the simulated device
 *
 * @return the device
 */
[[nodiscard]] std::unique_ptr<device::Device> make_sim_receiver(device::Clock const &clock, SimOptions const &options);

// The driver of the sim plugin: name "sim", discover lists sim:analyzer, sim:vna and sim:receiver, open parses the address options.
class SimDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;

private:
  device::SteadyClock clock; // the driver outlives its devices
};

} // namespace rfbench::plugins::sim

#endif
