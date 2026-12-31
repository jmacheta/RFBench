#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "sim_test.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"

namespace {

using namespace sim_test;

TEST_F(Sim, ASimTraceHoldsTheToneAboveTheNoiseFloor) {
  // Reading it later would wait behind the re-armed sweep.
  auto const start_values = recorder.of("schema")[0].values;
  auto const floor_entry = value_of(start_values, "noise_floor");
  ASSERT_TRUE(floor_entry.has_value());
  auto const floor_dbm = real_value(*floor_entry);
  EXPECT_NEAR(floor_dbm, -118.956, 0.5); // -174 + 10 log10(RBW * 1.065) + 10 at the default auto RBW of 30 kHz

  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &frame = *frames()[0].frame;
  auto const &trace = real_channel(frame, 0);
  ASSERT_EQ(trace.size(), 1001U);

  // 100 MHz on the 88-108 MHz grid of 1001 points is index 600.
  auto const peak = std::ranges::max_element(trace);
  EXPECT_EQ(static_cast<std::size_t>(peak - trace.begin()), 600U);
  EXPECT_NEAR(*peak, -40.0, 2.0); // the peak-detector offset rides on the noise, not the tone

  // The noise floor with the peak detector's +5 dB offset.
  std::vector<double> far(trace.begin(), trace.begin() + 400);
  std::ranges::sort(far);
  EXPECT_NEAR(far[far.size() / 2], floor_dbm + 5.0, 3.0); // median of the peak-detector noise ≈ floor + offset (σ = 1 dB)
}

// 100 to 400 MHz in 100 kHz steps: the point of f MHz is 10 f - 1000.
TEST_F(Sim, ASimToneHasHarmonicsAndASpurAndPulsesLowerTheRms) {
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{100e6}},
                                    {Id{"sweep.stop"}, Value{400e6}},
                                    {Id{"sweep.points"}, Value{std::int64_t{3001}}},
                                    {Id{"rbw"}, Value{100e3}},
                                    {Id{"detector"}, Value{std::string{"rms"}}},
                                    {Id{"tone.harmonics"}, Value{-10.0}},
                                    {Id{"spur.frequency"}, Value{150e6}},
                                    {Id{"spur.level"}, Value{-60.0}},
                                    {Id{"tone.pulse.duty"}, Value{10.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the signals"));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &trace = real_channel(*frames()[0].frame, 0);
  EXPECT_NEAR(trace[0], -50.0, 0.1);    // the tone, a tenth of the time on
  EXPECT_NEAR(trace[1000], -60.0, 0.1); // the second harmonic
  EXPECT_NEAR(trace[2000], -60.0, 0.1); // the third
  EXPECT_NEAR(trace[500], -60.0, 0.1);  // the spur is steady
}

TEST_F(Sim, ASimVbwBelowTheRbwNarrowsTheNoise) {
  auto const scatter = [&](double vbw, std::size_t frame) {
    auto write = post_write(*runner, {{Id{"rbw"}, Value{100e3}}, {Id{"vbw"}, Value{vbw}}});
    EXPECT_TRUE(post_ok(write.finish(), "set the VBW"));
    runner->watch();
    EXPECT_TRUE(collect_frames(frame));
    auto const all = frames();
    EXPECT_DOUBLE_EQ(real_value(value_of(all.back().frame->provenance, "vbw").value()), vbw);
    auto const &trace = real_channel(*all.back().frame, 0);
    auto const [low, high] = std::ranges::minmax(std::vector<float>(trace.begin(), trace.begin() + 400));
    runner->unwatch();
    return high - low;
  };
  double const wide = scatter(100e3, 1);
  EXPECT_LT(scatter(1e3, 2), wide / 4);
}

TEST_F(Sim, ASimSecondTraceIsASecondChannelOfTheSameFrame) {
  auto write = post_write(*runner, {{Id{"trace[2].enabled"}, Value{true}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_TRUE((*result)->schema_changed);
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 2; }));
  auto const schema = recorder.of("schema")[1].schema.value();
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].channels, (std::vector<Id>{"trace[1]", "trace[2]"}));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &frame = *frames()[0].frame;
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[1].id, "trace[2]");
  EXPECT_EQ(frame.channels[1].unit, "dBm");
  EXPECT_EQ(real_channel(frame, 1).size(), 1001U);
  EXPECT_TRUE(bool_value(value_of(frame.provenance, "trace[2].enabled").value()));
}

