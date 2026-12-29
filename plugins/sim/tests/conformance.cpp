// The devices are in the process: there is no call log, so check 2 is opted out.

#include <memory>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::plugins::sim::make_sim_analyzer;
using rfbench::plugins::sim::make_sim_ecal;
using rfbench::plugins::sim::make_sim_receiver;
using rfbench::plugins::sim::make_sim_vna;
using rfbench::plugins::sim::SimOptions;

// Real time, with the sweeps run 1000 times faster.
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
  analyzer.golden = "sim";
  analyzer.module = RFBENCH_UT_MODULE_SIM;
  analyzer.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) { return make_sim_analyzer(clock(), options); };
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.running = rfbench::conformance::Running{.values = {{"continuous", rfbench::device::Value{true}}}, .action = std::nullopt};
  analyzer.safe_writes = {
      {"sweep.points", rfbench::device::Value{std::int64_t{201}}, rfbench::device::Value{std::int64_t{1}},
       "the device accepts it and coerces out-of-range values"},
      {"rbw", rfbench::device::Value{10000.0}, rfbench::device::Value{1.0e12}, "the device accepts it and coerces out-of-range values"},
      {"trace[1].mode", rfbench::device::Value{std::string{"max_hold"}}, std::nullopt, "an in-range write the device accepts"},
      {"continuous", rfbench::device::Value{false}, std::nullopt, "an in-range write the device accepts"},
      {"unit.power", rfbench::device::Value{std::string{"dBmV"}}, std::nullopt, "an in-range write the device accepts"},
      {"ref_level", rfbench::device::Value{-30.0}, std::nullopt, "an in-range write the device accepts"},
  };
  analyzer.shapes_data_deviations = {{"ref_level", false, "ref_level is a display value, shapes_data no"}};
  analyzer.cancel_action = rfbench::conformance::CancelAction{.id = "self_test", .arguments = {}};
  analyzer.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"}};

  Fixture vna;
  vna.label = "sim_vna";
  vna.name = "sim";
  vna.golden = "sim_vna";
  vna.module = RFBENCH_UT_MODULE_SIM;
  vna.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) { return make_sim_vna(clock(), options); };
  vna.x_units = {{"s_parameters", "Hz"}};
  vna.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                  {Check::stop, "cancel", "sim:vna has no cancellable action"}};

  Fixture iq_mode;
  iq_mode.label = "sim_iq";
  iq_mode.name = "sim";
  iq_mode.module = RFBENCH_UT_MODULE_SIM;
  iq_mode.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &progress) {
    auto device = make_sim_analyzer(clock(), options);
    EXPECT_TRUE(device->write({{"mode", rfbench::device::Value{std::string{"iq"}}}}, progress).has_value());
    return rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>{std::move(device)};
  };
  iq_mode.x_units = {{"rx", "s"}};
  iq_mode.settings_sequence = 2;
  iq_mode.safe_writes = {
      {"iq.center", rfbench::device::Value{200.0e6}, rfbench::device::Value{1.0e18}, "the device accepts it and coerces out-of-range values"},
      {"iq.sample_rate", rfbench::device::Value{2.0e6}, std::nullopt, "an in-range write the device accepts"},
  };
  iq_mode.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                      {Check::stop, "cancel", "covered by sim_analyzer"}};

  Fixture cabled = iq_mode; // the receiver with gains and an antenna choice
  cabled.label = "sim_iq_cable";
  cabled.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &progress) {
    SimOptions with = options;
    with.cable = true;
    auto device = make_sim_analyzer(clock(), with);
    EXPECT_TRUE(device->write({{"mode", rfbench::device::Value{std::string{"iq"}}}}, progress).has_value());
    return rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>{std::move(device)};
  };

  Fixture dpx_mode = iq_mode;
  dpx_mode.label = "sim_dpx";
  dpx_mode.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &progress) {
    auto device = make_sim_analyzer(clock(), options);
    EXPECT_TRUE(device->write({{"mode", rfbench::device::Value{std::string{"dpx"}}}}, progress).has_value());
    return rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>{std::move(device)};
  };
  dpx_mode.x_units = {{"spectrum", "Hz"}, {"persistence", "Hz"}, {"spectrogram", "Hz"}};
  dpx_mode.safe_writes = {{"sweep.span", rfbench::device::Value{10.0e6}, std::nullopt, "an in-range write the device accepts"}};

  Fixture ecal;
  ecal.label = "sim_ecal";
  ecal.name = "sim";
  ecal.golden = "sim_ecal";
  ecal.module = RFBENCH_UT_MODULE_SIM;
  ecal.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) { return make_sim_ecal(options); };
  ecal.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                   {Check::acquire, "", "the module measures nothing: it has no stream"},
                   {Check::stop, "", "the module measures nothing: it has no stream"}};

  Fixture receiver;
  receiver.label = "sim_receiver";
  receiver.name = "sim";
  receiver.golden = "sim_receiver";
  receiver.module = RFBENCH_UT_MODULE_SIM;
  receiver.open = [options](Check, rfbench::device::Host &, rfbench::device::Progress &) { return make_sim_receiver(clock(), options); };
  receiver.x_units = {{"scan", "Hz"}, {"level", "s"}};
  receiver.running = rfbench::conformance::Running{.values = {{"continuous", rfbench::device::Value{true}}}, .action = std::nullopt};
  receiver.shapes_data_deviations = {{"ref_level", false, "ref_level is a display value, shapes_data no"}};
  receiver.safe_writes = {
      {"receiver.frequency", rfbench::device::Value{30.0e6}, rfbench::device::Value{1.0e12}, "the device accepts it and coerces out-of-range values"},
      {"receiver.rbw", rfbench::device::Value{120.0e3}, std::nullopt, "an in-range write the device accepts"},
      {"detector", rfbench::device::Value{std::string{"quasi_peak"}}, std::nullopt, "an in-range write the device accepts"},
  };
  receiver.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                       {Check::stop, "cancel", "covered by the unit test of the final measurement"}};

  return {analyzer, vna, iq_mode, cabled, dpx_mode, ecal, receiver};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
