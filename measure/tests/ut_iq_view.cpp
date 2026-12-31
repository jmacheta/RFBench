#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/iq_view.hpp"

#include "iq_source.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::iq_test;
using measure::IqView;
using measure::IqViewSpec;
using Frames = std::vector<std::shared_ptr<device::Frame const>>;

Frames run(IqView &view, Source &source, Samples samples) { return view.add(source.block(std::move(samples)), iq_schema()); }

std::vector<float> const &channel(device::Frame const &frame, std::string const &id) {
  for(auto const &one : frame.channels) {
    if(one.id == id) {
      return std::get<std::vector<float>>(one.data);
    }
  }
  static std::vector<float> const none;
  ADD_FAILURE() << "no channel " << id;
  return none;
}

double number(device::Frame const &frame, std::string const &id) {
  for(auto const &[key, value] : frame.provenance) {
    if(key == id) {
      return device::as_number(value).value_or(NAN);
    }
  }
  ADD_FAILURE() << "no " << id;
  return NAN;
}

std::shared_ptr<device::Frame const> capture(IqViewSpec spec, Samples samples) {
  IqView view{std::move(spec)};
  Source source;
  auto frames = run(view, source, std::move(samples));
  EXPECT_GE(frames.size(), 2U);
  return frames.empty() ? std::make_shared<device::Frame const>() : frames.front();
}

double info(device::Frame const &frame, std::string const &id) {
  auto const *const value = device::find_value(frame.info, id);
  return value == nullptr ? NAN : device::as_number(*value).value_or(NAN);
}

std::shared_ptr<device::Frame const> named(Frames const &frames, std::string const &stream) {
  auto const found = std::ranges::find(frames, stream, [](auto const &frame) { return frame->stream; });
  return found == frames.end() ? nullptr : *found;
}

float largest(std::vector<float> const &values) { return *std::ranges::max_element(values); }
float smallest(std::vector<float> const &values) { return *std::ranges::min_element(values); }

TEST(IqViewStreams, EveryIqStreamGetsItsTimeAndConstellationStreams) {
  auto schema = iq_schema();
  measure::add_iq_view_streams(schema);
  ASSERT_EQ(schema.streams.size(), 6U);
  EXPECT_EQ(schema.streams[5].id, "rx.ccdf");
  EXPECT_EQ(schema.streams[3].id, "rx.demod");
  EXPECT_EQ(schema.streams[4].id, "rx.audio");
  EXPECT_EQ(schema.streams[1].id, "rx.time");
  EXPECT_EQ(schema.streams[1].source, "rx");
  EXPECT_EQ(schema.streams[1].kind, device::StreamKind::trace);
  EXPECT_EQ(schema.streams[2].id, "rx.constellation");
  EXPECT_EQ(schema.streams[2].channels, std::vector<device::Id>{"iq"});
}

TEST(IqViewTone, AShortCaptureShowsItsSamplesWithTheTonesAmplitudeFrequencyAndPhaseSlope) {
  double const offset = 1000;
  auto const frame = capture({.span = 1e-3}, tone(0.5, offset, 40000));
  auto const &grid = std::get<device::Grid>(frame->x.points);
  ASSERT_EQ(grid.count, 1024U); // 1 ms at 1.024 MS/s: every sample
  EXPECT_EQ(grid.start, 0);
  EXPECT_NEAR(grid.stop, 1023 / rate, 1e-12);
  EXPECT_EQ(frame->stream, "rx.time");
  EXPECT_EQ(frame->x.unit, "s");
  auto const &in_phase = channel(*frame, "i");
  auto const &quadrature = channel(*frame, "q");
  auto const &phase = channel(*frame, "phase");
  for(std::size_t const point : {std::size_t{0}, std::size_t{100}, std::size_t{1023}}) {
    EXPECT_NEAR(std::hypot(in_phase[point], quadrature[point]), 0.5, 1e-6);
    EXPECT_NEAR(channel(*frame, "amplitude")[point], 0.5, 1e-6);
    EXPECT_NEAR(channel(*frame, "level")[point], -6.0206, 1e-3);
    EXPECT_NEAR(channel(*frame, "frequency")[point], offset, 5.0);
    // the capture's first point is the sample after the one the first frequency step starts from
    double const turns = offset * static_cast<double>(point + 1) / rate;
    EXPECT_NEAR(phase[point], 360 * turns, 0.01) << point;
  }
  EXPECT_EQ(frame->channels[0].unit, "FS");
  EXPECT_EQ(frame->channels[3].unit, "dBFS");
  EXPECT_DOUBLE_EQ(number(*frame, "iqv.bandwidth"), rate);
}

