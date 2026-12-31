#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

double spread_db(std::vector<float> const &values) {
  double mean = 0;
  for(float const value : values) {
    mean += value;
  }
  mean /= static_cast<double>(values.size());
  double variance = 0;
  for(float const value : values) {
    variance += (value - mean) * (value - mean);
  }
  return std::sqrt(variance / static_cast<double>(values.size()));
}

double mean_power(std::vector<float> const &values) {
  double power = 0;
  for(float const value : values) {
    power += std::pow(10.0, static_cast<double>(value) / 10.0);
  }
  return power / static_cast<double>(values.size());
}

TEST_F(Soapy, ASoapyFftOfAKnownToneFindsTheBinAndLevel) {
  // 100.003 MHz once the 96–104 MHz window is written
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  auto const peak = std::ranges::max_element(*magnitude);
  // the fft-shift puts bin 414 at index (414 + fft_size/2) mod fft_size; the crop starts at the first bin in the window
  std::size_t const expected = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), expected);
  EXPECT_NEAR(*peak, 0.0, 0.1); // a unit-amplitude tone with a rectangular window reads 0 dBFS
}

TEST_F(Soapy, ASoapyPlacesTheLoOutsideTheWindow) {
  open_with_rectangle();
  // the guard at RBW 10 kHz is 150 kHz + 8 bins = 230 kHz
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  EXPECT_LT(lo_hz, 96e6) << "the LO is not below the window's start";
  EXPECT_GE(96e6 - lo_hz, 230e3 - 1e-6) << "the LO is closer to the window than the guard";
  // span + guard ≤ 0.8 · rate / 2
  EXPECT_LE(8e6 + 230e3, (0.8 * real(back, "rf.sample_rate") / 2) + 1e-6);
  // Near the bottom of the fake's range the LO goes above the window.
  (void)written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{70.5e6}}});
  auto const edge = values();
  EXPECT_GT(real(edge, "rf.frequency"), 70.5e6) << "the LO did not move above the window at the range edge";
}

TEST_F(Soapy, ASoapyTraceFrameAxisIsTheWindow) {
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(trace->x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  auto const back = values();
  auto const [first, last] =
      crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 96e6, 104e6);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(last - first + 1));
}

TEST_F(Soapy, ASoapySpanBelowOneHertzIsZeroSpan) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{1e9}}, {Id{"sweep.span"}, Value{1e-12}}});
  EXPECT_EQ(report.results.at(1).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 0.0);
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
}

TEST_F(Soapy, ASoapyZeroSpanFrameCarriesATimeAxis) {
  open();
  (void)written(
      {{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.points"}, Value{101}}});
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  EXPECT_LT(lo_hz, 100e6) << "the LO — where the DC spike sits — is not below the zero-span window";
  // at the bin the crop picks
  fake::fake().tone_bin = zero_span_tone_bin(lo_hz, real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  EXPECT_EQ(trace->channels[0].unit, "dBFS");
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  EXPECT_EQ(grid->count, 101U); // the sweep holds more blocks than points
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level); }));
  EXPECT_NEAR(*std::ranges::max_element(*magnitude), 0.0, 1.0); // a unit-amplitude tone reads 0 dBFS at its bin
  EXPECT_TRUE(trace->overload);                                 // full-scale blocks clip
  EXPECT_DOUBLE_EQ(real(trace->provenance, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(trace->provenance, "sweep_time"), 0.5);
  EXPECT_DOUBLE_EQ(real(trace->provenance, "enbw_ratio"), 1.0); // the RBW is the noise bandwidth: no correction, no warning
}

TEST_F(Soapy, ASoapyZeroSpanShowsWhatItHasWhileTheSweepRuns) {
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{1.0}}});
  acquire_trace_until(1);
  ASSERT_GE(probe.running.size(), 8U) << "a frame every 100 ms of the sweep";
  Frame const &first = probe.running.front();
  EXPECT_EQ(first.x.unit, "s");
  EXPECT_FALSE(first.complete);
  ASSERT_TRUE(first.swept.has_value());
  auto const &levels = std::get<std::vector<float>>(first.channels.at(0).data);
  EXPECT_TRUE(std::isfinite(levels.at(*first.swept - 1)));
  EXPECT_TRUE(std::isnan(levels.back()));
  EXPECT_GT(*probe.running.at(1).swept, *first.swept);
}

