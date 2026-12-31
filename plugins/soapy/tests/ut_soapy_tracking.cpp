#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

namespace {

using namespace soapy_test;

class Tracking : public Generator {
protected:
  Device &open_tracking() {
    Device &opened = open_pluto();
    (void)written({{Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
    return opened;
  }
  // Counted like the shifted spectrum.
  static std::pair<std::size_t, std::size_t> toned_bins(std::vector<std::complex<float>> const &samples, std::size_t size) {
    std::size_t first = size;
    std::size_t last = 0;
    std::vector<std::complex<float>> const period(samples.begin(), samples.begin() + static_cast<long>(size));
    for(std::size_t bin = 0; bin < size; ++bin) {
      double const tone_hz = static_cast<double>(bin) - (static_cast<double>(size) / 2);
      if(amplitude_at(period, tone_hz, static_cast<double>(size)) > 1e-3) {
        first = std::min(first, bin);
        last = std::max(last, bin);
      }
    }
    return {first, last};
  }
  // The TX LO stands some bins off the RX LO.
  static std::pair<double, double> received_hz(std::pair<std::size_t, std::size_t> bins, std::size_t size) {
    double const bin_hz = fake::fake().tx_sample_rate / static_cast<double>(size);
    double const offset = fake::fake().tx_frequency - fake::fake().frequency;
    return {offset + ((static_cast<double>(bins.first) - (static_cast<double>(size) / 2)) * bin_hz),
            offset + ((static_cast<double>(bins.second) - (static_cast<double>(size) / 2)) * bin_hz)};
  }
  std::size_t fft_size() { return static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size"))); }
  Frame sweep() {
    std::size_t const before = probe.frames().size();
    acquire_until(before + 1);
    return probe.frames().back();
  }
};

TEST_F(Tracking, ASoapyTrackingSweepsAtTheRateTheTransmitterHoldsWithoutSwitchingTheOutputOn) {
  open_tracking();
  auto const back = values();
  EXPECT_TRUE(std::get<bool>(*find(back, "generator.tracking")));
  EXPECT_FALSE(output_is_on());
  EXPECT_LE(fake::fake().sample_rate, 2.5e6);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
  Frame const frame = sweep();
  EXPECT_EQ(frame.stream, "trace");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 432e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434e6);
  // the window of a tracking sweep is rectangular: the resolution is one bin
  EXPECT_DOUBLE_EQ(real(values(), "rbw"), fake::fake().sample_rate / static_cast<double>(fft_size()));
  // also a window one capture would hold sweeps in steps at that rate
  (void)written({{Id{"sweep.span"}, Value{200e3}}, {Id{"rbw"}, Value{1e3}}});
  (void)sweep();
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2.5e6);
  auto const zero = written({{Id{"sweep.span"}, Value{0.0}}});
  EXPECT_EQ(zero.results.front().outcome, Outcome::rejected);
  EXPECT_NE(zero.results.front().message.find("span"), std::string::npos) << zero.results.front().message;
}

// The axis of a stepped sweep, held by a tone at a frequency and not at a bin: in the middle of a step and on both sides of each seam.
class SweepAxis : public Tracking, public testing::WithParamInterface<bool> {};
INSTANTIATE_TEST_SUITE_P(Sweeps, SweepAxis, testing::Bool(), [](auto const &info) { return info.param ? "tracking" : "plain"; });

TEST_P(SweepAxis, ASoapySteppedSweepShowsAToneAtItsFrequency) {
  open("lime");
  double const span = GetParam() ? 20e6 : 100e6;
  double const start = 433e6 - (span / 2);
  (void)written({{Id{"sweep.start"}, Value{start}},
                 {Id{"sweep.stop"}, Value{start + span}},
                 {Id{"rbw"}, Value{20e3}},
                 {Id{"sweep.points"}, Value{std::int64_t{32768}}},
                 {Id{"generator.tracking"}, Value{GetParam()}}});
  if(GetParam()) {
    ASSERT_EQ(output(true).outcome, Outcome::applied);
  }
  (void)sweep();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  std::vector<double> los = fake::fake().frequency_writes;
  std::ranges::sort(los);
  los.erase(std::ranges::unique(los).begin(), los.end());
  std::size_t const steps = los.size();
  ASSERT_GT(steps, 2U);
  double const bin_hz = real(values(), "rf.sample_rate") / static_cast<double>(fft_size());
  double const width = span / static_cast<double>(steps);
  std::vector<double> tones{start + (width / 2)};
  for(std::size_t step = 1; step < steps; ++step) {
    double const seam = start + (width * static_cast<double>(step));
    tones.insert(tones.end(), {seam - (0.6 * bin_hz), seam + (0.6 * bin_hz)});
  }
  for(double const tone : tones) {
    fake::fake().tone_hz = tone;
    Frame const frame = sweep();
    auto const &levels = std::get<std::vector<float>>(frame.channels.at(0).data);
    auto const &grid = std::get<Grid>(frame.x.points);
    auto const top = std::ranges::max_element(levels);
    double const point_hz = (grid.stop - grid.start) / static_cast<double>(grid.count - 1);
    EXPECT_GT(*top, -12.0F) << "no tone at " << tone;
    EXPECT_NEAR(grid.start + (point_hz * static_cast<double>(top - levels.begin())), tone, bin_hz + point_hz);
  }
}

TEST_F(Tracking, ASoapyTrackingPutsTheTransmitLoOnEachStepAndATonePerReadBin) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep(); // the first step's LO of the next sweep then differs from the one held
  fake::fake().clear_calls();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  auto const calls = fake::fake().calls();
  std::vector<std::string> order;
  for(fake::Call const &call : calls) {
    if(call.method == "read_stream") {
      order.emplace_back("read");
    } else if(call.method == "set_frequency") {
      order.emplace_back(call.direction == rfbench::plugins::soapy::soapysdr_tx ? "tx" : "rx");
    }
  }
  order.erase(std::ranges::unique(order).begin(), order.end()); // a block comes in several reads
  std::size_t const steps = fake::fake().frequency_writes.size();
  ASSERT_GT(steps, 1U) << "2 MHz at the tracking rate is more than one step";
  std::vector<std::string> expected;
  for(std::size_t step = 0; step < steps; ++step) {
    expected.insert(expected.end(), {"rx", "tx", "read"});
  }
  EXPECT_EQ(order, expected) << "each step: the receiver's LO, the transmitter's, then the block";
  // inside the window, above the LO's guard, over a whole step
  double const rate = fake::fake().tx_sample_rate;
  std::size_t const size = fft_size();
  auto const bins = toned_bins(next_samples(size), size);
  auto const [low_hz, high_hz] = received_hz(bins, size);
  double const bin_hz = rate / static_cast<double>(size);
  EXPECT_GE(low_hz, 150e3);
  EXPECT_LE(high_hz, 0.4 * rate);
  EXPECT_NEAR(high_hz - low_hz, 2e6 / static_cast<double>(steps), 3 * bin_hz);
  // on the other side of its own LO, so nothing of its baseband falls on a bin read
  EXPECT_LT(bins.second, size / 2);
  EXPECT_GE(static_cast<double>(bins.first) - (static_cast<double>(size) / 2), -0.4 * static_cast<double>(size));
  // the peak is the digital level
  auto const samples = next_samples(size);
  EXPECT_NEAR(std::abs(*std::ranges::max_element(samples, {}, [](auto sample) { return std::abs(sample); })), std::pow(10.0, -6.0 / 20), 0.01);
}

TEST_F(Tracking, ASoapyTrackingPutsTheTonesBelowTheLoWhereTheWindowStartsAtTheBandEdge) {
  open_tracking();
  (void)written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{70.5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  EXPECT_GT(fake::fake().frequency, 70.5e6) << "no LO below the band";
  EXPECT_LT(fake::fake().tx_frequency, fake::fake().frequency);
  std::size_t const size = fft_size();
  auto const bins = toned_bins(next_samples(size), size);
  EXPECT_GT(bins.first, size / 2);
  auto const [low_hz, high_hz] = received_hz(bins, size);
  EXPECT_LT(high_hz, -150e3);
  EXPECT_LT(low_hz, high_hz);
}

TEST_F(Tracking, ASoapyTrackingFollowsAChangedSpanWithTheOutputOn) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  std::size_t const size = fft_size();
  auto const wide = toned_bins(next_samples(size), size);
  (void)written({{Id{"sweep.span"}, Value{200e3}}});
  Frame const frame = sweep();
  EXPECT_TRUE(output_is_on());
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).start, 432.9e6);
  std::size_t const narrow_size = fft_size();
  auto const narrow = toned_bins(next_samples(narrow_size), narrow_size);
  EXPECT_LT(narrow.second - narrow.first, wide.second - wide.first);
}

