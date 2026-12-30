#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "rfbench/measure/monitor.hpp"

namespace {

using namespace rfbench::measure;
namespace device = rfbench::device;
using std::chrono::milliseconds;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double threshold = -50;
constexpr double quiet = -90;
constexpr std::size_t points = 1001; // 100 to 110 MHz, 10 kHz apart
constexpr double start_hz = 100e6;
constexpr double step_hz = 10e3;

MonitorTime at(double seconds) { return MonitorTime{} + milliseconds{std::llround(seconds * 1000)}; }

/** A sweep against the threshold; `signals` are (point, level). */
MonitorSweep sweep(double seconds, std::vector<std::pair<std::size_t, double>> const &signals = {}) {
  MonitorSweep out{.time = at(seconds), .x = {}, .level = {}, .limit = {}, .margin = {}, .unit = "dBm", .rbw = 10e3, .problem = {}};
  for(std::size_t point = 0; point < points; ++point) {
    out.x.push_back(start_hz + (static_cast<double>(point) * step_hz));
    out.level.push_back(quiet);
  }
  for(auto const &[point, level] : signals) {
    out.level[point] = level;
  }
  for(double const level : out.level) {
    out.limit.push_back(threshold);
    out.margin.push_back(threshold - level);
  }
  return out;
}

TEST(Monitor, ASignalOnAndOffIsOneEvent) {
  Monitor monitor{1, 2};
  for(int tick = 0; tick < 100; ++tick) { // 10 Hz; on from 1.0 s to 3.0 s, the worst at 2.0 s
    bool const present = tick >= 10 && tick <= 30;
    monitor.add(sweep(tick * 0.1, present ? std::vector<std::pair<std::size_t, double>>{{500, tick == 20 ? -20.0 : -40.0}}
                                          : std::vector<std::pair<std::size_t, double>>{}));
  }
  auto const events = monitor.events();
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].start, at(1.0));
  ASSERT_TRUE(events[0].end.has_value());
  EXPECT_EQ(*events[0].end, at(3.0));
  EXPECT_DOUBLE_EQ(events[0].x, 105e6);
  EXPECT_DOUBLE_EQ(events[0].level, -20);
  EXPECT_DOUBLE_EQ(events[0].limit, threshold);
  EXPECT_DOUBLE_EQ(events[0].margin, -30);
  EXPECT_EQ(events[0].count, 21U);
}

TEST(Monitor, FlickerWithinTheHysteresisAndTheHoldIsOneEvent) {
  Monitor monitor{1, 2};
  for(int tick = 0; tick < 100; ++tick) {
    double const level = tick % 2 == 0 ? -49.5 : -50.5; // over, and under by less than the hysteresis
    monitor.add(sweep(tick * 0.1, {{500, level}}));
  }
  monitor.add(sweep(10.0));
  monitor.add(sweep(11.0, {{500, -40}})); // back within the hold
  auto const events = monitor.events();
  ASSERT_EQ(events.size(), 1U);
  EXPECT_FALSE(events[0].end.has_value());
  EXPECT_EQ(events[0].count, 51U);
}

TEST(Monitor, JustUnderTheLimitStaysOn) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{500, -40}}));
  for(int second = 1; second <= 10; ++second) {
    EXPECT_TRUE(monitor.add(sweep(second, {{500, -50.5}})).empty());
  }
}

TEST(Monitor, BelowTheHysteresisForTheHoldEndsIt) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{500, -40}}));
  EXPECT_TRUE(monitor.add(sweep(1.9, {{500, -51.5}})).empty());
  auto const finished = monitor.add(sweep(2.0, {{500, -51.5}}));
  ASSERT_EQ(finished.size(), 1U);
  EXPECT_EQ(*finished[0].end, at(0));
  monitor.add(sweep(2.1, {{500, -50.5}})); // within the hysteresis opens nothing
  EXPECT_EQ(monitor.size(), 1U);
}

