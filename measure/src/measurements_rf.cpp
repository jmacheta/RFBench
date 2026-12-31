#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/measure/level.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "rfbench/measure/run.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// Hz, where the measurement names none.
constexpr std::array<double, 4> default_offsets{1e3, 1e4, 1e5, 1e6};
// The half-width a value is averaged over, as a share of the offset.
constexpr double offset_window = 0.1;
// The nearest offset with a value, in RBWs.
constexpr double nearest_rbws = 3;
// The share of the span at each edge the floor is read from.
constexpr double floor_share = 0.1;
// points of L(f)
constexpr double curve_per_decade = 20;

constexpr double degrees_per_radian = 180.0 / std::numbers::pi;
// Points this much farther apart than the RBW are too far apart for the carrier.
constexpr double spacing_slack = 1.01;

struct Carrier {
  double x = 0;
  double level = 0; // dB scale of the unit
};

/** The highest point (near the given frequency), refined by a parabola through three dB values. */
std::optional<Carrier> carrier_of(Prepared const &prepared, std::optional<double> given, double rbw) {
  std::optional<std::size_t> best;
  for(std::size_t point = 0; point < prepared.x.size(); ++point) {
    if(std::isnan(prepared.power[point]) || (given.has_value() && std::abs(prepared.x[point] - *given) > rbw)) {
      continue;
    }
    if(!best.has_value() || prepared.level[point] > prepared.level[best.value_or(0)]) {
      best = point;
    }
  }
  if(!best.has_value()) {
    return std::nullopt;
  }
  std::size_t const top = *best;
  Carrier out{.x = prepared.x[top], .level = prepared.level[top]};
  if(top > 0 && top + 1 < prepared.x.size()) {
    double const left = prepared.level[top - 1];
    double const right = prepared.level[top + 1];
    if(auto const peak = vertex(left, out.level, right); peak.has_value()) {
      out.x += peak->shift * (prepared.x[top + 1] - prepared.x[top]);
      out.level = peak->height;
    }
  }
  return out;
}

/** Of the point nearest the middle when none is in the extent. */
std::optional<std::pair<double, std::size_t>> mean_power(Prepared const &prepared, Interval extent) RFBENCH_PRE(extent.from <= extent.to) {
  double const middle = (extent.from + extent.to) / 2;
  if(middle < prepared.x_min || middle > prepared.x_max) {
    return std::nullopt;
  }
  double sum = 0;
  std::size_t count = 0;
  auto const from = std::ranges::lower_bound(prepared.x, extent.from);
  for(auto at_point = static_cast<std::size_t>(from - prepared.x.begin()); at_point < prepared.x.size() && prepared.x[at_point] <= extent.to;
      ++at_point) {
    sum += prepared.power[at_point];
    ++count;
  }
  if(count > 0) {
    return std::pair{sum / static_cast<double>(count), count};
  }
  auto const nearest = std::ranges::min_element(prepared.x, {}, [middle](double value) { return std::abs(value - middle); });
  return std::pair{prepared.power[static_cast<std::size_t>(nearest - prepared.x.begin())], std::size_t{1}};
}

/** nullopt: the offset had no value. */
std::optional<bool> was_at_most(MeasurementResult const &previous, double offset) {
  auto const found = std::ranges::find(previous.rows, std::optional{offset}, &Row::x);
  return found != previous.rows.end() && found->value.has_value() ? std::optional{found->bound == Bound::max} : std::nullopt;
}

/** Within 3 dB of the floor: only an upper bound. `was` on the frame before moves the line 1 dB that way. */
bool in_floor(double power, double floor, std::optional<bool> was) {
  constexpr double one_db = 1.26;
  double slack = 1;
  if(was.has_value()) {
    slack = *was ? one_db : 1 / one_db;
  }
  return power <= 2 * floor * slack;
}

struct PhaseNoise {
  Prepared const *prepared = nullptr;
  Carrier carrier;
  double bandwidth = 0;  // RBW · ENBW ratio, Hz
  double correction = 0; // the noise correction of one point, dB
  bool single = false;   // the trace holds single samples: a mean over several needs no correction
  bool better = false;   // the lower sideband counts, not the mean of both
  double floor = 0;      // the floor beside the carrier, linear power

