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

#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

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

struct Extent {
  double low = 0;
  double high = 0;
};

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
    double const bend = left - (2 * out.level) + right;
    if(std::isfinite(bend) && bend < 0) {
      double const shift = (left - right) / (2 * bend);
      out.x += shift * (prepared.x[top + 1] - prepared.x[top]);
      out.level -= (left - right) * shift / 4;
    }
  }
  return out;
}

/** Of the point nearest the middle when none is in the extent. */
std::optional<std::pair<double, std::size_t>> mean_power(Prepared const &prepared, Extent extent) RFBENCH_PRE(extent.low <= extent.high) {
  double const middle = (extent.low + extent.high) / 2;
  if(middle < prepared.x_min || middle > prepared.x_max) {
    return std::nullopt;
  }
  double sum = 0;
  std::size_t count = 0;
  auto const from = std::ranges::lower_bound(prepared.x, extent.low);
  for(auto at_point = static_cast<std::size_t>(from - prepared.x.begin()); at_point < prepared.x.size() && prepared.x[at_point] <= extent.high;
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
  auto const found = std::ranges::find(previous.noise_points, offset, &PhaseNoisePoint::offset);
  return found != previous.noise_points.end() && found->level.has_value() ? std::optional{found->at_most} : std::nullopt;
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
  [[nodiscard]] std::optional<std::pair<double, std::size_t>> sidebands(Extent offsets) const {
    auto const upper = mean_power(*prepared, {.low = carrier.x + offsets.low, .high = carrier.x + offsets.high});
    auto const lower = mean_power(*prepared, {.low = carrier.x - offsets.high, .high = carrier.x - offsets.low});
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
    return (10.0 * std::log10(mean.first)) - (10.0 * std::log10(bandwidth)) + own - carrier.level;
  }
};

/** The lower of the mean powers of the span's two outer tenths. */
double floor_of(Prepared const &prepared) {
  double const width = (prepared.x_max - prepared.x_min) * floor_share;
  auto const left = mean_power(prepared, {.low = prepared.x_min, .high = prepared.x_min + width});
  auto const right = mean_power(prepared, {.low = prepared.x_max - width, .high = prepared.x_max});
  return std::min(left.value_or(std::pair{0.0, std::size_t{0}}).first, right.value_or(std::pair{0.0, std::size_t{0}}).first);
}

double spacing_of(Prepared const &prepared) { return (prepared.x_max - prepared.x_min) / static_cast<double>(prepared.x.size() - 1); }

void integrate_jitter(MeasurementResult &out, PhaseNoise const &noise, MeasurementSpec const &spec, double rbw, std::optional<bool> was) {
  Prepared const &prepared = *noise.prepared;
  double const above = prepared.x_max - noise.carrier.x;
  double const below = noise.carrier.x - prepared.x_min;
  double const nearest = nearest_rbws * rbw;
  // The farthest offset both sides cover; a carrier at the span's edge leaves one side.
  double const covered = std::min(above, below) > nearest ? std::min(above, below) : std::max(above, below);
  double const from = spec.int_start.value_or(nearest);
  double const upto = spec.int_stop.value_or(covered);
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
  out.int_start = from;
  out.int_stop = upto;
  out.jitter_deg = radians * degrees_per_radian;
  if(noise.carrier.x > 0) {
    out.jitter_s = radians / (2 * std::numbers::pi * noise.carrier.x);
  }
  out.jitter_at_most = in_floor(mean, noise.floor, was);
}

// The limited offsets, ascending, each once with its strictest limit.
using LimitLine = std::vector<std::pair<double, double>>;

LimitLine limit_line(std::vector<PhaseNoisePoint> const &points) {
  LimitLine line;
  for(PhaseNoisePoint const &point : points) {
    if(point.limit.has_value()) {
      line.emplace_back(point.offset, *point.limit);
    }
  }
  std::ranges::sort(line);
  auto const rest = std::ranges::unique(line, {}, &std::pair<double, double>::first);
  line.erase(rest.begin(), rest.end());
  return line;
}

/** Linear in dB over log f, nullopt outside. */
std::optional<double> limit_at(LimitLine const &line, double offset) {
  auto const above = std::ranges::lower_bound(line, offset, {}, &std::pair<double, double>::first);
  if(above == line.end() || (above == line.begin() && offset < above->first)) {
    return std::nullopt;
  }
  if(above->first == offset) {
    return above->second;
  }
  auto const below = std::prev(above);
  return std::lerp(below->second, above->second, std::log(offset / below->first) / std::log(above->first / below->first));
}

/** Above the limit it fails, unless the level is only an upper bound. */
std::optional<bool> judged(double margin, bool at_most) {
  if(margin >= 0) {
    return true;
  }
  return at_most ? std::nullopt : std::optional{false};
}

struct Judged {
  double offset = 0;
  double margin = 0;                         // limit - level, dB
  std::optional<bool> passed = std::nullopt; // nullopt: the level decides nothing
};

struct Verdict {
  bool failed = false;
  bool open = false; // a limit no value decides

  void take(MeasurementResult &out, Judged const &judged) {
    if(!judged.passed.has_value()) {
      open = true;
      return;
    }
    failed = failed || !*judged.passed;
    if(!out.worst_margin.has_value() || judged.margin < *out.worst_margin) {
      out.worst_margin = judged.margin;
      out.worst_offset = judged.offset;
    }
  }

  [[nodiscard]] std::optional<bool> overall() const {
    if(failed) {
      return false;
    }
    return open ? std::nullopt : std::optional{true};
  }
};

/** RBW times the ENBW ratio */
double noise_bandwidth_of(MeasurementResult &out, Provenance const &prov) {
  if(!prov.enbw_ratio.has_value()) {
    out.warnings.emplace_back("no ENBW ratio, using 1");
  }
  return prov.rbw.value_or(0) * prov.enbw_ratio.value_or(1.0);
}

// Hz: the one asked for and the one a point's level is in.
struct Bandwidths {
  double integration = 0; // 0: the points as read
  double noise = 0;
};

struct Integrated {
  Prepared const *prepared = nullptr;
  double half = 0;  // half the integration bandwidth, x unit
  double scale = 0; // spacing over noise bandwidth
  std::vector<double> running;

  Integrated(Prepared const &trace, Bandwidths widths)
      : prepared{&trace}, half{widths.integration / 2}, scale{spacing_of(trace) / widths.noise}, running(trace.x.size() + 1, 0.0) {
    for(std::size_t point = 0; point < trace.x.size(); ++point) {
      running[point + 1] = running[point] + trace.power[point];
    }
  }

  /** dB scale of the unit */
  [[nodiscard]] double between(Extent extent) const RFBENCH_PRE(extent.low <= extent.high) {
    auto const from = std::ranges::lower_bound(prepared->x, extent.low) - prepared->x.begin();
    auto const past = std::ranges::upper_bound(prepared->x, extent.high) - prepared->x.begin();
    return 10.0 * std::log10((running[static_cast<std::size_t>(past)] - running[static_cast<std::size_t>(from)]) * scale);
  }

  /** As read with a bandwidth of 0, else the power in the bandwidth around it. */
  [[nodiscard]] double at(std::size_t point) const RFBENCH_PRE(point < prepared->x.size()) {
    double const x_value = prepared->x[point];
    return half > 0 ? between({.low = x_value - half, .high = x_value + half}) : prepared->level[point];
  }
};

/** The reference of "peak". */
double peak_reference(Integrated const &levels, MeasurementSpec const &spec) {
  double best = -std::numeric_limits<double>::infinity();
  for(std::size_t point = 0; point < levels.prepared->x.size(); ++point) {
    if(levels.prepared->x[point] >= spec.start && levels.prepared->x[point] <= spec.stop) {
      best = std::max(best, levels.at(point));
    }
  }
  return best;
}

// What a mask's offsets and dBc limits are against.
struct Anchor {
  double centre = 0; // the carrier window's middle, x unit
  double reference = 0;
};

SemSegmentResult segment_result(Integrated const &levels, SemSegment const &segment, Anchor anchor) {
  double const centre = anchor.centre;
  SemSegmentResult out;
  double limit = std::numeric_limits<double>::infinity();
  if(segment.dbm.has_value()) {
    limit = *segment.dbm;
  }
  if(segment.dbc.has_value()) {
    limit = std::min(limit, anchor.reference + *segment.dbc);
  }
  out.limit = limit;
  Prepared const &prepared = *levels.prepared;
  bool partly = false;
  bool const narrow = segment.stop - segment.start < segment.ibw;
  for(auto const &[name, sign] : {std::pair{"lower", -1.0}, std::pair{"upper", 1.0}}) {
    if(segment.side != "both" && segment.side != name) {
      continue;
    }
    double const low = sign > 0 ? centre + segment.start : centre - segment.stop;
    double const high = sign > 0 ? centre + segment.stop : centre - segment.start;
    partly = partly || low < prepared.x_min || high > prepared.x_max;
    // The bandwidth's window stays inside the segment and the span.
    double const first = std::max(low, prepared.x_min) + levels.half;
    double const last = std::min(high, prepared.x_max) - levels.half;
    for(std::size_t point = 0; point < prepared.x.size(); ++point) {
      if(prepared.x[point] < first || prepared.x[point] > last) {
        continue;
      }
      double const level = levels.at(point);
      if(!out.margin.has_value() || limit - level < *out.margin) {
        out.x = prepared.x[point];
        out.level = level;
        out.margin = limit - level;
      }
    }
  }
  if(!out.margin.has_value()) {
    out.reason = narrow ? "narrower than its bandwidth" : "outside span";
    return out;
  }
  if(partly) {
    out.reason = "partly outside span";
  }
  // A part that was not seen can fail, so only a failure is a verdict there.
  if(*out.margin < 0) {
    out.passed = false;
  } else if(!partly) {
    out.passed = true;
  }
  return out;
}

/** False with any failure, true when all passed, none otherwise. */
std::optional<bool> overall(std::vector<SemSegmentResult> const &segments) {
  if(std::ranges::any_of(segments, [](auto const &segment) { return segment.passed.has_value() && !*segment.passed; })) {
    return false;
  }
  if(std::ranges::all_of(segments, [](auto const &segment) { return segment.passed.value_or(false); })) {
    return true;
  }
  return std::nullopt;
}

/** 0 for none. */
std::uint32_t harmonic_of(double frequency, Carrier const &carrier, double tolerance) {
  if(!(carrier.x > 0)) {
    return 0;
  }
  double const multiple = std::round(frequency / carrier.x);
  bool const near = multiple >= min_harmonics && std::abs(frequency - (multiple * carrier.x)) <= tolerance;
  return near ? static_cast<std::uint32_t>(multiple) : 0;
}

} // namespace