TEST_F(Soapy, ASoapyZeroSpanToneWithKnownAmGivesAKnownEnvelope) {
  // 50 % at 100 Hz: the envelope spans 20·log10(1.5) − 20·log10(0.5) = 9.54 dB
  fake::fake().tone_amplitude_mod = 0.5;
  fake::fake().tone_mod_rate_hz = 100.0;
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.1}}});
  auto const back = values();
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  // 0.1 s holds 225 blocks, below the 1001 points: the frame carries every block level
  auto const [low, high] = std::ranges::minmax(*magnitude);
  EXPECT_GT(magnitude->size(), 200U);
  EXPECT_GT(high - low, 7.0F) << "the zero-span frame shows no envelope";
  EXPECT_LT(high - low, 12.0F) << "the zero-span envelope spans more than the modulation";
}

TEST_F(Soapy, ASoapyZeroSpanBurstGivesItsOnTimeWithinOneDisplayPoint) {
  // on for the first 50 blocks of the sweep, each two reads: the block and the sample behind it
  fake::fake().burst_reads = 100;
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.05}}});
  auto const back = values();
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  double const point_s = grid->stop / static_cast<double>(grid->count); // one display point's width
  std::size_t on_blocks = 0;
  while(on_blocks < magnitude->size() && (*magnitude)[on_blocks] > -60.0F) {
    ++on_blocks; // the burst's levels read near 0 dBFS, the ones after it at the floor
  }
  double const measured_on_s = static_cast<double>(on_blocks) * point_s;
  double const true_on_s = 50.0 * static_cast<double>(fft_size) / rate; // 50 blocks of the stream
  EXPECT_EQ(on_blocks, 50U) << "the burst does not show in the frame's levels";
  EXPECT_NEAR(measured_on_s, true_on_s, point_s) << "the burst's on-time is off by more than one display point";
}

TEST_F(Soapy, ASoapySweepTimeWriteIsClampedAndReadsBack) {
  open();
  auto const applied = written({{Id{"sweep_time"}, Value{0.25}}});
  ASSERT_EQ(applied.results.size(), 1U);
  EXPECT_EQ(applied.results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(applied.results[0].value), 0.25);
  auto const clamped = written({{Id{"sweep_time"}, Value{1e9}}});
  ASSERT_EQ(clamped.results.size(), 1U);
  EXPECT_EQ(clamped.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(clamped.results[0].value), 600.0); // the range's highest value
  auto const low = written({{Id{"sweep_time"}, Value{-1.0}}});
  ASSERT_EQ(low.results.size(), 1U);
  EXPECT_EQ(low.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low.results[0].value), 0.01);
  auto const back = values({Id{"sweep_time"}});
  EXPECT_DOUBLE_EQ(real(back, "sweep_time"), 0.01);
}

TEST_F(Soapy, ASoapyTheFakeDcSpikeStaysOutsideTheFrame) {
  // the LO leakage, stronger than the tone: a frame that held it would peak on it
  fake::fake().dc_amplitude = 2.0;
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  EXPECT_LT(lo_hz, 96e6) << "the LO — where the DC spike sits — is inside the window";
  auto const peak = std::ranges::max_element(*magnitude);
  std::size_t const tone_index = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), tone_index) << "the frame peaks on the DC spike, not the tone";
  EXPECT_NEAR(*peak, 0.0, 0.1);
  EXPECT_GT(magnitude->size(), static_cast<std::size_t>(last - first)); // the crop holds the window's bins
}

