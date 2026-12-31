#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <ranges>
#include <spawn.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <sys/wait.h>

#include "hw_soapy_fixture.hpp"

#include "rfbench/plugins/soapy/soapy_device.hpp"
#include "rfbench/test_support/hw_tiers.hpp"

namespace {

using namespace hw_soapy_test;

// 89 dB of range minus 40 dB of attenuation: TX1A stays at or below -32 dBm.
constexpr double tx_gain_limit_db = 49.0;
constexpr double tx_gain_db = 39.0;
constexpr double carrier_hz = 433.92e6;

bool loopback_fitted() {
  auto const attenuation = test_support::rf_setup_parameter("libresdr_loopback_", "db");
  return attenuation.has_value() && *attenuation >= 20;
}

// The strongest point within 2 kHz.
double level_at(Frame const &frame, double wanted_hz) {
  double out = -300;
  if(frame.channels.empty()) {
    ADD_FAILURE() << "not a trace frame";
    return out;
  }
  auto const *levels = std::get_if<std::vector<float>>(&frame.channels[0].data);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  if(levels == nullptr || grid == nullptr || levels->size() < 2) {
    ADD_FAILURE() << "not a trace frame";
    return out;
  }
  double const step = (grid->stop - grid->start) / static_cast<double>(levels->size() - 1);
  for(std::size_t const index : iota(std::size_t{0}, levels->size())) {
    if(std::abs(grid->start + (step * static_cast<double>(index)) - wanted_hz) <= 2e3) {
      out = std::max(out, static_cast<double>((*levels)[index]));
    }
  }
  return out;
}

class LimeTransmit : public SoapyHardware {
protected:
  void SetUp() override {
    SoapyHardware::SetUp();
    if(IsSkipped()) {
      return;
    }
    open();
  }
  // The output is switched off and seen off, also after a failure.
  void TearDown() override {
    if(device != nullptr) {
      (void)dev().write({{Id{"generator.output"}, Value{false}}}, progress); // NOLINT(bugprone-unused-return-value): the reads below say what holds
      EXPECT_FALSE(output_is_on());
      if(switched_on) {
        expect_tx_muted(*chip, transmitter);
      }
    }
    SoapyHardware::TearDown();
  }
  // The PAD at its lowest, the IAMP at the lowest the TX filter's calibration leaves it.
  static void expect_tx_muted(Soapy &sdr, std::size_t channel = 0) {
    EXPECT_NEAR(sdr.get_gain(soapysdr_tx, channel, "PAD"), 0.0, 0.1);
    EXPECT_LE(sdr.get_gain(soapysdr_tx, channel, "IAMP"), -6.0);
  }
  Value one(std::string_view id) {
    auto const back = dev().read(std::vector<Id>{Id{id}}, progress);
    auto const *value = back.has_value() ? find(*back, id) : nullptr;
    return value != nullptr ? *value : Value{};
  }
  double number(std::string_view id) {
    auto const value = one(id);
    auto const *real_value = std::get_if<double>(&value);
    return real_value != nullptr ? *real_value : std::nan("");
  }
  std::int64_t underruns() {
    auto const value = one("generator.underruns");
    auto const *count = std::get_if<std::int64_t>(&value);
    return count != nullptr ? *count : -1;
  }
  std::string fault() {
    auto const value = one("generator.fault");
    auto const *text = std::get_if<std::string>(&value);
    return text != nullptr ? *text : "no generator.fault";
  }
  bool output_is_on() {
    auto const value = one("generator.output");
    auto const *flag = std::get_if<bool>(&value);
    return flag != nullptr && *flag;
  }
  void expect_no_fault() {
    EXPECT_TRUE(output_is_on());
    EXPECT_EQ(fault(), "");
  }
  void write_all(Values const &changes) {
    for(WriteResult const &result : written(changes).results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
    }
  }
  void switch_on(Values more = {}) {
    switched_on = true;
    more.emplace_back(Id{"generator.output"}, Value{true});
    write_all(more);
    ASSERT_TRUE(output_is_on()) << fault();
  }
  // The eighth trace frame from here: what the driver still held is read through.
  Frame trace() {
    CountingSink sink;
    sink.stop_after_trace_frames(8);
    sink.leave_running();
    sink.deadline(std::chrono::steady_clock::now() + 30s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
    return sink.last_trace().value_or(Frame{});
  }
  // A rate / 8 on the first channel, a rate / 4 on the second.
  void expect_tones(std::vector<std::size_t> const &channels) {
    Frame const frame = trace();
    ASSERT_EQ(frame.channels.size(), channels.size());
    double const rate = number("rf.sample_rate");
    double const lo_hz = number("rf.frequency");
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    double const point_hz = (grid->stop - grid->start) / static_cast<double>(grid->count - 1);
    for(std::size_t const slot : iota(std::size_t{0}, channels.size())) {
      EXPECT_NEAR(peak_of(frame, slot).hz, lo_hz + (rate / (channels[slot] == 0 ? 8 : 4)), std::max(2e3, 2 * point_hz)) << "slot " << slot;
    }
    EXPECT_NEAR(chip->get_sample_rate(soapysdr_rx, channels.front()), rate, 1.0);
  }
  // One capture at about 2 MS/s.
  void window_at(double center_hz) { write_all({{Id{"sweep.center"}, Value{center_hz}}, {Id{"sweep.span"}, Value{span_for_rate(2e6)}}}); }

  bool switched_on = false;
  std::size_t transmitter = 0; // the channel switched on last
};

TEST_F(LimeTransmit, TheOutputSwitchesOnAndOffAndTheChipFollows) {
  EXPECT_FALSE(output_is_on());
  switch_on({{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.gain.pad"}, Value{20.0}}, {Id{"generator.gain.iamp"}, Value{0.0}}});
  EXPECT_NEAR(chip->get_gain(soapysdr_tx, 0, "PAD"), 20.0, 0.1);
  EXPECT_NEAR(chip->get_gain(soapysdr_tx, 0, "IAMP"), 0.0, 0.1);
  EXPECT_NEAR(chip->get_frequency(soapysdr_tx, 0), 433e6 - 100e3, 100);
  std::this_thread::sleep_for(1s); // transmitting alone: no receive stream was ever set up
  expect_no_fault();
  std::println("[lime tx] alone for 1 s: {} underruns", underruns());
  EXPECT_EQ(underruns(), 0);
  {
    window_at(100e6);
    TestTone const tone(*chip);
    expect_tones({0}); // the receiver starts under the running output
  }
  expect_no_fault();
  write_all({{Id{"generator.output"}, Value{false}}});
  EXPECT_FALSE(output_is_on());
  expect_tx_muted(*chip);
}

TEST_F(LimeTransmit, EveryControlReadsBackWhileTheOutputIsOn) {
  window_at(100e6);
  (void)trace();
  switch_on();
  Schema const schema = dev().schema();
  auto const set = [&](char const *id, Value value) {
    SCOPED_TRACE(id);
    check_setting(dev(), progress, Id{id}, std::move(value));
    expect_no_fault();
  };
  for(double const carrier : {1e6, 30e6, 100.1e6, 433e6, 1.2e9, 2.4e9, 3.8e9}) {
    set("generator.frequency", Value{carrier});
  }
  set("generator.offset", Value{-200e3});
  set("generator.digital_level", Value{-20.0});
  for(char const *const waveform : {"am", "fm", "two_tone", "cw"}) {
    set("generator.waveform", Value{std::string{waveform}});
  }
  set("generator.mod_rate", Value{5e3});
  set("generator.depth", Value{80.0});
  set("generator.deviation", Value{25e3});
  set("generator.spacing", Value{40e3});
  // between their steps too
  for(char const *const id : {"generator.gain.pad", "generator.gain.iamp"}) {
    Span const span = span_of(schema, id);
    for(int step = 0; span.min + (0.85 * step) < span.max; ++step) {
      set(id, Value{span.min + (0.85 * step)});
    }
    set(id, Value{span.max});
  }
  Parameter const *const antenna = find_param(schema, "generator.antenna");
  ASSERT_NE(antenna, nullptr);
  for(Choice const &choice : antenna->choices) {
    set("generator.antenna", Value{choice.id});
  }
  for(double const bandwidth : {5e6, 20e6, 45e6, 60e6, 130e6, 1e6}) {
    set("generator.bandwidth", Value{bandwidth});
    EXPECT_GE(number("generator.bandwidth"), 5e6);
  }
  Frame const frame = trace(); // the receiver still delivers
  EXPECT_FALSE(frame.channels.empty());
  expect_no_fault();
}

// Heard by the second receiver inside the box: nothing is connected.
TEST_F(LimeTransmit, TheSecondTransmitterSendsAndIsCalibrated) {
  write_all({{Id{"receiver"}, Value{std::string{"rx2"}}}, {Id{"antenna"}, Value{std::string{"lnaw"}}}, {Id{"gain"}, Value{50.0}}});
  window_at(1.7e9);
  write_all({{Id{"rbw"}, Value{1e3}}});
  double const carrier = 1.7e9;
  transmitter = 1;
  write_all({{Id{"generator.channel"}, Value{std::string{"tx2"}}},
             {Id{"generator.antenna"}, Value{std::string{"band1"}}},
             {Id{"generator.offset"}, Value{100e3}},
             {Id{"generator.frequency"}, Value{carrier}},
             {Id{"generator.gain.pad"}, Value{52.0}}});
  double const before = level_at(trace(), carrier);
  switch_on();
  Frame const plain = trace();
  auto const run = dev().run("calibrate_tx", {}, progress);
  EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  expect_no_fault();
  Frame const calibrated = trace();
  std::println("[lime tx2] {:.1f} dBFS off, {:.1f} on; carrier/LO/image {:.1f}/{:.1f}/{:.1f} dBFS, calibrated {:.1f}/{:.1f}/{:.1f}", before,
               level_at(plain, carrier), level_at(plain, carrier), level_at(plain, carrier - 100e3), level_at(plain, carrier - 200e3),
               level_at(calibrated, carrier), level_at(calibrated, carrier - 100e3), level_at(calibrated, carrier - 200e3));
  EXPECT_GT(level_at(plain, carrier), before + 15);
  EXPECT_NEAR(level_at(calibrated, carrier), level_at(plain, carrier), 6);
  write_all({{Id{"generator.channel"}, Value{std::string{"tx1"}}}});
  EXPECT_FALSE(output_is_on()) << "a running output changed its connector";
  EXPECT_NEAR(chip->get_gain(soapysdr_tx, 1, "PAD"), 0.0, 0.1);
}

// The chip's receiver takes the transmitter's synthesizer while both LOs are equal.
TEST_F(LimeTransmit, TheReceiverKeepsItsLoWhileTheTransmitterMoves) {
  switch_on(); // the rate, and the LO with it, is another one without the output
  window_at(900e6);
  // only to the hertz does the chip take one synthesizer for both
  double const shared_lo = number("rf.frequency");
  write_all({{Id{"generator.output"}, Value{false}}});
  window_at(600e6);
  (void)trace();
  switch_on({{Id{"generator.frequency"}, Value{shared_lo + 100e3}}});
  window_at(900e6); // the receiver comes to the transmitter's LO
  ASSERT_NEAR(number("rf.frequency"), shared_lo, 100);
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100);
  write_all({{Id{"generator.frequency"}, Value{1.3e9}}});
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100) << "the receiver is not where it reads";
  EXPECT_NEAR(chip->get_frequency(soapysdr_tx, 0), 1.3e9 - 100e3, 100);
  write_all({{Id{"generator.output"}, Value{false}}});
  switch_on({{Id{"generator.frequency"}, Value{700e6}}});
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100);
}

TEST_F(LimeTransmit, ReceivingKeepsItsRateAndItsSignalWhileTransmitting) {
  window_at(100e6);
  TestTone const tone(*chip);
  expect_tones({0});
  switch_on(); // under a running receiver
  expect_tones({0});
  CountingSink sink;
  sink.skip_first(1s);
  sink.deadline(std::chrono::steady_clock::now() + 11s);
  auto const result = dev().acquire(sink); // ends idle: the next one restarts the receiver under the transmitter
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const rate = number("rf.sample_rate");
  double const received = static_cast<double>(sink.iq_samples()) / sink.counted_seconds();
  std::println("[lime tx duplex] rate {:.0f}, received {:.0f} S/s, {} gaps, {} underruns", rate, received, sink.gaps(), underruns());
  EXPECT_NEAR(received, rate, rate * 0.02);
  EXPECT_EQ(underruns(), 0);
  write_all({{Id{"sweep.span"}, Value{span_for_rate(4e6)}}}); // a rate change with the output on
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"generator.output"}, Value{false}}});
  expect_tones({0});
}