void run_phase_noise(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, TraceMode mode, MeasurementSpec const &spec,
                     MeasurementResult const &previous) {
  out.unit = "dBc/Hz";
  double const rbw = prov.rbw.value_or(0);
  if(prepared.x.size() < 2) {
    out.warnings.emplace_back("the channel holds too few points");
    return;
  }
  auto const carrier = carrier_of(prepared, spec.carrier, rbw);
  if(!carrier.has_value()) {
    out.warnings.emplace_back("no carrier");
    return;
  }
  out.fundamental_x = carrier->x;
  out.carrier = from_db(carrier->level, prepared.scale);
  if(spacing_of(prepared) > spacing_slack * rbw) {
    out.warnings.emplace_back("point spacing above RBW: the carrier may read low");
  }
  auto const correction = noise_correction(prov, mode, out.warnings);
  if(!correction.has_value()) {
    return;
  }
  PhaseNoise const noise{.prepared = &prepared,
                         .carrier = *carrier,
                         .bandwidth = noise_bandwidth_of(out, prov),
                         .correction = *correction,
                         .single = prov.detector == "sample" && mode != TraceMode::average,
                         .better = spec.sides == "better",
                         .floor = floor_of(prepared)};
  std::vector<double> const offsets = spec.offsets.empty() ? std::vector<double>{default_offsets.begin(), default_offsets.end()} : spec.offsets;
  Verdict verdict;
  for(auto const [index, offset] : enumerate(offsets)) {
    PhaseNoisePoint point{.offset = offset};
    if(static_cast<std::size_t>(index) < spec.offset_limits.size()) {
      point.limit = spec.offset_limits[static_cast<std::size_t>(index)];
    }
    auto const mean = noise.sidebands({.low = offset * (1 - offset_window), .high = offset * (1 + offset_window)});
    if(offset < nearest_rbws * rbw) {
      point.reason = "below 3 RBW";
    } else if(!mean.has_value()) {
      point.reason = "outside span";
    } else {
      point.level = noise.dbc_per_hz(*mean);
      point.at_most = in_floor(mean->first, noise.floor, was_at_most(previous, offset));
      if(!out.value.has_value()) {
        out.value = point.level;
      }
    }
    if(point.limit.has_value() && point.level.has_value()) {
      point.margin = *point.limit - *point.level;
      point.passed = judged(*point.margin, point.at_most);
      verdict.take(out, {.offset = offset, .margin = *point.margin, .passed = point.passed});
    } else if(point.limit.has_value()) {
      verdict.open = true;
    }
    out.noise_points.push_back(std::move(point));
  }
  double const farthest = std::max(prepared.x_max - carrier->x, carrier->x - prepared.x_min);
  double const nearest = nearest_rbws * rbw;
  auto const steps = farthest > nearest ? static_cast<int>(std::ceil(std::log10(farthest / nearest) * curve_per_decade)) : 0;
  LimitLine const line = limit_line(out.noise_points);
  for(int step = 0; step < steps; ++step) {
    Extent const bin{.low = nearest * std::pow(10.0, step / curve_per_decade),
                     .high = std::min(nearest * std::pow(10.0, (step + 1) / curve_per_decade), farthest)};
    if(auto const mean = noise.sidebands(bin); mean.has_value()) {
      PeakEntry const step_point{.x = std::sqrt(bin.low * bin.high), .y = noise.dbc_per_hz(*mean)};
      out.curve.push_back(step_point);
      if(auto const limit = limit_at(line, step_point.x); limit.has_value()) {
        double const margin = *limit - step_point.y;
        verdict.take(out, {.offset = step_point.x, .margin = margin, .passed = judged(margin, mean->first <= 2 * noise.floor)});
      }
    }
  }
  if(!line.empty()) {
    out.passed = verdict.overall();
  }
  integrate_jitter(out, noise, spec, rbw, previous.jitter_deg.has_value() ? std::optional{previous.jitter_at_most} : std::nullopt);
}