TEST_F(Soapy, ASoapyRbwSetsTheFftSizeAndReadsBackTheResolvedValue) {
  open_with_rectangle(); // the derived default: FFT 512 at 5.575 MS/s
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "trace.fft_size")), 512);
  // The window needs 5.975 MS/s, where the smallest FFT resolves only 23.3 kHz: the rate rises to 256 · rbw / ENBW = 7.68 MS/s.
  auto const report = written({{Id{"rbw"}, Value{30e3}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 7.68e6);
  EXPECT_EQ(std::get<std::int64_t>(*find(back, "trace.fft_size")), 256);
  // ENBW · rate / FFT size
  EXPECT_DOUBLE_EQ(real(back, "rbw"), 30e3);
}

TEST_F(Soapy, ASoapyTheRbwItReadsBackWrittenAgainChangesNothing) {
  open();
  for(double const asked : {10e3, 7e3, 25e3}) {
    written({{Id{"rbw"}, Value{asked}}});
    auto const before = values();
    written({{Id{"rbw"}, Value{real(before, "rbw")}}});
    auto const after = values();
    EXPECT_NEAR(real(after, "rf.sample_rate"), real(before, "rf.sample_rate"), 1) << asked;
    EXPECT_NEAR(real(after, "rbw"), real(before, "rbw"), 0.01) << asked;
  }
}

TEST_F(Soapy, ASoapyAWriteWhileIdleDoesNotSilenceTheNextRun) {
  open("lime");
  acquire_until_idle(1);
  fake::fake().stream_time_ns = 600'000'000'000; // ten minutes of receiving
  (void)written({{Id{"gain.tia"}, Value{3.0}}});
  std::size_t const before = probe.iq_frames();
  probe.stop_after_reads(static_cast<std::size_t>(fake::fake().read_count) + 100, StopReason::pause);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_GT(probe.iq_frames(), before);
}

TEST_F(Soapy, ASoapyARunAfterIdleStartsAnew) {
  open();
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_until_idle(2);
  auto const size = static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size")));
  float const loud = std::ranges::max(probe.last_trace_points());
  fake::fake().max_read = size / 2;
  fake::fake().tone_period = size;
  probe.clear();
  probe.stop_after_reads(static_cast<std::size_t>(fake::fake().read_count) + 1, StopReason::idle); // half a block stays
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.clear();
  fake::fake().tone_amplitude = 0.25;
  acquire_until(2);
  auto const frames = probe.frames();
  ASSERT_EQ(frames.front().stream, "iq");
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames.front().x.points).start, 0.0);
  EXPECT_TRUE(std::ranges::all_of(std::get<std::vector<std::complex<float>>>(frames.front().channels.at(0).data), [](std::complex<float> sample) {
    return std::abs(std::abs(sample) - 0.25F) < 0.01F;
  })) << "the block holds samples of before the idle time";
  EXPECT_LT(std::ranges::max(probe.last_trace_points()), loud - 6) << "the max hold claims the time nobody received";
}

TEST_F(Soapy, ASoapyMaxHoldKeepsAToneThatIsGoneInLaterFrames) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The hold starts empty: its first frame is the raw frame.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  auto const held0 = probe.last_trace_points();
  ASSERT_EQ(held0.size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_NEAR(held0[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  acquire_trace_until(2);
  auto const held = probe.last_trace_points();
  ASSERT_EQ(held.size(), held0.size());
  EXPECT_NEAR(held[tone], 0.0, 0.1) << "the max hold lost the tone";
  EXPECT_LT(held[(tone + 1) % held.size()], -20.0F) << "the held frame is not the floor away from the tone";
}

TEST_F(Soapy, ASoapyMinHoldKeepsTheLowestLevelAcrossFrames) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 0.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"min_hold"}}}});
  acquire_trace_until(1);
  auto const held0 = probe.last_trace_points();
  ASSERT_EQ(held0.size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_LT(held0[tone], -20.0F); // the first frame is the floor
  fake::fake().tone_amplitude = 1.0;
  acquire_trace_until(2);
  auto const held = probe.last_trace_points();
  ASSERT_EQ(held.size(), held0.size());
  EXPECT_LT(held[tone], -20.0F) << "the min hold kept the tone instead of the lower frames";
  // The tone is there: the held floor is the min hold's.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"clear_write"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1) << "the tone never appeared";
}

