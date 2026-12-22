// The limit lines: the settings check and the per-frame evaluation — the interpolation at the trace points, the
// margins, the failing ranges and the relative references.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t max_lines = 8;
constexpr std::size_t max_limit_points = 256;
constexpr std::size_t max_ranges = 32;
constexpr std::uint8_t last_trace = 6;

/**
 * The line level interpolated at x, in the line's own coordinates; nullopt outside the line's x range.
 *
 * @param line the limit line
 * @param at_x the x to interpolate at
 *
 * @return the level, or nullopt
 */
std::optional<double> line_level(LimitSpec const &line, double at_x) {
  auto const found = std::ranges::lower_bound(line.points, at_x, std::less<>{}, &LimitPoint::x);
  if (found == line.points.end()) {
    return std::nullopt; // past the line's last point: no extrapolation
  }
  if (found->x == at_x) {
    return found->y;
  }
  if (found == line.points.begin()) {
    return std::nullopt; // before the line's first point: no extrapolation
  }
  LimitPoint const &left = *(found - 1);
  LimitPoint const &right = *found;
  double const span = line.interp == LimitInterp::log ? std::log(right.x) - std::log(left.x) : right.x - left.x;
  double const offset = line.interp == LimitInterp::log ? std::log(at_x) - std::log(left.x) : at_x - left.x;
  return left.y + ((right.y - left.y) * (offset / span));
}

/**
 * The level of one channel point in the scale the line compares in: the value for a real channel, the point's value
 * in the line's format for a complex one; nullopt for a non-finite level.
 *
 * @param channel the channel
 * @param index the point's index
 * @param format the line's format, for a complex channel
 * @param levels the channel's group delay in s for the `delay` format or its unwrapped phase in ° for `unwrap`;
 * empty for any other format
 *
 * @return the level, or nullopt
 */
std::optional<double> point_level(device::Channel const &channel, std::size_t index, SFormat format,
                                  std::vector<double> const &levels) {
  if (auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    double const value = (*values)[index];
    return std::isfinite(value) ? std::optional<double>{value} : std::nullopt;
  }
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if (values == nullptr || index >= values->size()) {
    return std::nullopt;
  }
  if (format == SFormat::delay || format == SFormat::unwrap) {
    if (index >= levels.size()) {
      return std::nullopt;
    }
    double const level = levels[index];
    return std::isfinite(level) ? std::optional<double>{level} : std::nullopt;
  }
  auto const value = (*values)[index];
  return format_level(std::complex<double>{value.real(), value.imag()}, format);
}

/**
 * The unit's refusal reason of one line, or nullopt when the line's unit fits what it compares against: a relative
 * line in dB, an absolute line on a complex channel in its format's unit, an absolute line on a real channel in the
 * channel's unit.
 *
 * @param line the limit line
 * @param complex_channel whether the channel holds complex values
 * @param unit the channel's unit
 *
 * @return the reason, or nullopt
 */
std::optional<std::string> unit_reason(LimitSpec const &line, bool complex_channel, std::string const &unit) {
  if (line.relative) {
    return line.unit == "dB" ? std::nullopt : std::optional<std::string>{"a relative line's unit is dB"};
  }
  if (complex_channel) {
    return std::string_view{line.unit} == s_format_unit(line.format)
             ? std::nullopt
             : std::optional<std::string>{"the line's unit is not the format's unit"};
  }
  if (line.format != SFormat::logmag) {
    return std::optional<std::string>{"the format needs a complex channel"};
  }
  return line.unit == unit ? std::nullopt : std::optional<std::string>{"the line's unit is not the trace's unit"};
}

/**
 * The reference's offsets of a relative line: the reference level's value in y, or the marker's x and level; the
 * refusal reason in `reason` when the reference gives none.
 *
 * @param line the limit line
 * @param frame the frame whose provenance and channels the reference reads from
 * @param schema the device schema
 * @param markers the frame's marker readouts
 * @param channel_id the target channel's id, which the reference marker must sit on
 * @param reason the refusal reason when no offsets come back
 *
 * @return the x and y offsets, or nullopt
 */
