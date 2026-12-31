#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "hw_tinysa_fixture.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace hw_tinysa_test;

// A recording of an open may hold nothing else.
constexpr std::array<std::string_view, 10> open_reads{"\r",          "sweep\r",     "version\r", "info\r", "rbw\r",
                                                      "attenuate\r", "sweeptime\r", "trace\r",   "vbat\r", "status\r"};

/** The bytes of the "tx" lines, in order. */
std::vector<std::string> recording_tx(std::filesystem::path const &file) {
  std::vector<std::string> sent;
  std::ifstream input{file};
  std::string text;
  while(std::getline(input, text)) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_object() && json.value("dir", "") == "tx" && json.contains("data") && json["data"].is_string()) {
      sent.push_back(json["data"].get<std::string>());
    }
  }
  return sent;
}

TEST_F(TinySaHardware, ATinySaIsDiscovered) {
  auto const found = discover_tinysa(); // discovery opens no port; the identity is sysfs'
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "tinysa:" + port_path.value());
  EXPECT_TRUE(found[0].label.starts_with("tinySA")) << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  for(auto const &port : transport::list_usb_serial_ports()) {
    if(port.path != port_path.value()) {
      continue;
    }
    bool const stm32_id = port.usb.vendor_id == 0x0483 && port.usb.product_id == 0x5740;
    bool const tinysa_org_id = port.usb.vendor_id == 0x1781 && port.usb.product_id == 0x0a44;
    EXPECT_TRUE(stm32_id || tinysa_org_id) << std::hex << port.usb.vendor_id << ":" << port.usb.product_id;
    EXPECT_TRUE(port.usb.product.starts_with("tinySA"));
    // Under the STM32 ID the USB serial is 400 on every unit; the tinysa.org ID carries a unit serial.
    EXPECT_EQ(found[0].serial, tinysa_org_id ? port.usb.serial : "");
  }
}

TEST_F(TinySaHardware, ATinySaOpens) {
  open();
  auto const schema = device->schema();
  EXPECT_NE(schema.device_label.find("tinySA"), std::string::npos) << schema.device_label;
  EXPECT_NE(schema.device_label.find('('), std::string::npos) << "model (firmware)" << schema.device_label;
  for(auto const *id : {"mode", "sweep.start", "sweep.stop", "sweep.points", "rbw", "attenuation", "sweep_time", "preamp", "spur_removal",
                        "ref_level", "display.range", "battery", "status", "continuous"}) {
    EXPECT_TRUE(std::ranges::any_of(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; })) << "no parameter " << id;
  }
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "spectrum");
  ASSERT_EQ(schema.actions.size(), 2U);
  EXPECT_EQ(schema.actions[0].id, "single_sweep");
  EXPECT_EQ(schema.actions[1].id, "screen.capture");

  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  // A missing id fails this test instead of aborting the binary on std::get.
  auto find = [&](char const *id) -> Value const * {
    for(auto const &[value_id, value] : *values) {
      if(value_id == id) {
        return &value;
      }
    }
    ADD_FAILURE() << "no value " << id;
    return nullptr;
  };
  // The device prints no mode: it is known from the first acquisition on, which sends the mode it needs.
  if(auto const *mode = find("mode"); mode != nullptr) {
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*mode)) << "mode is no monostate after the open";
  }
  if(auto const *battery = find("battery"); battery != nullptr && std::get_if<double>(battery) != nullptr) {
    EXPECT_GT(std::get<double>(*battery), 2.5);
    EXPECT_LT(std::get<double>(*battery), 5.5);
  } else {
    ADD_FAILURE() << "battery is no real";
  }
  if(auto const *rbw = find("rbw"); rbw != nullptr && std::get_if<double>(rbw) != nullptr) {
    EXPECT_GT(std::get<double>(*rbw), 0.0);
  } else {
    ADD_FAILURE() << "rbw is no real";
  }
  if(auto const *status = find("status"); status != nullptr && std::get_if<std::string>(status) != nullptr) {
    EXPECT_FALSE(std::get<std::string>(*status).empty());
  } else {
    ADD_FAILURE() << "status is no text";
  }
}

