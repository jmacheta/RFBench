#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <print>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "hw_fsh_fixture.hpp"

#include "rfbench/test_support/hw_tiers.hpp"

namespace {

using namespace hw_fsh_test;

// The tracking generator at -20 dBm.
Values standard_nan_write() {
  return {{Id{"sweep.start"}, Value{950e6}},
          {Id{"sweep.stop"}, Value{1.05e9}},
          {Id{"if_bandwidth"}, Value{10e3}},
          {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
          {Id{"generator.level"}, Value{-20.0}}};
}

TEST_F(FshHardware, AFshSwitchesToTheNetworkAnalyzerAndBack) {
  open();
  auto const start = std::chrono::steady_clock::now();
  auto const into = write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  double const into_took = seconds_since(start);
  std::println("the switch to NAN took {:.1f} s", into_took);
  ASSERT_EQ(into.results.size(), 1U);
  EXPECT_EQ(into.results[0].outcome, Outcome::applied) << into.results[0].message;
  EXPECT_TRUE(into.schema_changed) << "the schema is mode-dependent";
  EXPECT_LT(into_took, 18.0) << "the switch took longer than the mode_switch_limit (3.7-6.0 s on the bench)";

  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(show(*find(*values, "mode")), "network_analyzer");
  for(Parameter const &parameter : device->schema().parameters) {
    if(parameter.access != Access::write) {
      EXPECT_NE(find(*values, parameter.id), nullptr) << "no value of " << parameter.id;
    }
  }
  for(char const *id : {"rbw", "ref_level", "unit.power", "detector", "trigger.source", "sweep.center", "sweep.span", "freq.offset",
                        "correction.transducer[1].select", "gps.receiver", "position.fix"}) {
    EXPECT_EQ(find(*values, id), nullptr) << "the NAN schema carries no " << id;
  }

  auto const back_start = std::chrono::steady_clock::now();
  auto const back = write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
  std::println("the switch back to SAN took {:.1f} s", seconds_since(back_start));
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
  auto const read_back = device->read({Id{"mode"}}, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_EQ(show((*read_back)[0].second), "analyzer");
}

TEST_F(FshHardware, AFshWritesAndReadsBackTheNetworkAnalyzerSettings) {
  open();
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  auto const found =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"s_parameters.select"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const start0 = std::get<double>(*find(*found, "sweep.start"));
  double const stop0 = std::get<double>(*find(*found, "sweep.stop"));
  double const bandwidth0 = std::get<double>(*find(*found, "if_bandwidth"));
  std::string const select0 = std::get<std::string>(*find(*found, "s_parameters.select"));
  double const level0 = std::get<double>(*find(*found, "generator.level"));
  std::println("[M] NAN settings as found: window {} to {} Hz, IF bandwidth {} Hz, select {}, level {} dBm", start0, stop0, bandwidth0, select0,
               level0);
  // Also when one of the test's asserts fails before the found values go back.
  restore_lines = {"FREQ:STAR " + scpi_hz(start0), "FREQ:STOP " + scpi_hz(stop0),
                   "MEAS:FUNC:SEL " + std::string{select0 == "reflection" ? "S22" : "S12"}, "SOUR:TG:POW " + scpi_number(level0)};

  auto const report = write(standard_nan_write(), "standard NAN");
  ASSERT_EQ(report.results.size(), 5U);
  for(auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const after = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "sweep.stop")), 1.05e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "generator.level")), -20.0);

  // The floor is 100 kHz.
  auto const refused = write({{Id{"sweep.start"}, Value{50e3}}}, "start 50 kHz");
  ASSERT_EQ(refused.results.size(), 1U);
  EXPECT_EQ(refused.results[0].outcome, Outcome::rejected);
  std::println("the 50 kHz start: {}", refused.results[0].message);
  EXPECT_NE(refused.results[0].message.find("-222"), std::string::npos) << refused.results[0].message;

  // The level rounds to whole dB.
  auto const level = write({{Id{"generator.level"}, Value{-23.5}}}, "level -23.5");
  ASSERT_EQ(level.results.size(), 1U);
  EXPECT_EQ(level.results[0].outcome, Outcome::coerced) << level.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level.results[0].value), -24.0);
  std::println("-23.5 dBm reads back {}", show(level.results[0].value));

  // The schema's channels follow.
  auto const select = write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}}, "select reflection");
  ASSERT_EQ(select.results.size(), 1U);
  EXPECT_NE(select.results[0].outcome, Outcome::rejected) << select.results[0].message;
  EXPECT_TRUE(select.schema_changed);
  EXPECT_EQ(device->schema().streams.front().channels, (std::vector<std::string>{"s22"}));
  EXPECT_EQ(show(select.results[0].value), "reflection");
  std::println("the selection reads back {}", show(select.results[0].value));

  write_ok({{Id{"sweep.start"}, Value{start0}},
            {Id{"sweep.stop"}, Value{stop0}},
            {Id{"if_bandwidth"}, Value{bandwidth0}},
            {Id{"s_parameters.select"}, Value{select0}},
            {Id{"generator.level"}, Value{level0}}},
           "restore the found");
  auto const restored =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"s_parameters.select"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "sweep.stop")), stop0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "if_bandwidth")), bandwidth0);
  EXPECT_EQ(show(*find(*restored, "s_parameters.select")), select0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "generator.level")), level0);
  restore_lines.clear(); // these are of the network analyzer; TearDown would send them to the spectrum analyzer
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