TEST_F(Tracking, ASoapyTrackingOutputGoesOffWhenTheSweepStopsAndWhenTheModeChanges) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  acquire_until_idle(1);
  EXPECT_FALSE(output_is_on());
  expect_off_on_the_device();

  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)written({{Id{"generator.tracking"}, Value{false}}});
  EXPECT_FALSE(output_is_on());
  expect_off_on_the_device();

  // the fixed carrier stays on when the sweep stops
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  acquire_until_idle(probe.frames().size() + 1);
  EXPECT_TRUE(output_is_on());
}

// A gap in what the transmitter sends takes away part of a step's signal while the rest stays.
class LostStep : public Tracking, public testing::WithParamInterface<std::string> {};
INSTANTIATE_TEST_SUITE_P(Receivers, LostStep, testing::Values("rx1", "both"), [](auto const &info) { return info.param; });

TEST_P(LostStep, ASoapyTrackingCapturesAStepThatLostItsSignalOnceMore) {
  fake::fake().set_pluto();
  fake::fake().num_channels = 2;
  fake::fake().second_tone_amplitude = 0; // nothing is cabled to the second receiver
  open("plutosdr");
  (void)written({{Id{"receiver"}, Value{GetParam()}}});
  (void)written({{Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
  fake::fake().no_stream_time = true; // as the plutosdr, whose stale samples are dropped by count
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  // 300 kHz above the LO, inside the part of every step that is read
  fake::fake().tone_bin = std::llround(300e3 / fake::fake().sample_rate * static_cast<double>(fft_size()));
  // and a stronger one beside it that no gap takes away
  fake::fake().steady_bin = std::llround(600e3 / fake::fake().sample_rate * static_cast<double>(fft_size()));
  fake::fake().steady_amplitude = 1.0;
  fake::fake().tone_amplitude = 0.5;
  (void)sweep(); // the next sweep has one to compare with
  struct Taken {
    int reads = 0;
    std::ptrdiff_t strong = 0; // the points that carry the tone
  };
  auto const take = [&] {
    int const before = fake::fake().read_count;
    Frame const frame = sweep();
    auto const &levels = std::get<std::vector<float>>(frame.channels.at(0).data);
    return Taken{.reads = fake::fake().read_count - before, .strong = std::ranges::count_if(levels, [](float level) { return level > -20; })};
  };
  fake::fake().frequency_writes.clear();
  Taken const whole = take();
  // every receiver is tuned at every step
  auto const steps = static_cast<int>(fake::fake().frequency_writes.size()) / (GetParam() == "both" ? 2 : 1);
  ASSERT_GT(steps, 1);
  ASSERT_GT(whole.strong, 0);
  int const per_step = whole.reads / steps;
  // the first `captures` captures of the second step of the next sweep carry no tone
  auto const silence_second_step = [&](int captures) {
    fake::fake().silent_reads.clear();
    for(int read = per_step + 1; read <= per_step * (1 + captures); ++read) {
      fake::fake().silent_reads.insert(fake::fake().read_count + read);
    }
  };
  silence_second_step(1);
  Taken const recovered = take();
  EXPECT_EQ(recovered.reads, whole.reads + per_step) << "one more capture, past the blocks queued before it";
  EXPECT_EQ(recovered.strong, whole.strong);
  silence_second_step(2);
  Taken const lost = take();
  EXPECT_EQ(lost.reads, whole.reads + per_step) << "the second capture stands";
  EXPECT_LT(lost.strong, whole.strong);
}

TEST_F(Tracking, ASoapyACarrierHoldsThePlutoRateDownAndGivesItBack) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  double const free_rate = fake::fake().sample_rate;
  ASSERT_GT(free_rate, 2.5e6);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_LE(fake::fake().sample_rate, 2.5e6);
  EXPECT_LE(fake::fake().tx_sample_rate, 2.5e6);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, free_rate);
}

TEST_F(Tracking, ASoapyAPlutoStepDropsWhatTheReceiveBuffersStillHold) {
  fake::fake().set_pluto();
  fake::fake().no_stream_time = true;
  open("plutosdr");
  (void)written({{Id{"sweep.span"}, Value{40e6}}});
  fake::fake().clear_calls();
  (void)sweep();
  auto const setups = fake::fake().setup_calls();
  ASSERT_FALSE(setups.empty());
  ASSERT_TRUE(setups.back().kwargs.contains("bufflen"));
  std::size_t const buffer = std::stoul(setups.back().kwargs.at("bufflen"));
  auto const calls = fake::fake().calls();
  auto const reads = static_cast<std::size_t>(std::ranges::count(calls, std::string{"read_stream"}, &fake::Call::method));
  std::size_t const steps = static_cast<std::size_t>(std::ranges::count(calls, std::string{"set_frequency"}, &fake::Call::method));
  EXPECT_GE(reads * fft_size(), steps * 5 * buffer);
}

// The LimeSDR's receiver is written again after the transmitter: at the LO of the step, not of the sweep's first.
TEST_F(Tracking, ASoapyLimeTrackingKeepsTheReceiverOnEachStepsLo) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{20e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  std::vector<double> const writes = fake::fake().frequency_writes;
  ASSERT_GE(writes.size(), 4U) << "more than one step";
  ASSERT_EQ(writes.size() % 2, 0U);
  for(std::size_t step = 0; step < writes.size(); step += 2) {
    EXPECT_DOUBLE_EQ(writes[step + 1], writes[step]) << "step " << step / 2;
  }
}

} // namespace
