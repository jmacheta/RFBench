#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
/** nullopt outside the line's x range. */
std::optional<double> line_level(LimitSpec const &line, double at_x) {
  auto const found = std::ranges::lower_bound(line.points, at_x, std::less<>{}, &LimitPoint::x);
  if(found == line.points.end()) {
    return std::nullopt; // past the line's last point: no extrapolation
  }
  if(found->x == at_x) {
    // A step: the stricter side.
    double out = found->y;
    for(auto next = std::next(found); next != line.points.end() && next->x == at_x; ++next) {
      out = line.kind == LimitKind::upper ? std::min(out, next->y) : std::max(out, next->y);
    }
    return out;
  }
  if(found == line.points.begin()) {
    return std::nullopt; // before the line's first point: no extrapolation
  }
  LimitPoint const &left = *(found - 1);
  LimitPoint const &right = *found;
  double const span = line.interp == LimitInterp::log ? std::log(right.x) - std::log(left.x) : right.x - left.x;
  double const offset = line.interp == LimitInterp::log ? std::log(at_x) - std::log(left.x) : at_x - left.x;
  return left.y + ((right.y - left.y) * (offset / span));
}

/** The reference level's value in y, or the marker's x and level; the marker must sit on the line's channel. */
std::optional<std::pair<double, double>> reference_shifts(LimitSpec const &line, device::Frame const &frame, device::Schema const &schema,
                                                          std::vector<Readout> const &markers, std::string const &channel_id, std::string &reason) {
  if(line.reference == "ref_level") {
    if(device::find_value(frame.provenance, "transducers") != nullptr) {
      reason = "the reference level does not include the transducers";
      return std::nullopt;
    }
    auto const level = number_of(frame, schema, "spectrum.ref_level");
    if(!level.has_value()) {
      reason = "no reference level in the provenance";
      return std::nullopt;
    }
    auto const *const stored = device::find_value(frame.provenance, "level_offset");
    auto const *const offset = stored != nullptr ? std::get_if<double>(stored) : nullptr;
    return std::pair{0.0, level.value() + (offset != nullptr ? *offset : 0.0)};
  }
  auto const found = std::ranges::find_if(markers, [&line](Readout const &readout) { return readout.id == line.reference; });
  if(found == markers.end() || !found->found) {
    reason = "the reference marker is not found";
    return std::nullopt;
  }
  if(found->channel != channel_id) {
    reason = "the reference marker is on another channel";
    return std::nullopt;
  }
  if(found->y.has_value()) {
    return std::pair{found->x, found->y.value()};
  }
  if(found->value.has_value()) {
    return std::pair{found->x, 10.0 * std::log10((found->value->real() * found->value->real()) + (found->value->imag() * found->value->imag()))};
  }
  reason = "the reference marker is not found";
  return std::nullopt;
}