  /** Of the better one when asked for. */
  [[nodiscard]] std::optional<std::pair<double, std::size_t>> sidebands(Interval offsets) const {
    auto const upper = mean_power(*prepared, {.from = carrier.x + offsets.from, .to = carrier.x + offsets.to});
    auto const lower = mean_power(*prepared, {.from = carrier.x - offsets.to, .to = carrier.x - offsets.from});
    if(!upper.has_value() || !lower.has_value()) {
      return upper.has_value() ? upper : lower;
    }
    if(better) {
      return upper->first < lower->first ? upper : lower;
    }
    return std::pair{(upper->first + lower->first) / 2, upper->second + lower->second};
  }

  /** dBc/Hz */
  [[nodiscard]] double dbc_per_hz(std::pair<double, std::size_t> const &mean) const RFBENCH_PRE(mean.second > 0 && bandwidth > 0) {
    double const own = single && mean.second > 1 ? 0.0 : correction;
    return density_db(mean.first, bandwidth) + own - carrier.level;
  }
};

/** The lower of the mean powers of the span's two outer tenths. */
double floor_of(Prepared const &prepared) {
  double const width = (prepared.x_max - prepared.x_min) * floor_share;
  auto const left = mean_power(prepared, {.from = prepared.x_min, .to = prepared.x_min + width});
  auto const right = mean_power(prepared, {.from = prepared.x_max - width, .to = prepared.x_max});
  return std::min(left.value_or(std::pair{0.0, std::size_t{0}}).first, right.value_or(std::pair{0.0, std::size_t{0}}).first);
}

void integrate_jitter(MeasurementResult &out, PhaseNoise const &noise, MeasurementSpec const &spec, double rbw, std::optional<bool> was) {
  Prepared const &prepared = *noise.prepared;
  double const above = prepared.x_max - noise.carrier.x;
  double const below = noise.carrier.x - prepared.x_min;
  double const nearest = nearest_rbws * rbw;
  // The farthest offset both sides cover; a carrier at the span's edge leaves one side.
  double const covered = std::min(above, below) > nearest ? std::min(above, below) : std::max(above, below);
  double const from = optional_field(spec, "int_start").value_or(nearest);
  double const upto = optional_field(spec, "int_stop").value_or(covered);
  if(from < nearest || upto > std::max(above, below) || !(upto > from)) {
    out.warnings.emplace_back("no jitter: the offsets are not between 3 RBW and the span's edge");
    return;
  }
  std::array<double, 2> sum{};
  std::array<std::size_t, 2> count{};
  for(std::size_t point = 0; point < prepared.x.size(); ++point) {
    double const offset = prepared.x[point] - noise.carrier.x;
    if(std::abs(offset) < from || std::abs(offset) > upto) {
      continue;
    }
    std::size_t const side = offset > 0 ? 1 : 0;
    sum[side] += prepared.power[point];
    ++count[side];
  }
  std::array<bool, 2> const full{below >= upto && count[0] > 0, above >= upto && count[1] > 0};
  double mean = 0;
  if(full[0] && full[1]) {
    double const low = sum[0] / static_cast<double>(count[0]);
    double const high = sum[1] / static_cast<double>(count[1]);
    mean = noise.better ? std::min(low, high) : (low + high) / 2;
  } else if(full[0] || full[1]) {
    std::size_t const side = full[0] ? 0 : 1;
    mean = sum[side] / static_cast<double>(count[side]);
  } else {
    out.warnings.emplace_back("no jitter: no points between the offsets");
    return;
  }
  // Both sidebands: twice the integral of L(f).
  double const ratio = 2 * std::pow(10.0, noise.dbc_per_hz({mean, 2}) / 10.0) * (upto - from);
  double const radians = std::sqrt(ratio);
  row_of(out, "int_start").value = from;
  row_of(out, "int_stop").value = upto;
  Bound const bound = in_floor(mean, noise.floor, was) ? Bound::max : Bound::none;
  Row &degrees = row_of(out, "jitter_deg");
  degrees.value = radians * degrees_per_radian;
  degrees.bound = bound;
  if(noise.carrier.x > 0) {
    Row &time = row_of(out, "jitter_s");
    time.value = radians / (2 * std::numbers::pi * noise.carrier.x);
    time.bound = bound;
  }
}

// The limited offsets, ascending, each once with its strictest limit.
using LimitLine = std::vector<std::pair<double, double>>;

LimitLine limit_line(std::vector<std::pair<double, std::optional<double>>> const &offsets) {
  LimitLine line;
  for(auto const &[offset, limit] : offsets) {
    if(limit.has_value()) {
      line.emplace_back(offset, *limit);
    }
  }
  std::ranges::sort(line);
  auto const rest = std::ranges::unique(line, {}, &std::pair<double, double>::first);
  line.erase(rest.begin(), rest.end());
  return line;
}

