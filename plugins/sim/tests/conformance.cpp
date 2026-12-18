// The conformance suite on the sim plugin's two offline devices, the analyzer and the network analyzer.
// Both are in-process: no command goes to a device, so there is no call log and check 2 is opted out.

#include <memory>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::plugins::sim::make_sim_analyzer;
using rfbench::plugins::sim::make_sim_vna;
using rfbench::plugins::sim::SimOptions;

// The clock of the devices: real time, with the sweeps run 1000 times faster than it.
rfbench::device::SteadyClock const &clock() {
  static rfbench::device::SteadyClock const instance;
  return instance;
}

std::vector<Fixture> fixtures() {
  SimOptions options;
  options.speed = 1000;

  Fixture analyzer;
  analyzer.label = "sim_analyzer";
  analyzer.name = "sim";
  analyzer.module = RFBENCH_UT_MODULE_SIM;
  analyzer.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) {
    return make_sim_analyzer(clock(), options);
  };
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.running = rfbench::conformance::Running{.values = {{"continuous", rfbench::device::Value{true}}}, .action = std::nullopt};
  analyzer.safe_writes = {
      {"sweep.points", rfbench::device::Value{std::int64_t{201}}, rfbench::device::Value{std::int64_t{1}}, "the device accepts it and coerces out-of-range values"},
      {"rbw", rfbench::device::Value{10000.0}, rfbench::device::Value{1.0e12}, "the device accepts it and coerces out-of-range values"},
      {"trace[1].mode", rfbench::device::Value{std::string{"max_hold"}}, std::nullopt, "the device accepts it and coerces out-of-range values"},
      {"continuous", rfbench::device::Value{false}, std::nullopt, "the device accepts it and coerces out-of-range values"},
      {"unit.power", rfbench::device::Value{std::string{"dBmV"}}, std::nullopt, "the device accepts it and coerces out-of-range values"},
      {"ref_level", rfbench::device::Value{-30.0}, std::nullopt, "the device accepts it and coerces out-of-range values"},
  };
  analyzer.shapes_data_deviations = {{"ref_level", false, "ref_level is a display value, shapes_data no"}};
  analyzer.cancel_action = rfbench::conformance::CancelAction{.id = "self_test", .arguments = {}};
  analyzer.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"}};

  Fixture vna;
  vna.label = "sim_vna";
  vna.name = "sim";
  vna.module = RFBENCH_UT_MODULE_SIM;
  vna.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) { return make_sim_vna(clock(), options); };
  vna.x_units = {{"s_parameters", "Hz"}};
  vna.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                  {Check::stop, "cancel", "sim:vna has no cancellable action"}};

  return {analyzer, vna};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