TEST(IqViewTone, TheViewsAreTakenFromTheChannelTheSpecNamesElseTheFirst) {
  Source source;
  auto block = source.block(tone(0.5, 1000, 40000));
  block.channels.push_back(device::Channel{.id = "rx[2]", .unit = "", .data = tone(0.25, 1000, 40000)});
  for(auto const &[named, amplitude] : {std::pair{"rx[2]", 0.25}, std::pair{"", 0.5}, std::pair{"rx[7]", 0.5}}) {
    IqView view{{.span = 1e-3, .source = named}};
    auto const frames = view.add(block, iq_schema());
    ASSERT_FALSE(frames.empty()) << named;
    EXPECT_NEAR(channel(*frames.front(), "amplitude").front(), amplitude, 1e-5) << named;
  }
}

TEST(IqViewTone, TheUnwrappedPhaseStartsWithinHalfATurnAndRunsOnOverManyTurns) {
  auto const frame = capture({.span = 1.5e-3}, tone(1.0, -100e3, 40000, 7)); // 150 turns backwards
  auto const &phase = channel(*frame, "phase");
  float const first_angle = std::atan2(channel(*frame, "q").front(), channel(*frame, "i").front());
  EXPECT_NEAR(phase.front(), first_angle * 180 / std::numbers::pi_v<float>, 0.01);
  EXPECT_NEAR(phase.back() - phase.front(), -360 * 100e3 * (1536 - 1) / rate, 0.05);
}

TEST(IqViewTone, TheOffsetIsTakenOutOfTheFrequencyAndTheConstellationStandsStill) {
  IqView view{{.span = 10e-3, .offset = 100.1e3}}; // over several passes of the mixer's table
  Source source;
  auto const frames = run(view, source, tone(0.25, 101.1e3, 80000));
  ASSERT_GE(frames.size(), 4U);
  EXPECT_NEAR(smallest(channel(*frames[0], "frequency")), 1000, 5);
  EXPECT_NEAR(largest(channel(*frames[0], "frequency")), 1000, 5);
  EXPECT_EQ(frames[1]->stream, "rx.constellation");
  auto const &cloud = std::get<std::vector<std::complex<float>>>(frames[1]->channels[0].data);
  ASSERT_EQ(cloud.size(), 4096U);
  EXPECT_NEAR(std::abs(cloud[10]), 0.25, 1e-5);
}

TEST(IqViewEnvelope, ALongCaptureKeepsTheAmplitudeModulationsPeaksInTwoThousandPoints) {
  std::size_t const count = 110000;
  Samples samples = tone(1.0, 50e3, count);
  for(std::size_t n = 0; n < count; ++n) {
    double const envelope = 0.5 + (0.3 * std::sin(2 * std::numbers::pi * 100 * static_cast<double>(n) / rate));
    samples[n] *= static_cast<float>(envelope);
  }
  auto const frame = capture({.span = 0.1}, std::move(samples));
  auto const &amplitude = channel(*frame, "amplitude");
  ASSERT_EQ(amplitude.size(), 2000U);
  EXPECT_NEAR(largest(amplitude), 0.8, 1e-5);
  EXPECT_NEAR(smallest(amplitude), 0.2, 1e-5);
  EXPECT_NEAR(largest(channel(*frame, "i")), 0.8, 1e-3); // the carrier's peaks, though a bucket holds several cycles
  EXPECT_NEAR(std::get<device::Grid>(frame->x.points).stop, 0.1, 1e-3);
}

// From `first` to `last` in a straight line.
Samples ramp(double first, double last, std::size_t count) {
  Samples samples(count);
  for(std::size_t n = 0; n < count; ++n) {
    samples[n] = {static_cast<float>(first + ((last - first) * static_cast<double>(n) / static_cast<double>(count))), 0.0F};
  }
  return samples;
}