TEST_F(FshHardware, AFshDeliversANetworkAnalyzerFrame) {
  open(300ms);
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  write_ok(standard_nan_write(), "standard NAN");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const start = std::chrono::steady_clock::now();
  auto const frames = measure(1, 15s);
  std::println("the single measurement took {:.2f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  EXPECT_EQ(frame.channels[0].unit, "");
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(data, [](std::complex<float> value) { return std::isfinite(value.real()) && std::isfinite(value.imag()); }));
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  EXPECT_EQ(grid.count, 631U);
  for(char const *id : {"sweep.start", "sweep.stop", "if_bandwidth", "s_parameters.select", "generator.level", "calibration.active"}) {
    EXPECT_NE(find(frame.provenance, id), nullptr) << "provenance lacks " << id;
  }
  std::println("the flags hold uncalibrated {} overload {}", frame.uncalibrated, frame.overload);

  // The next frame's channel is s22.
  write_ok({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}}, "select reflection");
  auto const armed_second = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed_second.has_value());
  auto const second = measure(1, 15s);
  ASSERT_EQ(second.size(), 1U);
  EXPECT_EQ(second[0]->stream, "s_parameters");
  EXPECT_EQ(second[0]->channels[0].id, Id{"s22"});

  // The 13-value poll is due at once, the frame is read while the sweep runs.
  write_ok({{Id{"continuous"}, Value{true}}}, "continuous on");
  auto const watched = measure(1, 20s);
  ASSERT_EQ(watched.size(), 1U);
  EXPECT_EQ(watched[0]->stream, "s_parameters");
  EXPECT_EQ(watched[0]->channels[0].id, Id{"s22"});
  std::println("the continuous frame's sequence {}", watched[0]->settings_sequence);
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

// Port 2 through the 10 dB attenuator into port 1: S12 reads the attenuator's loss, median -9.92 dB, spread 0.27 dB.
TEST_F(FshHardware, AFshMeasuresTheThruOfTheTrackingGenerator) {
  if(!test_support::rf_setup("fsh_input_10db")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=fsh_input_10db is not set (port 2 through the 10 dB attenuator into port 1)";
  }
  open();
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  auto const found = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const start0 = std::get<double>(*find(*found, "sweep.start"));
  double const stop0 = std::get<double>(*find(*found, "sweep.stop"));
  double const level0 = std::get<double>(*find(*found, "generator.level"));
  std::println("[M] NAN level and window as found: {} dBm, {} to {} Hz", level0, start0, stop0);
  write_ok({{Id{"sweep.start"}, Value{950e6}},
            {Id{"sweep.stop"}, Value{1.05e9}},
            {Id{"if_bandwidth"}, Value{10e3}},
            {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
            {Id{"generator.level"}, Value{-20.0}}},
           "the thru's window and level"); // the generator at -20 dBm
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const frames = measure(1, 15s);
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  std::vector<double> magnitudes;
  magnitudes.reserve(data.size());
  for(auto const &value : data) {
    magnitudes.push_back(20.0 * std::log10(std::abs(value)));
  }
  auto sorted = magnitudes;
  std::ranges::sort(sorted);
  std::println("the thru's S12: median {:.3f} dB, min {:.3f} dB, max {:.3f} dB, spread {:.3f} dB", sorted[315], sorted.front(), sorted.back(),
               sorted.back() - sorted.front());
  EXPECT_NEAR(sorted[315], -10.0, 1.5) << "the thru's median is not at the 10 dB attenuator's loss; measured -9.92 dB on the bench";
  EXPECT_LT(sorted.back() - sorted.front(), 1.5) << "the thru is not flat over the window; measured spread 0.27 dB on the bench";
  // The measurement leaves the window unchanged.
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  auto const window_after = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(window_after.has_value()) << window_after.error().message;
  ASSERT_NE(find(*window_after, "sweep.start"), nullptr);
  ASSERT_NE(find(*window_after, "sweep.stop"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*window_after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*window_after, "sweep.stop")), 1.05e9);
  auto const phase_at = [&](std::size_t index) { return std::atan2(data[index].imag(), data[index].real()) * 180.0 / std::numbers::pi; };
  std::println("the phases: {:.1f}°, {:.1f}°, {:.1f}° at the first, middle and last point", phase_at(0), phase_at(315), phase_at(630));

  write_ok({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}, {Id{"generator.level"}, Value{level0}}},
           "restore the found level and window");
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

} // namespace