std::optional<std::pair<double, double>> reference_shifts(LimitSpec const &line, device::Frame const &frame, device::Schema const &schema,
                                                          std::vector<Readout> const &markers, std::string const &channel_id,
                                                          std::string &reason) {
  if (line.reference == "ref_level") {
    if (provenance_of(frame, "transducers") != nullptr) {
      reason = "the reference level does not include the transducers";
      return std::nullopt;
    }
    auto const level = number_of(frame, schema, "spectrum.ref_level");
    if (!level.has_value()) {
      reason = "no reference level in the provenance";
      return std::nullopt;
    }
    return std::pair{0.0, level.value()};
  }
  auto const found = std::ranges::find_if(markers, [&line](Readout const &readout) { return readout.id == line.reference; });
  if (found == markers.end() || !found->found) {
    reason = "the reference marker is not found";
    return std::nullopt;
  }
  if (found->channel != channel_id) {
    reason = "the reference marker is on another channel";
    return std::nullopt;
  }
  if (found->y.has_value()) {
    return std::pair{found->x, found->y.value()};
  }
  if (found->value.has_value()) {
    return std::pair{found->x, 10.0 * std::log10((found->value->real() * found->value->real()) + (found->value->imag() * found->value->imag()))};
  }
  reason = "the reference marker is not found";
  return std::nullopt;
}

/**
 * The scan of one line's points: the margins at the points inside the line's x range, the worst margin with its x and
 * the merged failing ranges up to the cap, written to `out`; the verdict's failure with them.
 *
 * @param out the line's result, the margins and ranges written to it
 * @param line the limit line
 * @param channel the channel the points come from
 * @param format the format the points' levels are read in
 * @param coords the frame's x values
 * @param levels the channel's group delay in s for a `delay` line or its unwrapped phase in ° for `unwrap`, empty
 * otherwise
 * @param shift_x the reference's x offset
 * @param shift_y the reference's y offset
 *
 * @return false, with the reason in `out`, when the line gives no verdict: no point fell inside its x range, or a point
 * there has no value and none fails
 */
bool scan_points(LimitResult &out, LimitSpec const &line, device::Channel const &channel, SFormat format,
                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the x values and the levels are different axes; a wrapper type adds noise
                 std::vector<double> const &coords, std::vector<double> const &levels, double shift_x, double shift_y) {
  bool evaluated = false;
  bool failed = false;
  bool gap = false; // a point inside the line's x range without a value
  std::size_t last_failure = coords.size();
  for (auto [point, at_x] : enumerate(coords)) {
    auto const level = point_level(channel, static_cast<std::size_t>(point), format, levels);
    if (!level.has_value()) {
      if (auto const *values = std::get_if<std::vector<float>>(&channel.data);
          values != nullptr && std::isnan((*values)[static_cast<std::size_t>(point)])) {
        gap = gap || line_level(line, at_x - shift_x).has_value();
      }
      continue;
    }
    auto const line_y = line_level(line, at_x - shift_x);
    if (!line_y.has_value()) {
      continue; // outside the line's x range: no extrapolation
    }
    auto const limit = line_y.value() + shift_y;
    auto const margin = line.kind == LimitKind::upper ? limit - level.value() : level.value() - limit;
    if (!out.worst_margin.has_value() || margin < out.worst_margin.value()) {
      out.worst_margin = margin;
      out.worst_x = at_x;
    }
    evaluated = true;
    if (margin >= 0) {
      continue;
    }
    failed = true;
    if (out.ranges.empty() || last_failure + 1 != static_cast<std::size_t>(point)) {
      if (out.ranges.size() >= max_ranges) {
        continue; // the capped list stops growing
      }
      out.ranges.push_back(LimitRange{.start = at_x, .end = at_x});
    } else {
      out.ranges.back().end = at_x;
    }
    last_failure = static_cast<std::size_t>(point);
  }
  out.passed = !failed;
  if (gap && !failed) {
    // A line not checked everywhere gives no PASS.
    out.reason = "the trace has no value at points of the line";
    return false;
  }
  if (!evaluated) {
    out.reason = "the line's x range holds no trace point";
  }
  return evaluated;
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the refusals of one settings check stay in one ordered list
std::optional<std::string> check_limits(std::vector<LimitSpec> const &limits, std::vector<MarkerSpec> const &markers,
                                        std::vector<device::Id> const &channels) {
  if (limits.size() > max_lines) {
    return "more than 8 limit lines";
  }
  std::set<std::string> ids;
  for (auto const &line : limits) {
    if (line.id.empty() || !ids.insert(line.id).second) {
      return "a limit id is empty or used twice";
    }
    std::string const prefix = "limit " + line.id + ": ";
    if (line.points.size() < 2) {
      return prefix + "a line needs at least 2 points";
    }
    if (line.points.size() > max_limit_points) {
      return prefix + "a line holds more than 256 points";
    }
    for (auto const &point : line.points) {
      if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
        return prefix + "points are not {x, y} numbers";
      }
    }
    if (!std::ranges::is_sorted(line.points, [](LimitPoint const &left, LimitPoint const &right) { return left.x < right.x; })) {
      return prefix + "the points are not ascending in x";
    }
    if (line.interp == LimitInterp::log && line.points.front().x <= 0) {
      return prefix + "log interpolation needs points above 0";
    }
    if (line.trace_no < 1 || line.trace_no > last_trace) {
      return prefix + "trace_no is not within 1-6";
    }
    if (!line.channel.empty() && std::ranges::find(channels, line.channel) == channels.end()) {
      return prefix + "the stream has no channel " + line.channel;
    }
    if (line.relative) {
      if (line.unit != "dB") {
        return prefix + "a relative line's unit is dB";
      }
      if (line.reference.empty()) {
        return prefix + "a relative line needs a reference";
      }
      if (line.reference != "ref_level" &&
          std::ranges::none_of(markers, [&line](MarkerSpec const &marker) { return marker.id == line.reference; })) {
        return prefix + "reference names no marker";
      }
    } else if (!line.reference.empty()) {
      return prefix + "an absolute line carries no reference";
    }
  }
  return std::nullopt;
}

