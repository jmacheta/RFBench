#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "hw_soapy_fixture.hpp"

#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using namespace hw_soapy_test;

TEST_F(SoapyHardware, ALimeSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_FALSE(found.empty()) << "the LimeSDR was not discovered";
  EXPECT_EQ(found[0].serial, serial);
  EXPECT_TRUE(found[0].address.starts_with("soapy:driver=lime"));
  EXPECT_TRUE(found[0].label.starts_with("LimeSDR")) << "the label names the unit: " << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  std::println("[discovery] {} — {}", found[0].address, found[0].label);
}

TEST_F(SoapyHardware, ALimeSdrOpens) {
  open();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_TRUE(std::get<std::string>(*find(*all, "info.hardware")).starts_with("LimeSDR")) << "info.hardware";
  // the LimeSDR does not report its serial through getHardwareInfo
  std::println("[open] info.serial '{}' (discovery serial '{}')", std::get<std::string>(*find(*all, "info.serial")), serial);
  auto const schema = dev().schema();
  std::println("[open] {}", schema.device_label);
  for(Parameter const &param : schema.parameters) {
    if(!param.ranges.empty()) {
      std::println("[open] {} {}..{}", param.id, param.ranges.front().min, param.ranges.back().max);
    }
    if(param.id == "antenna") {
      for(Choice const &choice : param.choices) {
        std::println("[open] antenna {}", choice.id);
      }
    }
  }
}

