#ifndef RFBENCH_DEVICE_SCAN_RANGES_HPP
#define RFBENCH_DEVICE_SCAN_RANGES_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// The ranges a measuring receiver scans, which a parameter tagged `receiver.scan` holds as a table.

namespace rfbench::device {

/** One range of a scan: a step, a bandwidth and an input of its own. */
struct ScanRange {
  double start_hz = 0;
  double stop_hz = 0;
  double step_hz = 0;
  double rbw_hz = 0;
  double time_s = 0;       // at each point
  std::string attenuation; // a choice id of the limits, as are the next two; "" where the receiver has no such choice
  std::string preamp;
  std::string input;

  bool operator==(ScanRange const &) const = default;
};

/** What a receiver takes in one range. An empty list leaves its column out. The frequency range is in whole hertz. */
struct ScanLimits {
  Range frequency;
  Range time;
  std::vector<double> rbws; // Hz, ascending
  std::size_t max_ranges = 10;
  std::vector<Choice> attenuation;
  std::vector<Choice> preamp;
  std::vector<Choice> input;
};

inline constexpr std::size_t max_scan_points = 200000; // of all ranges together

/**
 * The parameter that holds the ranges.
 *
 * @param limits what the receiver takes
 *
 * @return `scan.ranges` with its columns, their units and options, without a default
 */
[[nodiscard]] Parameter scan_ranges_parameter(ScanLimits const &limits);

/**
 * The table of a list of ranges.
 *
 * @param ranges the ranges
 * @param limits what the receiver takes; it decides the columns
 *
 * @return one row per range
 */
[[nodiscard]] Table to_table(std::span<ScanRange const> ranges, ScanLimits const &limits);

/**
 * Reads a written table. The rows are sorted, the numbers clamped and the bandwidths rounded to the nearest the receiver has. A range that
 * overlaps the one before it starts where that ends; one that lies inside it moves above it with its width.
 *
 * @param table the written table; its columns may stand in any order
 * @param limits what the receiver takes
 *
 * @return the ranges in ascending order, none overlapping, or why the table cannot be a scan
 */
[[nodiscard]] std::expected<std::vector<ScanRange>, std::string> scan_ranges_from(Table const &table, ScanLimits const &limits)
    RFBENCH_PRE(limits.frequency.min < limits.frequency.max && limits.time.min <= limits.time.max && !limits.rbws.empty() &&
                limits.rbws.front() > 0 && std::ranges::is_sorted(limits.rbws) && limits.frequency.min == std::floor(limits.frequency.min) &&
                limits.frequency.max == std::floor(limits.frequency.max));

/**
 * The frequencies one range measures: its start and every whole step up to its stop.
 *
 * @param range the range
 *
 * @return Hz, ascending
 */
[[nodiscard]] std::vector<double> scan_frequencies(ScanRange const &range) RFBENCH_PRE(range.step_hz > 0 && range.start_hz <= range.stop_hz);

} // namespace rfbench::device

#endif