std::optional<LimitsReport> evaluate_limits(device::Frame const &frame, device::Schema const &schema,
                                            std::vector<LimitSpec> const &lines,
                                            std::vector<std::optional<std::size_t>> const &places,
                                            std::vector<Readout> const &markers, DelayAperture const &aperture) {
  if (lines.empty()) {
    return std::nullopt;
  }
  LimitsReport report;
  for (auto [index, line] : enumerate(lines)) {
    LimitResult result;
    result.id = line.id;
    result.name = line.name;
    report.lines.push_back(std::move(result));
    LimitResult &out = report.lines.back();
    auto const place = places[static_cast<std::size_t>(index)];
    if (!place.has_value() || place.value() >= frame.channels.size()) {
      out.reason = "the line's trace delivers no channel";
      continue;
    }
    device::Channel const &channel = frame.channels[place.value()];
    bool const complex_channel = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    if (auto refused = unit_reason(line, complex_channel, channel.unit); refused.has_value()) {
      out.reason = refused.value();
      continue;
    }
    // A relative line offsets dB from its reference: a target in a linear unit would compare nonsense.
    if (line.relative && !complex_channel && !channel.unit.starts_with("dB")) {
      out.reason = "a relative line needs a dB-scale channel";
      continue;
    }
    // A relative line's points are offsets: from the reference level in y, from a marker in x and y.
    double shift_x = 0;
    double shift_y = 0;
    if (line.relative) {
      std::string reason;
      auto const shifts = reference_shifts(line, frame, schema, markers, channel.id, reason);
      if (!shifts.has_value()) {
        out.reason = reason;
        continue;
      }
      shift_x = shifts->first;
      shift_y = shifts->second;
    }
    std::vector<double> const coords = x_values(frame.x, data_points(channel));
    // A relative line compares in log mag dB whatever its format field says.
    SFormat const format = line.relative ? SFormat::logmag : line.format;
    // A `delay` line compares the stream's group delay, an `unwrap` line the channel's unwrapped phase.
    std::vector<double> levels;
    if (complex_channel && format == SFormat::delay) {
      levels = group_delay(channel, coords, aperture);
    } else if (complex_channel && format == SFormat::unwrap) {
      levels = unwrapped_phase(channel);
    }
    if (!scan_points(out, line, channel, format, coords, levels, shift_x, shift_y)) {
      continue;
    }
    out.evaluated = true;
    out.unit = complex_channel ? std::string{s_format_unit(format)} : channel.unit;
    if (!out.passed) {
      report.passed = false;
    }
  }
  return report;
}

} // namespace rfbench::measure