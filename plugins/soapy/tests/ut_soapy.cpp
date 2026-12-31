// Only the module-load test runs the real enumeration of the drivers, and any result passes.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

TEST_F(Soapy, TheSoapyModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_SOAPY);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ(library.value()->driver().name(), "soapy");
  // with or without a device attached
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = library.value()->driver().discover(context);
  for(Found const &found_device : found) {
    EXPECT_TRUE(found_device.address.starts_with("soapy:driver=")) << found_device.address;
  }
}

TEST_F(Soapy, ASoapyShowsNoNameLikeItsHardwareAndNoEmptySerial) {
  fake::fake().hardware_info.clear();
  Schema const schema = open().schema();
  EXPECT_NE(find_param(schema, "info.hardware"), nullptr);
  EXPECT_EQ(find_param(schema, "info.name"), nullptr);
  EXPECT_EQ(find_param(schema, "info.serial"), nullptr);
}

TEST_F(Soapy, ASoapyBuildsTheSchemaFromTheFakeRanges) {
  open();
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "LimeSDR-USB 0009070602503135");
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  // the fake's range has a gap
  ASSERT_EQ(rate->ranges.size(), 2U);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 1);
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 20e6);
  EXPECT_DOUBLE_EQ(rate->ranges[1].min, 20e6 + 1);
  EXPECT_DOUBLE_EQ(rate->ranges[1].max, 61e6);

  auto const *freq = find_param(schema, "rf.frequency");
  ASSERT_NE(freq, nullptr);
  ASSERT_EQ(freq->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(freq->ranges[0].min, 70e6);
  EXPECT_DOUBLE_EQ(freq->ranges[0].max, 6e9);

  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 72);

  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  ASSERT_EQ(bandwidth->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].min, 200e3);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].max, 28e6);

  for(char const *id : {"info.driver", "info.hardware", "info.serial", "info.name"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id;
  }

  EXPECT_NE(find_param(schema, "gain.lna"), nullptr);
  EXPECT_NE(find_param(schema, "gain.tia"), nullptr);
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 3U);
  EXPECT_EQ(antenna->choices[0].id, "lnap");
  EXPECT_EQ(antenna->choices[0].label, "LNAP");

  auto const *fft = find_param(schema, "trace.fft_size");
  ASSERT_NE(fft, nullptr);
  EXPECT_EQ(fft->tag, "") << "the frame is cropped to the window: the FFT size is not the points per trace";
  EXPECT_FALSE(fft->allowed.empty());
  EXPECT_EQ(fft->access, Access::read) << "the FFT size is a derived result of the window";

  // The display values are kept in the plugin.
  for(auto const &[id, tag] :
      {std::pair{"sweep.start", "spectrum.start"}, std::pair{"sweep.stop", "spectrum.stop"}, std::pair{"sweep.center", "spectrum.center"},
       std::pair{"sweep.span", "spectrum.span"}, std::pair{"rbw", "spectrum.rbw"}}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->tag, tag) << id;
    EXPECT_EQ(param->access, Access::read_write) << id;
    EXPECT_TRUE(param->shapes_data) << id;
  }
  auto const *start = find_param(schema, "sweep.start");
  ASSERT_EQ(start->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(start->ranges[0].min, 70e6);
  EXPECT_DOUBLE_EQ(start->ranges[0].max, 6e9);
  EXPECT_TRUE(find_param(schema, "sweep.span")->ranges.empty()) << "the span is a plugin copy, not device-ranged";
  auto const *ref = find_param(schema, "ref_level");
  ASSERT_NE(ref, nullptr);
  EXPECT_EQ(ref->tag, "spectrum.ref_level");
  EXPECT_EQ(ref->unit, "dBFS");
  EXPECT_FALSE(ref->shapes_data) << "the display values are plugin-side";
  auto const *range = find_param(schema, "display.range");
  ASSERT_NE(range, nullptr);
  EXPECT_EQ(range->tag, "spectrum.display_range");
  EXPECT_EQ(range->unit, "dB");
  EXPECT_FALSE(range->shapes_data);
  for(char const *id : {"rf.frequency"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id << " is a derived result of the window";
  }
  for(char const *id : {"rf.sample_rate", "rf.bandwidth"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read_write) << id;
    EXPECT_TRUE(param->shapes_data) << id;
  }
  EXPECT_EQ(find_param(schema, "rf.sample_rate.auto")->auto_of, "rf.sample_rate");
  EXPECT_EQ(find_param(schema, "rf.bandwidth.auto")->auto_of, "rf.bandwidth");
  EXPECT_NE(find_param(schema, "rf.oversampling"), nullptr);
  EXPECT_NE(find_param(schema, "rf.gfir"), nullptr);
  EXPECT_NE(find_param(schema, "rf.dc_offset_mode"), nullptr);
  EXPECT_NE(find_param(schema, "rf.dc_offset.re"), nullptr);
  EXPECT_NE(find_param(schema, "rf.iq_balance.re"), nullptr);
  EXPECT_NE(find_param(schema, "clock.source"), nullptr);
  EXPECT_NE(find_param(schema, "clock.reference_rate"), nullptr);
  EXPECT_EQ(find_param(schema, "clock.master_rate")->access, Access::read);
  EXPECT_NE(find_param(schema, "status.temperature"), nullptr);
  EXPECT_NE(find_param(schema, "status.clock_locked"), nullptr);
  EXPECT_NE(find_param(schema, "status.lo_locked"), nullptr);
  // Without a context; the Lime has no gain mode.
  EXPECT_EQ(find_param(schema, "rf.freq_correction"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.rssi"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.iq_tracking"), nullptr);
  EXPECT_EQ(find_param(schema, "agc.mode"), nullptr);
  ASSERT_EQ(schema.actions.size(), 2U);
  EXPECT_EQ(schema.actions[0].id, "calibrate_rx");
  EXPECT_EQ(schema.actions[1].id, "calibrate_tx");
  EXPECT_FALSE(schema.actions[0].cancellable);

  ASSERT_EQ(schema.streams.size(), 2U);
  EXPECT_EQ(schema.streams[0].id, "iq");
  EXPECT_EQ(schema.streams[0].kind, StreamKind::iq);
  EXPECT_EQ(schema.streams[1].id, "trace");
  EXPECT_EQ(schema.streams[1].kind, StreamKind::trace);
}

// The window is placed around the LO the device holds: start = LO + guard.
TEST_F(Soapy, ASoapyOpenWritesNothingAndReadsTheDevicesValues) {
  open();
  auto const calls = fake::fake().calls();
  EXPECT_EQ(std::ranges::count_if(calls, [](auto const &call) { return call.method.starts_with("set_"); }), 0);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "gain"), 20);
  EXPECT_DOUBLE_EQ(real(back, "gain.lna"), 20);
  EXPECT_DOUBLE_EQ(real(back, "gain.tia"), 0);
  auto const *antenna = find(back, "antenna");
  ASSERT_NE(antenna, nullptr);
  EXPECT_EQ(std::get<std::string>(*antenna), "lnap");
  // the window starts at the LO + the guard: 150 kHz and 8 bins of rate / 2048, with rate = 2 · (2 MHz + guard) / 0.8
  EXPECT_NEAR(real(back, "sweep.center"), 101e6 + (169531.25 / (1 - (2.5 / 256))), 1);
  EXPECT_DOUBLE_EQ(real(back, "rf.frequency"), 100e6); // the LO the device holds, unwritten
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 2e6); // the rate the device holds, unwritten
  EXPECT_DOUBLE_EQ(real(back, "rf.bandwidth"), 1e6);   // the bandwidth the device holds, unwritten
}