// SoapyLMS7 crashes on a TX stream set up under the two-channel receiver, and mixes the channels of a receiver set up under a
// running transmitter until the streams restart.
TEST_F(LimeTransmit, TheTwoChannelReceiverAndTheOutputSwitchInEitherOrder) {
  window_at(100e6);
  TestTone const first(*chip, 0, "8");
  TestTone const second(*chip, 1, "4");
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  expect_tones({0, 1});
  switch_on(); // under the running two-channel receiver
  expect_tones({0, 1});
  write_all({{Id{"receiver"}, Value{std::string{"rx1"}}}}); // rebuilds under the running output
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  expect_tones({1});
  expect_no_fault();
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  expect_tones({0, 1});
  expect_no_fault();
  write_all({{Id{"sweep.span"}, Value{span_for_rate(4e6)}}});
  expect_tones({0, 1});
  write_all({{Id{"generator.output"}, Value{false}}});
  expect_tones({0, 1});
  switch_on();
  expect_tones({0, 1});
}

// SoapyLMS7 re-applies the transmitter's last rate on an oversampling write, after the output is off too.
TEST_F(LimeTransmit, AnOversamplingWriteKeepsTheReceiversRate) {
  window_at(100e6);
  TestTone const tone(*chip);
  (void)trace();
  switch_on();
  write_all({{Id{"generator.output"}, Value{false}}});
  write_all({{Id{"sweep.span"}, Value{span_for_rate(8e6)}}});
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{8}}}});
  expect_tones({0});
  switch_on();
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{0}}}});
}