TEST_F(TinySaHardware, ATinySaReadsBackAttenuationAndRbw) {
  open();
  expect_write_ok({{Id{"attenuation"}, Value{6.0}}}, "attenuation 6");
  expect_write_ok({{Id{"rbw"}, Value{3000.0}}}, "rbw 3 kHz");
  {
    auto const values = device->read({Id{"attenuation"}, Id{"rbw"}}, progress);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 6.0); // the device itself answers 6
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 3000.0);
  }
  expect_write_ok({{Id{"attenuation.auto"}, Value{true}}, {Id{"rbw.auto"}, Value{true}}}, "back to auto");
  auto const values = device->read({Id{"attenuation"}, Id{"rbw"}}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_GE(std::get<double>(values->at(0).second), 0.0);
  EXPECT_GT(std::get<double>(values->at(1).second), 0.0);

  // At 3 kHz the device needs about 2 ms per span/RBW step: 1 MHz holds a fraction of a second, 20 MHz needs seconds.
  expect_write_ok({{Id{"rbw"}, Value{3000.0}}}, "rbw 3 kHz for the raise");
  auto const narrow = device->write({{Id{"sweep.span"}, Value{1e6}}, {Id{"sweep_time"}, Value{0.003}}}, progress);
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  double const narrow_time = [&] {
    for(auto const &result : narrow->results) {
      if(result.id == "sweep_time") {
        return std::get<double>(result.value);
      }
    }
    ADD_FAILURE() << "no sweep_time result";
    return 0.0;
  }();
  EXPECT_GT(narrow_time, 0.003) << "the device raised 3 ms already at the narrow span";
  auto const widen = device->write({{Id{"sweep.span"}, Value{20e6}}}, progress); // window only: the raise must show up
  ASSERT_TRUE(widen.has_value()) << widen.error().message;
  ASSERT_EQ(widen->results.size(), 1U);
  EXPECT_EQ(widen->results[0].outcome, Outcome::applied) << widen->results[0].message;
  bool side_effect_reported = false;
  double widened_time = 0.0;
  for(auto const &[id, value] : widen->changed) {
    if(id == "sweep_time") {
      side_effect_reported = true;
      widened_time = std::get<double>(value);
      EXPECT_GT(widened_time, narrow_time) << "changed carries the raised sweep time, not the old one";
    }
  }
  EXPECT_TRUE(side_effect_reported) << "the window write did not report the raised sweep time it caused";
  auto const reread = device->read({Id{"sweep_time"}}, progress);
  ASSERT_TRUE(reread.has_value()) << reread.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(reread->at(0).second), widened_time);
}

// The settings stay as the test left them: keeping them is the behaviour under test.
TEST_F(TinySaHardware, ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen) {
  open();
  expect_write_ok({{Id{"rbw"}, Value{30e3}}, {Id{"attenuation"}, Value{10.0}}}, "RBW 30 kHz, attenuation 10 dB");
  auto const before = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_EQ(before->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(before->at(0).second), 30e3);
  EXPECT_DOUBLE_EQ(std::get<double>(before->at(1).second), 10.0);

  device.reset(); // the open changed no setting to put back
  auto reopened = open_device(false);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_EQ(after->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(0).second), 30e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(1).second), 10.0) << "the next open reset the attenuation";
}

TEST_F(TinySaHardware, ATinySaKeepsTheRbwAndAttenuationAndTheOpenChangesNothing) {
  open();
  expect_write_ok({{Id{"rbw"}, Value{30e3}}, {Id{"attenuation"}, Value{10.0}}}, "RBW 30 kHz, attenuation 10 dB");
  device.reset(); // the open changed no setting to put back

  std::filesystem::path const recording = std::filesystem::temp_directory_path() / "tinysa_open_recording.jsonl";
  std::filesystem::remove(recording);
  TinySaDriver driver;
  auto reopened = driver.open("tinysa:" + port_path.value() + "?record=" + recording.string(), host, progress);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_EQ(after->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(0).second), 30e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(1).second), 10.0) << "the next open reset the attenuation";

  for(std::string const &sent : recording_tx(recording)) {
    EXPECT_NE(std::ranges::find(open_reads, sent), open_reads.end()) << "the open sent a state-changing command: " << sent;
  }
}

