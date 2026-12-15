// The conformance suite on the tinySA's replayed sessions (doc/plugins/tinysa.md §5). A replay refuses any command the recording
// does not hold next, so each check opens the recording of its own sequence; a check with no recording of its sequence is opted out.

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

// The writes of the device the fixture last opened. The device owns its stream, so the writes are kept here, where they
// outlive the device that a check closes before it reads them.
struct Harness {
  std::shared_ptr<std::vector<std::string>> writes = std::make_shared<std::vector<std::string>>();
};

std::filesystem::path recording(char const *name) {
  return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl");
}

// The recording a check replays: the one of its own sequence (tinysa.md §5), or nothing when there is none.
char const *recording_of(Check check) {
  switch (check) {
  case Check::acquire:
    return "ATinySaScansOnceWhenArmed";
  case Check::schema:
  case Check::open_close:
  case Check::read:
  case Check::write:
  case Check::stop:
  case Check::errors:
  case Check::module_abi:
    return "ATinySaOpens";
  }
  return "ATinySaOpens";
}

// The commands the plugin wrote, each without its line end: the commands as the device received them.
std::vector<std::string> commands_of(std::vector<std::string> const &writes) {
  std::vector<std::string> commands;
  for (auto command : writes) {
    while (!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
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
  fixture.open = [harness](Check check, rfbench::device::Host &host, rfbench::device::Progress &progress)
      -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    auto replayed = transport::replay(recording(recording_of(check)));
    if (!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    harness->writes = std::make_shared<std::vector<std::string>>();
    auto spy = std::make_unique<SpyStream>(std::move(*replayed), harness->writes);
    return rfbench::plugins::tinysa::open_tinysa(std::move(spy), host, progress);
  };
  fixture.sent = [harness] { return commands_of(*harness->writes); };
  // the open's commands: every one a read, and the bare line end that syncs the shell (tinysa.md §2b)
  fixture.read_only = {
      {"", "tinysa.md §2b"},
      {"version", "tinysa.md §2b"},
      {"info", "tinysa.md §2b"},
      {"sweep", "tinysa.md §2b"},
      {"rbw", "tinysa.md §2b"},
      {"attenuate", "tinysa.md §2b"},
      {"sweeptime", "tinysa.md §2b"},
      {"trace", "tinysa.md §2b"},
      {"vbat", "tinysa.md §2b"},
      {"status", "tinysa.md §2b"},
      {"calc 1", "tinysa.md §2b"},
      {"ext_gain", "tinysa.md §2b"},
  };
  // the scan's write: the recording holds it between the open and the scan (the values of ut_tinysa.cpp's short_window)
  fixture.running = rfbench::conformance::Running{
      .values = {{"sweep.center", Value{98e6}}, {"sweep.span", Value{1e6}}, {"sweep.points", Value{std::int64_t{200}}},
                 {"rbw.auto", Value{true}}, {"sweep_time", Value{0.1}}},
      .action = std::nullopt};
  fixture.x_units = {{"spectrum", "Hz"}};
  fixture.level_unit = rfbench::conformance::LevelUnit{.unit = "dBm", .doc = "device model §5 (analyzers: dBm)"};
  fixture.shapes_data_deviations = {{"ref_level", false, "device model §5: the tinySA's ref_level is a display value"}};
  fixture.opt_outs = {
      {Check::read, "", "no recording of the check's sequence: no session replays read({}) right after open (tinysa.md §5)"},
      {Check::write, "", "no recording of the check's sequence: no session replays one-entry writes (tinysa.md §5)"},
      {Check::stop, "", "no recording of the check's sequence: no session replays idle, pause and close on one scan (tinysa.md §5)"},
      {Check::stop, "cancel", "its only action, single_sweep, arms one scan and returns; it has no long-running, cancellable action (tinysa.md §4)"},
  };
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