// A second handle keeps the driver open over the close, so the chip's TX state is read as the close left it.
TEST_F(LimeTransmit, TheOutputIsOffAfterCloseWhileReceiving) {
  auto held = make_soapy_sdr("lime", serial.empty() ? std::map<std::string, std::string>{} : std::map<std::string, std::string>{{"serial", serial}});
  ASSERT_TRUE(held.has_value()) << held.error().message;
  window_at(100e6);
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  (void)trace();
  switch_on({{Id{"generator.gain.pad"}, Value{30.0}}, {Id{"generator.gain.iamp"}, Value{0.0}}});
  (void)trace();
  ASSERT_NEAR((*held)->get_gain(soapysdr_tx, 0, "PAD"), 30.0, 0.1);
  device.reset();
  expect_tx_muted(**held);
}

class PlutoTransmit : public PlutoHardware {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    if(!loopback_fitted()) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP does not name libresdr_loopback_<dB>db (TX1A through at least 20 dB into RX1A)";
    }
    PlutoHardware::SetUp(); // finds the unit on this transport
    if(IsSkipped()) {
      return;
    }
    reopen();
  }
  // The output is switched off and seen off, also after a failure.
  void TearDown() override {
    if(device != nullptr && chip != nullptr) {
      (void)dev().write({{Id{"generator.output"}, Value{false}}}, progress); // NOLINT(bugprone-unused-return-value): nothing to report it to
      EXPECT_FALSE(output_is_on());
      if(switched_on) {
        EXPECT_DOUBLE_EQ(chip_gain(), 0.0) << "the TX attenuation is not the highest after the test";
      }
    }
    PlutoHardware::TearDown();
    chip = nullptr;
  }

  // Keeps hold of its Soapy to read the chip's TX state back.
  void reopen() {
    device.reset();
    chip = nullptr;
    auto sdr = make_soapy_sdr("plutosdr", {{"uri", uri}});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    Soapy *const held = sdr->get();
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, "CF32", "plutosdr");
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    chip = held;
    device = std::move(*opened);
  }
  double chip_gain() { return chip->get_gain(soapysdr_tx, 0, "PGA"); }
  bool output_is_on() {
    auto const back = dev().read(std::vector<Id>{"generator.output"}, progress);
    return back.has_value() && std::get<bool>(*find(*back, "generator.output"));
  }
  // Leaves the TX LO, 100 kHz below the carrier, outside.
  void look_at_the_carrier() {
    written({{Id{"sweep.center"}, Value{carrier_hz}},
             {Id{"sweep.span"}, Value{150e3}},
             {Id{"rbw"}, Value{1e3}},
             {Id{"trace.window"}, Value{std::string{"blackman_harris"}}},
             {Id{"gain"}, Value{40.0}}});
  }
  // The attenuation is written and read back while no stream runs; only then does the output go on.
  void switch_on(double gain_db, Values more = {}) {
    ASSERT_LE(gain_db, tx_gain_limit_db);
    ASSERT_FALSE(output_is_on());
    ASSERT_TRUE(chip->set_gain(soapysdr_tx, 0, "PGA", gain_db).has_value());
    ASSERT_LE(chip_gain(), tx_gain_limit_db) << "the TX attenuation did not take";
    switched_on = true;
    more.emplace_back(Id{"generator.frequency"}, Value{carrier_hz});
    more.emplace_back(Id{"generator.gain.pga"}, Value{gain_db});
    more.emplace_back(Id{"generator.output"}, Value{true});
    auto const report = written(more);
    for(WriteResult const &result : report.results) {
      ASSERT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
    }
    ASSERT_LE(chip_gain(), tx_gain_limit_db);
  }
  // The first frame: what the driver held from before a write is the plugin's to drop.
  Frame trace() {
    CountingSink sink;
    sink.stop_after_trace_frames(1);
    sink.deadline(std::chrono::steady_clock::now() + 30s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
    return sink.last_trace().value_or(Frame{});
  }

  Soapy *chip = nullptr; // owned by the device
  bool switched_on = false;
};

