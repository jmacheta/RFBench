// The relay has no call log: its own tests cover open and close.

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/remote/remote.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;

// One for the run. gtest ends it after the last test, before the static objects it logs with are destroyed.
class RelayServer final : public ::testing::Environment {
public:
  void SetUp() override {
    manager = std::make_unique<rfbench::server::DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_REMOTE_SERVER_PLUGINS},
                                                               std::vector<std::string>{});
    server.emplace(rfbench::server::HttpServer::start(*manager, "127.0.0.1", 0, ".").value());
    address = "remote:127.0.0.1:" + std::to_string(server->port());
  }
  void TearDown() override {
    server.reset();
    manager.reset();
  }

  std::unique_ptr<rfbench::server::DeviceManager> manager;
  std::optional<rfbench::server::HttpServer> server;
  std::string address;
};

// gtest owns it
// NOLINTNEXTLINE(cert-err58-cpp,cppcoreguidelines-avoid-non-const-global-variables,cppcoreguidelines-pro-type-static-cast-downcast): the registration gtest documents
auto *const relay_server = static_cast<RelayServer *>(::testing::AddGlobalTestEnvironment(new RelayServer));

auto relayed(std::string const &inner) {
  return [inner](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    static rfbench::plugins::remote::RemoteDriver driver;
    return driver.open(relay_server->address + "?inner=" + inner, host, progress);
  };
}

std::vector<Fixture> fixtures() {
  Fixture analyzer;
  analyzer.label = "remote_sim_analyzer";
  analyzer.name = "remote";
  analyzer.module = RFBENCH_UT_MODULE_REMOTE;
  // slow enough that a cancel reaches the self test while it runs, but no random write waits for a sweep of minutes
  analyzer.open = [slow = relayed("sim:analyzer%3Fspeed%3D20"),
                   fast = relayed("sim:analyzer%3Fspeed%3D100000")](Check check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    return check == Check::random_writes ? fast(check, host, progress) : slow(check, host, progress);
  };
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
  vna.opt_outs = {{Check::open_close, "", "the relay has no call log"}, {Check::stop, "cancel", "sim:vna has no cancellable action"}};

  return {analyzer, vna};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