// The smallest margin along the limit line and whether a limit is left undecided.
struct Verdict {
  std::optional<double> margin = std::nullopt;
  double offset = 0;
  bool open = false;

  /** Above the limit a level that is only an upper bound decides nothing. */
  void take(Point judged, bool at_most) { // x: the offset, y: its margin
    if(judged.y < 0 && at_most) {
      open = true;
    } else if(!margin.has_value() || judged.y < *margin) {
      margin = judged.y;
      offset = judged.x;
    }
  }
};

/** The highest level inside the channel window: the reference of "peak". */
double peak_reference(Integrated const &levels, Interval window) {
  double best = -std::numeric_limits<double>::infinity();
  for(std::size_t point = 0; point < levels.prepared->x.size(); ++point) {
    if(window.contains(levels.prepared->x[point])) {
      best = std::max(best, levels.at(point));
    }
  }
  return best;
}

// What a mask's limits count from and are against.
struct Anchor {
  double centre = 0; // the carrier window's middle, x unit
  double width = 0;  // the channel's
  double reference = 0;
};

/** The limit in the channel's unit at a distance. */
double limit_of(Limit const &limit, double distance, double reference) { return limit.level_at(distance) + (limit.unit == "dBc" ? reference : 0); }

/** A piece of the art, held against the one at its place on the frame before. */
void add_piece(Art &art, Art const &before, LimitSegment piece) {
  std::size_t const place = art.limits.size();
  auto const last = place < before.limits.size() ? before.limits[place].state : std::nullopt;
  piece.state = line_state(piece.margin, line_close_db, last);
  art.limits.push_back(piece);
}

/** The limit's line over a window, with the worst margin of the points it holds there. */
LimitSegment piece_of(Limit const &limit, Interval const &window, Anchor const &anchor, std::optional<double> margin)
    RFBENCH_PRE(window.from <= window.to) {
  double const near = limit_of(limit, distance_of(limit, window.from, anchor.centre, anchor.width), anchor.reference);
  double const far = limit_of(limit, distance_of(limit, window.to, anchor.centre, anchor.width), anchor.reference);
  return {.from = window.from, .to = window.to, .y = near, .y2 = far, .margin = margin};
}

// What of a segment the sweep holds.
struct Sight {
  bool partly = false; // some of it is outside the span
  bool narrow = false; // narrower than its bandwidth
  bool hidden = false; // some of it is in the line at 0 Hz
  bool inside = false; // some of it is in the span
};

/** Why a segment's row has no whole verdict. */
void explain_segment(Row &row, Sight const &sight) {
  if(!row.margin.has_value()) {
    if(sight.narrow) {
      row.reason = "narrower than its bandwidth";
    } else if(sight.hidden) {
      row.reason = "hidden by the line at 0 Hz";
    } else {
      row.reason = sight.inside ? "no points" : "outside span";
    }
  } else if(sight.partly || sight.hidden) {
    // A part that was not seen can fail, so only a failure is a verdict there.
    row.partial = true;
    row.reason = sight.partly ? "partly outside span" : "partly hidden by the line at 0 Hz";
  }
}

/** The worst point of one limit of the mask into `row`, and its line into the art. */
void judge_segment(MeasurementResult &out, Art const &before, Row &row, Integrated const &levels, Limit const &segment, Anchor const &anchor) {
  Prepared const &prepared = *levels.prepared;
  bool partly = false;
  bool narrow = false;
  bool hidden = false;
  bool inside = false;
  for(Interval const &window : windows_of(segment, {.centre = anchor.centre, .width = anchor.width})) {
    partly = partly || window.from < prepared.x_min || window.to > prepared.x_max;
    narrow = narrow || window.width() < 2 * levels.half;
    inside = inside || (window.to >= prepared.x_min && window.from <= prepared.x_max);
    // The bandwidth's window stays inside the segment and what was seen of the span.
    bool const fits = window.width() >= 2 * levels.half;
    double const seen_from = prepared.hidden < prepared.x.size() ? prepared.x[prepared.hidden] : prepared.x_max;
    Interval const allowed{.from = std::max(window.from, seen_from), .to = std::min(window.to, prepared.x_max)};
    std::optional<double> worst;
    for(std::size_t point = 0; point < prepared.x.size(); ++point) {
      double const at_x = prepared.x[point];
      if(point < prepared.hidden) {
        hidden = hidden || window.contains(at_x);
        continue;
      }
      if(!fits || !window.contains(at_x)) {
        continue;
      }
      double const level = levels.half > 0 ? level_within(levels, at_x, 2 * levels.half, allowed) : levels.at(point);
      double const limit = limit_of(segment, distance_of(segment, at_x, anchor.centre, anchor.width), anchor.reference);
      worst = std::min(worst.value_or(limit - level), limit - level);
      if(!row.margin.has_value() || limit - level < *row.margin) {
        row.x = at_x;
        row.value = level;
        row.limit = limit;
        row.margin = limit - level;
      }
    }
    add_piece(out.art, before, piece_of(segment, window, anchor, worst));
  }
  if(!row.margin.has_value()) {
    row.limit = limit_of(segment, segment.start, anchor.reference);
  }
  explain_segment(row, {.partly = partly, .narrow = narrow, .hidden = hidden, .inside = inside});
}