INSTANTIATE_TEST_SUITE_P(Pluto, PlutoTransmit, testing::Values("usb", "ip"));

TEST_P(PlutoTransmit, ATonePresentOnlyWhileTheOutputIsOnFollowsTheGain) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  switch_on(tx_gain_db);
  Frame const with_tone = trace();
  double const level_db = level_at(with_tone, carrier_hz);
  EXPECT_FALSE(with_tone.overload) << "the receiver clips";
  ASSERT_GT(level_db, floor_db + 30) << "no tone at the set frequency";
  EXPECT_NEAR(peak_of(with_tone).hz, carrier_hz, 2e3);
  auto const step = written({{Id{"generator.gain.pga"}, Value{tx_gain_db + 10}}});
  ASSERT_EQ(step.results.front().outcome, Outcome::applied) << step.results.front().message;
  EXPECT_DOUBLE_EQ(chip_gain(), tx_gain_db + 10);
  Frame const louder = trace();
  double const louder_db = level_at(louder, carrier_hz);
  EXPECT_FALSE(louder.overload);
  EXPECT_NEAR(louder_db - level_db, 10.0, 1.5);
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx tone {}] off {:.1f} dBFS, on {:.1f} dBFS, +10 dB {:.1f} dBFS, off again {:.1f} dBFS", GetParam(), floor_db, level_db, louder_db,
               after_db);
  EXPECT_LT(after_db, floor_db + 10);
}