TEST_F(Sim, ASimIqBlocksAreContiguousInTime) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"iq"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_TRUE((*result)->schema_changed);
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 3; })); // blocks come in real time
  auto const blocks = frames();
  double const block_s = 4096.0 / 1e6; // 4096 samples at the default 1 MS/s
  for(std::size_t index = 0; index < 3; ++index) {
    auto const &frame = *blocks[index].frame;
    EXPECT_EQ(frame.stream, "rx");
    EXPECT_EQ(frame.sequence, index + 1);
    EXPECT_FALSE(frame.gap);
    auto const grid = grid_of(frame);
    EXPECT_DOUBLE_EQ(grid.start, static_cast<double>(index) * block_s);
    EXPECT_DOUBLE_EQ(grid.stop, static_cast<double>(index + 1) * block_s);
    EXPECT_EQ(grid.count, 4096U);
    EXPECT_EQ(frame.x.unit, "s");
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "rx[1]");
    EXPECT_EQ(frame.channels[0].unit, "");
    auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frame.channels[0].data);
    ASSERT_TRUE(samples != nullptr);
    EXPECT_EQ(samples->size(), 4096U);
    EXPECT_EQ(frame.settings_sequence, 2U);
  }
}

TEST_F(Sim, ASimIqOverflowSetsGap) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.overflow_every"}, Value{std::int64_t{3}}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter iq mode with an overflow every third block"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 4; }));
  auto const blocks = frames();
  double const block_s = 4096.0 / 1e6;
  // Every third block loses one block of time: it starts one block late.
  std::array<double, 4> const starts = {0.0, block_s, 3 * block_s, 4 * block_s};
  std::array<bool, 4> const gaps = {false, false, true, false};
  for(std::size_t index = 0; index < 4; ++index) {
    auto const &frame = *blocks[index].frame;
    EXPECT_EQ(frame.gap, gaps[index]) << "block " << index;
    EXPECT_DOUBLE_EQ(grid_of(frame).start, starts[index]) << "block " << index;
    EXPECT_DOUBLE_EQ(grid_of(frame).stop, starts[index] + block_s) << "block " << index;
  }
}

TEST_F(Sim, ASimDpxDeliversASpectrumAPersistenceBitmapAndASpectrogram) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"dpx"}}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter dpx mode"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 6; })); // two sets of the three frames
  auto const got = frames();

  auto const &spectrum = *got[3].frame;
  EXPECT_EQ(spectrum.stream, "spectrum");
  EXPECT_FALSE(spectrum.y.has_value());
  auto const &trace = real_channel(spectrum, 0);
  ASSERT_EQ(trace.size(), 101U);
  auto const column = static_cast<std::size_t>(std::ranges::max_element(trace) - trace.begin()); // the tone's column
  double const tone_dbm = trace[column];

  auto const &persistence = *got[4].frame;
  ASSERT_TRUE(persistence.y.has_value());
  EXPECT_EQ(persistence.y->unit, "dBm");
  auto const rows = std::get<Grid>(persistence.y->points);
  EXPECT_EQ(rows.start, 0.0); // row 0 is the top
  EXPECT_EQ(rows.stop, -100.0);
  auto const &hits = real_channel(persistence, 0);
  ASSERT_EQ(hits.size(), 101U * 51U);
  auto const tone_row = static_cast<std::size_t>(std::lround(-tone_dbm / 2.0));
  EXPECT_GT(hits[(tone_row * 101U) + column], 1.0F); // the steady tone is hit in both frames

  auto const &spectrogram = *got[5].frame;
  ASSERT_TRUE(spectrogram.y.has_value());
  EXPECT_EQ(spectrogram.y->unit, "s");
  auto const &times = std::get<std::vector<double>>(spectrogram.y->points);
  ASSERT_EQ(times.size(), 2U);
  EXPECT_EQ(times[0], 0.0); // the newest line first
  EXPECT_LT(times[1], 0.0);
  auto const &lines = real_channel(spectrogram, 0);
  ASSERT_EQ(lines.size(), 202U);
  EXPECT_TRUE(std::ranges::equal(trace, lines | std::views::take(101))); // the first line is this set's spectrum
}

TEST_F(Sim, ASimDpxRunsAtZeroSpan) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"sweep.span"}, Value{0.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter dpx mode at zero span"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 3; }));
  EXPECT_TRUE(std::ranges::all_of(real_channel(*frames()[0].frame, 0), [](float level) { return std::isfinite(level); }));
}