void run_sem(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, MeasurementSpec const &spec) {
  if(!out.unit.starts_with("dB") || prepared.x.size() < 2) {
    out.warnings.emplace_back("the mask needs a trace in a dB unit");
    return;
  }
  out.unit = "dB";
  double const bandwidth = noise_bandwidth_of(out, prov);
  double const centre = (spec.start + spec.stop) / 2;
  bool const to_peak = spec.reference == "peak";
  Integrated const trace{prepared, {.integration = 0, .noise = bandwidth}};
  double const channel = trace.between({.low = spec.start, .high = spec.stop});
  if(!std::isfinite(channel)) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.fundamental_x = centre;
  out.carrier = to_peak ? peak_reference(trace, spec) : channel;
  for(SemSegment const &segment : spec.segments) {
    // At or below the noise bandwidth a point is read as it is.
    Integrated const levels{prepared, {.integration = segment.ibw > bandwidth ? segment.ibw : 0, .noise = bandwidth}};
    double const reference = to_peak ? peak_reference(levels, spec) : channel;
    out.segments.push_back(segment_result(levels, segment, {.centre = centre, .reference = reference}));
    auto const &margin = out.segments.back().margin;
    if(margin.has_value() && (!out.value.has_value() || *margin < out.value.value_or(0))) {
      out.value = margin;
    }
  }
  out.passed = overall(out.segments);
}