TEST_P(PlutoTransmit, AmSidebandsStandAtTheRateAndTheDepth) {
  look_at_the_carrier();
  switch_on(tx_gain_db,
            {{Id{"generator.waveform"}, Value{std::string{"am"}}}, {Id{"generator.mod_rate"}, Value{10e3}}, {Id{"generator.depth"}, Value{50.0}}});
  Frame const frame = trace();
  double const carrier = level_at(frame, carrier_hz);
  double const lower = level_at(frame, carrier_hz - 10e3);
  double const upper = level_at(frame, carrier_hz + 10e3);
  std::println("[tx am {}] carrier {:.1f} dBFS, sidebands {:.1f} and {:.1f} dBFS", GetParam(), carrier, lower, upper);
  double const expected_db = 20 * std::log10(0.5 / 2); // half the depth, against the carrier
  EXPECT_NEAR(lower - carrier, expected_db, 1.5);
  EXPECT_NEAR(upper - carrier, expected_db, 1.5);
  EXPECT_LT(level_at(frame, carrier_hz + 5e3), lower - 20);
}

TEST_P(PlutoTransmit, TwoTonesStandAtTheSpacing) {
  look_at_the_carrier();
  switch_on(tx_gain_db, {{Id{"generator.waveform"}, Value{std::string{"two_tone"}}}, {Id{"generator.spacing"}, Value{30e3}}});
  Frame const frame = trace();
  double const lower = level_at(frame, carrier_hz - 15e3);
  double const upper = level_at(frame, carrier_hz + 15e3);
  double const middle = level_at(frame, carrier_hz);
  std::println("[tx two tones {}] {:.1f} and {:.1f} dBFS, between them {:.1f} dBFS", GetParam(), lower, upper, middle);
  EXPECT_NEAR(lower, upper, 1.5);
  EXPECT_LT(middle, lower - 20);
}