TEST(IqViewEnvelope, TheTwoPointsOfABucketStandInTheOrderOfTheirTimes) {
  for(bool const rising : {true, false}) {
    auto const frame = capture({.span = 0.1}, rising ? ramp(0.1, 0.9, 110000) : ramp(0.9, 0.1, 110000));
    for(auto const *const id : {"amplitude", "i"}) {
      auto const &values = channel(*frame, id);
      ASSERT_EQ(values.size(), 2000U);
      EXPECT_TRUE(rising ? std::ranges::is_sorted(values) : std::ranges::is_sorted(values, std::greater{})) << id << rising;
    }
    EXPECT_NEAR(std::get<device::Grid>(frame->x.points).stop, 0.1 * 1999 / 2000, 1e-9);
  }
}

TEST(IqViewEnvelope, TheConstellationSpreadsItsPointsEvenlyOverTheCapture) {
  std::size_t const count = 110000;
  IqView view{{.span = 0.1}};
  Source source;
  auto const frames = run(view, source, ramp(0.0, 1.0, count));
  ASSERT_GE(frames.size(), 3U);
  auto const &cloud = std::get<std::vector<std::complex<float>>>(frames[1]->channels[0].data);
  ASSERT_EQ(cloud.size(), 4096U);
  for(std::size_t point = 0; point < cloud.size(); ++point) {
    // every 25th of the 102400 samples, after the one before the first point
    ASSERT_NEAR(cloud[point].real(), static_cast<double>((25 * point) + 1) / static_cast<double>(count), 1e-6) << point;
  }
  EXPECT_NEAR(std::get<device::Grid>(frames[1]->x.points).stop, 0.1 * 4095 / 4096, 1e-9);
}

TEST(IqViewEnvelope, ASingleSampleSpikeSurvivesAtItsTime) {
  Samples samples = tone(0.1, 0, 110000);
  samples[40001] = {0.9F, 0.0F};
  auto const frame = capture({.span = 0.1}, std::move(samples));
  auto const &amplitude = channel(*frame, "amplitude");
  auto const peak = std::ranges::max_element(amplitude) - amplitude.begin();
  EXPECT_NEAR(amplitude[static_cast<std::size_t>(peak)], 0.9, 1e-6);
  // the point before the capture is sample 0, so sample 40001 is point 40000 of 102400
  EXPECT_NEAR(static_cast<double>(peak) / 2000 * 0.1, 40000 / rate, 0.1 / 1000);
}

TEST(IqViewFilter, ThePassBandIsFlatAndAnImageOutsideItIsGone) {
  double const bandwidth = 64e3; // 8 times decimation
  double span = 0.02;
  auto const level = [&](double offset) {
    auto const frame = capture({.span = span, .bandwidth = bandwidth}, tone(1.0, offset, 40000));
    EXPECT_DOUBLE_EQ(number(*frame, "iqv.rate"), rate / 8);
    return std::pair{smallest(channel(*frame, "level")), largest(channel(*frame, "level"))};
  };
  for(double const offset : {0.0, 10e3, -20e3, 32e3}) {
    auto const [low, high] = level(offset);
    EXPECT_NEAR(low, 0, 0.02) << offset;
    EXPECT_NEAR(high, 0, 0.02) << offset;
  }
  span = 5e-3; // every output is a point of its own, the last one included
  EXPECT_NEAR(level(10e3).first, 0, 0.02);
  span = 0.02;
  // from the output rate less half the bandwidth on, what would fold into the pass band is gone
  for(double const offset : {96e3, -100e3, 128e3, 300e3, 500e3}) {
    EXPECT_LT(level(offset).second, -58) << offset;
  }
}

TEST(IqViewFilter, AFilterWiderThanAQuarterOfTheRateStillPassesAndStops) {
  // two filter lengths: one with an odd and one with an even number of tap pairs
  for(double const width : {0.3, 0.5}) {
    auto const level = [width](double offset) {
      auto const frame = capture({.span = 0.005, .bandwidth = width * rate}, tone(1.0, offset, 40000));
      return std::pair{smallest(channel(*frame, "level")), largest(channel(*frame, "level"))};
    };
    EXPECT_NEAR(level(width / 2 * rate).first, 0, 0.02) << width;
    EXPECT_NEAR(level(width / 2 * rate).second, 0, 0.02) << width;
    EXPECT_LT(level(std::min(width + 0.05, 0.49) * rate).second, -55) << width;
  }
}

