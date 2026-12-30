// A replay refuses any command the recording does not hold next: each check opens the recording of its own sequence, and one
// without a recording is opted out.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/transport/stream.hpp"
#include "spy.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::tinysa_spy::SpyStream;
namespace transport = rfbench::transport;

// Kept here to outlive the device: a check closes it before it reads its writes.
struct Harness {
  std::shared_ptr<std::vector<std::string>> writes = std::make_shared<std::vector<std::string>>();
};

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl"); }

// Nothing when there is none.
char const *recording_of(Check check) {
  switch(check) {
  case Check::acquire:
    return "ATinySaScansOnceWhenArmed";
  case Check::schema:
  case Check::open_close:
  case Check::read:
  case Check::write:
  case Check::stop:
  case Check::errors:
  case Check::module_abi:
  case Check::random_writes:
    return "ATinySaOpens";
  }
  return "ATinySaOpens";
}

std::vector<std::string> commands_of(std::vector<std::string> const &writes) {
  std::vector<std::string> commands;
  for(auto command : writes) {
    while(!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    commands.push_back(command);
  }
  return commands;
}

std::vector<Fixture> fixtures() {
  auto harness = std::make_shared<Harness>();

  Fixture fixture;
  fixture.label = "tinysa";
  fixture.name = "tinysa";
  fixture.module = RFBENCH_UT_MODULE_TINYSA;
  fixture.open = [harness](Check check, rfbench::device::Host &host,
                           rfbench::device::Progress &progress) -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    auto replayed = transport::replay(recording(recording_of(check)));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    harness->writes = std::make_shared<std::vector<std::string>>();
    auto spy = std::make_unique<SpyStream>(std::move(*replayed), harness->writes);
    return rfbench::plugins::tinysa::open_tinysa(std::move(spy), host, progress);
  };
  fixture.golden = "tinysa";
  fixture.open_mode = [open =
                           fixture.open](std::string const &mode, rfbench::device::Host &host,
                                         rfbench::device::Progress &progress) -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    if(mode == "analyzer") {
      return open(Check::schema, host, progress);
    }
    auto replayed = transport::replay(recording("ATinySaGeneratesWithEverySetting"));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    auto device = rfbench::plugins::tinysa::open_tinysa(std::move(*replayed), host, progress);
    if(device.has_value()) {
      EXPECT_TRUE((*device)->read({rfbench::device::Id{"sweep.start"}, rfbench::device::Id{"sweep.stop"}}, progress).has_value());
      EXPECT_TRUE((*device)->write({{"mode", Value{mode}}}, progress).has_value());
    }
    return device;
  };
  fixture.sent = [harness] { return commands_of(*harness->writes); };
  // every one a read, and the bare line end that syncs the shell
  // the empty command is the bare line end that syncs the shell; the rest are queries
  fixture.read_only = {"", "version", "info", "sweep", "rbw", "attenuate", "sweeptime", "trace", "vbat", "status", "calc 1", "ext_gain"};
  // the recording holds it between the open and the scan
  fixture.running = rfbench::conformance::Running{.values = {{"sweep.center", Value{98e6}},
                                                             {"sweep.span", Value{1e6}},
                                                             {"sweep.points", Value{std::int64_t{200}}},
                                                             {"rbw.auto", Value{true}},
                                                             {"sweep_time", Value{0.1}}},
                                                  .action = std::nullopt};
  fixture.x_units = {{"spectrum", "Hz"}};
  fixture.level_unit = "dBm";
  fixture.shapes_data_deviations = {{"ref_level", false}};
  fixture.opt_outs = {
      {Check::random_writes, "", "a replay takes only the commands it holds"},
      {Check::read, "", "no recording of the check's sequence: no session replays read({}) right after open"},
      {Check::write, "", "no recording of the check's sequence: no session replays one-entry writes"},
      {Check::stop, "", "no recording of the check's sequence: no session replays idle, pause and close on one scan"},
      {Check::stop, "cancel", "its only action, single_sweep, arms one scan and returns; it has no long-running, cancellable action"},
  };
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
