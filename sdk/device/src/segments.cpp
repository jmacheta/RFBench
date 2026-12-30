#include "rfbench/device/segments.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>

#include "rfbench/device/helpers.hpp"

namespace rfbench::device {

using std::views::enumerate;
using std::views::iota;

namespace {

constexpr std::array<std::string_view, 5> column_ids = {"start", "stop", "points", "if_bandwidth", "level"};
constexpr std::array<std::string_view, 5> labels = {"Start", "Stop", "Points", "IFBW", "Level"};
constexpr std::array<std::string_view, 5> units = {"Hz", "Hz", "", "Hz", "dBm"};

using Order = std::array<std::size_t, column_ids.size()>; // where each of our columns stands in the written table

std::optional<SweepSegment> segment_of(std::vector<Scalar> const &row, Order const &order, SegmentLimits const &limits) {
  if(std::ranges::any_of(order, [&row](std::size_t column) { return column >= row.size(); })) {
    return std::nullopt;
  }
  auto const clamped = [](double value, Range const &range) { return std::clamp(value, range.min, range.max); };
  std::array<double, column_ids.size()> cells{};
  for(auto const &[cell, column] : std::views::zip(cells, order)) {
    auto const number = std::visit([](auto const &held) { return as_number(Value{held}); }, row[column]);
    if(!number.has_value() || !std::isfinite(*number)) {
      return std::nullopt;
    }
    cell = *number;
  }
  auto const &[start, stop, points, if_bandwidth, level] = cells;
  return SweepSegment{.start_hz = std::round(clamped(start, limits.frequency)),
                      .stop_hz = std::round(clamped(stop, limits.frequency)),
                      .points = std::llround(clamped(points, limits.points)),
                      .if_bandwidth_hz = std::round(clamped(if_bandwidth, limits.if_bandwidth)),
                      .level_dbm = clamped(level, limits.level)};
}

} // namespace

Parameter segments_parameter() {
  Parameter parameter;
  parameter.id = "sweep.segments";
  parameter.label = "Segments";
  parameter.description = "The parts of a segmented sweep, each with its own points, IF bandwidth and level.";
  parameter.type = Type::table;
  parameter.columns.assign(column_ids.begin(), column_ids.end());
  parameter.column_labels.assign(labels.begin(), labels.end());
  parameter.column_units.assign(units.begin(), units.end());
  parameter.shapes_data = true;
  parameter.tag = "vna.segments";
  parameter.applies_when = AppliesWhen{.id = "sweep.type", .values = {"segments"}};
  return parameter;
}

Table to_table(std::span<SweepSegment const> segments) {
  Table table;
  table.columns.assign(column_ids.begin(), column_ids.end());
  table.rows.reserve(segments.size());
  for(auto const &segment : segments) {
    table.rows.push_back({segment.start_hz, segment.stop_hz, segment.points, segment.if_bandwidth_hz, segment.level_dbm});
  }
  return table;
}

std::expected<std::vector<SweepSegment>, std::string> segments_from(Table const &table, SegmentLimits const &limits) {
  if(table.rows.empty() || table.rows.size() > max_segments) {
    return std::unexpected(std::format("a sweep has 1 to {} segments", max_segments));
  }
  Order order{};
  for(auto const &[position, id] : std::views::zip(order, column_ids)) {
    auto const found = std::ranges::find(table.columns, id);
    if(found == table.columns.end()) {
      return std::unexpected(std::format("no column {}", id));
    }
    position = static_cast<std::size_t>(found - table.columns.begin());
  }
  std::vector<SweepSegment> segments;
  segments.reserve(table.rows.size());
  for(auto const &row : table.rows) {
    auto const segment = segment_of(row, order, limits);
    if(!segment.has_value()) {
      return std::unexpected(std::format("segment {}: a number is required in every column", segments.size() + 1));
    }
    if(segment->start_hz >= segment->stop_hz) {
      return std::unexpected(std::format("segment {}: the stop is not above the start", segments.size() + 1));
    }
    segments.push_back(*segment);
  }
  std::ranges::stable_sort(segments, {}, &SweepSegment::start_hz);
  double free_from = limits.frequency.min;
  std::int64_t points = 0;
  for(auto &segment : segments) {
    double const width = segment.stop_hz - segment.start_hz;
    segment.start_hz = std::max(segment.start_hz, free_from);
    if(segment.stop_hz <= segment.start_hz) {
      segment.stop_hz = std::min(segment.start_hz + width, limits.frequency.max);
    }
    // the device tunes in whole hertz: no more points than there are
    segment.points = std::min(segment.points, static_cast<std::int64_t>(segment.stop_hz - segment.start_hz));
    if(static_cast<double>(segment.points) < limits.points.min) {
      return std::unexpected("no room for a segment above the others");
    }
    free_from = segment.stop_hz;
    points += segment.points;
  }
  if(points > max_segmented_points) {
    return std::unexpected(std::format("the segments have {} points together, at most {} are possible", points, max_segmented_points));
  }
  return segments;
}

double first_frequency(std::span<SweepSegment const> segments, std::size_t index) {
  bool const joined = index > 0 && segments[index - 1].stop_hz == segments[index].start_hz;
  return segments[index].start_hz + (joined ? 1 : 0);
}

std::vector<double> segment_frequencies(std::span<SweepSegment const> segments) {
  RFBENCH_ASSERT(std::ranges::all_of(segments, [](SweepSegment const &segment) { return segment.points >= 2; }));
  std::vector<double> frequencies;
  for(auto const &[position, segment] : enumerate(segments)) {
    double const start = first_frequency(segments, static_cast<std::size_t>(position));
    double const step = (segment.stop_hz - start) / static_cast<double>(segment.points - 1);
    for(std::int64_t const point : iota(std::int64_t{0}, segment.points)) {
      frequencies.push_back(start + (step * static_cast<double>(point)));
    }
  }
  return frequencies;
}

} // namespace rfbench::device