void run_spurious(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, MeasurementSpec const &spec, double excursion,
                  MeasurementResult const &previous) {
  if(!out.unit.starts_with("dB")) {
    out.warnings.emplace_back("the limits need a trace in a dB unit");
    return;
  }
  out.unit = "dB";
  double const rbw = prov.rbw.value_or(0);
  auto const carrier = carrier_of(prepared, spec.carrier, rbw);
  double const carrier_x = carrier.has_value() ? carrier->x : spec.carrier.value_or(0);
  out.fundamental_x = carrier_x;
  bool covered = true;
  for(auto [index, range] : enumerate(spec.ranges)) {
    bool const outside = range.stop < prepared.x_min || range.start > prepared.x_max;
    if(outside || range.start < prepared.x_min || range.stop > prepared.x_max) {
      out.warnings.emplace_back(std::format("range {} is {}outside span", index + 1, outside ? "" : "partly "));
      covered = false;
    }
  }
  double const near = std::max(2 * spacing_of(prepared), rbw);
  std::vector<bool> taken(previous.spurs.size());
  for(Peak const &peak : peaks_of(prepared.level)) {
    double const at_x = prepared.x[(peak.first + peak.last) / 2];
    bool const held = take(previous.spurs, taken, at_x, near);
    auto const range =
        std::ranges::find_if(spec.ranges, [at_x](SpurRange const &candidate) { return at_x >= candidate.start && at_x <= candidate.stop; });
    if(range == spec.ranges.end() || !(peak.level > range->limit - spec.margin - (held ? hold_db : 0)) ||
       (spec.exclude > 0 && std::abs(at_x - carrier_x) <= spec.exclude) ||
       !stands_out(prepared.level, peak, std::max(excursion - (held ? hold_db : 0), 0.0))) {
      continue;
    }
    out.spurs.push_back(Spur{.x = at_x,
                             .level = peak.level,
                             .limit = range->limit,
                             .margin = range->limit - peak.level,
                             .range = static_cast<std::uint32_t>(range - spec.ranges.begin()) + 1,
                             .harmonic = harmonic_of(at_x, {.x = carrier_x}, std::max(spec.window, rbw))});
  }
  std::ranges::sort(out.spurs, {}, &Spur::margin);
  out.found = static_cast<std::uint32_t>(out.spurs.size());
  if(!out.spurs.empty()) {
    out.value = out.spurs.front().margin;
  }
  keep_order(out.spurs, previous.spurs, near, [](Spur const &spur) { return -spur.margin; });
  if(out.value.value_or(0) < 0) {
    out.passed = false;
  } else if(covered) {
    out.passed = true;
  }
  if(out.spurs.size() > spec.peaks) {
    out.spurs.resize(spec.peaks);
  }
}

} // namespace rfbench::measure