// One spurious emission.
struct Spur {
  double x = 0;
  double level = 0;
  double limit = 0;
  double margin = 0; // limit - level, dB; negative fails
  std::size_t range = 0;
  std::uint32_t harmonic = 0; // the carrier's harmonic it sits on; 0: none
};

// What the ranges of a spurious search are judged with.
struct Search {
  MeasurementInput const &input; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one call
  std::vector<Limit> ranges;
  std::optional<Carrier> carrier = std::nullopt;
  double carrier_x = 0; // the given one while none is found
  double width = 0;     // the channel width
  double bandwidth = 0; // RBW · ENBW ratio
  double exclude = 0;
  double margin = 0;

  [[nodiscard]] bool anchored(Limit const &range) const { return range.from == "zero" || carrier.has_value(); }
  [[nodiscard]] double reference() const { return carrier.has_value() ? carrier->level : 0; }

  std::vector<std::size_t> owner = {}; // NOLINT(readability-redundant-member-init): GCC wants it; see assign_owners

  /** Per point the range with the lowest limit among those holding it; the number of ranges where none does. */
  void assign_owners() {
    std::vector<double> const &places = input.prepared.x;
    owner.assign(places.size(), ranges.size());
    std::vector<double> lowest(places.size(), std::numeric_limits<double>::infinity());
    for(std::size_t index = 0; index < ranges.size(); ++index) {
      Limit const &range = ranges[index];
      if(!anchored(range)) {
        continue;
      }
      for(Interval const &window : windows_of(range, {.centre = carrier_x, .width = width})) {
        for(std::size_t point = 0; point < places.size(); ++point) {
          if(!window.contains(places[point])) {
            continue;
          }
          double const limit = range.level_at(distance_of(range, places[point], carrier_x, width)) + (range.unit == "dBc" ? reference() : 0);
          if(limit < lowest[point]) {
            owner[point] = index;
            lowest[point] = limit;
          }
        }
      }
    }
  }

  [[nodiscard]] bool excludes(double at_x) const { return exclude > 0 && std::abs(at_x - carrier_x) <= exclude; }

  /** What the excluded range around the carrier leaves of a window. */
  [[nodiscard]] std::vector<Interval> searched(Interval const &window) const {
    if(!(exclude > 0) || window.to <= carrier_x - exclude || window.from >= carrier_x + exclude) {
      return {window};
    }
    std::vector<Interval> out;
    if(window.from < carrier_x - exclude) {
      out.push_back({.from = window.from, .to = carrier_x - exclude});
    }
    if(window.to > carrier_x + exclude) {
      out.push_back({.from = carrier_x + exclude, .to = window.to});
    }
    return out;
  }

  // The points of a range beside the excluded one, those in the line at 0 Hz, and whether one has no value.
  struct Points {
    std::size_t all = 0;
    std::size_t hidden = 0;
    bool holed = false;
  };
  [[nodiscard]] Points points_in(std::vector<Interval> const &windows) const {
    Prepared const &prepared = input.prepared;
    Points out;
    for(Interval const &window : windows) {
      for(std::size_t point = 0; point < prepared.x.size(); ++point) {
        if(!window.contains(prepared.x[point])) {
          continue;
        }
        out.holed = out.holed || std::isnan(prepared.power[point]);
        if(!excludes(prepared.x[point])) {
          ++out.all;
          out.hidden += point < prepared.hidden ? 1U : 0U;
        }
      }
    }
    return out;
  }

