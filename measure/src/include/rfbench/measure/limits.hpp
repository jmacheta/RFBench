#ifndef RFBENCH_MEASURE_LIMITS_HPP
#define RFBENCH_MEASURE_LIMITS_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/formats.hpp"
#include "rfbench/measure/markers.hpp"
#include "rfbench/measure/measurements.hpp"
#include "rfbench/transport/contract.hpp"

// Limit lines: their rules and results.

namespace rfbench::measure {

// How a limit line fails.
enum class LimitKind : std::uint8_t { upper, lower };

// How a limit line interpolates between its points, in x.
enum class LimitInterp : std::uint8_t { lin, log };

// One point of a limit line: x in the frame's x unit, y in the line's unit.
struct LimitPoint {
  double x = 0;
  double y = 0;

  /**
   * Whether two points are the same.
   *
   * @param other the other point
   *
   * @return true when x and y are equal
   */
  bool operator==(LimitPoint const &other) const = default;
};

// One limit line.
struct LimitSpec {
  std::string id;
  std::string name; // the display name
  LimitKind kind = LimitKind::upper;
  LimitInterp interp = LimitInterp::lin;
  SFormat format = SFormat::logmag; // what an absolute line on a complex channel is evaluated in
  std::string unit;                 // the unit of y: the channel's unit (absolute), "dB" (relative)
  device::Id channel;               // "" = the trace's channel
  std::uint8_t trace_no = 1;        // the layer-2 trace the line applies to, 1–12
  bool relative = false;            // the y values are offsets from the reference
  std::string reference;            // "" none, "ref_level" or the id of a marker of the stream
  std::vector<LimitPoint> points;

  /**
   * Whether two lines are the same rule.
   *
   * @param other the other line
   *
   * @return true when every field is equal
   */
  bool operator==(LimitSpec const &other) const = default;
};

// One failing x range of a limit line.
struct LimitRange {
  double start = 0;
  double end = 0;

  /**
   * Whether two ranges are the same.
   *
   * @param other the other range
   *
   * @return true when start and end are equal
   */
  bool operator==(LimitRange const &other) const = default;
};

// The part of a limit line between two of its points.
struct LinePiece {
  std::optional<double> margin; // the worst; nullopt: no trace point is judged by it
  std::optional<LineState> state;

  /**
   * Whether two pieces are the same.
   *
   * @param other the other piece
   *
   * @return true when every field is equal
   */
  bool operator==(LinePiece const &other) const = default;
};

// One limit line's result on one frame.
struct LimitResult {
  std::string id;
  std::string name;
  bool evaluated = false; // false: skipped, carries the reason and no verdict
  std::string reason;     // why the line was skipped or holds no trace point, "" when evaluated
  bool passed = true;
  std::optional<double> worst_margin;   // the smallest margin of the evaluated points
  double worst_x = 0;                   // the x of the worst margin
  std::vector<LimitRange> ranges;       // the failing x ranges, merged, capped
  std::vector<LinePiece> segments = {}; // one per pair of the line's points
  std::string unit;                     // the unit the margins are in
  std::optional<LimitPoint> shift;      // a relative line's offset from its reference, evaluated or not

  /**
   * Whether two results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(LimitResult const &other) const = default;
};

// The limit lines' result of one frame.
struct LimitsReport {
  std::optional<bool> passed; // false: a line fails; true: all are evaluated and pass
  std::vector<LimitResult> lines;

  /**
   * Whether two reports are the same.
   *
   * @param other the other report
   *
   * @return true when every field is equal
   */
  bool operator==(LimitsReport const &other) const = default;
};

/**
 * The limit lines' results of one frame.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the reference level's tag
 * @param lines the limit lines, already checked
 * @param places where each line evaluates: the frame's channel index, one per line in order
 * @param markers the frame's marker readouts, for a line referenced to a marker
 * @param aperture the group delay aperture, for a line in the `delay` format
 *
 * @param before the report of the frame before, to hold the states of the pieces
 *
 * @return the report, or nullopt when there are no lines
 */
[[nodiscard]] std::optional<LimitsReport> evaluate_limits(device::Frame const &frame, device::Schema const &schema,
                                                          std::vector<LimitSpec> const &lines, std::vector<std::optional<std::size_t>> const &places,
                                                          std::vector<Readout> const &markers, DelayAperture const &aperture = {},
                                                          LimitsReport const *before = nullptr) RFBENCH_PRE(places.size() == lines.size());

} // namespace rfbench::measure

#endif