namespace {

constexpr std::size_t max_lines = 8;
constexpr std::size_t max_limit_points = 256;
constexpr std::size_t max_ranges = 32;

/** The piece of the line that `spot` lies on: at a step the two sides are two pieces. */
std::size_t piece_of(LimitSpec const &line, LimitPoint const &spot) {
  auto const [first, last] = std::ranges::equal_range(line.points, spot.x, std::less<>{}, &LimitPoint::x);
  auto const place = static_cast<std::size_t>(first - line.points.begin());
  if(first == last || first->y == spot.y) {
    return place == 0 ? 0 : place - 1;
  }
  auto const side = std::ranges::find(first, last, spot.y, &LimitPoint::y);
  return std::min(static_cast<std::size_t>(side - line.points.begin()), line.points.size() - 2);
}

/** The states of the pieces, held against those of the frame before. */
void colour_pieces(LimitResult &out, LimitsReport const *before) {
  double const within = out.unit.starts_with("dB") ? line_close_db : 0;
  LimitResult const *held = nullptr;
  if(before != nullptr) {
    auto const found = std::ranges::find(before->lines, out.id, &LimitResult::id);
    held = found != before->lines.end() && found->segments.size() == out.segments.size() ? std::to_address(found) : nullptr;
  }
  for(auto [place, piece] : enumerate(out.segments)) {
    auto const last = held != nullptr ? held->segments[static_cast<std::size_t>(place)].state : std::nullopt;
    piece.state = line_state(piece.margin, within, last);
  }
}

/** A relative line is in dB, one on a complex channel in its format's unit, one on a real channel in the channel's. */
std::optional<std::string> unit_reason(LimitSpec const &line, bool complex_channel, std::string const &unit) {
  if(line.relative) {
    return line.unit == "dB" ? std::nullopt : std::optional<std::string>{"a relative line's unit is dB"};
  }
  if(complex_channel) {
    return std::string_view{line.unit} == s_format_unit(line.format) ? std::nullopt
                                                                     : std::optional<std::string>{"the line's unit is not the format's unit"};
  }
  if(line.format != SFormat::logmag) {
    return std::optional<std::string>{"the format needs a complex channel"};
  }
  return line.unit == unit ? std::nullopt : std::optional<std::string>{"the line's unit is not the trace's unit"};
}

bool scan_points(LimitResult &out, LimitSpec const &line, device::Channel const &channel, SFormat format,
                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the x values and the levels are different axes; a wrapper type adds noise
                 std::vector<double> const &coords, std::vector<double> const &levels, double shift_x, double shift_y)
    RFBENCH_PRE(coords.size() == data_points(channel)) {
  bool evaluated = false;
  bool failed = false;
  bool gap = false; // a point inside the line's x range without a value
  std::size_t last_failure = coords.size();
  for(auto [point, at_x] : enumerate(coords)) {
    auto const level = point_level(channel, static_cast<std::size_t>(point), format, levels);
    if(!level.has_value()) {
      if(auto const *values = std::get_if<std::vector<float>>(&channel.data);
         values != nullptr && std::isnan((*values)[static_cast<std::size_t>(point)])) {
        gap = gap || line_level(line, at_x - shift_x).has_value();
      }
      continue;
    }
    auto const line_y = line_level(line, at_x - shift_x);
    if(!line_y.has_value()) {
      continue; // outside the line's x range: no extrapolation
    }
    auto const limit = line_y.value() + shift_y;
    auto const margin = line.kind == LimitKind::upper ? limit - level.value() : level.value() - limit;
    if(!out.worst_margin.has_value() || margin < out.worst_margin.value()) {
      out.worst_margin = margin;
      out.worst_x = at_x;
    }
    evaluated = true;
    auto &piece = out.segments[piece_of(line, {.x = at_x - shift_x, .y = line_y.value()})].margin;
    piece = std::min(piece.value_or(margin), margin);
    if(margin >= 0) {
      continue;
    }
    failed = true;
    if(out.ranges.empty() || last_failure + 1 != static_cast<std::size_t>(point)) {
      if(out.ranges.size() >= max_ranges) {
        continue; // the capped list stops growing
      }
      out.ranges.push_back(LimitRange{.start = at_x, .end = at_x});
    } else {
      out.ranges.back().end = at_x;
    }
    last_failure = static_cast<std::size_t>(point);
  }
  out.passed = !failed;
  if(gap && !failed) {
    // A line not checked everywhere gives no PASS.
    out.reason = "the trace has no value at points of the line";
    return false;
  }
  if(!evaluated) {
    out.reason = "the line's x range holds no trace point";
  }
  return evaluated;
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the refusals of one settings check stay in one ordered list
std::optional<std::string> check_limits(std::vector<LimitSpec> const &limits, std::vector<MarkerSpec> const &markers,
                                        std::vector<device::Id> const &channels) {
  if(limits.size() > max_lines) {
    return "more than 8 limit lines";
  }
  std::set<std::string> ids;
  for(auto const &line : limits) {
    if(line.id.empty() || !ids.insert(line.id).second) {
      return "a limit id is empty or used twice";
    }
    std::string const prefix = "limit " + line.id + ": ";
    if(line.points.size() < 2) {
      return prefix + "a line needs at least 2 points";
    }
    if(line.points.size() > max_limit_points) {
      return prefix + "a line holds more than 256 points";
    }
    for(auto const &point : line.points) {
      if(!std::isfinite(point.x) || !std::isfinite(point.y)) {
        return prefix + "points are not {x, y} numbers";
      }
    }
    if(!std::ranges::is_sorted(line.points, [](LimitPoint const &left, LimitPoint const &right) { return left.x < right.x; })) {
      return prefix + "the points are not ascending in x";
    }
    if(line.interp == LimitInterp::log && line.points.front().x <= 0) {
      return prefix + "log interpolation needs points above 0";
    }
    if(line.trace_no < 1 || line.trace_no > trace_limit) {
      return prefix + "trace_no is not within 1-12";
    }
    if(!line.channel.empty() && std::ranges::find(channels, line.channel) == channels.end()) {
      return prefix + "the stream has no channel " + line.channel;
    }
    if(line.relative) {
      if(line.unit != "dB") {
        return prefix + "a relative line's unit is dB";
      }
      if(line.reference.empty()) {
        return prefix + "a relative line needs a reference";
      }
      if(line.reference != "ref_level" && std::ranges::none_of(markers, [&line](MarkerSpec const &marker) { return marker.id == line.reference; })) {
        return prefix + "reference names no marker";
      }
    } else if(!line.reference.empty()) {
      return prefix + "an absolute line carries no reference";
    }
  }
  return std::nullopt;
}

std::optional<LimitsReport> evaluate_limits(device::Frame const &frame, device::Schema const &schema, std::vector<LimitSpec> const &lines,
                                            std::vector<std::optional<std::size_t>> const &places, std::vector<Readout> const &markers,
                                            DelayAperture const &aperture, LimitsReport const *before) {
  if(lines.empty()) {
    return std::nullopt;
  }
  LimitsReport report;
  report.lines.reserve(lines.size());
  std::vector<double> const coords = x_values(frame.x, axis_points(frame.x));
  for(auto [index, line] : enumerate(lines)) {
    LimitResult result;
    result.id = line.id;
    result.name = line.name;
    result.segments.resize(line.points.size() - 1);
    report.lines.push_back(std::move(result));
    LimitResult &out = report.lines.back();
    auto const place = places[static_cast<std::size_t>(index)];
    if(!place.has_value() || place.value() >= frame.channels.size()) {
      out.reason = "the line's trace delivers no channel";
      continue;
    }
    device::Channel const &channel = frame.channels[place.value()];
    bool const complex_channel = is_complex(channel);
    if(auto refused = unit_reason(line, complex_channel, channel.unit); refused.has_value()) {
      out.reason = refused.value();
      continue;
    }
    // A relative line offsets dB from its reference: a target in a linear unit would compare nonsense.
    if(line.relative && !complex_channel && !channel.unit.starts_with("dB")) {
      out.reason = "a relative line needs a dB-scale channel";
      continue;
    }
    // A relative line's points are offsets: from the reference level in y, from a marker in x and y.
    double shift_x = 0;
    double shift_y = 0;
    if(line.relative) {
      std::string reason;
      auto const shifts = reference_shifts(line, frame, schema, markers, channel.id, reason);
      if(!shifts.has_value()) {
        out.reason = reason;
        continue;
      }
      shift_x = shifts->first;
      shift_y = shifts->second;
    }
    // A relative line compares in log mag dB whatever its format field says.
    SFormat const format = line.relative ? SFormat::logmag : line.format;
    std::vector<double> const levels = format_levels(channel, format, coords, aperture);
    if(!scan_points(out, line, channel, format, coords, levels, shift_x, shift_y)) {
      continue;
    }
    out.evaluated = true;
    out.unit = complex_channel ? std::string{s_format_unit(format)} : channel.unit;
    colour_pieces(out, before);
    if(!out.passed) {
      report.passed = false;
    }
  }
  return report;
}

} // namespace rfbench::measure