TEST_F(Sim, ASimToneMoreThanTenDbAboveTheReferenceLevelOverloadsTheFrame) {
  // −40 dBm against the −20 dBm reference level.
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  EXPECT_FALSE(frames()[0].frame->overload);

  // The writes wait the pending sweep out, which ends only with the clock. A sweep armed before a write can
  // still deliver after it, so the waits below are on the newest frame.
  auto write = [&](double tone_dbm, double ref_dbm) {
    auto call = post_write(*runner, {{Id{"tone.level"}, Value{tone_dbm}}, {Id{"ref_level"}, Value{ref_dbm}}});
    for(auto pass = 0; pass < 100; ++pass) {
      auto result = call.finish(10ms);
      if(result.has_value()) {
        EXPECT_TRUE(post_ok(result, "wrote the tone and the reference level"));
        return;
      }
      clock.advance(50ms);
    }
    ADD_FAILURE() << "the write did not finish";
  };
  auto newest_overloads = [&] { return frames().back().frame->overload; };

  // Every step is a real transition, so the wait cannot pass on the state the write did not change.
  write(0.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(-40.0, -20.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));

  // The margin is strict: a tone exactly 10 dB above does not overload.
  write(0.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(0.0, 30.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));
  write(20.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(-10.0, -20.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));
}

// With the tone at +100 kHz.
std::vector<std::complex<float>> iq_block(Values changes) {
  class OneFrame final : public Sink {
  public:
    void report(double /*fraction*/, std::string_view /*note*/) override {}
    void busy_until(SteadyTime /*end*/, std::string_view /*note*/) override {}
    void not_busy() override {}
    [[nodiscard]] StopReason stop_requested() const override { return samples.empty() ? StopReason::none : StopReason::pause; }
    void frame(Frame frame) override { samples = std::get<std::vector<std::complex<float>>>(frame.channels.at(0).data); }
    void changed(Values /*values*/, std::uint64_t /*sequence*/) override {}
    void schema_changed() override {}
    std::vector<std::complex<float>> samples;
  } sink;
  SteadyClock const clock;
  auto const device = make_sim_analyzer(clock, SimOptions{});
  EXPECT_TRUE(device->write({{Id{"mode"}, Value{std::string{"iq"}}}}, sink).has_value());
  if(std::ranges::none_of(changes, [](auto const &change) { return change.first == Id{"tone.level"}; })) {
    changes.insert(changes.begin(), {Id{"tone.level"}, Value{0.0}}); // full scale
  }
  changes.insert(changes.begin(), {Id{"tone.frequency"}, Value{100.1e6}});
  auto const report = device->write(changes, sink);
  EXPECT_TRUE(report.has_value() && std::ranges::all_of(report->results, [](auto const &result) { return result.outcome == Outcome::applied; }));
  EXPECT_TRUE(device->acquire(sink).has_value());
  return sink.samples;
}

// From the phase step, at the default 1 MS/s.
std::vector<double> frequencies(std::vector<std::complex<float>> const &samples) {
  std::vector<double> values;
  values.reserve(samples.size());
  for(std::size_t index = 1; index < samples.size(); ++index) {
    values.push_back(std::arg(samples[index] * std::conj(samples[index - 1])) * 1e6 / (2 * std::numbers::pi));
  }
  return values;
}

std::pair<double, double> range_of(std::vector<double> const &values) {
  auto const [low, high] = std::ranges::minmax_element(values);
  return {*low, *high};
}

std::vector<double> magnitudes(std::vector<std::complex<float>> const &samples) {
  std::vector<double> values;
  values.reserve(samples.size());
  for(auto const &sample : samples) {
    values.push_back(std::abs(sample));
  }
  return values;
}

TEST(SimModulation, TheUnmodulatedToneHasOneFrequencyAndFullScale) {
  auto const samples = iq_block({});
  auto const [low, high] = range_of(frequencies(samples));
  EXPECT_NEAR(low, 1e5, 1e3);
  EXPECT_NEAR(high, 1e5, 1e3);
  EXPECT_NEAR(range_of(magnitudes(samples)).first, 1, 0.01);
}

TEST(SimModulation, TheToneLevelActsInIq) {
  auto const samples = iq_block({{Id{"tone.level"}, Value{-20.0}}});
  EXPECT_NEAR(std::abs(samples.at(0)), 0.1, 0.01);
}

TEST(SimModulation, TheNoiseIsAtMinus60dBFS) {
  double power = 0;
  auto const samples = iq_block({{Id{"tone.level"}, Value{-100.0}}});
  for(auto const &sample : samples) {
    power += std::norm(sample);
  }
  EXPECT_NEAR(10 * std::log10(power / static_cast<double>(samples.size())), -60, 0.5);
}