  /** Why the range has no whole verdict, "" when it has. */
  [[nodiscard]] std::string unseen(Limit const &range) const {
    if(!anchored(range) || (range.unit == "dBc" && !carrier.has_value())) {
      return "no carrier";
    }
    Prepared const &prepared = input.prepared;
    std::size_t outside = 0;
    std::size_t partly = 0;
    bool left = false; // something is left of it beside the excluded range
    auto const windows = windows_of(range, {.centre = carrier_x, .width = width});
    for(Interval const &window : windows) {
      outside += window.to < prepared.x_min || window.from > prepared.x_max ? 1U : 0U;
      partly += window.from < prepared.x_min || window.to > prepared.x_max ? 1U : 0U;
      left = left || !searched(window).empty();
    }
    auto const [points, hidden, holed] = points_in(windows);
    if(outside == windows.size()) {
      return "outside span";
    }
    if(!left) {
      return "excluded around the carrier";
    }
    if(points == 0) {
      return "no points";
    }
    if(hidden == points) {
      return "hidden by the line at 0 Hz";
    }
    if(partly > 0) {
      return "partly outside span";
    }
    if(hidden > 0) {
      return "partly hidden by the line at 0 Hz";
    }
    return holed ? "has points without a value" : "";
  }
};

/** The levels a range is judged on: in its bandwidth; -inf without a value. */
std::vector<double> levels_of(Search const &search, Limit const &range) {
  Prepared const &prepared = search.input.prepared;
  std::vector<double> levels = prepared.level;
  double const wanted = range.bandwidth.value_or(0);
  if(wanted > search.bandwidth) {
    Integrated const sums{prepared, {.integration = wanted, .noise = search.bandwidth}};
    std::vector<Interval> parts;
    for(Interval const &window : windows_of(range, {.centre = search.carrier_x, .width = search.width})) {
      parts.append_range(search.searched(window));
    }
    for(std::size_t point = prepared.hidden; point < levels.size(); ++point) {
      if(std::isnan(prepared.power[point])) {
        levels[point] = -std::numeric_limits<double>::infinity();
        continue;
      }
      double const at_x = prepared.x[point];
      // A point of the range reads inside its part of it, any other inside the span.
      Interval allowed{.from = prepared.x[prepared.hidden], .to = prepared.x_max};
      if(auto const part = std::ranges::find_if(parts, [at_x](Interval const &one) { return one.contains(at_x); });
         part != parts.end() && !search.excludes(at_x)) {
        allowed = {.from = std::max(part->from, allowed.from), .to = std::min(part->to, allowed.to)};
      }
      levels[point] = level_within(sums, at_x, wanted, allowed);
    }
  }
  return levels;
}

/** The peaks of one range above its limit less the margin, and its worst point over the limit where no peak stands for it. */
void search_range(std::vector<Spur> &spurs, Search const &search, std::size_t index, std::vector<double> const &levels,
                  std::vector<Point> const &before) {
  Limit const &range = search.ranges[index];
  Prepared const &prepared = search.input.prepared;
  if(!search.anchored(range) || (range.unit == "dBc" && !search.carrier.has_value())) {
    return;
  }
  double const rbw = search.input.prov.rbw.value_or(0);
  double const near = std::max(2 * spacing_of(prepared), rbw);
  auto const spur_at = [&](double at_x, double level) {
    double const limit = limit_of(range, distance_of(range, at_x, search.carrier_x, search.width), search.reference());
    return Spur{
        .x = at_x, .level = level, .limit = limit, .margin = limit - level, .range = index, .harmonic = harmonic_of(at_x, search.carrier_x, rbw)};
  };
  std::vector<bool> taken(before.size());
  for(Peak const &peak : peaks_of(levels)) {
    std::size_t const point = (peak.first + peak.last) / 2;
    double const at_x = prepared.x[point];
    bool const held = take(before, taken, at_x, near);
    Spur const spur = spur_at(at_x, peak.level);
    if(search.owner[point] != index || !(peak.level > spur.limit - search.margin - (held ? hold_db : 0)) || search.excludes(at_x) ||
       !stands_out(levels, peak, std::max(search.input.excursion - (held ? hold_db : 0), 0.0))) {
      continue;
    }
    spurs.push_back(spur);
  }
  std::optional<Spur> worst;
  for(std::size_t point = 0; point < levels.size(); ++point) {
    double const at_x = prepared.x[point];
    if(search.owner[point] != index || search.excludes(at_x) || levels[point] == -std::numeric_limits<double>::infinity()) {
      continue;
    }
    if(Spur const spur = spur_at(at_x, levels[point]); !worst.has_value() || spur.margin < worst->margin) {
      worst = spur;
    }
  }
  if(worst.has_value() && worst->margin < 0 &&
     !std::ranges::any_of(spurs, [&](Spur const &spur) { return spur.range == index && spur.margin <= worst->margin; })) {
    spurs.push_back(*worst);
  }
}

