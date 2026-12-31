#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

TEST_P(PlutoHardware, APlutoSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  std::string const want = "soapy:driver=plutosdr,uri=" + uri;
  auto const it = std::ranges::find_if(found, [&](Found const &candidate) { return candidate.address == want; });
  ASSERT_NE(it, found.end()) << "the LibreSDR was not discovered on the " << GetParam() << " transport";
  EXPECT_TRUE(it->label.starts_with("PlutoSDR")) << "the label names the unit and shows the transport: " << it->label;
  EXPECT_TRUE(it->serial.empty()) << "the enumeration carries no serial";
  EXPECT_FALSE(it->in_use);
  std::println("[discovery] {} — {}", it->address, it->label);
}

TEST_P(PlutoHardware, APlutoSdrOpens) {
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.hardware")), "ADALM-PLUTO") << "info.hardware";
  EXPECT_EQ(find(*all, "info.serial"), nullptr) << "the module reports no serial key";
  auto const schema = dev().schema();
  std::println("[open] {} at {}", schema.device_label, uri);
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

TEST_P(PlutoHardware, APlutoSdrReadsBackEverySetting) {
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
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_P(PlutoHardware, APlutoSdrReadsBackEveryReceiveControl) {
  Schema const schema = dev().schema();
  StartState const guard{dev(),
                         progress,
                         {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"}, Id{"rf.bandwidth"}, Id{"rf.sample_rate.auto"},
                          Id{"rf.bandwidth.auto"}, Id{"agc.mode"}, Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"}, Id{"rf.freq_correction"}}};
  auto const check_one = [&](Id const &id, Value value) {
    check_setting(dev(), progress, id, std::move(value));
    expect_trace_frame(dev(), progress);
  };
  // the rate stays within the sustained 8 MS/s
  check_one("rf.sample_rate.auto", Value{false});
  double const fixed_rate = fit(4e6, span_of(schema, "rf.sample_rate"));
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
  // Over usb the module's two choices, over ip: the four of libiio's gain_control_mode.
  check_one("agc.mode", Value{std::string{"manual"}});
  check_one("agc.mode", Value{std::string{"slow_attack"}});
  if(GetParam() == "ip") {
    check_one("agc.mode", Value{std::string{"fast_attack"}});
    check_one("agc.mode", Value{std::string{"hybrid"}});
    // The LibreSDR's firmware has no attributes for rf.dc_offset_mode and rf.iq_tracking; it refuses rf.freq_correction outside a
    // narrow window around its read value.
    std::array<Id, 2> const absent_rows = {Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"}};
    for(Id const &id : absent_rows) {
      if(find_param(schema, id) == nullptr) {
        std::println("[ip] {} is absent: the firmware does not carry its libiio attribute", id);
      }
    }
    auto const correction = dev().write({{Id{"rf.freq_correction"}, Value{5.0}}}, progress);
    ASSERT_TRUE(correction.has_value()) << correction.error().message;
    ASSERT_EQ(correction->results.size(), 1U);
    std::println("[ip] rf.freq_correction 5.0: outcome {} — {}", static_cast<int>(correction->results[0].outcome), correction->results[0].message);
  } else {
    std::println("[{}] the transport does not carry the libiio rows: rf.dc_offset_mode, rf.iq_tracking, "
                 "rf.freq_correction, rf.rssi and the fast_attack/hybrid AGC choices",
                 GetParam());
  }
  // Which of them the module tells depends on the transport.
  for(Id const &id : {Id{"info.hw_serial"}, Id{"info.fw_version"}}) {
    if(find_param(schema, id) != nullptr) {
      auto const info = dev().read({&id, 1}, progress);
      ASSERT_TRUE(info.has_value()) << info.error().message;
      std::println("[{}] {} '{}'", GetParam(), id, std::get<std::string>(*find(*info, id)));
    } else {
      std::println("[{}] {} is absent", GetParam(), id);
    }
  }
}

// The sensors travel through the module, not libiio: the same list over both transports.
TEST_P(PlutoHardware, APlutoSdrStatusSensorsAreRead) {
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
      std::println("[sensor {}] {} {} {}", GetParam(), param.id, *number, param.unit);
    } else if(auto const *flag = std::get_if<bool>(value)) {
      std::println("[sensor {}] {} {}", GetParam(), param.id, *flag ? "true" : "false");
    } else {
      // The module's sensor list is fixed: the LibreSDR lacks the adm1177 pair.
      std::println("[sensor {}] {} no value (the device does not carry it)", GetParam(), param.id);
    }
  }
  // The one sensor every bench device carries.
  auto const *temperature = find(*all, "status.temperature");
  ASSERT_NE(temperature, nullptr);
  EXPECT_TRUE(std::holds_alternative<double>(*temperature)) << "status.temperature carries no value";
}

TEST_P(PlutoHardware, APlutoSdrStreamsTenSecondsOfIqAtTwoMSpsWithNoGap) {
  // the window that derives 2 MS/s
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(2e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::println("[iq 2 MS/s {}] {} iq frames, {} samples in {:.2f} s, {} gaps, {} x-discontinuities, mean {:.2f} MS/s", GetParam(), sink.iq_frames(),
               sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0U);
  EXPECT_EQ(sink.gaps(), 0U) << "the iq stream reported a gap within 10 s at 2 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0U) << "the iq x axis is not consecutive";
  auto const fault = dev().read(std::vector<Id>{"status.receiver_fault"}, progress);
  ASSERT_TRUE(fault.has_value());
  EXPECT_EQ(std::get<std::string>(fault->at(0).second), "") << "the receiver stands still";
}

TEST_P(PlutoHardware, APlutoSdrFindsTheHighestSustainableSampleRate) {
  device.reset(); // the rate test opens each wire format itself
  std::array const steps = {1e6, 2e6, 2.5e6, 3e6, 4e6, 5e6, 6e6, 8e6, 10e6, 12e6, 15e6, 20e6, 25e6, 30e6};
  for(char const *format : {"CF32", "CS16"}) {
    ASSERT_TRUE(open_on_format(format)) << open_error;
    double highest_sustained = 0;
    for(double const rate : steps) {
      auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
      ASSERT_EQ(report.results.size(), 1U);
      EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
      auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
      ASSERT_TRUE(back.has_value());
      double const read_back = real(*back, "rf.sample_rate");
      CountingSink sink;
      auto const start = std::chrono::steady_clock::now();
      sink.skip_first(100ms);
      sink.deadline(start + 10s);
      (void)dev().acquire(sink); // NOLINT(bugprone-unused-return-value): the ladder measures the sink's counted frames; a failed run only ends it
      double const elapsed_s = sink.counted_seconds();
      double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
      // this module never reports a gap
      bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
      std::println("[rate {} {}] asked {:.2f} MS/s, device reads {:.2f} MS/s: measured {:.2f} MS/s ({:.1f} MB/s), {} gaps -> {}", GetParam(), format,
                   rate / 1e6, read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
      if(!sustained) {
        break;
      }
      highest_sustained = read_back;
    }
    std::println("[rate {} {}] highest sustained {:.2f} MS/s = {:.1f} MB/s", GetParam(), format, highest_sustained / 1e6,
                 highest_sustained * 8 / 1e6);
    EXPECT_GT(highest_sustained, 0.0);
    device.reset(); // close before the next format
  }
}

// libiio reaches the second receiver over ip: only.
TEST_P(PlutoHardware, APlutoSdrReceivesOnBothChannels) {
  auto const schema = dev().schema();
  if(find_param(schema, "receiver") == nullptr) {
    EXPECT_EQ(GetParam(), "usb") << "no second receiver over ip:";
    GTEST_SKIP() << "one receiver on this transport";
  }
  StartState const guard{dev(), progress, {Id{"receiver"}, Id{"agc.mode"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}},
                 {Id{"agc.mode"}, Value{std::string{"manual"}}},
                 {Id{"rx[2].agc.mode"}, Value{std::string{"manual"}}},
                 {Id{"sweep.center"}, Value{1.7e9}}});
  for(double const rate : {1e6, 2.5e6, 5e6, 8e6}) {
    (void)written({{Id{"rf.sample_rate"}, Value{rate}}});
    CountingSink sink;
    sink.expect_iq_channels(2);
    sink.skip_first(200ms);
    sink.deadline(std::chrono::steady_clock::now() + 9s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    double const measured = static_cast<double>(sink.iq_samples()) / sink.counted_seconds();
    std::println("[pluto both] {:.2f} MS/s: received {:.3f} MS/s per channel, {} gaps", rate / 1e6, measured / 1e6, sink.gaps());
    EXPECT_EQ(sink.iq_channel_violations(), 0U);
    EXPECT_GE(measured, 0.98 * rate);
    EXPECT_EQ(sink.gaps(), 0U);
  }
  (void)written({{Id{"rf.sample_rate.auto"}, Value{true}}, {Id{"sweep.span"}, Value{2e6}}});
  auto const floors = [this](double first_db, double second_db) {
    (void)written({{Id{"gain"}, Value{first_db}}, {Id{"rx[2].gain"}, Value{second_db}}});
    auto const frame = one_trace(dev());
    EXPECT_TRUE(frame.has_value() && frame->channels.size() == 2);
    return frame.has_value() && frame->channels.size() == 2 ? std::pair{floor_of(*frame, 0), floor_of(*frame, 1)} : std::pair{0.0, 0.0};
  };
  auto const low = floors(30, 30);
  auto const second_up = floors(30, 60);
  auto const first_up = floors(60, 30);
  std::println("[pluto both] floors 30/30 dB {:.1f}/{:.1f}, 30/60 dB {:.1f}/{:.1f}, 60/30 dB {:.1f}/{:.1f} dBFS", low.first, low.second,
               second_up.first, second_up.second, first_up.first, first_up.second);
  EXPECT_GT(second_up.second, low.second + 6);
  EXPECT_NEAR(second_up.first, low.first, 3);
  EXPECT_GT(first_up.first, low.first + 6);
  EXPECT_NEAR(first_up.second, low.second, 3);

  (void)written({{Id{"sweep.start"}, Value{1.7e9}}, {Id{"sweep.stop"}, Value{1.75e9}}, {Id{"rbw"}, Value{100e3}}});
  auto const begin = std::chrono::steady_clock::now();
  auto const swept = one_trace(dev());
  ASSERT_TRUE(swept.has_value() && swept->channels.size() == 2);
  std::println("[pluto both] a 50 MHz sweep in {:.2f} s", std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  EXPECT_DOUBLE_EQ(real(*dev().read(std::vector<Id>{"gain"}, progress), "gain"), 30);
  EXPECT_TRUE(one_trace(dev()).has_value());
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_DOUBLE_EQ(real(*dev().read(std::vector<Id>{"gain"}, progress), "gain"), 60);
  EXPECT_TRUE(one_trace(dev()).has_value());
}

// Heard by the second receiver inside the chip: nothing is connected.
TEST_P(PlutoHardware, APlutoSdrTransmitsOnItsSecondChannel) {
  if(find_param(dev().schema(), "generator.channel") == nullptr) {
    EXPECT_EQ(GetParam(), "usb") << "no second transmitter over ip:";
    GTEST_SKIP() << "one transmitter on this transport";
  }
  StartState const guard{dev(), progress, {Id{"receiver"}, Id{"agc.mode"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}},
                 {Id{"agc.mode"}, Value{std::string{"manual"}}},
                 {Id{"gain"}, Value{50.0}},
                 {Id{"sweep.center"}, Value{1.7e9}},
                 {Id{"sweep.span"}, Value{span_for_rate(2e6)}},
                 {Id{"generator.channel"}, Value{std::string{"tx2"}}},
                 {Id{"generator.frequency"}, Value{1.7e9}},
                 {Id{"generator.gain.pga"}, Value{60.0}}});
  auto const level = [this] {
    CountingSink sink;
    sink.stop_after_trace_frames(20);
    sink.deadline(std::chrono::steady_clock::now() + 20s);
    EXPECT_TRUE(dev().acquire(sink).has_value());
    return sink.last_trace().has_value() ? peak_of(*sink.last_trace(), 0) : Peak{};
  };
  auto const before = level();
  EXPECT_EQ(written({{Id{"generator.output"}, Value{true}}}).results[0].outcome, Outcome::applied);
  auto const during = level();
  auto const values = dev().read(std::vector<Id>{"generator.fault", "generator.underruns"}, progress);
  EXPECT_EQ(std::get<std::string>(values->at(0).second), "");
  auto const count = std::get<std::int64_t>(values->at(1).second);
  EXPECT_NE(written({{Id{"generator.output"}, Value{false}}}).results[0].outcome, Outcome::rejected);
  auto const after = level();
  std::println("[pluto tx2] {:.1f} dBFS off, {:.1f} dBFS at {:.4f} MHz on, {:.1f} dBFS off again, {} underruns", before.level, during.level,
               during.hz / 1e6, after.level, count);
  EXPECT_GT(during.level, before.level + 15);
  EXPECT_NEAR(during.hz, 1.7e9, 10e3); // one point
  EXPECT_LT(after.level, during.level - 15);
}

TEST_P(PlutoHardware, APlutoSdrZeroSpanFrameHasATimeAxis) {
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
  std::println("[zero span {}] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", GetParam(), static_cast<std::size_t>(grid->count), grid->stop,
               lo_hz, *std::ranges::max_element(*magnitude));
  // as the session found them
  written({{Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{2e6}},
           {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameWithATwoMegahertzWindow) {
  // What reaches RX1A over the loopback is not asserted.
  written({{Id{"sweep.start"}, Value{99e6}}, {Id{"sweep.stop"}, Value{101e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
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
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 99e6) << "the LO — where the DC spike sits — is not outside the window";
  EXPECT_GT(real(*back, "rf.sample_rate"), 4e6) << "the derived rate does not hold the window in the usable band";
  std::println("[2 MHz window {}] {} bins, axis {}..{} Hz, LO {} Hz at {} MS/s, max {:.1f} dBFS", GetParam(), static_cast<std::size_t>(grid->count),
               grid->start, grid->stop, lo_hz, real(*back, "rf.sample_rate") / 1e6, *std::ranges::max_element(*magnitude));
}

TEST_P(PlutoHardware, APlutoSdrTracesAWindowWiderThanOneCapture) {
  // 45 LO steps at 8 MS/s; at the lowest gain the floor is the receiver's own, whatever stands at its input
  auto const report = written({{Id{"gain"}, Value{0.0}},
                               {Id{"sweep.start"}, Value{400e6}},
                               {Id{"sweep.stop"}, Value{500e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}}); // one bin per point (coerced to the bin count)
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  // The mean of some sweeps is compared across the seams.
  constexpr std::size_t n_sweeps = 32;
  std::vector<double> power;
  Grid axis{};
  auto const start = std::chrono::steady_clock::now();
  for([[maybe_unused]] auto const sweep : iota(std::size_t{0}, n_sweeps)) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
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
    EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; }))
        << "a level is not finite dBFS";
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(frame.x.unit, "Hz");
    EXPECT_EQ(grid->count, magnitude->size());
    axis = *grid;
    power.resize(magnitude->size(), 0.0);
    for(auto const index : iota(std::size_t{0}, magnitude->size())) {
      power[index] += std::pow(10.0, static_cast<double>((*magnitude)[index]) / 10.0);
    }
  }
  double const sweep_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / n_sweeps;
  EXPECT_DOUBLE_EQ(axis.start, 400e6);
  EXPECT_DOUBLE_EQ(axis.stop, 500e6);
  std::vector<float> magnitude(power.size());
  for(auto const index : iota(std::size_t{0}, power.size())) {
    magnitude[index] = static_cast<float>(10.0 * std::log10(power[index] / static_cast<double>(n_sweeps)));
  }
  // Each sub-window holds 0.8 · 8 MHz / 2 − guard = 2.8 MHz.
  double const guard = 150e3 + (8 * 8e6 / 256); // the flat top at RBW 100 kHz takes 256 points
  double const sub_width = (0.8 * 8e6 / 2) - guard;
  auto const n_steps = static_cast<std::size_t>(std::ceil(100e6 / sub_width));
  expect_seams_continuous(magnitude, n_steps, 3.0);
  std::vector<double> sorted(magnitude.begin(), magnitude.end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  double const peak = *std::ranges::max_element(magnitude);
  std::println("[wide sweep {}] {} steps, {} points, {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, max {:.1f} dBFS", GetParam(), n_steps,
               magnitude.size(), sweep_s, axis.start, axis.stop, median_dbfs, peak);
}

TEST_P(PlutoHardware, APlutoSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  // The first acquire sets up the stream: after the first frame the close meets a readStream.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close {}] returned after {} ms", GetParam(),
               static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  device.reset();
}

TEST_P(PlutoHardware, APlutoSdrSecondOpenIsBusy) {
  SoapyDriver driver;
  std::string const other_uri = GetParam() == "usb" ? std::string("ip:libre.local") : std::string("usb:3.45.5");
  auto const result = driver.open("soapy:driver=plutosdr,uri=" + other_uri, host, progress);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::busy) << "the second plutosdr open was not busy: " << result.error().message;
  std::println("[busy {}] {} refused while {} is open: {}", GetParam(), other_uri, uri, result.error().message);
}

} // namespace
