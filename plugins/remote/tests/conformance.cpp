// The conformance suite on two relayed devices, the sim analyzer and network analyzer of a server in the process. The
// relay has no call log: open and close are covered by the relay's own tests.

#include <memory>
#include <string>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/remote/remote.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;

// The server the relayed devices live in: one for the run, on a free port.
std::string const &server_address() {
  static rfbench::server::DeviceManager manager{{RFBENCH_UT_REMOTE_SERVER_PLUGINS}, {}};
  static auto server = rfbench::server::HttpServer::start(manager, "127.0.0.1", 0, ".");
  static std::string const address = "remote:127.0.0.1:" + std::to_string(server.value().port());
  return address;
}

auto relayed(std::string inner) {
  return [inner](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    static rfbench::plugins::remote::RemoteDriver driver;
    return driver.open(server_address() + "?inner=" + inner, host, progress);
  };
}

std::vector<Fixture> fixtures() {
  Fixture analyzer;
  analyzer.label = "remote_sim_analyzer";
  analyzer.name = "remote";
  analyzer.module = RFBENCH_UT_MODULE_REMOTE;
  // slow enough that a cancel reaches the self test while it runs
  analyzer.open = relayed("sim:analyzer%3Fspeed%3D20");
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.running = rfbench::conformance::Running{.values = {{"continuous", rfbench::device::Value{true}}}, .action = std::nullopt};
  analyzer.safe_writes = {
      {"sweep.points", rfbench::device::Value{std::int64_t{201}}, rfbench::device::Value{std::int64_t{1}}, "coerced by the remote device"},
      {"rbw", rfbench::device::Value{10000.0}, rfbench::device::Value{1.0e12}, "coerced by the remote device"},
      {"trace[1].mode", rfbench::device::Value{std::string{"max_hold"}}, std::nullopt, "an in-range write"},
      {"continuous", rfbench::device::Value{false}, std::nullopt, "an in-range write"},
      {"unit.power", rfbench::device::Value{std::string{"dBmV"}}, std::nullopt, "a write that changes the schema"},
      {"ref_level", rfbench::device::Value{-30.0}, std::nullopt, "an in-range write"},
  };
  analyzer.shapes_data_deviations = {{"ref_level", false, "ref_level is a display value, shapes_data no"}};
  analyzer.cancel_action = rfbench::conformance::CancelAction{.id = "self_test", .arguments = {}};
  analyzer.opt_outs = {{Check::open_close, "", "the relay has no call log"}};

  Fixture vna;
  vna.label = "remote_sim_vna";
  vna.name = "remote";
  vna.module = RFBENCH_UT_MODULE_REMOTE;
  vna.open = relayed("sim:vna%3Fspeed%3D1000");
  vna.x_units = {{"s_parameters", "Hz"}};
  vna.opt_outs = {{Check::open_close, "", "the relay has no call log"},
                  {Check::stop, "cancel", "sim:vna has no cancellable action"}};

  return {analyzer, vna};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