TEST(IqViewSettings, ValuesTheRateDoesNotAllowAreBroughtIntoItAndTheLimitsAreTold) {
  auto const frame = capture({.span = 1e-9, .offset = 1e9, .bandwidth = 1}, tone(1.0, 0, 100000));
  EXPECT_DOUBLE_EQ(number(*frame, "iqv.offset"), rate / 2);
  EXPECT_DOUBLE_EQ(number(*frame, "iqv.bandwidth"), rate / 1000);
  EXPECT_EQ(std::get<device::Grid>(frame->x.points).count, 16U);
  auto const limit = std::ranges::find(frame->info, std::string{"iqv.bandwidth_max"}, [](auto const &entry) { return entry.first; });
  ASSERT_NE(limit, frame->info.end());
  EXPECT_DOUBLE_EQ(device::as_number(limit->second).value_or(0), 0.8 * rate);
  EXPECT_DOUBLE_EQ(info(*frame, "iqv.bandwidth_min"), rate / 1000);
  EXPECT_DOUBLE_EQ(info(*frame, "iqv.offset_max"), rate / 2);
  EXPECT_DOUBLE_EQ(info(*frame, "iqv.span_min"), 16 / number(*frame, "iqv.rate"));
  EXPECT_DOUBLE_EQ(info(*frame, "iqv.span_max"), 10);

  auto const other = capture({.offset = -1e9, .bandwidth = 1e9}, tone(1.0, 0, 100000));
  EXPECT_DOUBLE_EQ(number(*other, "iqv.offset"), -rate / 2);
  EXPECT_DOUBLE_EQ(number(*other, "iqv.bandwidth"), 0.8 * rate);
  // a demodulated capture is shorter at the most: 2^21 samples
  auto const demodulated = capture({.demod = measure::Demod::am}, tone(1.0, 0, 10000));
  EXPECT_DOUBLE_EQ(info(*demodulated, "iqv.span_max"), (1U << 21U) / rate);
}

TEST(IqViewTiming, ShortCapturesComeThirtyTimesASecondAndLongOnesWhenTheyAreFull) {
  IqView view{{.span = 1e-3}};
  Source source;
  EXPECT_EQ(run(view, source, tone(1.0, 0, 1024000)).size(), 3U * 30); // one second of samples
  IqView slow{{.span = 0.5}};
  Source other;
  EXPECT_TRUE(run(slow, other, tone(1.0, 0, 512000)).empty()); // one sample short of the step before the first point
  EXPECT_EQ(run(slow, other, tone(1.0, 0, 16)).size(), 3U);
}

TEST(IqViewTiming, AFrameSaysWhenItsFirstAndItsLastSampleArrived) {
  IqView view{{.span = 1e-3}};
  Source source;
  auto block = source.block(tone(1.0, 0, 3000));
  block.time = std::chrono::system_clock::time_point{std::chrono::seconds{1000}};
  auto const frames = view.add(block, iq_schema());
  ASSERT_EQ(frames.size(), 3U);
  auto const seconds = [](auto duration) { return std::chrono::duration<double>(duration).count(); };
  EXPECT_NEAR(seconds(block.time - frames[0]->time_start), 3000 / rate, 2e-6); // the block's time is its end
  EXPECT_NEAR(seconds(frames[0]->time - frames[0]->time_start), 1025 / rate, 2e-6);
  EXPECT_NEAR(number(*frames[0], "iqv.span"), 1e-3, 1 / rate);
  auto const grid = std::get<device::Grid>(frames[0]->x.points);
  EXPECT_NEAR(grid.stop, 1e-3 * (grid.count - 1) / grid.count, 1 / rate);

  // The next capture starts inside a later block: its start counts from that block's end.
  auto const period = static_cast<std::size_t>(rate / 30);
  EXPECT_TRUE(view.add(source.block(tone(1.0, 0, period - 4000)), iq_schema()).empty());
  auto later = source.block(tone(1.0, 0, 3000));
  later.time = std::chrono::system_clock::time_point{std::chrono::seconds{2000}};
  auto const next = view.add(later, iq_schema());
  ASSERT_EQ(next.size(), 3U);
  EXPECT_NEAR(seconds(later.time - next[0]->time_start), 2000 / rate, 2e-6);
}