/** The rows of the offsets, the headline and the limited offsets' verdicts. */
void judge_offsets(MeasurementResult &out, PhaseNoise const &noise, MeasurementInput const &input,
                   std::vector<std::pair<double, std::optional<double>>> const &offsets, Verdict &verdict) {
  for(std::size_t place = 0; place < offsets.size(); ++place) {
    double const offset = offsets[place].first;
    Row &row = row_of(out, std::format("offset{}", place + 1));
    auto const mean = noise.sidebands({.from = offset * (1 - offset_window), .to = offset * (1 + offset_window)});
    if(offset < nearest_rbws * input.prov.rbw.value_or(0)) {
      row.reason = "below 3 RBW";
    } else if(!mean.has_value()) {
      row.reason = "outside span";
    } else {
      bool const at_most = in_floor(mean->first, noise.floor, was_at_most(input.previous, offset));
      row.value = noise.dbc_per_hz(*mean);
      row.bound = at_most ? Bound::max : Bound::none;
      out.art.lines.insert(out.art.lines.end(), {noise.carrier.x - offset, noise.carrier.x + offset});
      if(!out.value.has_value()) {
        out.value = row.value;
        out.bound = row.bound;
      }
    }
    if(row.limit.has_value() && row.value.has_value()) {
      row.margin = *row.limit - *row.value;
      verdict.take({.x = offset, .y = *row.margin}, row.bound == Bound::max);
    } else if(row.limit.has_value()) {
      verdict.open = true;
    }
  }
}

/** A range's row, warning and limit line. */
void report_range(MeasurementResult &out, Search const &search, std::size_t index, std::vector<double> const &levels,
                  std::vector<Spur> const &spurs) {
  Row &row = row_of(out, std::format("range{}", index + 1));
  std::string const unseen = search.unseen(search.ranges[index]);
  for(Spur const &spur : spurs) {
    if(spur.range == index && (!row.margin.has_value() || spur.margin < *row.margin)) {
      row.x = spur.x;
      row.value = spur.level;
      row.limit = spur.limit;
      row.margin = spur.margin;
    }
  }
  row.partial = !unseen.empty();
  row.reason = unseen;
  if(!row.margin.has_value()) {
    // Nothing above the limit less the margin: it passes where all of it was seen.
    row.limit = limit_of(search.ranges[index], search.ranges[index].start, search.reference());
    row.passed = unseen.empty() ? std::optional{true} : std::nullopt;
    row.reason = unseen.empty() ? "no spur" : unseen;
  }
  if(!unseen.empty()) {
    std::string_view verb = unseen.starts_with("has") ? "" : " is";
    if(unseen == "no points") {
      verb = " has";
    } else if(unseen == "no carrier") {
      verb = ":";
    }
    out.warnings.emplace_back(std::format("range {}{} {}", index + 1, verb, unseen));
  }
  Limit const &range = search.ranges[index];
  if(!search.anchored(range)) {
    return;
  }
  Anchor const anchor{.centre = search.carrier_x, .width = search.width, .reference = search.reference()};
  Prepared const &prepared = search.input.prepared;
  std::vector<Interval> parts;
  for(Interval const &window : windows_of(range, {.centre = search.carrier_x, .width = search.width})) {
    parts.append_range(search.searched(window));
  }
  for(Interval const &window : parts) {
    std::optional<double> worst;
    for(std::size_t point = 0; point < prepared.x.size(); ++point) {
      double const at_x = prepared.x[point];
      if(!window.contains(at_x) || levels[point] == -std::numeric_limits<double>::infinity() || search.excludes(at_x)) {
        continue;
      }
      double const margin = limit_of(range, distance_of(range, at_x, anchor.centre, anchor.width), anchor.reference) - levels[point];
      worst = std::min(worst.value_or(margin), margin);
    }
    add_piece(out.art, search.input.previous.art, piece_of(range, window, anchor, worst));
  }
}

/** The number found and the first `most` of them. */
void list_spurs(MeasurementResult &out, std::vector<Spur> const &spurs, std::size_t most) {
  row_of(out, "found").value = static_cast<double>(spurs.size());
  auto const places = std::min(spurs.size(), most);
  for(std::size_t place = 0; place < places; ++place) {
    Spur const &spur = spurs[place];
    Row &row = row_of(out, std::format("spur{}", place + 1));
    std::string const harmonic = spur.harmonic == 0 ? std::string{} : std::format(" H{}", spur.harmonic);
    row.label = std::format("Spur {} R{}{}", place + 1, spur.range + 1, harmonic);
    row.x = spur.x;
    row.value = spur.level;
    row.limit = spur.limit;
    row.margin = spur.margin;
    out.art.marks.push_back({.x = spur.x, .y = spur.level, .label = spur.harmonic == 0 ? std::to_string(place + 1) : harmonic.substr(1)});
  }
}

} // namespace

