// A replay refuses any command the recording does not hold next: the checks that send what no recording holds run on the fake.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "fake.hpp"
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

// Null: the check runs on the fake, which keeps what it is told.
char const *recording_of(Check check) {
  switch(check) {
  case Check::acquire:
    return "ATinySaScansOnceWhenArmed";
  case Check::schema:
  case Check::open_close:
  case Check::errors:
  case Check::module_abi:
    return "ATinySaOpens";
  case Check::read:
  case Check::write:
  case Check::stop:
  case Check::random_writes:
    return nullptr;
  }
  return nullptr;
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
    harness->writes = std::make_shared<std::vector<std::string>>();
    char const *const name = recording_of(check);
    if(name == nullptr) {
      return rfbench::plugins::tinysa::open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(harness->writes), host, progress);
    }
    auto replayed = transport::replay(recording(name));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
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
  fixture.safe_writes = {
      {.id = "sweep.points", .value = Value{std::int64_t{100}}, .out_of_range = Value{std::int64_t{1000000}}, .doc = "kept by the plugin"},
      {.id = "rbw", .value = Value{30e3}, .out_of_range = Value{1e9}, .doc = "picked from the list"},
      {.id = "attenuation", .value = Value{10.0}, .out_of_range = Value{100.0}, .doc = "input only"},
      {.id = "sweep.stop", .value = Value{110e6}, .out_of_range = std::nullopt, .doc = "a window edge"},
      {.id = "measurement", .value = Value{std::string{"channel_power"}}, .out_of_range = std::nullopt, .doc = "a choice"},
      {.id = "continuous", .value = Value{false}, .out_of_range = std::nullopt, .doc = "no device command"},
      {.id = "mode", .value = Value{std::string{"generator"}}, .out_of_range = std::nullopt, .doc = "the generator, output off"},
  };
  fixture.opt_outs = {
      {Check::stop, "cancel", "its only action, single_sweep, arms one scan and returns; it has no long-running, cancellable action"},
  };
  // The Basic: its own ranges, ladder, words and screen. No recording of one exists, so all runs on the fake.
  Fixture basic = fixture;
  basic.label = "tinysa_basic";
  basic.golden = "tinysa_basic";
  basic.open = [harness](Check /*check*/, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    harness->writes = std::make_shared<std::vector<std::string>>();
    return rfbench::plugins::tinysa::open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(harness->writes, true), host, progress);
  };
  basic.open_mode = [open = basic.open](std::string const &mode, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    auto device = open(Check::schema, host, progress);
    if(device.has_value() && mode != "analyzer") {
      EXPECT_TRUE((*device)->write({{"mode", Value{mode}}}, progress).has_value());
    }
    return device;
  };
  basic.safe_writes[3].value = Value{100e6};
  return {fixture, basic};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