TEST_P(PlutoTransmit, ReceivingKeepsItsRateWhileTransmitting) {
  written({{Id{"sweep.center"}, Value{carrier_hz}}, {Id{"sweep.span"}, Value{span_for_rate(2e6)}}});
  switch_on(0); // the weakest output: only the data path is measured
  CountingSink sink;
  sink.skip_first(1s);
  sink.deadline(std::chrono::steady_clock::now() + 11s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const back = dev().read(std::vector<Id>{"generator.underruns", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const rate = real(*back, "rf.sample_rate");
  auto const underruns = std::get<std::int64_t>(*find(*back, "generator.underruns"));
  double const received = static_cast<double>(sink.iq_samples()) / sink.counted_seconds();
  std::println("[tx duplex {}] rate {:.0f}, received {:.0f} S/s, {} underruns", GetParam(), rate, received, underruns);
  EXPECT_NEAR(received, rate, rate * 0.02);
  EXPECT_EQ(underruns, 0);
  EXPECT_TRUE(output_is_on());
}

TEST_P(PlutoTransmit, TheZeroSpanAtTheToneAgreesWithTheSpectrumPeak) {
  look_at_the_carrier();
  switch_on(tx_gain_db);
  Frame const spectrum = trace();
  double const peak_db = peak_of(spectrum).level;
  written({{Id{"sweep.center"}, Value{peak_of(spectrum).hz}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.2}}});
  Frame const zero = trace();
  EXPECT_EQ(zero.x.unit, "s");
  ASSERT_FALSE(zero.channels.empty());
  auto const *levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_NE(levels, nullptr);
  ASSERT_FALSE(levels->empty());
  std::vector<float> sorted = *levels;
  std::ranges::sort(sorted);
  double const median_db = sorted[sorted.size() / 2];
  std::println("[tx zero span {}] median {:.1f} dBFS, spectrum peak {:.1f} dBFS", GetParam(), median_db, peak_db);
  EXPECT_NEAR(median_db, peak_db, 3.0);
}

// The chip's RSSI counts down from full scale: a stronger signal reads a smaller number.
TEST_P(PlutoTransmit, TheRssiMovesWithTheTone) {
  if(GetParam() != "ip") {
    GTEST_SKIP() << "rf.rssi needs the libiio context: the usb transport does not carry it";
  }
  auto const rssi = [this] {
    (void)trace();
    auto const back = dev().read(std::vector<Id>{"rf.rssi"}, progress);
    return back.has_value() ? real(*back, "rf.rssi") : std::nan("");
  };
  look_at_the_carrier();
  double const quiet = rssi();
  switch_on(tx_gain_limit_db);
  double const loud = rssi();
  std::println("[tx rssi {}] {:.1f} without, {:.1f} with the tone", GetParam(), quiet, loud);
  EXPECT_GT(quiet - loud, 10.0);
}

TEST_P(PlutoTransmit, TheTrackingSweepRepeatsAndStandsAboveTheOutputOff) {
  struct Window {
    double start_hz;
    double stop_hz;
    double rbw_hz;
  };
  for(Window const window :
      {Window{.start_hz = 500e6, .stop_hz = 502e6, .rbw_hz = 10e3}, Window{.start_hz = 485e6, .stop_hz = 515e6, .rbw_hz = 30e3}}) {
    written({{Id{"sweep.start"}, Value{window.start_hz}},
             {Id{"sweep.stop"}, Value{window.stop_hz}},
             {Id{"rbw"}, Value{window.rbw_hz}},
             {Id{"sweep.points"}, Value{std::int64_t{201}}},
             {Id{"detector"}, Value{std::string{"rms"}}},
             {Id{"gain"}, Value{50.0}},
             {Id{"generator.tracking"}, Value{true}}});
    auto sweep = [this] {
      CountingSink sink;
      sink.stop_after_trace_frames(1);
      sink.leave_running(); // an idle stop would switch the tracking output off
      sink.deadline(std::chrono::steady_clock::now() + 60s);
      auto const result = dev().acquire(sink);
      EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
      EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
      return sink.last_trace().value_or(Frame{});
    };
    auto levels = [](Frame const &frame) {
      EXPECT_EQ(frame.channels.size(), 1U);
      EXPECT_FALSE(frame.overload);
      auto const *values = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels[0].data);
      return values == nullptr ? std::vector<float>{} : *values;
    };
    auto const off = levels(sweep());
    switch_on(tx_gain_limit_db);
    auto const start = std::chrono::steady_clock::now();
    auto const first = levels(sweep());
    double const sweep_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    auto const second = levels(sweep());
    ASSERT_EQ(first.size(), off.size());
    ASSERT_EQ(first.size(), second.size());
    ASSERT_FALSE(first.empty());
    double worst_db = 0;
    double least_above_db = 1000;
    for(std::size_t index = 0; index < first.size(); ++index) {
      worst_db = std::max(worst_db, std::abs(static_cast<double>(first[index] - second[index])));
      least_above_db = std::min(least_above_db, static_cast<double>(first[index] - off[index]));
    }
    std::println("[tracking {}] {:.0f} MHz span: {:.2f} s a sweep, repeats within {:.2f} dB, at least {:.1f} dB above the output off", GetParam(),
                 (window.stop_hz - window.start_hz) / 1e6, sweep_s, worst_db, least_above_db);
    EXPECT_LT(worst_db, 1.0);
    EXPECT_GT(least_above_db, 20.0);
    CountingSink idle;
    idle.stop_after_trace();
    idle.deadline(std::chrono::steady_clock::now() + 60s);
    EXPECT_TRUE(dev().acquire(idle).has_value());
    EXPECT_FALSE(output_is_on()) << "the output outlived the sweep";
    EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  }
}

// A gap in what the transmitter sends leaves part of a step without signal, and the step is captured once more; a gap that
// outlasts the second capture shows.
TEST_P(PlutoTransmit, TheTrackingSweepLosesNoStepOverHundredsOfSweeps) {
  written({{Id{"sweep.start"}, Value{485e6}},
           {Id{"sweep.stop"}, Value{515e6}},
           {Id{"rbw"}, Value{30e3}},
           {Id{"sweep.points"}, Value{std::int64_t{201}}},
           {Id{"detector"}, Value{std::string{"rms"}}},
           {Id{"gain"}, Value{50.0}},
           {Id{"generator.tracking"}, Value{true}}});
  auto sweep = [this] {
    CountingSink sink;
    sink.stop_after_trace_frames(1);
    sink.leave_running();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
    EXPECT_TRUE(dev().acquire(sink).has_value());
    auto const frame = sink.last_trace().value_or(Frame{});
    auto const *values = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels[0].data);
    return values == nullptr ? std::vector<float>{} : *values;
  };
  auto const off = sweep();
  switch_on(tx_gain_limit_db);
  auto const first = sweep();
  ASSERT_FALSE(first.empty());
  ASSERT_EQ(first.size(), off.size());
  for(std::size_t index = 0; index < first.size(); ++index) {
    ASSERT_GT(first[index] - off[index], 20.0F) << "the sweeps are compared with one that has no transmitter's signal at point " << index;
  }
  constexpr int sweeps = 150; // about two minutes at 0.83 s a sweep
  int lost = 0;
  auto const start = std::chrono::steady_clock::now();
  for(int count = 0; count < sweeps; ++count) {
    auto const next = sweep();
    ASSERT_EQ(next.size(), first.size());
    float fall = 0;
    for(std::size_t index = 0; index < next.size(); ++index) {
      fall = std::max(fall, first[index] - next[index]);
    }
    lost += fall > 10 ? 1 : 0;
  }
  std::println("[tracking {}] {} of {} sweeps lost a step, {:.2f} s a sweep", GetParam(), lost, sweeps,
               std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / sweeps);
  EXPECT_LE(lost, 1);
}

