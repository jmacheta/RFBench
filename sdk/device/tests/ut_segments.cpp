#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/segments.hpp"

namespace {

using namespace rfbench::device;
using Row = std::vector<Scalar>;

constexpr double ghz = 1e9;
SegmentLimits const limits{.frequency = {.min = 1e5, .max = 6 * ghz, .step = 0},
                           .points = {.min = 2, .max = 4501, .step = 1},
                           .if_bandwidth = {.min = 10, .max = 50e3, .step = 0},
                           .level = {.min = -40, .max = 0, .step = 0}};

Table table_of(std::vector<Row> rows) {
  Table table = to_table({});
  table.rows = std::move(rows);
  return table;
}

Row row(double start_hz, double stop_hz, std::int64_t points = 101) { return {start_hz, stop_hz, points, 1e3, -20.0}; }

std::vector<SweepSegment> taken(std::vector<Row> rows) {
  auto const segments = segments_from(table_of(std::move(rows)), limits);
  EXPECT_TRUE(segments.has_value()) << (segments.has_value() ? "" : segments.error());
  return segments.value_or(std::vector<SweepSegment>{});
}

std::string refusal(Table const &table) {
  auto const segments = segments_from(table, limits);
  return segments.has_value() ? "" : segments.error();
}

TEST(Segments, AListReadsBackAsItWasWrittenWithTheColumnsInAnyOrder) {
  std::vector<SweepSegment> const segments = {
      {.start_hz = 1e6, .stop_hz = 1e8, .points = 11, .if_bandwidth_hz = 100, .level_dbm = -30},
      {.start_hz = 2e9, .stop_hz = 3e9, .points = 201, .if_bandwidth_hz = 1e3, .level_dbm = -10.5},
  };
  Table table = to_table(segments);
  EXPECT_EQ(segments_from(table, limits), segments);
  std::ranges::reverse(table.columns);
  for(auto &cells : table.rows) {
    std::ranges::reverse(cells);
  }
  EXPECT_EQ(segments_from(table, limits), segments);
}

TEST(Segments, NumbersAreClampedToWhatTheDeviceTakesAndTheRowsSorted) {
  auto const segments = taken({{2 * ghz, 9 * ghz, std::int64_t{9000}, 1.0, 10.0}, {0.0, ghz, 1.0, 1e9, -90.0}});
  ASSERT_EQ(segments.size(), 2U);
  EXPECT_EQ(segments[0], (SweepSegment{.start_hz = 1e5, .stop_hz = ghz, .points = 2, .if_bandwidth_hz = 50e3, .level_dbm = -40}));
  EXPECT_EQ(segments[1], (SweepSegment{.start_hz = 2 * ghz, .stop_hz = 6 * ghz, .points = 4501, .if_bandwidth_hz = 10, .level_dbm = 0}));
}

TEST(Segments, AnOverlapIsCutAndACopyMovesAboveItsOriginal) {
  auto const cut = taken({row(1 * ghz, 2.5 * ghz), row(2 * ghz, 3 * ghz)});
  EXPECT_EQ(cut[1].start_hz, 2.5 * ghz);
  EXPECT_EQ(cut[1].stop_hz, 3 * ghz);
  auto const copied = taken({row(1 * ghz, 2 * ghz), row(1 * ghz, 2 * ghz)});
  EXPECT_EQ(copied[1].start_hz, 2 * ghz);
  EXPECT_EQ(copied[1].stop_hz, 3 * ghz);
  auto const at_the_end = taken({row(1 * ghz, 5 * ghz), row(1 * ghz, 5 * ghz)});
  EXPECT_EQ(at_the_end[1].stop_hz, 6 * ghz);
  EXPECT_EQ(refusal(table_of({row(1 * ghz, 6 * ghz), row(1 * ghz, 6 * ghz)})), "no room for a segment above the others");
}

TEST(Segments, WhatIsNoSweepIsRefusedWithTheReason) {
  EXPECT_EQ(refusal(table_of({})), "a sweep has 1 to 32 segments");
  EXPECT_EQ(refusal(table_of(std::vector<Row>(33, row(1e6, 2e6)))), "a sweep has 1 to 32 segments");
  EXPECT_EQ(refusal(Table{}), "a sweep has 1 to 32 segments");
  EXPECT_EQ(refusal(Table{.columns = {"start"}, .rows = {{1e6}}}), "no column stop");
  EXPECT_EQ(refusal(table_of({{1e6}})), "segment 1: a number is required in every column");
  EXPECT_EQ(refusal(Table{.columns = {"x", "start", "stop", "points", "if_bandwidth", "level"}, .rows = {row(1e6, 2e6)}}),
            "segment 1: a number is required in every column");
  EXPECT_EQ(refusal(table_of({{1e6, 2e6, std::string{"x"}, 1e3, 0.0}})), "segment 1: a number is required in every column");
  EXPECT_EQ(refusal(table_of({{1e6, NAN, 11.0, 1e3, 0.0}})), "segment 1: a number is required in every column");
  EXPECT_EQ(refusal(table_of({row(1e6, 2e6), row(4e6, 3e6)})), "segment 2: the stop is not above the start");
  EXPECT_EQ(refusal(table_of({row(1e9, 2e9, 4501), row(2e9, 3e9, 4501), row(3e9, 4e9, 1000)})),
            "the segments have 10002 points together, at most 10001 are possible");
}

TEST(Segments, TheFrequenciesRiseAlsoWhereTwoSegmentsMeet) {
  auto const segments = taken({row(1e6, 2e6, 11), row(2e6, 3e6, 11), row(5e6, 5e6 + 4, 4501)});
  EXPECT_EQ(segments[2].points, 4); // one a hertz
  auto const frequencies = segment_frequencies(segments);
  ASSERT_EQ(frequencies.size(), 26U);
  EXPECT_EQ(frequencies[1], 1.1e6);
  EXPECT_EQ(frequencies[10], 2e6);
  EXPECT_EQ(frequencies[11], 2e6 + 1);
  EXPECT_EQ(frequencies[21], 3e6);
  EXPECT_EQ(frequencies[22], 5e6);
  EXPECT_EQ(frequencies.back(), 5e6 + 4);
  EXPECT_TRUE(std::ranges::is_sorted(frequencies, std::less_equal{}));
}

} // namespace