TEST(SimModulation, AmHasTheDepthAndTheRate) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"am"}}}, {Id{"tone.am.depth"}, Value{25.0}}, {Id{"tone.am.rate"}, Value{2000.0}}});
  auto const [low, high] = range_of(magnitudes(samples));
  EXPECT_NEAR((high - low) / (high + low), 0.25, 0.01);
  EXPECT_NEAR(high, 1, 0.01);
  // a sine from 0: the peak a quarter period in, the trough at three quarters
  EXPECT_NEAR(std::abs(samples[125]), 1, 0.01);
  EXPECT_NEAR(std::abs(samples[375]), 0.6, 0.01);
}

TEST(SimModulation, FmSwingsTheFrequencyByTheDeviation) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"fm"}}}, {Id{"tone.fm.deviation"}, Value{30e3}}, {Id{"tone.fm.rate"}, Value{2000.0}}});
  auto const swing = frequencies(samples);
  EXPECT_NEAR(range_of(swing).first, 1e5 - 30e3, 1.5e3);
  EXPECT_NEAR(range_of(swing).second, 1e5 + 30e3, 1.5e3);
  EXPECT_NEAR(swing[250], 1e5 - 30e3, 1.5e3); // half a period after the upper end
}

TEST(SimModulation, PmSwingsThePhaseByTheDeviation) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"pm"}}}, {Id{"tone.pm.deviation"}, Value{1.5}}, {Id{"tone.pm.rate"}, Value{2000.0}}});
  std::vector<double> phase;
  phase.reserve(samples.size());
  for(std::size_t index = 0; index < samples.size(); ++index) {
    auto const carrier = std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * 0.1 * static_cast<double>(index)));
    phase.push_back(std::arg(samples[index] * std::conj(carrier)));
  }
  EXPECT_NEAR(range_of(phase).first, -1.5, 0.02);
  EXPECT_NEAR(range_of(phase).second, 1.5, 0.02);
}

TEST(SimModulation, PskHoldsOneOfFourPhasesForASymbol) {
  auto const samples = iq_block({{Id{"tone.modulation"}, Value{std::string{"psk"}}}, {Id{"tone.psk.symbol_rate"}, Value{10000.0}}});
  std::array<int, 4> seen{};
  for(std::size_t symbol = 0; symbol < 40; ++symbol) {
    std::optional<std::complex<float>> first;
    for(std::size_t index = (symbol * 100) + 1; index < (symbol * 100) + 99; ++index) {
      auto const carrier = std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * 0.1 * static_cast<double>(index)));
      auto const state = samples[index] * std::conj(carrier);
      first = first.value_or(state);
      ASSERT_LT(std::abs(state - *first), 0.02) << symbol;
    }
    int const quadrant = (first->real() > 0 ? 0 : 1) + (first->imag() > 0 ? 0 : 2);
    EXPECT_NEAR(std::abs(first->real()), std::sqrt(0.5), 0.02);
    ++seen.at(static_cast<std::size_t>(quadrant));
  }
  EXPECT_TRUE(std::ranges::all_of(seen, [](int count) { return count > 0; }));
}

TEST(SimIq, ThePauseBetweenTwoAcquiresIsLostFromTheStream) {
  class OneBlock final : public Sink {
  public:
    std::optional<Frame> block;
    void report(double /*fraction*/, std::string_view /*note*/) override {}
    void busy_until(SteadyTime /*end*/, std::string_view /*note*/) override {}
    void not_busy() override {}
    [[nodiscard]] StopReason stop_requested() const override { return block.has_value() ? StopReason::pause : StopReason::none; }
    void frame(Frame frame) override { block = std::move(frame); }
    void changed(Values /*values*/, std::uint64_t /*sequence*/) override {}
    void schema_changed() override {}
  };
  ManualClock const clock;
  SilentProgress progress;
  auto const device = make_sim_analyzer(clock, {});
  ASSERT_TRUE(device->write({{Id{"mode"}, Value{std::string{"iq"}}}}, progress).has_value());
  auto const next = [&] {
    OneBlock sink;
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.block.value_or(Frame{});
  };
  Frame const first = next();
  EXPECT_FALSE(first.gap);
  std::this_thread::sleep_for(300ms);
  Frame const late = next();
  EXPECT_TRUE(late.gap);
  EXPECT_GE(std::get<Grid>(late.x.points).start - std::get<Grid>(first.x.points).stop, 0.25);
}

} // namespace