TEST_F(Soapy, ASoapyTheAverageLowersTheNoiseSpreadAndKeepsTheMean) {
  // Sigma 0.03 per I and Q: the bins around −60 dBFS.
  fake::fake().noise_sigma = 0.03;
  fake::fake().tone_amplitude = 0.0;
  open();
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(1); // the first averaged frame is the raw frame
  auto const raw = probe.last_trace_points();
  ASSERT_GT(raw.size(), 100U);
  double const raw_spread = spread_db(raw);
  double const raw_mean = mean_power(raw);
  // the last one is the mean of a full window of 10
  acquire_trace_until(12);
  auto const averaged = probe.last_trace_points();
  ASSERT_EQ(averaged.size(), raw.size());
  EXPECT_LE(spread_db(averaged), raw_spread / 2.0) << "the average did not lower the floor's spread";
  EXPECT_NEAR(mean_power(averaged), raw_mean, 0.2 * raw_mean) << "the average moved the mean power";
}

TEST_F(Soapy, ASoapyAWindowWriteRestartsTheHoldAndAverage) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The window write raises the settings sequence, which restarts the hold.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"sweep.center"}, Value{101e6}}});
  acquire_trace_until(2);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the window write did not restart the max hold";
  // The same restart clears the average.
  fake::fake().tone_amplitude = 1.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"sweep.center"}, Value{102e6}}});
  acquire_trace_until(4);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the window write did not restart the average";
}

TEST_F(Soapy, ASoapyTheModeWriteRestartsTheHoldAndAverage) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The value does not change, so the settings sequence stays; the write itself restarts the hold.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(2);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the mode write did not restart the max hold";
  fake::fake().tone_amplitude = 1.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(4);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the mode write did not restart the average";
}

TEST_F(Soapy, ASoapyAnotherFftWindowKeepsTheRbw) {
  open();
  acquire_until(1);
  auto const before = real(values(), "rbw");
  (void)written({{Id{"trace.window"}, Value{std::string{"blackman_harris"}}}});
  auto const after = values();
  EXPECT_NEAR(real(after, "rbw"), before, before / 2);
  acquire_until_idle(1);
  acquire_until(probe.frames().size() + 1);
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), real(after, "rf.sample_rate")) << "the stream took other settings than the write";
}

// Halfway between two bins the rectangle window loses 3.9 dB.
TEST_F(Soapy, ASoapyAToneBetweenTwoBinsReadsItsLevelWithTheFlatTopWindow) {
  open();
  (void)written({{Id{"sweep.start"}, Value{99e6}}, {Id{"sweep.stop"}, Value{101e6}}});
  auto const sweep = [this] {
    auto const before = probe.frames();
    acquire_trace_until(static_cast<std::size_t>(std::ranges::count(before, Id{"trace"}, &Frame::stream)) + 1);
  };
  auto const highest = [&](char const *window) {
    (void)written({{Id{"trace.window"}, Value{std::string{window}}}});
    sweep(); // tunes
    auto const back = values();
    auto const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
    fake::fake().tone_period = static_cast<std::size_t>(2 * fft_size);
    fake::fake().tone_position = 0;
    fake::fake().tone_bin = (2 * zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 100e6)) + 1;
    sweep();
    auto const frames = probe.frames();
    auto const last = std::ranges::find_last(frames, Id{"trace"}, &Frame::stream);
    return *std::ranges::max_element(std::get<std::vector<float>>(last.front().channels[0].data));
  };
  EXPECT_NEAR(highest("rectangle"), -3.9, 0.2);
  EXPECT_NEAR(highest("flat_top"), 0, 0.05);
}

} // namespace