TEST(IqViewTiming, SmallBlocksGiveTheSameThirtyCapturesASecond) {
  IqView view{{.span = 1e-3}};
  Source source;
  std::size_t frames = 0;
  for(int block = 0; block < 1000; ++block) {
    frames += run(view, source, tone(1.0, 0, 1024)).size();
  }
  EXPECT_EQ(frames, 3U * 30);
}

TEST(IqViewGaps, TheFilterStartsAfreshAfterAGap) {
  IqView view{{.span = 4e-3, .bandwidth = 64e3}};
  Source source;
  EXPECT_TRUE(run(view, source, Samples(3000, {0.0F, 0.9F})).empty());
  auto block = source.block(Samples(6000, {0.25F, 0.0F}));
  block.gap = true;
  auto const frames = view.add(block, iq_schema());
  ASSERT_EQ(frames.size(), 3U);
  EXPECT_NEAR(largest(channel(*frames[0], "q")), 0, 1e-3);
  EXPECT_NEAR(smallest(channel(*frames[0], "q")), 0, 1e-3);
  for(auto const &point : std::get<std::vector<std::complex<float>>>(frames[1]->channels[0].data)) {
    ASSERT_NEAR(std::abs(point - std::complex<float>{0.25F, 0}), 0, 1e-3);
  }
}

TEST(IqViewGaps, ACaptureNeverBridgesAGapOrASettingsChange) {
  enum class Change : std::uint8_t { marked, jump, settings };
  for(auto const change : {Change::marked, Change::jump, Change::settings}) {
    IqView view{{.span = 4e-3}}; // 4096 points
    Source source;
    EXPECT_TRUE(run(view, source, tone(0.5, 0, 3000)).empty());
    auto block = source.block(tone(0.25, 0, 3000));
    if(change == Change::marked) {
      block.gap = true;
    } else if(change == Change::jump) {
      ++block.sequence;
    } else {
      ++block.settings_sequence;
    }
    EXPECT_TRUE(view.add(block, iq_schema()).empty()) << "the samples before are dropped";
    auto next = source.block(tone(0.25, 0, 3000));
    next.settings_sequence = block.settings_sequence;
    next.sequence = block.sequence + 1;
    auto const frames = view.add(next, iq_schema());
    ASSERT_EQ(frames.size(), 3U);
    EXPECT_NEAR(largest(channel(*frames[0], "amplitude")), 0.25, 1e-6);
    EXPECT_EQ(frames[0]->gap, change != Change::settings);
  }
}

TEST(IqViewGaps, DroppedBlocksRestartTheCaptureAndMarkTheNextFrame) {
  IqView view{{.span = 4e-3}};
  Source source;
  EXPECT_TRUE(run(view, source, tone(0.5, 0, 3000)).empty());
  view.drop();
  auto const frames = run(view, source, tone(0.25, 0, 5000));
  ASSERT_EQ(frames.size(), 3U);
  EXPECT_TRUE(frames[0]->gap);
  EXPECT_NEAR(largest(channel(*frames[0], "amplitude")), 0.25, 1e-6);
}

TEST(IqViewUnits, VoltsReadTheirLevelInDbm) {
  IqView view{{.span = 1e-3}};
  Source source{.unit = "V"};
  auto const frames = run(view, source, tone(0.1, 0, 2000));
  ASSERT_EQ(frames.size(), 3U);
  EXPECT_EQ(frames[0]->channels[0].unit, "V");
  EXPECT_EQ(frames[0]->channels[3].unit, "dBm");
  EXPECT_NEAR(channel(*frames[0], "level")[0], -10, 1e-4);
}