std::uint32_t harmonic_of(double frequency, double carrier, double tolerance) {
  RFBENCH_ASSERT(tolerance >= 0);
  if(!(carrier > 0)) {
    return 0;
  }
  double const multiple = std::round(frequency / carrier);
  bool const near = multiple >= min_harmonics && std::abs(frequency - (multiple * carrier)) <= tolerance;
  return near ? static_cast<std::uint32_t>(multiple) : 0;
}

void run_phase_noise(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Provenance const &prov = input.prov;
  TraceMode const mode = input.mode;
  out.unit = "dBc/Hz";
  double const rbw = prov.rbw.value_or(0);
  if(prepared.x.size() < 2) {
    out.warnings.emplace_back("the channel holds too few points");
    return;
  }
  auto const carrier = carrier_of(prepared, optional_field(spec, "carrier"), rbw);
  if(!carrier.has_value()) {
    out.warnings.emplace_back("no carrier");
    return;
  }
  Row &carrier_row = row_of(out, "carrier");
  carrier_row.x = carrier->x;
  carrier_row.value = from_db(carrier->level, prepared.scale);
  out.art.lines.push_back(carrier->x);
  if(spacing_of(prepared) > spacing_slack * rbw) {
    out.warnings.emplace_back("point spacing above RBW: the carrier may read low");
  }
  auto const correction = noise_correction(prov, mode, out.warnings);
  out.unsuited_detector = !detector_suits_noise(prov);
  if(!correction.has_value()) {
    return;
  }
  PhaseNoise const noise{.prepared = &prepared,
                         .carrier = *carrier,
                         .bandwidth = prepared.noise_bandwidth,
                         .correction = *correction,
                         .single = prov.detector == "sample" && mode != TraceMode::average,
                         .better = choice_of_field(spec, "sides") == "better",
                         .floor = floor_of(prepared)};
  auto const offsets = noise_offsets(spec);
  Verdict verdict;
  judge_offsets(out, noise, input, offsets, verdict);
  double const farthest = std::max(prepared.x_max - carrier->x, carrier->x - prepared.x_min);
  double const nearest = nearest_rbws * rbw;
  auto const steps = farthest > nearest ? static_cast<int>(std::ceil(std::log10(farthest / nearest) * curve_per_decade)) : 0;
  LimitLine const line = limit_line(offsets);
  for(int step = 0; step < steps; ++step) {
    Interval const bin{.from = nearest * std::pow(10.0, step / curve_per_decade),
                       .to = std::min(nearest * std::pow(10.0, (step + 1) / curve_per_decade), farthest)};
    if(auto const mean = noise.sidebands(bin); mean.has_value()) {
      Point const step_point{.x = std::sqrt(bin.from * bin.to), .y = noise.dbc_per_hz(*mean)};
      out.curve.push_back(step_point);
      if(auto const limit = interpolate(line, step_point.x, true); limit.has_value()) {
        verdict.take({.x = step_point.x, .y = *limit - step_point.y}, mean->first <= 2 * noise.floor);
      }
    }
  }
  if(!line.empty()) {
    Row &worst = row_of(out, "worst");
    worst.value = verdict.margin;
    worst.margin = verdict.margin;
    worst.partial = verdict.open;
    if(verdict.margin.has_value()) {
      worst.x = verdict.offset;
      worst.x_unit = "Hz";
    } else {
      worst.reason = "no verdict";
    }
  }
  auto const *const jitter = find_row(input.previous, "jitter_deg");
  integrate_jitter(out, noise, spec, rbw, jitter != nullptr && jitter->value.has_value() ? std::optional{jitter->bound == Bound::max} : std::nullopt);
}

std::vector<std::pair<double, std::optional<double>>> noise_offsets(MeasurementSpec const &spec) {
  std::vector<std::pair<double, std::optional<double>>> out;
  for(auto const &entry : spec.fields.value("offsets", nlohmann::json::array())) {
    auto const limit = entry.find("limit");
    out.emplace_back(entry.value("offset", 0.0), limit != entry.end() && limit->is_number() ? std::optional{limit->get<double>()} : std::nullopt);
  }
  if(out.empty()) {
    for(double const offset : default_offsets) {
      out.emplace_back(offset, std::nullopt);
    }
  }
  return out;
}