TEST_P(PlutoTransmit, ASteppedSweepShowsTheCarrierAtItsFrequency) {
  written({{Id{"sweep.start"}, Value{carrier_hz - 3.2e6}},
           {Id{"sweep.stop"}, Value{carrier_hz + 1.8e6}},
           {Id{"rbw"}, Value{10e3}},
           {Id{"sweep.points"}, Value{std::int64_t{32768}}},
           {Id{"gain"}, Value{40.0}}});
  switch_on(tx_gain_db);
  auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  EXPECT_LE(real(*back, "rf.sample_rate"), 2.5e6);
  for(int repeat = 0; repeat < 3; ++repeat) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
    ASSERT_TRUE(dev().acquire(sink).has_value());
    ASSERT_TRUE(sink.first_trace().has_value());
    std::println("[stepped carrier {}] highest {:.1f} dBFS at {:.4f} MHz", GetParam(), peak_of(*sink.first_trace()).level,
                 peak_of(*sink.first_trace()).hz / 1e6);
    // the TX LO stands 100 kHz below the carrier
    EXPECT_NEAR(peak_of(*sink.first_trace()).hz, carrier_hz, 20e3);
  }
}

// The window moves by less than a step holds, so the carrier passes a seam of the sweep.
TEST_P(PlutoTransmit, ASteppedSweepShowsTheCarrierAtItsFrequencyAcrossItsSeams) {
  written({{Id{"rbw"}, Value{10e3}}, {Id{"sweep.points"}, Value{std::int64_t{32768}}}, {Id{"gain"}, Value{40.0}}});
  written({{Id{"sweep.start"}, Value{carrier_hz - 3.2e6}}, {Id{"sweep.stop"}, Value{carrier_hz + 1.8e6}}});
  switch_on(tx_gain_db);
  for(int move = 0; move <= 12; ++move) {
    double const start_hz = carrier_hz - 3.2e6 + (100e3 * move);
    written({{Id{"sweep.start"}, Value{start_hz}}, {Id{"sweep.stop"}, Value{start_hz + 5e6}}});
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
    ASSERT_TRUE(dev().acquire(sink).has_value());
    ASSERT_TRUE(sink.first_trace().has_value());
    EXPECT_NEAR(peak_of(*sink.first_trace()).hz, carrier_hz, 20e3) << "the window starts at " << start_hz;
  }
}

