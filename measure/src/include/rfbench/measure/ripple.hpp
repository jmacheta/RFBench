#ifndef RFBENCH_MEASURE_RIPPLE_HPP
#define RFBENCH_MEASURE_RIPPLE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/formats.hpp"
#include "rfbench/transport/contract.hpp"

// Ripple tables: their rules and results.

namespace rfbench::measure {

// One band of a ripple table: the edges in the frame's x unit and the limit in the format's unit.
struct RippleBandSpec {
  double f1 = 0;
  double f2 = 0;
  double max = 0; // the peak-to-peak the band allows, in the format's unit

  /**
   * Whether two bands are the same rule.
   *
   * @param other the other band
   *
   * @return true when f1, f2 and max are equal
   */
  bool operator==(RippleBandSpec const &other) const = default;
};

// One ripple table of a stream.
struct RippleTableSpec {
  std::string id;
  std::string name;                 // the display name
  std::uint8_t trace_no = 1;        // the layer-2 trace the bands read, 1–12
  SFormat format = SFormat::logmag; // what the bands measure
  std::vector<RippleBandSpec> bands;

  /**
   * Whether two tables are the same rule.
   *
   * @param other the other table
   *
   * @return true when every field is equal
   */
  bool operator==(RippleTableSpec const &other) const = default;
};

// One band's result of a ripple table.
struct RippleBandResult {
  double f1 = 0;
  double f2 = 0;
  double max = 0;
  std::optional<double> measured = std::nullopt; // the peak-to-peak in the format's unit; nullopt: the band holds no point
  bool passed = true;
  std::string reason = {}; // why the band holds no verdict, "" when it does

  /**
   * Whether two band results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(RippleBandResult const &other) const = default;
};

// One ripple table's result on one frame.
struct RippleTableResult {
  std::string id;
  std::string name;
  bool evaluated = false;  // false: skipped, carries the reason and no verdict
  std::string reason = {}; // why the table was skipped, "" when evaluated
  bool passed = true;
  std::string unit = {}; // the unit the measured ripples are in
  std::vector<RippleBandResult> bands;

  /**
   * Whether two table results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(RippleTableResult const &other) const = default;
};

// The ripple tables' result of one frame.
struct RippleReport {
  std::optional<bool> passed; // false: a table fails; true: all are evaluated and pass
  std::vector<RippleTableResult> tables;

  /**
   * Whether two reports are the same.
   *
   * @param other the other report
   *
   * @return true when every field is equal
   */
  bool operator==(RippleReport const &other) const = default;
};

/**
 * The ripple tables' results of one frame.
 *
 * @param frame the (processed) frame
 * @param tables the ripple tables, already checked
 * @param places where each table evaluates: the frame's channel index, one per table in order
 * @param aperture the group delay aperture, for a table in the `delay` format
 *
 * @return the report, or nullopt when there are no tables
 */
[[nodiscard]] std::optional<RippleReport> evaluate_ripple(device::Frame const &frame, std::vector<RippleTableSpec> const &tables,
                                                          std::vector<std::optional<std::size_t>> const &places, DelayAperture const &aperture = {})
    RFBENCH_PRE(places.size() == tables.size());

} // namespace rfbench::measure

#endif
