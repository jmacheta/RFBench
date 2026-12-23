// The conformance suite on the tinySA's replayed sessions. A replay refuses any command the recording does not hold
// next, so each check opens the recording of its own sequence; a check with no recording of its sequence is opted out.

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

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl"); }

// The recording a check replays: the one of its own sequence, or nothing when there is none.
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
    return "ATinySaOpens";
  }
  return "ATinySaOpens";
}

// The commands the plugin wrote, each without its line end: the commands as the device received them.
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
  // The generator's schema on the recording that enters the mode as the bench session does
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
  // The open's commands: every one a read, and the bare line end that syncs the shell
  fixture.read_only = {
      {"", "the bare line end that syncs the shell; it changes nothing"},
      {"version", "the firmware version query; it changes nothing"},
      {"info", "the device's info query; it changes nothing"},
      {"sweep", "the sweep window query (start, stop, points); it changes nothing"},
      {"rbw", "the resolution bandwidth query; it changes nothing"},
      {"attenuate", "the input attenuation query; it changes nothing"},
      {"sweeptime", "the sweep time query; it changes nothing"},
      {"trace", "the trace display query (unit, reference level, scale); it changes nothing"},
      {"vbat", "the battery voltage query; it changes nothing"},
      {"status", "the device status query; it changes nothing"},
      {"calc 1", "the trace 1 calc mode query; it changes nothing"},
      {"ext_gain", "the external gain query; it changes nothing"},
  };
  // the scan's write: the recording holds it between the open and the scan (the values of ut_tinysa.cpp's short_window)
  fixture.running = rfbench::conformance::Running{.values = {{"sweep.center", Value{98e6}},
                                                             {"sweep.span", Value{1e6}},
                                                             {"sweep.points", Value{std::int64_t{200}}},
                                                             {"rbw.auto", Value{true}},
                                                             {"sweep_time", Value{0.1}}},
                                                  .action = std::nullopt};
  fixture.x_units = {{"spectrum", "Hz"}};
  fixture.level_unit = rfbench::conformance::LevelUnit{.unit = "dBm", .doc = "the device reports levels in dBm"};
  fixture.shapes_data_deviations = {{"ref_level", false, "the tinySA's ref_level is a display value"}};
  fixture.opt_outs = {
      {Check::read, "", "no recording of the check's sequence: no session replays read({}) right after open"},
      {Check::write, "", "no recording of the check's sequence: no session replays one-entry writes"},
      {Check::stop, "", "no recording of the check's sequence: no session replays idle, pause and close on one scan"},
      {Check::stop, "cancel", "its only action, single_sweep, arms one scan and returns; it has no long-running, cancellable action"},
  };
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