TEST(Monitor, TwoSignalsAreTwoEventsAndAHopIsAnother) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{100, -40}, {102, -41}, {700, -45}})); // 100 and 102 lie within 3 RBW
  ASSERT_EQ(monitor.size(), 2U);
  monitor.add(sweep(0.1, {{101, -40}, {700, -45}})); // a little drift stays
  EXPECT_EQ(monitor.size(), 2U);
  monitor.add(sweep(0.2, {{101, -40}, {900, -45}})); // a hop
  EXPECT_EQ(monitor.size(), 3U);
  monitor.add(sweep(3, {{101, -40}, {900, -45}}));
  auto const events = monitor.events();
  ASSERT_EQ(events.size(), 3U);
  EXPECT_FALSE(events[0].end.has_value());
  EXPECT_EQ(*events[1].end, at(0.1));
  EXPECT_DOUBLE_EQ(events[2].x, start_hz + (900 * step_hz));
  EXPECT_FALSE(events[2].end.has_value());
}

TEST(Monitor, NaNSaysNothingAboutASignalAndAGapEndsIt) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{500, -40}}));
  for(int tick = 1; tick <= 5; ++tick) {
    auto blind = sweep(tick);
    blind.margin.assign(points, nan);
    monitor.add(blind);
  }
  ASSERT_EQ(monitor.size(), 1U);
  EXPECT_FALSE(monitor.events()[0].end.has_value());
  auto const finished = monitor.add(sweep(100, {{500, -40}}));
  ASSERT_EQ(finished.size(), 2U);
  EXPECT_EQ(finished[0].margin, -10);
  EXPECT_EQ(*finished[0].end, at(5));
  EXPECT_EQ(finished[1].note, "gap");
  EXPECT_EQ(finished[1].start, at(5));
  EXPECT_EQ(*finished[1].end, at(100));
  EXPECT_EQ(monitor.size(), 3U); // the signal is a new event after the gap
}

TEST(Monitor, AMovedAxisEndsTheEventsAndIsNoted) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{500, -40}}));
  auto moved = sweep(1, {{500, -40}});
  for(double &place : moved.x) {
    place += 1e6;
  }
  auto const finished = monitor.add(moved);
  ASSERT_EQ(finished.size(), 2U);
  EXPECT_EQ(finished[1].note, "settings changed");
  ASSERT_EQ(monitor.size(), 3U);
  EXPECT_DOUBLE_EQ(monitor.events()[2].x, 106e6);
}

TEST(Monitor, AChangedRbwEndsTheEventsAndIsNoted) {
  Monitor monitor{1, 2};
  monitor.add(sweep(0, {{500, -40}}));
  auto wider = sweep(1, {{500, -40}});
  wider.rbw = 100e3;
  auto const finished = monitor.add(wider);
  ASSERT_EQ(finished.size(), 2U);
  EXPECT_EQ(finished[1].note, "settings changed");
}

TEST(Monitor, ADayOfSweepsKeepsItsSize) {
  Monitor monitor{1, 2};
  std::mt19937 random{1}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same day every run
  std::uniform_int_distribution<std::size_t> where{0, points - 1};
  auto base = sweep(0);
  constexpr int day = 86400;
  std::size_t largest = 0;
  for(int second = 0; second < day; ++second) {
    base.time = at(second);
    std::size_t const hit = where(random);
    base.margin[hit] = -5;
    monitor.add(base);
    base.margin[hit] = threshold - quiet;
    largest = std::max(largest, monitor.size());
  }
  EXPECT_LE(largest, Monitor::event_capacity);
  EXPECT_EQ(monitor.size(), Monitor::event_capacity);
  EXPECT_EQ(monitor.dropped() + monitor.size(), monitor.last_id());
  EXPECT_LE(monitor.timeline().margins.size(), MonitorTimeline::capacity);
  EXPECT_DOUBLE_EQ(monitor.timeline().bin_s, 128); // 720 bins of 128 s hold 86400 s
  EXPECT_EQ(monitor.timeline().margins.size(), 675U);
  EXPECT_DOUBLE_EQ(monitor.timeline().margins.front().value_or(0), -5);
}

TEST(Monitor, TheTimelineKeepsTheWorstWhenTheBinsDouble) {
  MonitorTimeline timeline;
  for(int second = 0; second < 1000; ++second) {
    timeline.add(at(second), second == 700 ? -3.0 : 10.0);
  }
  EXPECT_DOUBLE_EQ(timeline.bin_s, 2);
  ASSERT_EQ(timeline.margins.size(), 500U);
  EXPECT_DOUBLE_EQ(*timeline.margins[350], -3);
  EXPECT_DOUBLE_EQ(*timeline.margins[349], 10);
}