TEST_F(SoapyHardware, ALimeSdrReadsBackEverySetting) {
  open();
  Schema const schema = dev().schema();
  auto const check_one = [&](Id const &id, Value value) { check_setting(dev(), progress, id, std::move(value)); };
  // rf.* and trace.fft_size are read-only results.
  check_one("sweep.center", Value{fit(433e6, span_of(schema, "sweep.center"))});
  check_one("sweep.span", Value{2e6});
  check_one("rbw", Value{20e3});
  check_one("gain", Value{fit(20.0, span_of(schema, "gain"))});
  for(Parameter const &param : schema.parameters) {
    if(param.id.starts_with("gain.") && !param.ranges.empty()) {
      check_one(param.id, Value{fit((param.ranges.front().min + param.ranges.front().max) / 2, span_of(schema, param.id))});
    }
  }
  std::string const antenna = first_choice(schema, "antenna");
  if(!antenna.empty()) {
    check_one("antenna", Value{antenna});
  }
  check_one("receiver", Value{std::string{"rx1"}});
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_F(SoapyHardware, ALimeSdrReadsBackEveryReceiveControl) {
  open();
  Schema const schema = dev().schema();
  StartState const guard{dev(),
                         progress,
                         {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"}, Id{"rf.bandwidth"}, Id{"rf.sample_rate.auto"},
                          Id{"rf.bandwidth.auto"}, Id{"rf.oversampling"}, Id{"rf.gfir"}, Id{"rf.dc_offset_mode"}, Id{"rf.dc_offset.re"},
                          Id{"rf.dc_offset.im"}, Id{"rf.iq_balance.re"}, Id{"rf.iq_balance.im"}, Id{"clock.source"}, Id{"clock.reference_rate"}}};
  auto const check_one = [&](Id const &id, Value value) {
    check_setting(dev(), progress, id, std::move(value));
    expect_trace_frame(dev(), progress);
  };
  // a window wider than the fixed rate holds
  check_one("rf.sample_rate.auto", Value{false});
  double const fixed_rate = fit(10e6, span_of(schema, "rf.sample_rate"));
  check_one("rf.sample_rate", Value{fixed_rate});
  double const usable = 0.4 * fixed_rate; // above the LO
  auto const wide = dev().write({{Id{"sweep.span"}, Value{usable * 2}}}, progress);
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  ASSERT_EQ(wide->results.size(), 1U);
  EXPECT_EQ(wide->results[0].outcome, Outcome::coerced) << "the too-wide window was not coerced: " << wide->results[0].message;
  auto const edges = dev().read(std::vector<Id>{"sweep.stop", "rf.frequency"}, progress);
  ASSERT_TRUE(edges.has_value());
  EXPECT_NEAR(real(*edges, "sweep.stop") - real(*edges, "rf.frequency"), usable, 5.0); // the PLL's step
  expect_trace_frame(dev(), progress);
  // the device rounds the bandwidth
  check_one("rf.bandwidth.auto", Value{false});
  check_one("rf.bandwidth", Value{fit(2e6, span_of(schema, "rf.bandwidth"))});
  // Ratio 32 needs a 640 MHz master clock (rate × 2 × ratio) at 10 MHz, beyond the CGEN range: the device rejects it.
  for(std::int64_t ratio : {std::int64_t{0}, std::int64_t{1}, std::int64_t{2}, std::int64_t{4}, std::int64_t{8}, std::int64_t{16}}) {
    check_one("rf.oversampling", Value{ratio});
  }
  auto const ratio_32 = written({{Id{"rf.oversampling"}, Value{std::int64_t{32}}}});
  ASSERT_EQ(ratio_32.results.size(), 1U);
  EXPECT_EQ(ratio_32.results[0].outcome, Outcome::rejected) << ratio_32.results[0].message;
  auto const ratio_now = dev().read(std::vector<Id>{"rf.oversampling"}, progress);
  ASSERT_TRUE(ratio_now.has_value());
  EXPECT_EQ(std::get<std::int64_t>(*find(*ratio_now, "rf.oversampling")), 16);
  check_setting(dev(), progress, "rf.sample_rate", Value{8e6});
  check_one("rf.oversampling", Value{std::int64_t{0}});
  check_one("rf.gfir", Value{true});
  check_one("rf.gfir", Value{false});
  check_one("rf.dc_offset_mode", Value{true});
  check_one("rf.dc_offset_mode", Value{false});
  check_one("rf.dc_offset.re", Value{0.25});
  check_one("rf.dc_offset.im", Value{-0.25});
  check_one("rf.iq_balance.re", Value{1.0});
  check_one("rf.iq_balance.im", Value{0.0});
  std::string const external = first_choice(schema, "clock.source") == "internal" ? "external" : "internal";
  check_one("clock.source", Value{external});
  check_one("clock.reference_rate", Value{40e6});
  auto const master = dev().read(std::vector<Id>{"clock.master_rate"}, progress);
  ASSERT_TRUE(master.has_value());
  std::println("[lime] clock.master_rate {} Hz", real(*master, "clock.master_rate"));
}

TEST_F(SoapyHardware, ALimeSdrStatusSensorsAreRead) {
  open();
  Schema const schema = dev().schema();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  for(Parameter const &param : schema.parameters) {
    if(!param.id.starts_with("status.")) {
      continue;
    }
    auto const *value = find(*all, param.id);
    ASSERT_NE(value, nullptr) << param.id << ": the read has no entry";
    if(auto const *number = std::get_if<double>(value)) {
      std::println("[sensor lime] {} {} {}", param.id, *number, param.unit);
    } else if(auto const *flag = std::get_if<bool>(value)) {
      std::println("[sensor lime] {} {}", param.id, *flag ? "true" : "false");
    } else {
      ADD_FAILURE() << param.id << ": the sensor carries no value";
    }
  }
}

// LimeSuite does not tune the receive LO to exactly 1200 MHz, where it starts, and reports no error.
TEST_F(SoapyHardware, ALimeSdrLocksItsLoAtTwelveHundredMHz) {
  open();
  auto const locked_at = [&]() -> std::pair<bool, double> {
    auto const back = dev().read(std::vector<Id>{"status.lo_locked", "rf.frequency"}, progress);
    if(!back.has_value()) {
      return {false, 0};
    }
    auto const *locked = std::get_if<bool>(find(*back, "status.lo_locked"));
    return {locked != nullptr && *locked, real(*back, "rf.frequency")};
  };
  EXPECT_TRUE(locked_at().first) << "after the open";
  auto const edges = dev().read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(edges.has_value());
  double const start = real(*edges, "sweep.start");
  double const stop = real(*edges, "sweep.stop");
  ASSERT_TRUE(dev().write({{"sweep.start", start + 1e9}, {"sweep.stop", stop + 1e9}}, progress).has_value());
  double const guard = start + 1e9 - locked_at().second;
  ASSERT_TRUE(dev().write({{"sweep.start", 1200e6 + guard}, {"sweep.stop", 1200e6 + guard + stop - start}}, progress).has_value());
  auto const [locked, lo_hz] = locked_at();
  EXPECT_TRUE(locked);
  EXPECT_NEAR(lo_hz, 1200e6, 100);
}

TEST_F(SoapyHardware, ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap) {
  open();
  // the window that derives 10 MS/s
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(10e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::println("[iq 10 MS/s] {} iq frames, {} samples in {:.2f} s, {} gaps, {} x-discontinuities, mean {:.2f} MS/s", sink.iq_frames(),
               sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0U);
  EXPECT_EQ(sink.gaps(), 0U) << "the iq stream overflowed within 10 s at 10 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0U) << "the iq x axis is not consecutive";
}

TEST_F(SoapyHardware, ALimeSdrFindsTheHighestSustainableSampleRate) {
  open();
  // Windows that derive the rate; the run stops at the first rate the device does not sustain.
  std::array const steps = {10e6, 15e6, 20e6, 25e6, 30e6, 40e6, 50e6, 61.44e6};
  double highest_sustained = 0;
  for(double const rate : steps) {
    auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
    ASSERT_EQ(report.results.size(), 1U);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
    auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
    ASSERT_TRUE(back.has_value());
    double const read_back = real(*back, "rf.sample_rate"); // the chip's rate, which is not always the requested one
    CountingSink sink;
    auto const start = std::chrono::steady_clock::now();
    sink.skip_first(100ms);
    sink.deadline(start + 10s);
    (void)dev().acquire(sink); // NOLINT(bugprone-unused-return-value): the ladder measures the sink's counted frames; a failed run only ends it
    double const elapsed_s = sink.counted_seconds();
    double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
    bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
    std::println("[rate] asked {:.2f} MS/s, device reads {:.2f} MS/s: measured {:.2f} MS/s ({:.1f} MB/s CF32), {} gaps -> {}", rate / 1e6,
                 read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
    if(!sustained) {
      break;
    }
    highest_sustained = read_back;
  }
  std::println("[rate] highest sustained {:.2f} MS/s = {:.1f} MB/s of CF32", highest_sustained / 1e6, highest_sustained * 8 / 1e6);
  EXPECT_GT(highest_sustained, 0.0);
}

TEST_F(SoapyHardware, ALimeSdrTunesANarrowWindowBelow30MHzAndBack) {
  open();
  for(double const center : {100e6, 7e6, 1e6, 100e6, 3e6}) {
    auto const report = written({{Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{100e3}}});
    for(WriteResult const &result : report.results) {
      EXPECT_EQ(result.outcome, Outcome::applied) << result.id << " at " << center << " Hz: " << result.message;
    }
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 30s);
    auto const run = dev().acquire(sink);
    EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
    EXPECT_TRUE(sink.first_trace().has_value()) << "no trace frame at " << center << " Hz";
    auto const back = dev().read(std::vector<Id>{"status.lo_locked"}, progress);
    ASSERT_TRUE(back.has_value() && !back->empty());
    EXPECT_EQ(back->front().second, Value{true}) << "the LO is not locked at " << center << " Hz";
  }
}

TEST_F(SoapyHardware, ALimeSdrTraceFrameAtOneHundredMHz) {
  open();
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  // the LO is at least the guard below the start
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 99e6) << "the LO is not below the window";
  std::println("[trace] {} bins, axis {}..{} Hz, LO {} Hz, max {:.1f} dBFS", grid->count, grid->start, grid->stop, lo_hz,
               *std::ranges::max_element(*magnitude));
}

TEST_F(SoapyHardware, ALimeSdrZeroSpanFrameHasATimeAxis) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{100e6}},
                               {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.5}},
                               {Id{"sweep.points"}, Value{std::int64_t{101}}}});
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_EQ(magnitude->size(), 101U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "s");
  EXPECT_EQ(grid->count, 101U);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  // The LO sits below the zero-width window, so the level is not the DC spike's.
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 100e6) << "the LO is not below the center";
  std::println("[zero span] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", static_cast<std::size_t>(grid->count), grid->stop, lo_hz,
               *std::ranges::max_element(*magnitude));
  // as the session found them
  written({{Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{2e6}},
           {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

// The LO's DC spike, left uncorrected, stays outside the frame; the test tone lands where the LO and the rate put it.
TEST_F(SoapyHardware, ALimeSdrTraceFrameShowsTheTestToneAtItsFrequency) {
  open();
  StartState const restore{dev(), progress, {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.dc_offset_mode"}}};
  written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}, {Id{"rbw"}, Value{10e3}}, {Id{"rf.dc_offset_mode"}, Value{false}}});
  auto const quiet = one_trace(dev());
  ASSERT_TRUE(quiet.has_value());
  auto const *grid = std::get_if<Grid>(&quiet->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  double const rate = real(*back, "rf.sample_rate");
  EXPECT_GE(96e6 - lo_hz, least_lo_distance_hz - 1.0) << "the LO is closer to the window than the guard"; // 1 Hz: the PLL's step
  // the spike's skirt reaches about 100 kHz from the LO
  auto const *levels = std::get_if<std::vector<float>>(&quiet->channels[0].data);
  ASSERT_NE(levels, nullptr);
  std::vector<float> sorted(levels->begin(), levels->end());
  std::ranges::sort(sorted);
  double const floor_dbfs = sorted[sorted.size() / 2];
  auto const edge = static_cast<std::ptrdiff_t>(static_cast<double>(levels->size()) * 100e3 / 8e6);
  double const edge_dbfs = *std::ranges::max_element(levels->begin(), levels->begin() + edge);
  std::println("[tone off] floor {:.1f} dBFS, first 100 kHz max {:.1f} dBFS, LO {} Hz", floor_dbfs, edge_dbfs, lo_hz);
  EXPECT_LT(edge_dbfs, floor_dbfs + 20.0) << "the DC spike reaches into the frame";

  TestTone const tone{*chip};
  auto const frame = one_trace(dev());
  ASSERT_TRUE(frame.has_value());
  Peak const peak = peak_of(*frame);
  std::println("[tone] {:.1f} dBFS at {:.4f} MHz, expected {:.4f} MHz", peak.level, peak.hz / 1e6, (lo_hz + (rate / 8)) / 1e6);
  EXPECT_GT(peak.level, -3.0);
  EXPECT_NEAR(peak.hz, lo_hz + (rate / 8), 2 * 8e6 / 1000); // two of the frame's points
}

// The tone sits an eighth of the rate above the LO. At 15.2 MS/s that is inside the spectrum's window; at 1.6 MS/s and 256 points it is as far as
// the zero span's center, 150 kHz and 8 bins.
TEST_F(SoapyHardware, ALimeSdrZeroSpanAtTheTestToneAgreesWithTheSpectrumPeak) {
  open();
  StartState const restore{dev(), progress, {Id{"rf.sample_rate.auto"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"sweep_time"}}};
  TestTone const tone{*chip};
  written({{Id{"rbw"}, Value{100e3}}, {Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{4e6}}, {Id{"rf.sample_rate"}, Value{15.2e6}}});
  auto const spectrum = one_trace(dev());
  ASSERT_TRUE(spectrum.has_value());
  Peak const peak = peak_of(*spectrum);

  auto const report = written({{Id{"rf.sample_rate"}, Value{1.6e6}},
                               {Id{"rbw"}, Value{23.6e3}}, // the flat top's 3.77 bins
                               {Id{"sweep.center"}, Value{peak.hz}},
                               {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.1}}});
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const zero = one_trace(dev());
  ASSERT_TRUE(zero.has_value());
  EXPECT_EQ(zero->x.unit, "s");
  auto const *levels = std::get_if<std::vector<float>>(&zero->channels[0].data);
  ASSERT_NE(levels, nullptr);
  ASSERT_GT(levels->size(), 10U);
  std::vector<float> sorted(levels->begin(), levels->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  std::println("[tone zero] spectrum peak {:.2f} dBFS at {:.4f} MHz, zero-span median {:.2f} dBFS", peak.level, peak.hz / 1e6, median_dbfs);
  EXPECT_GT(peak.level, -3.0);
  EXPECT_NEAR(median_dbfs, peak.level, 1.5);
}

TEST_F(SoapyHardware, ALimeSdrMaxHoldIsAtLeastClearWrite) {
  open();
  // No input port: the floor needs no signal.
  written(
      {{Id{"antenna"}, Value{std::string{"none"}}}, {Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  // a baseline: printed, not asserted
  CountingSink clear;
  clear.stop_after_trace();
  clear.deadline(std::chrono::steady_clock::now() + 30s);
  auto const clear_result = dev().acquire(clear);
  EXPECT_TRUE(clear_result.has_value()) << (clear_result.has_value() ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // the mode write restarts the hold: its first frame is a clear-write frame
  written({{Id{"trace[1].mode"}, Value{"max_hold"}}});
  CountingSink hold;
  hold.keep_first_and_last();
  hold.deadline(std::chrono::steady_clock::now() + 2s);
  auto const hold_result = dev().acquire(hold);
  EXPECT_TRUE(hold_result.has_value()) << (hold_result.has_value() ? "" : hold_result.error().message);
  ASSERT_TRUE(hold.first_trace().has_value()) << "no held trace frame arrived";
  ASSERT_TRUE(hold.last_trace().has_value()) << "no last held trace frame arrived";
  auto const *first_levels = std::get_if<std::vector<float>>(&hold.first_trace()->channels[0].data);
  auto const *last_levels = std::get_if<std::vector<float>>(&hold.last_trace()->channels[0].data);
  ASSERT_NE(first_levels, nullptr);
  ASSERT_NE(last_levels, nullptr);
  ASSERT_EQ(first_levels->size(), last_levels->size());
  std::size_t lost = 0;
  for(auto const index : iota(std::size_t{0}, last_levels->size())) {
    if((*last_levels)[index] < (*first_levels)[index]) {
      ++lost;
    }
  }
  EXPECT_EQ(lost, 0U) << "the max hold lost " << lost << " points of its own first frame";
  std::size_t below_clear = 0;
  auto const comparable = std::min(last_levels->size(), clear_levels->size());
  for(auto const index : iota(std::size_t{0}, comparable)) {
    if((*last_levels)[index] < (*clear_levels)[index]) {
      ++below_clear;
    }
  }
  std::println("[max hold] {} points held over 2 s, {} below the earlier clear-write frame (about one point in sixty of the floor)",
               last_levels->size(), below_clear);
}

TEST_F(SoapyHardware, ALimeSdrAverageLowersTheFloorSpread) {
  open();
  // No input port: the floor needs no signal.
  written(
      {{Id{"antenna"}, Value{std::string{"none"}}}, {Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  // the spread's reference
  CountingSink clear;
  clear.stop_after_trace();
  clear.deadline(std::chrono::steady_clock::now() + 30s);
  auto const clear_result = dev().acquire(clear);
  EXPECT_TRUE(clear_result.has_value()) << (clear_result.has_value() ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // 26 frames, so the last one averages a full window of 20
  written({{Id{"trace[1].mode"}, Value{"average"}}, {Id{"trace[1].average_count"}, Value{std::int64_t{20}}}});
  CountingSink avg;
  avg.stop_after_trace_frames(26);
  avg.deadline(std::chrono::steady_clock::now() + 60s);
  auto const avg_result = dev().acquire(avg);
  EXPECT_TRUE(avg_result.has_value()) << (avg_result.has_value() ? "" : avg_result.error().message);
  ASSERT_TRUE(avg.last_trace().has_value()) << "no averaged trace frame arrived";
  auto const *avg_levels = std::get_if<std::vector<float>>(&avg.last_trace()->channels[0].data);
  ASSERT_NE(avg_levels, nullptr);
  ASSERT_EQ(clear_levels->size(), avg_levels->size());
  // The floor: the points at or below the clear-write frame's median. The spread: the deviation of the differences of adjacent floor
  // points, where slow antenna features cancel.
  auto const spread = [](std::vector<float> const &levels, double median) {
    std::vector<double> diffs;
    auto const pairs = levels.size() >= 2 ? levels.size() - 1 : 0;
    for(auto const index : iota(std::size_t{0}, pairs)) {
      if(levels[index] <= median && levels[index + 1] <= median) {
        diffs.push_back(std::abs(static_cast<double>(levels[index + 1]) - static_cast<double>(levels[index])));
      }
    }
    if(diffs.size() < 10) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    double total = 0;
    for(double const difference : diffs) {
      total += difference;
    }
    double const mean = total / static_cast<double>(diffs.size());
    double squared_total = 0;
    for(double const difference : diffs) {
      squared_total += (difference - mean) * (difference - mean);
    }
    double const var = squared_total / static_cast<double>(diffs.size());
    return std::sqrt(var);
  };
  std::vector<double> sorted(clear_levels->begin(), clear_levels->end());
  std::ranges::sort(sorted);
  double const floor_median = sorted[sorted.size() / 2];
  double const clear_spread = spread(*clear_levels, floor_median);
  double const avg_spread = spread(*avg_levels, floor_median);
  std::println("[average] floor spread {:.2f} dB clear-write, {:.2f} dB averaged over 20 frames ({:.1f}×)", clear_spread, avg_spread,
               clear_spread / avg_spread);
  EXPECT_LE(avg_spread, clear_spread / 2.0) << "the average did not lower the floor spread by 2×";
}

// The noise floor repeats from sweep to sweep (a block that still carries the retune does not) and is continuous across the seams.
TEST_F(SoapyHardware, ALimeSdrTracesAWindowWiderThanOneCapture) {
  open();
  StartState const restore{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"sweep.points"}}};
  // No input port: what LNAW picks up on this bench (900 MHz) moves the floor.
  auto const report = written({{Id{"antenna"}, Value{std::string{"none"}}},
                               {Id{"sweep.start"}, Value{70e6}},
                               {Id{"sweep.stop"}, Value{1000e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  // coerced to the bin count: one bin per point
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  // The LO sits at least the 6 MHz near-LO strip below each sub-window: a step is 0.8 · rate / 2 − 6 MHz = 18.576 MHz wide, 51 steps.
  double const rate = 61.44e6;
  double const lo_dist = 6e6; // the near-LO strip
  auto const n_steps = static_cast<std::size_t>(std::ceil(930e6 / ((0.8 * rate / 2) - lo_dist)));
  // One sweep in about a hundred steps would carry the retune if it is not dropped.
  std::size_t const n_sweeps = 8;
  std::vector<std::vector<double>> floors(n_steps); // each step's noise floor, one per sweep
  std::vector<double> power;
  double grid_start = 0;
  double grid_stop = 0;
  std::uint32_t grid_count = 0;
  double sweep_s = 0;
  for(auto const sweep : iota(std::size_t{0}, n_sweeps)) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 120s);
    auto const acquire_start = std::chrono::steady_clock::now();
    auto const result = dev().acquire(sink);
    sweep_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - acquire_start).count();
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
    Frame const &frame = *sink.first_trace();
    EXPECT_EQ(frame.stream, "trace");
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "trace[1]");
    EXPECT_EQ(frame.channels[0].unit, "dBFS");
    auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
    ASSERT_NE(magnitude, nullptr);
    ASSERT_GT(magnitude->size(), 0U);
    EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; }))
        << "a level is not finite dBFS";
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(frame.x.unit, "Hz");
    EXPECT_EQ(grid->count, magnitude->size());
    if(sweep == 0) {
      grid_start = grid->start;
      grid_stop = grid->stop;
      grid_count = grid->count;
      power.assign(magnitude->size(), 0.0);
    }
    for(auto const index : iota(std::size_t{0}, magnitude->size())) {
      power[index] += std::pow(10.0, static_cast<double>((*magnitude)[index]) / 10.0);
    }
    for(auto const step : iota(std::size_t{0}, n_steps)) {
      // the step's quarter-percentile level, two bins inside its edges
      std::vector<float> part(magnitude->begin() + static_cast<std::ptrdiff_t>((step * magnitude->size() / n_steps) + 2),
                              magnitude->begin() + static_cast<std::ptrdiff_t>(((step + 1) * magnitude->size() / n_steps) - 2));
      std::ranges::sort(part);
      floors[step].push_back(part[part.size() / 4]);
    }
  }
  double largest_bump_db = 0;
  for(auto const step : iota(std::size_t{0}, n_steps)) {
    std::vector<double> sorted_floor = floors[step];
    std::ranges::sort(sorted_floor);
    double const bump_db = sorted_floor.back() - sorted_floor[sorted_floor.size() / 2];
    largest_bump_db = std::max(largest_bump_db, bump_db);
    EXPECT_LT(bump_db, 4.0) << "one sweep's noise floor of step " << step << " stands above the other sweeps'";
  }
  EXPECT_DOUBLE_EQ(grid_start, 70e6);
  EXPECT_DOUBLE_EQ(grid_stop, 1000e6);
  std::vector<float> avg(power.size());
  for(auto const index : iota(std::size_t{0}, power.size())) {
    avg[index] = static_cast<float>(10.0 * std::log10(power[index] / static_cast<double>(n_sweeps)));
  }
  std::vector<float> sorted(avg);
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  // A biased near-LO floor or a leaked spike makes a step of 10–15 dB at a sub-window boundary.
  expect_seams_continuous(avg, n_steps, 4.0);
  std::println("[wide sweep] {} steps, {} points, {} sweeps in {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, largest floor bump {:.1f} dB", n_steps,
               static_cast<std::size_t>(grid_count), n_sweeps, sweep_s, grid_start, grid_stop, median_dbfs, largest_bump_db);

  TestTone const tone{*chip};
  auto const toned = one_trace(dev());
  ASSERT_TRUE(toned.has_value());
  auto const *levels = std::get_if<std::vector<float>>(&toned->channels[0].data);
  ASSERT_NE(levels, nullptr);
  double const bin_hz = 930e6 / static_cast<double>(levels->size() - 1);
  for(auto const step : iota(std::size_t{0}, n_steps)) {
    auto const first = static_cast<std::ptrdiff_t>(step * levels->size() / n_steps);
    auto const last = static_cast<std::ptrdiff_t>((step + 1) * levels->size() / n_steps);
    auto const top = std::max_element(levels->begin() + first, levels->begin() + last);
    double const found_hz = 70e6 + (bin_hz * static_cast<double>(top - levels->begin()));
    // the step's LO is lo_dist below its sub-window, the tone an eighth of the rate above the LO
    double const expected_hz = 70e6 + (930e6 * static_cast<double>(step) / static_cast<double>(n_steps)) - lo_dist + (rate / 8);
    EXPECT_GT(*top, -6.0F) << "no tone in step " << step;
    EXPECT_NEAR(found_hz, expected_hz, 2 * bin_hz) << "the tone of step " << step << " is misplaced";
  }
}

// The chip's own offset, on the terminated input.
TEST_F(SoapyHardware, ALimeSdrDcOffsetModeChangesTheCentreBin) {
  open();
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.dc_offset_mode"}}};
  written({{Id{"antenna"}, Value{std::string{"lnaw"}}},
           {Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{span_for_rate(2e6)}},
           {Id{"rbw"}, Value{10e3}}});
  auto const measure = [&](bool mode) {
    check_setting(dev(), progress, "rf.dc_offset_mode", Value{mode});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 1s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_GT(sink.iq_samples(), 0U) << "no iq samples arrived";
    return sink.iq_mean();
  };
  std::complex<double> const on_mean = measure(true);
  std::complex<double> const off_mean = measure(false);
  std::println("[dc lime] the centre bin with the mode on {:.6f}{:+.6f}j (|{:.6f}|), off {:.6f}{:+.6f}j (|{:.6f}|)", on_mean.real(), on_mean.imag(),
               std::abs(on_mean), off_mean.real(), off_mean.imag(), std::abs(off_mean));
  // The correction suppresses the spike by well over 20 times.
  EXPECT_TRUE(std::isfinite(on_mean.real()) && std::isfinite(on_mean.imag()));
  EXPECT_TRUE(std::isfinite(off_mean.real()) && std::isfinite(off_mean.imag()));
  EXPECT_GT(std::abs(off_mean), 5.0 * std::abs(on_mean))
      << "the DC offset mode does not move the centre bin: on |" << std::abs(on_mean) << "|, off |" << std::abs(off_mean) << "|";
}

// No input port is selected, so the two noise floors are comparable.
TEST_F(SoapyHardware, ALimeSdrMimoDeliversBothChannels) {
  open();
  auto const schema = dev().schema();
  ASSERT_NE(find_param(schema, "receiver"), nullptr) << "the receiver choice is not offered on the LimeSDR";
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  // the same gain on both channels and no input port
  Values const changes{{Id{"receiver"}, Value{std::string{"both"}}},
                       {Id{"gain"}, Value{fit(20.0, span_of(schema, "gain"))}},
                       {Id{"rx[2].gain"}, Value{fit(20.0, span_of(schema, "gain"))}},
                       {Id{"sweep.center"}, Value{100e6}},
                       {Id{"sweep.span"}, Value{span_for_rate(10e6)}},
                       {Id{"antenna"}, Value{std::string{"none"}}},
                       {Id{"rx[2].antenna"}, Value{std::string{"none"}}}};
  auto const report = written(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(report.schema_changed) << "the toggle changed the schema and did not say so";
  auto const back = dev().read(std::vector<Id>{"rf.sample_rate", "trace.fft_size"}, progress);
  ASSERT_TRUE(back.has_value());
  double const rate = real(*back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(*back, "trace.fft_size"));
  CountingSink sink;
  sink.keep_first_and_last();
  sink.expect_iq_channels(2);
  sink.skip_first(500ms); // the blocks the driver buffered before the rate write are not counted
  sink.deadline(std::chrono::steady_clock::now() + 5s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_GT(sink.iq_frames(), 0U) << "no iq frame arrived";
  EXPECT_EQ(sink.iq_channel_violations(), 0U) << "an iq frame did not carry both channels";
  double const elapsed_s = sink.counted_seconds();
  double const measured_msps = static_cast<double>(sink.iq_frames()) * static_cast<double>(fft_size) / elapsed_s / 1e6;
  std::println("[mimo] {} iq frames in {:.2f} s: {:.2f} MS/s per channel (device {:.2f} MS/s), {} gaps", sink.iq_frames(), elapsed_s, measured_msps,
               rate / 1e6, sink.gaps());
  EXPECT_GE(measured_msps, 0.9 * rate / 1e6) << "the stream did not deliver at the configured rate";
  auto const &trace = *sink.first_trace();
  ASSERT_EQ(trace.channels.size(), 2U);
  EXPECT_EQ(trace.channels[0].id, "trace[1]");
  EXPECT_EQ(trace.channels[1].id, "trace[2]");
  auto const *first = std::get_if<std::vector<float>>(&trace.channels[0].data);
  auto const *second = std::get_if<std::vector<float>>(&trace.channels[1].data);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_FALSE(first->empty());
  ASSERT_FALSE(second->empty());
  std::vector<float> sorted(first->begin(), first->end());
  std::ranges::sort(sorted);
  double const floor_first = sorted[sorted.size() / 2];
  std::vector<float> sorted2(second->begin(), second->end());
  std::ranges::sort(sorted2);
  double const floor_second = sorted2[sorted2.size() / 2];
  std::println("[mimo] trace noise floors {:.1f} / {:.1f} dBFS", floor_first, floor_second);
  EXPECT_LT(std::abs(floor_first - floor_second), 6.0) << "the two channels' noise floors differ by more than a few dB";

  // the tone, an eighth of the 10 MS/s above the LO, lies inside the window
  TestTone const tone{*chip, 1};
  auto const toned = one_trace(dev());
  ASSERT_TRUE(toned.has_value());
  std::println("[mimo tone] trace[1] max {:.1f} dBFS, trace[2] max {:.1f} dBFS", peak_of(*toned, 0).level, peak_of(*toned, 1).level);
  EXPECT_GT(peak_of(*toned, 1).level, -3.0);
  EXPECT_LT(peak_of(*toned, 0).level, -40.0) << "the second channel's tone shows in the first channel";

  // A retune that stalls the stream takes seconds, and a block with samples missing smears the tone.
  (void)written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}}});
  auto const begin = std::chrono::steady_clock::now();
  TestTone const stepped_tone{*chip, 1, "4"}; // a quarter of the rate above the LO: inside every step's sub-window
  CountingSink swept;
  swept.stop_after_trace_frames(5);
  swept.deadline(begin + 15s);
  auto const run = dev().acquire(swept);
  EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  std::println("[mimo sweep] 5 sweeps of 100 MHz in {:.2f} s", std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
  ASSERT_TRUE(swept.last_trace().has_value()) << "no stepped sweep on both channels";
  EXPECT_LT(std::chrono::steady_clock::now() - begin, 10s);
  auto const *const levels = std::get_if<std::vector<float>>(&swept.last_trace()->channels.at(1).data);
  ASSERT_NE(levels, nullptr);
  auto const smeared = std::ranges::count_if(*levels, [](float level) { return level > -40; });
  std::println("[mimo sweep] trace[2] max {:.1f} dBFS, {} of {} points above -40 dBFS", peak_of(*swept.last_trace(), 1).level, smeared,
               levels->size());
  EXPECT_GT(peak_of(*swept.last_trace(), 1).level, -3.0);
  EXPECT_LT(smeared, static_cast<std::ptrdiff_t>(levels->size() / 10));
}

// The receivers share one LO: tuning the second alone must leave no digital shift in the first. With the DC correction off, the
// chip's own offset stands at 0 Hz of the samples, and a shift moves it.
TEST_F(SoapyHardware, ALimeSdrFirstReceiverStaysOnItsFrequencyWhileTheSecondIsTuned) {
  open();
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rf.dc_offset_mode"}}};
  auto const offset = [&] {
    check_setting(dev(), progress, "rf.dc_offset_mode", Value{false});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 1s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_GT(sink.iq_samples(), 0U) << "no iq samples arrived";
    return std::abs(sink.iq_mean());
  };
  (void)written({{Id{"antenna"}, Value{std::string{"none"}}}, {Id{"sweep.span"}, Value{4e6}}, {Id{"sweep.center"}, Value{449e6}}});
  double const before = offset();
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  for(double const center : {450e6, 449e6}) {
    (void)written({{Id{"sweep.center"}, Value{center}}});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 200ms);
    EXPECT_TRUE(dev().acquire(sink).has_value());
  }
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  double const after = offset();
  std::println("[lime lo] the first receiver's DC offset {:.6f} before, {:.6f} after the second was tuned", before, after);
  EXPECT_GT(after, before / 3) << "the first receiver is shifted from its frequency";
  // Nor may the second's frequency stall a sweep of the first past it.
  (void)written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}}});
  CountingSink swept;
  swept.stop_after_trace_frames(2);
  swept.deadline(std::chrono::steady_clock::now() + 10s);
  auto const run = dev().acquire(swept);
  EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  EXPECT_TRUE(swept.last_trace().has_value()) << "no sweep past the second receiver's frequency";
}

