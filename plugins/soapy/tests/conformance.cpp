#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

#include "fake_soapy.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::plugins::soapy::fake::fake;

std::vector<rfbench::conformance::ReadOnlyCommand> read_only_commands() {
  std::vector<rfbench::conformance::ReadOnlyCommand> commands;
  for(char const *name : {"driver_key", "hardware_key", "hardware_info"}) {
    commands.push_back({name, "the device's identity"});
  }
  for(char const *name : {"num_channels",
                          "frequency_range",
                          "sample_rate_range",
                          "bandwidth_range",
                          "gain_range",
                          "gain_range_element",
                          "list_gains",
                          "list_antennas",
                          "get_frequency",
                          "get_sample_rate",
                          "get_bandwidth",
                          "get_gain",
                          "get_gain_element",
                          "get_antenna",
                          "has_dc_offset_mode",
                          "get_dc_offset_mode",
                          "has_dc_offset",
                          "get_dc_offset",
                          "list_sensors",
                          "sensor_info",
                          "list_sensors_channel",
                          "sensor_info_channel",
                          "has_iq_balance",
                          "get_iq_balance",
                          "has_gain_mode",
                          "has_frequency_correction",
                          "get_frequency_correction",
                          "get_gain_mode",
                          "list_clock_sources",
                          "get_clock_source",
                          "get_reference_clock_rate",
                          "get_master_clock_rate",
                          "read_device_setting",
                          "read_setting",
                          "iio_device_attr_read",
                          "iio_channel_attr_read"}) {
    for(char const *direction : {"", " 0", " 1"}) {
      commands.push_back({std::string{name} + direction, "the device's ranges, settings and sensors"});
    }
  }
  return commands;
}

std::vector<Fixture> fixtures() {
  static rfbench::device::SteadyClock const clock;

  Fixture fixture;
  fixture.label = "soapy_lime";
  fixture.name = "soapy";
  fixture.golden = "soapy_lime";
  fixture.module = RFBENCH_UT_MODULE_SOAPY;
  fixture.open = [](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    fake().reset();
    return rfbench::plugins::soapy::open_soapy(rfbench::plugins::soapy::fake::make(), host, progress, clock, "CF32", "lime");
  };
  fixture.sent = [] {
    std::vector<std::string> log;
    for(auto const &call : fake().calls()) {
      log.push_back(call.direction < 0 ? call.method : call.method + " " + std::to_string(call.direction));
    }
    return log;
  };
  fixture.read_only = read_only_commands();
  fixture.x_units = {{"spectrum", "Hz"}, {"trace", "Hz"}, {"iq", "s"}};
  fixture.level_unit = rfbench::conformance::LevelUnit{.unit = "dBFS", .doc = "an SDR's level unit is dBFS"};
  fixture.shapes_data_deviations = {{"ref_level", false, "ref_level on an SDR is a display value"}};
  fixture.safe_writes = {
      {"sweep.center", Value{101.0e6}, Value{1.0e12}, "the center inside the device's range"},
      {"display.range", Value{80.0}, std::nullopt, "a plugin-side display value"},
      {"ref_level", Value{-25.0}, std::nullopt, "a plugin-side display value"},
  };
  fixture.opt_outs = {{Check::stop, "cancel", "calibrate_rx is not cancellable and returns no values"}};
  // The Pluto: the fake with what its module lacks turned off.
  Fixture pluto = fixture;
  pluto.label = "soapy_pluto";
  pluto.golden = "soapy_pluto";
  pluto.opt_outs.push_back(
      {rfbench::conformance::Check::open_close, "", "opening a plutosdr device switches off what a killed process left transmitting"});
  pluto.open = [](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    fake().reset();
    fake().set_pluto();
    return rfbench::plugins::soapy::open_soapy(rfbench::plugins::soapy::fake::make(), host, progress, clock);
  };
  // Both receivers on: the second's controls, the second trace and the channel names.
  Fixture both = fixture;
  both.label = "soapy_lime_mimo";
  both.golden = "soapy_lime_mimo";
  both.opt_outs.push_back({rfbench::conformance::Check::open_close, "", "the receiver choice is written after the open"});
  both.open = [](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    fake().reset();
    auto opened = rfbench::plugins::soapy::open_soapy(rfbench::plugins::soapy::fake::make(), host, progress, clock, "CF32", "lime");
    if(opened.has_value()) {
      auto const written = (*opened)->write({{rfbench::device::Id{"receiver"}, Value{std::string{"both"}}}}, progress);
      EXPECT_TRUE(written.has_value() && written->results.front().outcome == rfbench::device::Outcome::applied);
    }
    return opened;
  };
  std::vector<Fixture> all{fixture, pluto, both};
  for(std::string const driver : {"rtlsdr", "hackrf", "airspy", "airspyhf"}) {
    Fixture receiver = fixture;
    receiver.label = receiver.golden = "soapy_" + driver;
    receiver.opt_outs = {{Check::stop, "cancel", "it has no action"}};
    receiver.open = [driver](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
      fake().reset();
      fake().set_receiver(driver);
      return rfbench::plugins::soapy::open_soapy(rfbench::plugins::soapy::fake::make(), host, progress, clock, "CF32", driver);
    };
    all.push_back(std::move(receiver));
  }
  return all;
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