TEST(IqViewCcdf, GaussianNoiseFollowsTheExponentialAndAToneHasNoPowerAboveItsAverage) {
  std::mt19937 engine{7}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same noise every time
  std::normal_distribution<float> normal{0, 0.01F};
  Samples noise(200000);
  std::ranges::generate(noise, [&] { return std::complex<float>{normal(engine), normal(engine)}; });
  Source source;
  IqView view{{.span = 0.1}};
  auto const frame = named(run(view, source, noise), "rx.ccdf");
  ASSERT_NE(frame, nullptr);
  EXPECT_EQ(frame->x.unit, "dB");
  auto const &curve = std::get<std::vector<float>>(frame->channels.front().data);
  ASSERT_EQ(curve.size(), 201U);
  std::vector<double> powers; // of the capture, which starts at the second sample
  for(auto const &sample : std::span{noise}.subspan(1, 102400)) {
    powers.push_back(std::norm(std::complex<double>{sample}));
  }
  double const average = std::ranges::fold_left(powers, 0.0, std::plus{}) / static_cast<double>(powers.size());
  for(std::size_t const tenths : {0U, 30U, 60U, 80U}) {
    double const level = average * std::pow(10, static_cast<double>(tenths) / 100);
    double const counted = 100 * static_cast<double>(std::ranges::count_if(powers, [&](double power) { return power > level; })) / 102400;
    EXPECT_NEAR(static_cast<double>(curve[tenths]) / counted, 1, 0.01) << tenths;
    EXPECT_NEAR(counted / (100 * std::exp(-level / average)), 1, 0.2) << tenths;
  }
  EXPECT_NEAR(info(*frame, "ccdf.average"), 10 * std::log10(average), 1e-3);
  EXPECT_NEAR(info(*frame, "ccdf.papr"), 10 * std::log10(std::ranges::max(powers) / average), 1e-3);
  EXPECT_EQ(curve.back(), 0);
  EXPECT_TRUE(std::ranges::is_sorted(curve, std::greater{}));
  auto ranked = powers;
  std::ranges::sort(ranked, std::greater{});
  for(auto const &[id, above] : {std::pair{"ccdf.level_10", 10240U}, std::pair{"ccdf.level_1", 1024U}, std::pair{"ccdf.level_0.1", 102U}}) {
    EXPECT_NEAR(info(*frame, id), 10 * std::log10(ranked[above] / average), 0.05) << id;
  }
  EXPECT_NEAR(info(*frame, "ccdf.level_1"), 10 * std::log10(std::log(100)), 0.1);

  IqView fresh{{.span = 0.1}};
  auto const tone_frame = named(run(fresh, source, tone(0.5, 1000, 200000)), "rx.ccdf");
  ASSERT_NE(tone_frame, nullptr);
  EXPECT_NEAR(info(*tone_frame, "ccdf.papr"), 0, 0.01);
  EXPECT_EQ(std::get<std::vector<float>>(tone_frame->channels.front().data)[1], 0);
}

TEST(IqViewCcdf, ALevelThatLessThanOneSampleIsExpectedAboveIsLeftOut) {
  Source source;
  IqView view{{.span = 2e-3}};
  auto const frame = named(run(view, source, tone(0.5, 1000, 10000)), "rx.ccdf");
  ASSERT_NE(frame, nullptr);
  auto const *const counted = device::find_value(frame->provenance, "iqv.samples");
  ASSERT_NE(counted, nullptr);
  double const samples = device::as_number(*counted).value_or(0);
  ASSERT_GE(samples, 1000);
  ASSERT_LT(samples, 10000);
  EXPECT_NEAR(info(*frame, "ccdf.level_0.1"), 0, 0.05);
  EXPECT_TRUE(std::ranges::none_of(frame->info, [](auto const &entry) { return entry.first == "ccdf.level_0.01"; }));
}

TEST(IqViewCcdf, ItIsComputedOnlyWhileItIsWantedAndNeverOfHalfACapture) {
  Source source;
  IqView view{{.span = 1e-3}};
  auto const add = [&](std::size_t count, bool wanted) {
    return named(view.add(source.block(tone(1.0, 0, count)), iq_schema(), {.demod = false, .ccdf = wanted}), "rx.ccdf");
  };
  auto const capture_samples = static_cast<std::size_t>(rate / 30);
  EXPECT_EQ(add(500, false), nullptr);
  EXPECT_EQ(add(capture_samples - 500, true), nullptr);
  EXPECT_NE(add(capture_samples, true), nullptr);
  EXPECT_EQ(add(capture_samples, false), nullptr);
}

} // namespace