void run_sem(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  if(!out.unit.starts_with("dB") || prepared.x.size() < 2) {
    out.warnings.emplace_back("the mask needs a trace in a dB unit");
    return;
  }
  out.unit = "dB";
  Interval const window{.from = number_of_field(spec, "start"), .to = number_of_field(spec, "stop")};
  bool const to_peak = choice_of_field(spec, "reference") == "peak";
  Integrated const trace{prepared, {.integration = 0, .noise = prepared.noise_bandwidth}};
  double const channel = trace.between(window);
  out.art.bands.push_back(window);
  if(!std::isfinite(channel)) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  bool const whole = window_covered(out, swept_of(prepared), window);
  row_of(out, "reference").x = (window.from + window.to) / 2;
  row_of(out, "reference").value = to_peak ? peak_reference(trace, window) : channel;
  std::size_t place = 0;
  for(Limit const &segment : limits_of(spec, "segments")) {
    // At or below the noise bandwidth a point is read as it is.
    double const wanted = segment.bandwidth.value_or(0);
    Integrated const levels{prepared, {.integration = wanted > prepared.noise_bandwidth ? wanted : 0, .noise = prepared.noise_bandwidth}};
    Anchor const anchor{
        .centre = (window.from + window.to) / 2, .width = window.width(), .reference = to_peak ? peak_reference(levels, window) : channel};
    Row &row = row_of(out, std::format("segment{}", ++place));
    warn_narrow(out, segment, input.prov.rbw.value_or(0), std::format("segment {}", place));
    std::size_t const pieces = out.art.limits.size();
    judge_segment(out, input.previous.art, row, levels, segment, anchor);
    // A reference read low makes every dBc margin wrong, a failure too.
    if(segment.unit == "dBc" && !whole) {
      row.margin.reset();
      row.partial = true;
      row.reason = "window partly outside span";
      for(LimitSegment &piece : out.art.limits | std::views::drop(pieces)) {
        piece.margin.reset();
        piece.state.reset();
      }
    } else if(row.margin.has_value()) {
      out.value = std::min(out.value.value_or(*row.margin), *row.margin);
    }
  }
}

void run_spurious(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  if(!out.unit.starts_with("dB")) {
    out.warnings.emplace_back("the limits need a trace in a dB unit");
    return;
  }
  out.unit = "dB";
  double const rbw = input.prov.rbw.value_or(0);
  auto const given = optional_field(spec, "carrier");
  Search search{.input = input,
                .ranges = limits_of(spec, "ranges"),
                .carrier = carrier_of(prepared, given, rbw),
                .width = number_of_field(spec, "width"),
                .margin = number_of_field(spec, "margin")};
  search.bandwidth = prepared.noise_bandwidth;
  search.carrier_x = search.carrier.has_value() ? search.carrier->x : given.value_or(0);
  constexpr double excluded_widths = 2.5; // ITU-R SM.329: where the spurious domain begins
  search.exclude = optional_field(spec, "exclude").value_or(excluded_widths * search.width);
  if(search.carrier.has_value()) {
    row_of(out, "carrier").x = search.carrier->x;
    row_of(out, "carrier").value = search.carrier->level;
  } else {
    row_of(out, "carrier").reason = "no carrier";
  }
  search.assign_owners();
  std::vector<Point> const before = placed_before(input.previous, "spur");
  std::vector<Spur> spurs;
  std::vector<std::vector<double>> levels;
  levels.reserve(search.ranges.size());
  for(std::size_t index = 0; index < search.ranges.size(); ++index) {
    warn_narrow(out, search.ranges[index], rbw, std::format("range {}", index + 1));
    levels.push_back(levels_of(search, search.ranges[index]));
    search_range(spurs, search, index, levels.back(), before);
  }
  std::ranges::sort(spurs, {}, &Spur::margin);
  if(!spurs.empty()) {
    out.value = spurs.front().margin;
  }
  keep_order(spurs, before, std::max(2 * spacing_of(prepared), rbw), [](Spur const &spur) { return -spur.margin; });
  for(std::size_t index = 0; index < search.ranges.size(); ++index) {
    report_range(out, search, index, levels[index], spurs);
  }
  list_spurs(out, spurs, static_cast<std::size_t>(number_of_field(spec, "peaks")));
  if(!out.value.has_value()) {
    out.reason = "no spurs";
  }
}

} // namespace rfbench::measure
