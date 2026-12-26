#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/host/hosted.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;

auto hosted(std::string const &address) {
  return [address](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    static rfbench::host::HostedDriver driver{"sim", RFBENCH_UT_MODULE_SIM, RFBENCH_UT_HOST_PROGRAM};
    return driver.open(address, host, progress);
  };
}

std::vector<Fixture> fixtures() {
  Fixture analyzer;
  analyzer.label = "hosted_sim_analyzer";
  analyzer.name = "sim";
  analyzer.module = RFBENCH_UT_MODULE_SIM;
  // slow enough that a cancel reaches the self test while it runs, but no random write waits for a sweep of minutes
  analyzer.open = [slow = hosted("sim:analyzer?speed=20"), fast = hosted("sim:analyzer?speed=100000")](Check check, rfbench::device::Host &host,
                                                                                                       rfbench::device::Progress &progress) {
    return check == Check::random_writes ? fast(check, host, progress) : slow(check, host, progress);
  };
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.running = rfbench::conformance::Running{.values = {{"continuous", rfbench::device::Value{true}}}, .action = std::nullopt};
  analyzer.safe_writes = {
      {"sweep.points", rfbench::device::Value{std::int64_t{201}}, rfbench::device::Value{std::int64_t{1}}, "coerced by the device"},
      {"rbw", rfbench::device::Value{10000.0}, rfbench::device::Value{1.0e12}, "coerced by the device"},
      {"trace[1].mode", rfbench::device::Value{std::string{"max_hold"}}, std::nullopt, "an in-range write"},
      {"continuous", rfbench::device::Value{false}, std::nullopt, "an in-range write"},
      {"unit.power", rfbench::device::Value{std::string{"dBmV"}}, std::nullopt, "a write that changes the schema"},
      {"ref_level", rfbench::device::Value{-30.0}, std::nullopt, "an in-range write"},
  };
  analyzer.shapes_data_deviations = {{"ref_level", false, "ref_level is a display value, shapes_data no"}};
  analyzer.cancel_action = rfbench::conformance::CancelAction{.id = "self_test", .arguments = {}};
  analyzer.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"}};

  Fixture vna;
  vna.label = "hosted_sim_vna";
  vna.name = "sim";
  vna.module = RFBENCH_UT_MODULE_SIM;
  vna.open = hosted("sim:vna?speed=1000");
  vna.x_units = {{"s_parameters", "Hz"}};
  vna.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"},
                  {Check::stop, "cancel", "sim:vna has no cancellable action"}};

  return {analyzer, vna};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