TEST_F(Soapy, ASoapyFiveOpenCloseCyclesLeaveTheFrequencyUnwritten) {
  for(int const cycle : std::views::iota(0, 5)) {
    open();
    EXPECT_DOUBLE_EQ(fake::fake().frequency, 100e6) << "cycle " << cycle;
    device.reset();
  }
}

// The open sets up no stream.
TEST_F(Soapy, ASoapyCloseOfAnIdleDeviceMakesNoDeviceCall) {
  open();
  auto const calls_before = fake::fake().calls().size();
  device.reset();
  EXPECT_EQ(fake::fake().calls().size(), calls_before) << "the close made a device call";
}

TEST_F(Soapy, ASoapyMakesNoTransmitCall) {
  open();
  Values const changes{{Id{"sweep.center"}, Value{200e6}},
                       {Id{"sweep.span"}, Value{4e6}},
                       {Id{"rbw"}, Value{20e3}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.lna"}, Value{10.0}},
                       {Id{"antenna"}, Value{std::string{"lnaw"}}},
                       {Id{"receiver"}, Value{std::string{"rx2"}}}, // the receiver write rebuilds the stream
                       {Id{"trace.window"}, Value{std::string{"hann"}}},
                       {Id{"rf.sample_rate.auto"}, Value{false}},
                       {Id{"rf.bandwidth.auto"}, Value{false}},
                       {Id{"rf.sample_rate"}, Value{10e6}},
                       {Id{"rf.bandwidth"}, Value{2e6}},
                       {Id{"rf.oversampling"}, Value{std::int64_t{4}}},
                       {Id{"rf.gfir"}, Value{true}},
                       {Id{"rf.dc_offset_mode"}, Value{true}},
                       {Id{"rf.dc_offset.re"}, Value{0.1}},
                       {Id{"rf.dc_offset.im"}, Value{-0.1}},
                       {Id{"rf.iq_balance.re"}, Value{1.0}},
                       {Id{"rf.iq_balance.im"}, Value{0.0}},
                       {Id{"clock.source"}, Value{std::string{"external"}}},
                       {Id{"clock.reference_rate"}, Value{40e6}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{}) << "a transmit call without the output switched on";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal";
}

TEST_F(Soapy, ASoapyDriverRejectsABadAddress) {
  SoapyDriver driver;
  // rejected before the SoapySDR call
  EXPECT_EQ(driver.open("fsh:/dev/null", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:bogus=1", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:driver=lime?extra=1", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:", host, probe).error().code, Code::invalid_argument);
  // A driver the plugin does not list is rejected before any device is made.
  auto const unlisted = driver.open("soapy:driver=audio", host, probe);
  ASSERT_FALSE(unlisted.has_value());
  EXPECT_EQ(unlisted.error().code, Code::invalid_argument);
  EXPECT_NE(unlisted.error().message.find("audio"), std::string::npos) << unlisted.error().message;
}

TEST_F(Soapy, ASoapyLibiioParametersAreAbsentOverUsb) {
  // the usb transport: no libiio context
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const schema = dev().schema();
  EXPECT_EQ(find_param(schema, "rf.freq_correction"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.rssi"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.iq_tracking"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.dc_offset_mode"), nullptr);
  auto const *agc = find_param(schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  EXPECT_EQ(agc->choices.size(), 2U) << "the module carries manual and slow_attack on both transports";
}

TEST_F(Soapy, ASoapyStatusSensorsAreReadAndPoll) {
  open("plutosdr");
  Schema const schema = dev().schema();
  auto const *temperature = find_param(schema, "status.temperature");
  ASSERT_NE(temperature, nullptr);
  EXPECT_EQ(temperature->type, Type::real);
  EXPECT_EQ(temperature->unit, "°C"); // the device's "C" mapped
  auto const *clock_locked = find_param(schema, "status.clock_locked");
  ASSERT_NE(clock_locked, nullptr);
  EXPECT_EQ(clock_locked->type, Type::boolean);
  EXPECT_NE(find_param(schema, "status.lo_locked"), nullptr);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "status.temperature"), 35.0);
  EXPECT_EQ(std::get<bool>(*find(back, "status.clock_locked")), true);
  EXPECT_EQ(std::get<bool>(*find(back, "status.lo_locked")), true);
  // The settings sequence does not rise.
  device.reset();
  auto opened = open_soapy(fake::make(), host, probe, poll_clock, "CF32", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  probe.pause_after_frames(1);
  auto result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const reports = probe.changed_reports();
  ASSERT_EQ(reports.size(), 2U); // the settings the stream starts with, then every sensor
  EXPECT_EQ(reports[1].size(), 3U);
  fake::fake().sensor_values["lms7_temp"] = "36.5";
  poll_clock.advance(std::chrono::duration_cast<std::chrono::nanoseconds>(1100ms));
  probe.pause_after_frames(probe.frames().size() + 1); // one more frame, so the loop runs and polls
  result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const after = probe.changed_reports();
  ASSERT_EQ(after.size(), 3U);
  ASSERT_EQ(after[2].size(), 1U);
  EXPECT_EQ(after[2][0].first, Id{"status.temperature"});
  EXPECT_DOUBLE_EQ(std::get<double>(after[2][0].second), 36.5);
  auto const frames = probe.frames();
  ASSERT_FALSE(frames.empty());
  EXPECT_EQ(probe.changed_sequences(), (std::vector<std::uint64_t>(3, frames[0].settings_sequence)));
  device.reset();
  probe.clear_stop(); // the pause script of the poll acquires would cancel the open
  fake::fake().set_pluto();
  open("plutosdr");
  auto const pluto_schema = dev().schema();
  EXPECT_NE(find_param(pluto_schema, "status.temperature"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.board_temperature"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.xadc_voltage0"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.adm1177_current0"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.ad9361_phy_voltage2"), nullptr);
  EXPECT_DOUBLE_EQ(real(values(), "status.temperature"), 0.0);
}

TEST_F(Soapy, ASoapyCalibrateRxAction) {
  open("plutosdr");
  // the bandwidth is clamped to 2.5–120 MHz
  auto const run = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  ASSERT_EQ(fake::fake().setting_writes.size(), 1U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "CALIBRATE_RX");
  EXPECT_DOUBLE_EQ(std::stod(fake::fake().setting_writes[0].second), 2.5e6); // the fake's 1 MHz clamped to the floor
  // The real Lime module's getDriverKey answers its connection module's name (e.g. "FX3"), not "lime".
  fake::fake().driver_key = "FX3";
  open("plutosdr");
  EXPECT_EQ(dev().schema().actions.size(), 2U);
  fake::fake().set_pluto();
  open("plutosdr");
  EXPECT_TRUE(dev().schema().actions.empty());
  auto const pluto_run = dev().run("calibrate_rx", {}, probe);
  EXPECT_FALSE(pluto_run.has_value());
}

TEST_F(Soapy, ASoapyACalibrationInARunLeavesAGapAndReportsTheCorrectionsItChanged) {
  open("lime");
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_until(2);
  std::uint64_t const sequence = probe.frames().back().settings_sequence;
  auto const calibrated = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(calibrated.has_value()) << calibrated.error().message;
  probe.clear();
  acquire_until(1);
  EXPECT_GT(probe.frames().front().settings_sequence, sequence) << "the corrections moved";
  auto const reports = probe.changed_reports();
  ASSERT_FALSE(reports.empty());
  EXPECT_DOUBLE_EQ(real(reports.back(), "rf.dc_offset.re"), 0.01);
  EXPECT_DOUBLE_EQ(real(values({"rf.dc_offset.re"}), "rf.dc_offset.re"), 0.01);
  // one that finds what was there: the run goes on, over a gap
  ASSERT_TRUE(dev().run("calibrate_rx", {}, probe).has_value());
  probe.clear();
  acquire_until(1);
  EXPECT_TRUE(probe.frames().front().gap) << "what the calibration's tones left was not marked";
}

TEST_F(Soapy, APlutoOpensWithEveryTransmitterAtItsLowestGain) {
  fake::fake().set_pluto();
  fake::fake().tx_channels = 2;
  open("plutosdr");
  EXPECT_EQ(fake::fake().tx_gain_channels, (std::set<std::size_t>{0, 1}));
}

// +10 dBm for the lime, +2.5 dBm for the plutosdr.
TEST_F(Soapy, ASoapyReportsTheMaximumInputOfItsDriver) {
  struct Case {
    char const *driver = nullptr;
    std::optional<double> expected_dbm;
  };
  for(auto const &[driver, expected_dbm] : {Case{.driver = "lime", .expected_dbm = 10.0}, Case{.driver = "plutosdr", .expected_dbm = 2.5},
                                            Case{.driver = "other", .expected_dbm = std::nullopt}}) {
    fake::fake().reset();
    auto opened = open_soapy(fake::make(), host, probe, clock, "CF32", driver);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    auto const schema = (*opened)->schema();
    auto const found = std::ranges::find(schema.parameters, Id{"max_input_level"}, &Parameter::id);
    ASSERT_EQ(found != schema.parameters.end(), expected_dbm.has_value()) << driver;
    if(!expected_dbm.has_value()) {
      continue;
    }
    EXPECT_EQ(found->tag, "device.max_input_level");
    EXPECT_EQ(found->access, Access::read);
    EXPECT_FALSE(found->shapes_data);
    auto const read = (*opened)->read({Id{"max_input_level"}}, probe);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(0).second), *expected_dbm) << driver;
  }
}

TEST_F(Soapy, ASoapyInfoHwSerialAndFwVersion) {
  // From hardware_info.
  fake::fake().set_pluto();
  open("plutosdr");
  auto const back = values();
  EXPECT_EQ(std::get<std::string>(*find(back, "info.hw_serial")), "10:00:00:00");
  EXPECT_EQ(std::get<std::string>(*find(back, "info.fw_version")), "ad9363-0.36");
  fake::fake().reset();
  open("plutosdr");
  EXPECT_EQ(find(values(), "info.hw_serial"), nullptr);
  EXPECT_EQ(find(values(), "info.fw_version"), nullptr);
}

std::vector<std::map<std::string, std::string>> enumerate_others(std::string const &driver) {
  if(driver == "lime") {
    return {{{"addr", "1d50:6108"}, {"name", "LimeSDR-USB"}, {"serial", "0009070602503135"}}};
  }
  if(driver == "rtlsdr") {
    return {{{"label", "Generic RTL2832U OEM :: 00000001"}, {"serial", "00000001"}, {"tuner", "Rafael Micro R820T"}}};
  }
  if(driver == "uhd") {
    return {{{"addr", "192.168.10.2"}, {"label", "x300 F5CE88"}, {"name", ""}, {"serial", "F5CE88"}, {"type", "x300"}}};
  }
  return {};
}

TEST_F(Soapy, ASoapyNamesTheUnitsOfOtherDrivers) {
  SoapyDriver driver(enumerate_others);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "soapy:driver=lime,serial=0009070602503135");
  EXPECT_EQ(found[1].address, "soapy:driver=rtlsdr,serial=00000001");
  EXPECT_EQ(found[1].label, "Generic RTL2832U OEM :: 00000001") << "the serial once";
  EXPECT_EQ(found[2].address, "soapy:driver=uhd,serial=F5CE88,addr=192.168.10.2");
  EXPECT_EQ(found[2].label, "x300 F5CE88") << "an empty name is none";
}

TEST_F(Soapy, ASoapyOffersOnlyWhatTheReceiverHas) {
  fake::fake().set_receiver("airspyhf");
  open("airspyhf");
  for(char const *const absent : {"gain", "agc.mode", "rf.bandwidth", "rf.bandwidth.auto", "rf.ppm", "rf.bias_tee", "generator.output"}) {
    EXPECT_EQ(find_param(dev().schema(), absent), nullptr) << absent;
  }
  fake::fake().reset();
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_EQ(dev().schema().device_label, "RTL-SDR R820T 00000001");
  auto const report = written({{Id{"rf.ppm"}, Value{12.0}}, {Id{"rf.bias_tee"}, Value{true}}, {Id{"rf.digital_agc"}, Value{true}}});
  for(WriteResult const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  EXPECT_DOUBLE_EQ(fake::fake().ppm, 12);
  EXPECT_EQ(fake::fake().device_settings["biastee"], "true");
  EXPECT_EQ(fake::fake().device_settings["digital_agc"], "true");
}

} // namespace