// The device rounds the scale up to its ladder: 80 dB reads back 100.
TEST_F(TinySaHardware, ATinySaWritesAndReadsBackTheDisplayValues) {
  open();
  auto const before = device->read({Id{"ref_level"}, Id{"display.range"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const ref0 = std::get<double>(before->at(0).second);
  double const range0 = std::get<double>(before->at(1).second);

  auto const report = device->write({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 2U);
  EXPECT_EQ(report->results[0].outcome, Outcome::applied) << report->results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report->results[0].value), -30);
  EXPECT_EQ(report->results[1].outcome, Outcome::coerced) << report->results[1].message; // 8 rounds up to 10
  EXPECT_DOUBLE_EQ(std::get<double>(report->results[1].value), 100);

  // as the session found them
  auto const restore = device->write({{Id{"ref_level"}, Value{ref0}}, {Id{"display.range"}, Value{range0}}}, progress);
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = device->read({Id{"ref_level"}, Id{"display.range"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), ref0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), range0);
}

TEST_F(TinySaHardware, ATinySaWritesAndReadsBackTheControlSettings) {
  open();
  auto const before =
      device->read({Id{"ext_gain"}, Id{"lna2"}, Id{"agc"}, Id{"avoid"}, Id{"ultra"}, Id{"trace[1].mode"}, Id{"trigger.level"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"ext_gain"}, before->at(0).second}, // the device reports these two
                      {Id{"trace[1].mode"}, before->at(5).second},
                      {Id{"lna2"}, Value{"auto"}},
                      {Id{"agc"}, Value{"auto"}},
                      {Id{"avoid"}, Value{"auto"}},
                      {Id{"ultra"}, Value{"off"}},
                      {Id{"trigger.mode"}, Value{"auto"}}}; // the device reports none: safe defaults
  auto const check = [&](Id const &id, Value const &value, Outcome wanted, Value const &back_wanted) {
    auto const report = device->write({{id, value}}, progress);
    ASSERT_TRUE(report.has_value()) << id << ": " << report.error().message;
    ASSERT_EQ(report->results.size(), 1U) << id;
    EXPECT_EQ(report->results[0].outcome, wanted) << id << ": " << report->results[0].message;
    EXPECT_TRUE(same_value(report->results[0].value, back_wanted)) << id << ": wrote " << report->results[0].message;
    auto const back = device->read({id}, progress);
    ASSERT_TRUE(back.has_value()) << id << ": " << back.error().message;
    EXPECT_TRUE(same_value(back->at(0).second, back_wanted)) << id << " reads back differently";
  };
  check(Id{"ext_gain"}, Value{5.0}, Outcome::applied, Value{5.0});
  check(Id{"ext_gain"}, Value{150.0}, Outcome::coerced, Value{100.0}); // the device takes any number; the plugin clamps
  check(Id{"lna2"}, Value{"3"}, Outcome::applied, Value{"3"});
  check(Id{"lna2"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"agc"}, Value{"2"}, Outcome::applied, Value{"2"});
  check(Id{"agc"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"avoid"}, Value{"on"}, Outcome::applied, Value{"on"});
  check(Id{"avoid"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"ultra"}, Value{"on"}, Outcome::applied, Value{"on"});
  check(Id{"ultra"}, Value{"off"}, Outcome::applied, Value{"off"});
  check(Id{"trace[1].mode"}, Value{"maxh"}, Outcome::applied, Value{"maxh"});
  check(Id{"trace[1].mode"}, Value{"off"}, Outcome::applied, Value{"off"});
  check(Id{"trigger.level"}, Value{-30.0}, Outcome::applied, Value{-30.0});
  check(Id{"trigger.mode"}, Value{"normal"}, Outcome::applied, Value{"normal"});
  check(Id{"trigger.mode"}, Value{"auto"}, Outcome::applied, Value{"auto"});
}

// The levels are whatever the input sees; only their presence is checked.
TEST_F(TinySaHardware, ATinySaMeasuresChannelPower) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"measurement"}, Value{std::string{"off"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"sweep.start"}, Value{97.95e6}}, {Id{"sweep.stop"}, Value{98.05e6}}}, "the window");
  expect_write_ok({{Id{"measurement.channel_width"}, Value{200e3}}, {Id{"measurement"}, Value{std::string{"channel_power"}}}}, "channel power on");
  auto const powers = device->read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, progress);
  ASSERT_TRUE(powers.has_value()) << powers.error().message;
  for(auto const &[id, value] : *powers) {
    ASSERT_TRUE(std::holds_alternative<double>(value)) << id;
    EXPECT_LT(std::get<double>(value), 0.0) << id;
    EXPECT_GT(std::get<double>(value), -200.0) << id;
  }
  expect_write_ok({{Id{"measurement"}, Value{std::string{"off"}}}}, "channel power off");
}