TEST_F(SoapyHardware, ALimeSdrControlsEachReceiverOnItsOwn) {
  open();
  StartState const guard{dev(), progress, {Id{"receiver"}, Id{"antenna"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}});
  auto const read = [this](char const *id) {
    auto const back = dev().read(std::vector<Id>{Id{id}}, progress);
    return back.has_value() ? back->front().second : Value{};
  };
  auto const floors = [this](double first_db, double second_db) {
    (void)written({{Id{"gain"}, Value{first_db}}, {Id{"rx[2].gain"}, Value{second_db}}});
    auto const frame = one_trace(dev());
    EXPECT_TRUE(frame.has_value() && frame->channels.size() == 2);
    return frame.has_value() && frame->channels.size() == 2 ? std::pair{floor_of(*frame, 0), floor_of(*frame, 1)} : std::pair{0.0, 0.0};
  };
  auto const low = floors(10.0, 10.0);
  auto const second_up = floors(10.0, 60.0);
  auto const first_up = floors(60.0, 10.0);
  std::println("[receivers] floors rx1/rx2: 10/10 dB {:.1f}/{:.1f}, 10/60 dB {:.1f}/{:.1f}, 60/10 dB {:.1f}/{:.1f} dBFS", low.first, low.second,
               second_up.first, second_up.second, first_up.first, first_up.second);
  EXPECT_GT(second_up.second, low.second + 6.0) << "RX2's gain does not move RX2's floor";
  EXPECT_LT(std::abs(second_up.first - low.first), 3.0) << "RX2's gain moved RX1's floor";
  EXPECT_GT(first_up.first, low.first + 6.0) << "RX1's gain does not move RX1's floor";
  EXPECT_LT(std::abs(first_up.second - low.second), 3.0) << "RX1's gain moved RX2's floor";

  (void)written({{Id{"antenna"}, Value{std::string{"lnal"}}}, {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}}});
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal");
  EXPECT_EQ(std::get<std::string>(read("rx[2].antenna")), "lnaw");
  (void)written({{Id{"rx[2].antenna"}, Value{std::string{"lnah"}}}});
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal") << "RX2's antenna moved RX1's";
  (void)written({{Id{"gain"}, Value{20.0}}, {Id{"rx[2].gain"}, Value{40.0}}});
  double const gain_first = std::get<double>(read("gain"));
  double const gain_second = std::get<double>(read("rx[2].gain"));
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  EXPECT_EQ(std::get<double>(read("gain")), gain_second);
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnah");
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(std::get<double>(read("gain")), gain_first);
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal");
}

TEST_F(SoapyHardware, ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  open();
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  // The first acquire sets up the stream: after the first frame the close meets a readStream.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close] returned after {} ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  device.reset();
}

INSTANTIATE_TEST_SUITE_P(Pluto, PlutoHardware, testing::Values("usb", "ip"));

} // namespace