device::Frame frame_of(std::vector<float> data, std::string const &unit) {
  device::Frame frame;
  frame.x = device::Axis{
      .points = device::Grid{.start = 100, .stop = 100 + static_cast<double>(data.size()) - 1, .count = static_cast<std::uint32_t>(data.size())},
      .unit = "Hz"};
  frame.channels.push_back(device::Channel{.id = "a", .unit = unit, .data = std::move(data)});
  return frame;
}

TEST(Monitor, AThresholdAndLinesGiveMarginsInDb) {
  device::Schema const schema;
  auto const by_threshold = judge_sweep(frame_of({-60, -40, std::numeric_limits<float>::quiet_NaN()}, "dBm"), schema, {}, -50);
  EXPECT_DOUBLE_EQ(by_threshold.margin[0], 10);
  EXPECT_DOUBLE_EQ(by_threshold.margin[1], -10);
  EXPECT_TRUE(std::isnan(by_threshold.margin[2]));

  // 2 mW over a line at 1 mW is 3.01 dB over
  LimitSpec const line{
      .id = "L1", .name = "L1", .unit = "W", .channel = {}, .reference = {}, .points = {{.x = 100, .y = 1e-3}, {.x = 101, .y = 1e-3}}};
  auto const watts = judge_sweep(frame_of({2e-3F, 1e-4F, 1.0F}, "W"), schema, {line}, std::nullopt);
  EXPECT_NEAR(watts.margin[0], -3.0103, 1e-4);
  EXPECT_NEAR(watts.margin[1], 10, 1e-4);
  EXPECT_TRUE(std::isnan(watts.margin[2])); // past the line
  EXPECT_TRUE(watts.problem.empty());

  // the worst of an upper and a lower line
  LimitSpec const upper{
      .id = "U", .name = "U", .unit = "dBm", .channel = {}, .reference = {}, .points = {{.x = 100, .y = -30}, {.x = 101, .y = -30}}};
  LimitSpec lower = upper;
  lower.kind = LimitKind::lower;
  lower.points = {{.x = 100, .y = -45}, {.x = 101, .y = -45}};
  auto const both = judge_sweep(frame_of({-44, -31}, "dBm"), schema, {upper, lower}, std::nullopt);
  EXPECT_DOUBLE_EQ(both.margin[0], 1);
  EXPECT_DOUBLE_EQ(both.limit[0], -45);
  EXPECT_DOUBLE_EQ(both.margin[1], 1);
  EXPECT_DOUBLE_EQ(both.limit[1], -30);

  // 2 mW against a threshold of 1 mW
  EXPECT_NEAR(judge_sweep(frame_of({2e-3F, 0}, "W"), schema, {}, 1e-3).margin[0], -3.0103, 1e-4);

  auto const wrong = judge_sweep(frame_of({0, 0}, "dBuV"), schema, {upper}, std::nullopt);
  EXPECT_EQ(wrong.problem, "the line's unit is not the trace's unit");
  EXPECT_TRUE(std::isnan(wrong.margin[0]));
}

TEST(Monitor, ALineThatCannotJudgeIsNamedBesideTheOthers) {
  device::Schema const schema;
  auto two = frame_of({-44, -31}, "dBm");
  two.channels.push_back(device::Channel{.id = "b", .unit = "W", .data = std::vector<float>{2e-3F, 0}});
  LimitSpec const volts{.id = "V", .name = "volts", .unit = "V", .channel = {}, .reference = {}, .points = {{.x = 100, .y = 1}, {.x = 101, .y = 1}}};
  LimitSpec const watts{
      .id = "W", .name = "watts", .unit = "W", .channel = "b", .reference = {}, .points = {{.x = 100, .y = 1e-3}, {.x = 101, .y = 1e-3}}};
  auto const judged = judge_sweep(two, schema, {volts, watts}, std::nullopt);
  // 2 mW of the second channel over its own line at 1 mW.
  EXPECT_NEAR(judged.margin[0], -3.0103, 1e-4);
  EXPECT_EQ(judged.problem, "line volts: the line's unit is not the trace's unit");
}

} // namespace
