#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/scan_ranges.hpp"

namespace {

using namespace rfbench::device;

ScanLimits const &limits() {
  static ScanLimits const held{
      .frequency = {.min = 9e3, .max = 7e9, .step = 0},
      .time = {.min = 1e-5, .max = 100, .step = 0},
      .rbws = {200, 9e3, 120e3, 1e6},
      .max_ranges = 3,
      .attenuation = {Choice{.id = "auto", .label = "Auto", .tag_value = ""}, Choice{.id = "10", .label = "10 dB", .tag_value = ""}},
      .preamp = {Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "on", .label = "On", .tag_value = ""}},
      .input = {}};
  return held;
}

ScanRange range(double start_hz, double stop_hz, double step_hz) {
  return {.start_hz = start_hz,
          .stop_hz = stop_hz,
          .step_hz = step_hz,
          .rbw_hz = 9e3,
          .time_s = 1e-3,
          .attenuation = "auto",
          .preamp = "off",
          .input = ""};
}

auto read_back(std::vector<ScanRange> const &ranges) { return scan_ranges_from(to_table(ranges, limits()), limits()); }

std::string refusal(std::vector<ScanRange> const &ranges) {
  auto const read = read_back(ranges);
  return read.has_value() ? "" : read.error();
}

TEST(ScanRanges, TheParameterOffersOnlyWhatTheReceiverHas) {
  Parameter const parameter = scan_ranges_parameter(limits());
  EXPECT_EQ(parameter.columns, (std::vector<std::string>{"start", "stop", "step", "rbw", "time", "attenuation", "preamp"}));
  ASSERT_EQ(parameter.column_choices.size(), parameter.columns.size());
  EXPECT_TRUE(parameter.column_choices.front().empty());
  EXPECT_EQ(parameter.column_choices.back().size(), 2U);
}

TEST(ScanRanges, AListReadsBackAsItWasWrittenWithTheColumnsInAnyOrder) {
  std::vector<ScanRange> const ranges = {range(150e3, 30e6, 4e3), range(30e6, 1e9, 40e3)};
  Table table = to_table(ranges, limits());
  std::ranges::reverse(table.columns);
  for(auto &row : table.rows) {
    std::ranges::reverse(row);
  }
  EXPECT_EQ(scan_ranges_from(table, limits()), ranges);
}

TEST(ScanRanges, NumbersAreClampedTheBandwidthRoundedAndTheRowsSorted) {
  ScanRange high = range(30e6, 9e9, 1e6);
  high.rbw_hz = 100e3;
  high.time_s = 0;
  auto const read = read_back({high, range(0, 100e3, 0)});
  ASSERT_TRUE(read.has_value()) << read.error();
  EXPECT_EQ(read->front().start_hz, 9e3);
  EXPECT_EQ(read->front().step_hz, 1);
  EXPECT_EQ(read->back().stop_hz, 7e9);
  EXPECT_EQ(read->back().rbw_hz, 120e3);
  EXPECT_EQ(read->back().time_s, 1e-5);
  EXPECT_EQ(read_back({range(1e6, 3e6, 1e9)}).value().front().step_hz, 2e6);
}

TEST(ScanRanges, ARangeThatOverlapsStartsWhereTheOneBeforeItEnds) {
  auto const read = read_back({range(1e6, 3e6, 1e3), range(2e6, 4e6, 1e3), range(2.5e6, 3e6, 1e3)});
  ASSERT_TRUE(read.has_value()) << read.error();
  EXPECT_EQ((*read)[1].start_hz, 3e6);
  EXPECT_EQ((*read)[1].stop_hz, 4e6);
  EXPECT_EQ((*read)[2].start_hz, 4e6); // it lay inside the others
  EXPECT_EQ((*read)[2].stop_hz, 4.5e6);
}

TEST(ScanRanges, ATableThatCannotBeAScanIsRefused) {
  EXPECT_EQ(refusal({}), "a scan has 1 to 3 ranges");
  EXPECT_EQ(refusal(std::vector<ScanRange>(4, range(1e6, 2e6, 1e3))), "a scan has 1 to 3 ranges");
  EXPECT_EQ(refusal({range(2e6, 1e6, 1e3)}), "range 1: the stop is not above the start");
  EXPECT_EQ(refusal({range(1e6, 7e9, 1e3)}), "the ranges have 6999001 points together, at most 200000 are possible");
  EXPECT_EQ(refusal({range(6e9, 7e9, 1e6), range(6.5e9, 7e9, 1e6)}), "no room for a range above the others");
  ScanRange unknown = range(1e6, 2e6, 1e3);
  unknown.preamp = "loud";
  EXPECT_EQ(refusal({unknown}), "range 1: not one of the choices for preamp");
  Table without = to_table(std::vector{range(1e6, 2e6, 1e3)}, limits());
  without.columns[2] = "other";
  auto const read = scan_ranges_from(without, limits());
  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error(), "range 1: a number is required for step");
}

TEST(ScanRanges, TheFrequenciesAreWholeStepsUpToTheStop) {
  EXPECT_EQ(scan_frequencies(range(10, 45, 10)), (std::vector<double>{10, 20, 30, 40}));
  EXPECT_EQ(scan_frequencies(range(10, 40, 10)), (std::vector<double>{10, 20, 30, 40}));
}

} // namespace