// The outputs end off.
TEST_F(TinySaHardware, ATinySaGeneratesWithEverySetting) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"calibration.output"}, Value{std::string{"off"}}}, {Id{"mode"}, Value{std::string{"analyzer"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"mode"}, Value{std::string{"generator"}}}}, "the generator mode");
  auto const off = device->read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(off.has_value()) << off.error().message;
  EXPECT_FALSE(std::get<bool>(off->at(0).second)) << "entering the mode switches nothing on";
  expect_write_ok({{Id{"generator.frequency"}, Value{433.92e6}}}, "the frequency");
  expect_write_ok({{Id{"generator.level"}, Value{-30.0}}}, "the level");
  expect_write_ok({{Id{"generator.output"}, Value{true}}}, "the output on");
  for(auto const &entry : Values{{Id{"generator.modulation"}, Value{std::string{"am"}}},
                                 {Id{"generator.modulation.frequency"}, Value{1000.0}},
                                 {Id{"generator.modulation.depth"}, Value{50.0}},
                                 {Id{"generator.modulation"}, Value{std::string{"fm"}}},
                                 {Id{"generator.modulation.deviation"}, Value{5000.0}},
                                 {Id{"generator.modulation"}, Value{std::string{"off"}}},
                                 {Id{"generator.level_change"}, Value{10.0}},
                                 {Id{"generator.level_change"}, Value{0.0}},
                                 {Id{"generator.sweep.start"}, Value{433e6}},
                                 {Id{"generator.sweep.stop"}, Value{434e6}},
                                 {Id{"generator.sweep.time"}, Value{1.0}}}) {
    expect_write_ok({entry}, entry.first.c_str());
  }
  auto const sweep = device->read(std::vector<Id>{"generator.sweep.start", "generator.sweep.stop", "generator.sweep.time"}, progress);
  ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(0).second), 433e6);
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(1).second), 434e6);
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(2).second), 1.0);
  expect_write_ok({{Id{"generator.output"}, Value{false}}}, "the output off");
  expect_write_ok({{Id{"calibration.output"}, Value{std::string{"30"}}}}, "the calibration output on");
  expect_write_ok({{Id{"calibration.output"}, Value{std::string{"off"}}}}, "the calibration output off");
}

// The output ends off.
TEST_F(TinySaHardware, ATinySaGeneratesBurstsAndACtcssTone) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"generator.output"}, Value{false}}, {Id{"mode"}, Value{std::string{"analyzer"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"mode"}, Value{std::string{"generator"}}}}, "the generator mode");
  auto const ctcss = device->read({Id{"generator.modulation.ctcss"}}, progress);
  ASSERT_TRUE(ctcss.has_value()) << ctcss.error().message;
  auto const was = std::get<bool>(ctcss->at(0).second); // the device keeps it in its configuration
  expect_write_ok({{Id{"generator.frequency"}, Value{433.92e6}}}, "the frequency");
  expect_write_ok({{Id{"generator.level"}, Value{-30.0}}}, "the level");
  expect_write_ok({{Id{"generator.output"}, Value{true}}}, "the output on");
  for(auto const &entry : Values{{Id{"generator.modulation"}, Value{std::string{"burst"}}},
                                 {Id{"generator.modulation.period"}, Value{10e-3}},
                                 {Id{"generator.modulation.on_time"}, Value{2.5e-3}},
                                 {Id{"generator.modulation.count"}, Value{std::int64_t{5}}}}) {
    expect_write_ok({entry}, entry.first.c_str());
  }
  auto const triggered = device->run("generator.burst_trigger", {}, progress);
  EXPECT_TRUE(triggered.has_value()) << triggered.error().message;
  expect_write_ok({{Id{"generator.modulation"}, Value{std::string{"fm"}}}}, "FM");
  expect_write_ok({{Id{"generator.modulation.frequency"}, Value{88.5}}}, "a CTCSS tone");
  expect_write_ok({{Id{"generator.modulation.ctcss"}, Value{!was}}}, "the 1 kHz tone");
  auto const back = device->read({Id{"generator.modulation.ctcss"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(std::get<bool>(back->at(0).second), !was) << "as the device prints it";
  expect_write_ok({{Id{"generator.modulation.ctcss"}, Value{was}}}, "the tone as it was");
  expect_write_ok({{Id{"generator.modulation"}, Value{std::string{"off"}}}}, "the modulation off");
  expect_write_ok({{Id{"generator.output"}, Value{false}}}, "the output off");
}

// With RFBENCH_RECORD_DIR the picture is written there to be looked at.
TEST_F(TinySaHardware, ATinySaCapturesItsScreenAndKeepsScanning) {
  open();
  expect_write_ok({{Id{"continuous"}, Value{false}}}, "stopped");
  restore_settings = {{Id{"continuous"}, Value{true}}};
  auto const scan_once = [&] {
    BenchSink sink;
    std::jthread const guard{[&](std::stop_token const &stop) {
      for(int i = 0; i < 200 && !stop.stop_requested(); ++i) {
        std::this_thread::sleep_for(100ms);
      }
      sink.request_close();
    }};
    EXPECT_TRUE(device->run("single_sweep", {}, progress).has_value());
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.frame_count();
  };
  EXPECT_EQ(scan_once(), 1U);
  auto const captured = device->run("screen.capture", {}, progress);
  ASSERT_TRUE(captured.has_value()) << captured.error().message;
  auto const &png = std::get<Bytes>(captured->at(0).second);
  ASSERT_GT(png.size(), 480U * 320U * 3U);
  EXPECT_EQ(std::to_integer<char>(png[1]), 'P');
  if(auto const dir = record_dir(); dir.has_value()) {
    std::ofstream out{dir.value() / "screen.png", std::ios::binary};
    std::ranges::transform(png, std::ostreambuf_iterator<char>{out}, [](std::byte byte) { return std::to_integer<char>(byte); });
  }
  EXPECT_EQ(scan_once(), 1U) << "the device keeps measuring after a capture";
}

TEST_F(TinySaHardware, ATinySaAveragesSamplesPerPointAndSwitchesTheDirectPath) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "continuous"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"repeat"}, Value{std::int64_t{1}}}, {Id{"direct"}, Value{false}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"sweep.start"}, Value{965e6}}, {Id{"sweep.stop"}, Value{985e6}}, {Id{"continuous"}, Value{false}}}, "the direct band");
  auto const seconds_of = [&](Values const &changes) {
    expect_write_ok(changes, "the setting");
    BenchSink sink;
    sink.pause_after_frames(1);
    EXPECT_TRUE(device->run("single_sweep", {}, progress).has_value());
    EXPECT_TRUE(device->acquire(sink).has_value());
    auto const frames = sink.frames();
    EXPECT_EQ(frames.size(), 1U);
    return frames.empty() ? 0.0 : std::chrono::duration<double>(frames.front()->time - frames.front()->time_start).count();
  };
  double const once = seconds_of({{Id{"repeat"}, Value{std::int64_t{1}}}});
  double const sixteen = seconds_of({{Id{"repeat"}, Value{std::int64_t{16}}}});
  EXPECT_GT(sixteen, 2 * once) << once << " s and " << sixteen << " s";
  expect_write_ok({{Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{965e6}}, {Id{"direct.stop"}, Value{985e6}}}, "direct on");
}