TEST_P(PlutoTransmit, TheOutputIsOffAfterClose) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  switch_on(tx_gain_db);
  ASSERT_GT(level_at(trace(), carrier_hz), floor_db + 30);
  reopen(); // the close switches off; the open writes nothing
  EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  look_at_the_carrier();
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx close {}] floor {:.1f} dBFS, after close {:.1f} dBFS", GetParam(), floor_db, after_db);
  EXPECT_LT(after_db, floor_db + 10);
}

// The child of the next test: says that the output is on and waits to be killed.
TEST_P(PlutoTransmit, DISABLED_TransmitsUntilKilled) {
  look_at_the_carrier();
  switch_on(tx_gain_db);
  (void)trace();
  std::println("TRANSMITTING");
  std::fflush(stdout);              // NOLINT(cert-err33-c): nothing to report it to
  std::this_thread::sleep_for(60s); // the parent kills this process long before
}

TEST_P(PlutoTransmit, AKilledProcessLeavesNoSignal) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  device.reset(); // the child is the only user of the unit
  chip = nullptr;

  std::array<int, 2> out{};
  ASSERT_EQ(pipe(out.data()), 0);
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
  posix_spawn_file_actions_addclose(&actions, out[0]);
  std::string program = "/proc/self/exe";
  std::string const here = testing::UnitTest::GetInstance()->current_test_info()->name(); // ends in this transport's index
  std::string filter = "--gtest_filter=Pluto/PlutoTransmit.DISABLED_TransmitsUntilKilled" + here.substr(here.find('/'));
  std::string disabled = "--gtest_also_run_disabled_tests";
  std::array<char *, 4> arguments{program.data(), filter.data(), disabled.data(), nullptr};
  pid_t child = 0;
  int const spawned = posix_spawn(&child, program.c_str(), &actions, nullptr, arguments.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(out[1]);
  ASSERT_EQ(spawned, 0);
  std::string said;
  std::array<char, 512> chunk{};
  bool transmitting = false;
  auto const until = std::chrono::steady_clock::now() + 30s;
  while(!transmitting && std::chrono::steady_clock::now() < until) {
    pollfd waiting{.fd = out[0], .events = POLLIN, .revents = 0};
    if(poll(&waiting, 1, 500) <= 0) {
      continue;
    }
    auto const count = read(out[0], chunk.data(), chunk.size());
    if(count <= 0) {
      break;
    }
    said.append(chunk.data(), static_cast<std::size_t>(count));
    transmitting = said.find("TRANSMITTING") != std::string::npos;
  }
  kill(child, SIGKILL);
  int status = 0;
  waitpid(child, &status, 0);
  close(out[0]);

  reopen();
  ASSERT_NE(chip, nullptr);
  double const left_gain = chip_gain();
  look_at_the_carrier();
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx kill {}] floor {:.1f} dBFS, after the kill {:.1f} dBFS; after the open the chip holds TX gain {:.0f} dB", GetParam(), floor_db,
               after_db, left_gain);
  EXPECT_DOUBLE_EQ(left_gain, 0.0) << "the open did not switch off what the killed process left";
  EXPECT_TRUE(transmitting) << "the child did not transmit: " << said;
  EXPECT_LT(after_db, floor_db + 10) << "the signal stayed on after the process was killed";
}

} // namespace
