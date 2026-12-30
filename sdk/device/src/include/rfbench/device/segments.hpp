#ifndef RFBENCH_DEVICE_SEGMENTS_HPP
#define RFBENCH_DEVICE_SEGMENTS_HPP

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// The segments of a network analyzer's sweep, which a parameter tagged `vna.segments` holds as a table.

namespace rfbench::device {

/** One part of a segmented sweep, with settings of its own. */
struct SweepSegment {
  double start_hz = 0;
  double stop_hz = 0;
  std::int64_t points = 0;
  double if_bandwidth_hz = 0;
  double level_dbm = 0;

  bool operator==(SweepSegment const &) const = default;
};

/** What a device takes in one segment. */
struct SegmentLimits {
  Range frequency;
  Range points;
  Range if_bandwidth;
  Range level;
};

inline constexpr std::size_t max_segments = 32;
inline constexpr std::int64_t max_segmented_points = 10001; // of all segments together

/**
 * The parameter that holds the segments, in force while `sweep.type` is `segments`.
 *
 * @return `sweep.segments` with its columns and their units, without a default
 */
[[nodiscard]] Parameter segments_parameter();

/**
 * The table of a segment list.
 *
 * @param segments the segments
 *
 * @return one row per segment
 */
[[nodiscard]] Table to_table(std::span<SweepSegment const> segments);

/**
 * Reads a written table. The rows are sorted, the numbers rounded and clamped, and a segment that overlaps the one before it starts
 * where that ends; one that lies inside it moves above it with its width.
 *
 * @param table the written table; its columns may stand in any order
 * @param limits what the device takes
 *
 * @return the segments in ascending order, none overlapping, or why the table cannot be a sweep
 */
[[nodiscard]] std::expected<std::vector<SweepSegment>, std::string> segments_from(Table const &table, SegmentLimits const &limits)
    RFBENCH_PRE(limits.frequency.min < limits.frequency.max && limits.points.min >= 2 && limits.points.min <= limits.points.max &&
                limits.if_bandwidth.min <= limits.if_bandwidth.max && limits.level.min <= limits.level.max);

/**
 * The first frequency a segment measures: 1 Hz above its start where the segment before it ends there, so that no point stands twice.
 *
 * @param segments the segments, in ascending order
 * @param index the segment
 *
 * @return the frequency in Hz
 */
[[nodiscard]] double first_frequency(std::span<SweepSegment const> segments, std::size_t index) RFBENCH_PRE(index < segments.size());

/**
 * The frequencies of a whole segmented sweep, evenly spaced within each segment.
 *
 * @param segments the segments, in ascending order
 *
 * @return Hz, ascending
 */
[[nodiscard]] std::vector<double> segment_frequencies(std::span<SweepSegment const> segments);

} // namespace rfbench::device

#endif