TEST_F(TinySaHardware, ATinySaCoercesAWindowWithStartAboveStop) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(before->at(0).second);
  double const stop0 = std::get<double>(before->at(1).second);

  auto const above = device->write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, progress);
  ASSERT_TRUE(above.has_value()) << above.error().message;
  ASSERT_EQ(above->results.size(), 1U);
  EXPECT_EQ(above->results[0].outcome, Outcome::coerced) << above->results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above->results[0].value), stop0 + 10e6);
  auto const collapsed = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(collapsed.has_value()) << collapsed.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(0).second), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(1).second), stop0 + 10e6); // the span is 0, the device's smallest

  auto const below = device->write({{Id{"sweep.stop"}, Value{start0}}}, progress);
  ASSERT_TRUE(below.has_value()) << below.error().message;
  ASSERT_EQ(below->results.size(), 1U);
  EXPECT_EQ(below->results[0].outcome, Outcome::coerced) << below->results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below->results[0].value), start0);
  auto const low = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(low.has_value()) << low.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(1).second), start0);

  // as the session found it
  auto const restore = device->write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, progress);
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), stop0);
}

// The device recomputes the auto RBW from the span, and the sweep time from the span and RBW.
TEST_F(TinySaHardware, ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime) {
  open();
  // The device runs max(sweep time, what span and RBW need): a longer time left by an earlier session would hide the recomputation.
  expect_write_ok(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      "the wide window");
  // The auto RBW moves to 1 kHz and the sweep time to what 1 kHz needs.
  auto const narrow = device->write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, progress);
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  auto const *rbw = find_value(narrow->changed, "rbw");
  ASSERT_TRUE(rbw != nullptr) << "the window write did not report the RBW the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 1000.0);
  auto const *sweep_time = find_value(narrow->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the window write did not report the sweep time the device recomputed";
  EXPECT_GT(std::get<double>(*sweep_time), 0.0);
  // The sweep time falls below half a second at this span.
  auto const report = device->write({{Id{"rbw"}, Value{100e3}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *time = find_value(report->changed, "sweep_time");
  ASSERT_TRUE(time != nullptr) << "the RBW write did not report the sweep time the device recomputed";
  EXPECT_LT(std::get<double>(*time), 0.5);
}

} // namespace
