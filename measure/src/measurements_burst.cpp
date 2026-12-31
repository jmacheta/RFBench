#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::string_view zero_span_caveat = "rise and fall are limited by the RBW";
constexpr std::string_view spacing_caveat = "rise and fall are limited by the point spacing";

// Peaks of noise: so few points long, and no higher over the rest.
constexpr double noise_run_points = 3;
constexpr double noise_ratio = 16; // 12 dB

// The first burst's 10 % and 90 % points.
struct BurstEdges {
  std::vector<Point> rise;
  std::vector<Point> fall;
};

// The first complete burst and how far its edges may be searched.
struct BurstSpan {
  std::size_t first = 0;
  std::size_t last = 0; // the last point over the threshold
  std::size_t gap_start = 0;
  std::size_t fall_bound = 0;
};

/** Linear between the two points. */
double power_crossing(Prepared const &prepared, std::size_t i_below, std::size_t i_above, double target)
    RFBENCH_PRE(i_below < prepared.power.size() && i_above < prepared.power.size()) {
  double const below = prepared.power[i_below];
  double const above = prepared.power[i_above];
  if(above == below) {
    return prepared.x[i_above];
  }
  double const fraction = (target - below) / (above - below);
  return prepared.x[i_below] + (fraction * (prepared.x[i_above] - prepared.x[i_below]));
}

/** Scans down from `first` within the gap before the burst, and up otherwise; it never reaches an earlier burst. */
std::optional<double> rise_ten_x(Prepared const &prepared, std::size_t first, std::size_t gap_start, std::size_t last, double t10)
    RFBENCH_PRE(gap_start <= first && first <= last && last < prepared.power.size()) {
  if(prepared.power[first] < t10) {
    for(std::size_t i = first + 1; i <= last; ++i) {
      if(prepared.power[i] >= t10) {
        return power_crossing(prepared, i - 1, i, t10);
      }
    }
    return std::nullopt;
  }
  for(std::size_t j = first; j-- > gap_start;) {
    if(prepared.power[j] < t10) {
      return power_crossing(prepared, j, j + 1, t10);
    }
  }
  return std::nullopt;
}

/** nullopt when the rise holds no point at or above `t90`. */
std::optional<double> rise_ninety_x(Prepared const &prepared, std::size_t first, std::size_t last, double t90) {
  for(std::size_t j = first; j <= last; ++j) {
    if(prepared.power[j] >= t90) {
      return j > 0 ? std::optional<double>{power_crossing(prepared, j - 1, j, t90)} : std::nullopt;
    }
  }
  return std::nullopt;
}

/** 100 % is the mean of the middle half of the burst: slow edges are not part of its top. */
std::optional<BurstEdges> burst_edges(Prepared const &prepared, BurstSpan const &burst, double off_power) {
  auto const [first, last, gap_start, fall_bound] = burst;
  BurstEdges edges;
  double on_sum = 0;
  std::size_t const edge = (last - first + 1) / 4;
  for(std::size_t i = first + edge; i <= last - edge; ++i) {
    on_sum += prepared.power[i];
  }
  double const step = (on_sum / static_cast<double>(last - first + 1 - (2 * edge))) - off_power;
  if(step <= 0) {
    return std::nullopt;
  }
  double const t10 = off_power + (0.1 * step);
  double const t90 = off_power + (0.9 * step);
  std::optional<double> const t10_x = rise_ten_x(prepared, first, gap_start, last, t10);
  std::optional<double> const t90_x = rise_ninety_x(prepared, first, last, t90);
  if(t10_x.has_value()) {
    edges.rise.push_back(Point{.x = t10_x.value(), .y = from_power(t10, prepared.scale)});
  }
  if(t90_x.has_value()) {
    edges.rise.push_back(Point{.x = t90_x.value(), .y = from_power(t90, prepared.scale)});
  }
  // When the burst's last on-point already sits below the 90 % point the crossing is searched backwards inside the burst, never past it.
  std::optional<std::size_t> f90_at;
  if(prepared.power[last] < t90) {
    for(std::size_t j = last; j-- > first;) {
      if(prepared.power[j] >= t90) {
        f90_at = j + 1;
        break;
      }
    }
  } else {
    for(std::size_t j = last + 1; j <= fall_bound; ++j) {
      if(prepared.power[j] < t90) {
        f90_at = j;
        break;
      }
    }
  }
  if(!f90_at.has_value()) {
    return edges;
  }
  double const f90_x = power_crossing(prepared, f90_at.value(), f90_at.value() - 1, t90);
  edges.fall.push_back(Point{.x = f90_x, .y = from_power(t90, prepared.scale)});
  for(std::size_t k = f90_at.value(); k <= fall_bound; ++k) {
    if(prepared.power[k] < t10) {
      edges.fall.push_back(Point{.x = power_crossing(prepared, k, k - 1, t10), .y = from_power(t10, prepared.scale)});
      break;
    }
  }
  return edges;
}

/** A time needs both crossings of its edge. */
void write_edge_times(MeasurementResult &out, BurstEdges const &edges) {
  if(edges.rise.size() == 2) {
    row_of(out, "rise").value = edges.rise[1].x - edges.rise[0].x;
  } else {
    out.warnings.emplace_back("the first burst's rise is not inside the window");
  }
  if(edges.fall.size() == 2) {
    row_of(out, "fall").value = edges.fall[1].x - edges.fall[0].x;
  } else {
    out.warnings.emplace_back("the first burst's fall is not inside the window");
  }
}

/** The points between the 10 % and 90 % crossings of each edge are ramp, not off level. */
std::optional<std::pair<double, std::size_t>> off_level_excluding_ramps(Prepared const &prepared, std::vector<std::size_t> const &off_points,
                                                                        BurstEdges const &edges) {
  double sum = 0;
  std::size_t count = 0;
  for(std::size_t const point : off_points) {
    double const time = prepared.x[point];
    bool const in_rise = edges.rise.size() == 2 && time > edges.rise[0].x && time < edges.rise[1].x;
    bool const in_fall = edges.fall.size() == 2 && time > edges.fall[0].x && time < edges.fall[1].x;
    if(!in_rise && !in_fall) {
      sum += prepared.power[point];
      ++count;
    }
  }
  if(count == 0) {
    return std::nullopt;
  }
  return std::pair<double, std::size_t>{sum / static_cast<double>(count), count};
}

struct ThresholdSplit {
  std::vector<std::pair<std::size_t, std::size_t>> periods;
  std::vector<std::pair<std::size_t, std::size_t>> complete;
  std::vector<std::size_t> complete_at;
  std::vector<std::size_t> off_points;
  double on_sum = 0;
  double off_sum = 0;
  std::size_t on_count = 0;
};

/** One point below the threshold minus 1 dB closes a period; one that touches a window edge is not complete. */
ThresholdSplit split_at_threshold(Prepared const &prepared, double threshold_power) {
  ThresholdSplit split;
  std::optional<std::size_t> run_start;
  // The 1 dB hold keeps ripple near the threshold from splitting one burst.
  double const hold_power = threshold_power * std::pow(10.0, -0.1);
  std::size_t const point_count = prepared.power.size();
  for(std::size_t i = 0; i < point_count; ++i) {
    if(!run_start.has_value()) {
      if(prepared.power[i] >= threshold_power) {
        run_start = i;
        split.on_sum += prepared.power[i];
        ++split.on_count;
      } else {
        split.off_points.push_back(i);
      }
      continue;
    }
    if(prepared.power[i] >= threshold_power) {
      split.on_sum += prepared.power[i];
      ++split.on_count;
    } else if(prepared.power[i] < hold_power) {
      split.periods.emplace_back(*run_start, i - 1);
      run_start.reset();
      split.off_points.push_back(i);
    }
  }
  if(run_start.has_value()) {
    split.periods.emplace_back(*run_start, point_count - 1);
  }
  // A burst touching the window's edge is cut: its width and its place in the train are not observable.
  for(std::size_t k = 0; k < split.periods.size(); ++k) {
    auto const [start, end] = split.periods[k];
    if(start > 0 && end + 1 < point_count) {
      split.complete.emplace_back(start, end);
      split.complete_at.push_back(k);
    }
  }
  for(std::size_t const point : split.off_points) {
    split.off_sum += prepared.power[point];
  }
  RFBENCH_ASSERT(split.complete.size() == split.complete_at.size() && split.complete.size() <= split.periods.size());
  RFBENCH_ASSERT(split.periods.empty() == (split.on_count == 0));
  return split;
}

/** The last point of the burst at or above the threshold. */
std::size_t last_on_of(Prepared const &prepared, std::size_t last, double threshold_power) {
  while(prepared.power[last] < threshold_power) {
    --last;
  }
  return last;
}

/** Between the threshold crossings: the right one sits after the last on-point, so a point at the burst's end cannot extrapolate it. */
double burst_width(Prepared const &prepared, std::pair<std::size_t, std::size_t> const &burst, double threshold_power) {
  std::size_t const last_on = last_on_of(prepared, burst.second, threshold_power);
  return power_crossing(prepared, last_on + 1, last_on, threshold_power) - power_crossing(prepared, burst.first - 1, burst.first, threshold_power);
}

/** % of the time on over the whole periods: the bursts but the last. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the threshold and the period, a power and a time
double duty_cycle_of(Prepared const &prepared, ThresholdSplit const &split, double threshold_power, double period)
    RFBENCH_PRE(split.complete.size() >= 2 && period > 0) {
  double on_time = 0;
  for(auto const &burst : split.complete | std::views::take(split.complete.size() - 1)) {
    on_time += burst_width(prepared, burst, threshold_power);
  }
  return 100.0 * on_time / static_cast<double>(split.complete.size() - 1) / period;
}

/** Of the points below the threshold: ramps do not move it. */
double median_power(Prepared const &prepared, std::vector<std::size_t> const &points) RFBENCH_PRE(!points.empty()) {
  std::vector<double> power;
  power.reserve(points.size());
  for(std::size_t const point : points) {
    power.push_back(prepared.power[point]);
  }
  auto const middle = power.begin() + static_cast<std::ptrdiff_t>(power.size() / 2);
  std::ranges::nth_element(power, middle);
  return *middle;
}

} // namespace

void run_burst(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  double const down_db = number_of_field(spec, "db");
  std::size_t const point_count = prepared.power.size();
  // Linear power: the absolute level when given, else `db` dB below the peak.
  double const peak_power = *std::ranges::max_element(prepared.power);
  auto const given = optional_field(spec, "threshold");
  double const threshold_power = given.has_value() ? to_power(*given, prepared.scale) : peak_power * std::pow(10.0, -down_db / 10.0);
  double const threshold = from_power(threshold_power, prepared.scale);
  row_of(out, "threshold").value = threshold;
  out.art.levels.push_back(threshold);
  ThresholdSplit const split = split_at_threshold(prepared, threshold_power);
  if(split.periods.empty() || split.off_points.empty()) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  double off_power = split.off_sum / static_cast<double>(split.off_points.size());
  std::size_t off_adj_count = 0;
  double width = 0;
  std::optional<BurstEdges> measured;
  if(!split.complete.empty()) {
    auto const [first, last] = split.complete.front();
    std::size_t const gap_start = split.complete_at.front() > 0 ? split.periods[split.complete_at.front() - 1].second + 1 : 0;
    std::size_t const fall_bound = split.complete.size() > 1 ? split.complete[1].first - 1 : point_count - 1;
    std::size_t const last_on = last_on_of(prepared, last, threshold_power);
    width = burst_width(prepared, split.complete.front(), threshold_power);
    measured = burst_edges(prepared, {.first = first, .last = last_on, .gap_start = gap_start, .fall_bound = fall_bound},
                           median_power(prepared, split.off_points));
    if(auto const adjusted = off_level_excluding_ramps(prepared, split.off_points, measured.value_or(BurstEdges{})); adjusted.has_value()) {
      off_power = adjusted->first;
      off_adj_count = adjusted->second;
    }
  }
  // Less than `db` above the off level is a reason, never bursts of noise.
  double const on_power = split.on_sum / static_cast<double>(split.on_count);
  bool const short_runs = static_cast<double>(split.on_count) < noise_run_points * static_cast<double>(split.periods.size());
  if(on_power < off_power * std::pow(10.0, down_db / 10.0) || (short_runs && on_power < noise_ratio * off_power)) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  // Only now: a refusal shows no edge of what is no burst.
  if(measured.has_value()) {
    write_edge_times(out, *measured);
  }
  BurstEdges const edges = measured.value_or(BurstEdges{});
  out.value = from_power(on_power, prepared.scale);
  for(auto const &[start, end] : split.periods) {
    out.art.bands.push_back({.from = prepared.x[start], .to = prepared.x[end]});
  }
  for(auto const &points : {edges.rise, edges.fall}) {
    for(Point const &point : points) {
      out.art.marks.push_back({.x = point.x, .y = point.y});
    }
  }
  if(off_adj_count > 0) {
    row_of(out, "off_level").value = from_power(off_power, prepared.scale);
  }
  if(split.complete.empty()) {
    out.warnings.emplace_back("the bursts touch the window's edge");
    return;
  }
  row_of(out, "width").value = width;
  if(split.complete.size() < 2) {
    out.warnings.emplace_back("needs two bursts");
  } else {
    auto const begins = [&](std::size_t first) { return power_crossing(prepared, first - 1, first, threshold_power); };
    double const period =
        (begins(split.complete.back().first) - begins(split.complete.front().first)) / static_cast<double>(split.complete.size() - 1);
    row_of(out, "period").value = period;
    row_of(out, "frequency").value = 1.0 / period;
    row_of(out, "duty_cycle").value = duty_cycle_of(prepared, split, threshold_power, period);
  }
  // The reasons come first.
  auto const an_edge_under = [&out](double limit) {
    return row_of(out, "rise").value.value_or(limit) < limit || row_of(out, "fall").value.value_or(limit) < limit;
  };
  double const least_by_rbw = input.prov.rbw.has_value() ? 1.0 / *input.prov.rbw : 0;
  double const least_by_spacing = 2 * (prepared.x[1] - prepared.x[0]); // a step reads as 0.8 of a spacing
  if(an_edge_under(std::max(least_by_rbw, least_by_spacing))) {
    out.warnings.emplace_back(least_by_rbw > least_by_spacing ? zero_span_caveat : spacing_caveat);
  }
}

void run_gate(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Interval const gate = reads_gate(spec, input).front();
  out.art.lines = {gate.from, gate.to};
  out.art.bands.push_back(gate);
  double gate_sum = 0;
  std::size_t gate_count = 0;
  std::optional<double> peak_level;
  std::optional<double> min_level;
  for(auto [index, time] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if(!gate.contains(time)) {
      continue;
    }
    gate_sum += prepared.power[point];
    ++gate_count;
    if(!peak_level.has_value() || prepared.level[point] > peak_level.value()) {
      peak_level = prepared.level[point];
    }
    if(!min_level.has_value() || prepared.level[point] < min_level.value()) {
      min_level = prepared.level[point];
    }
  }
  if(!peak_level.has_value() || !min_level.has_value()) {
    out.warnings.emplace_back("no points in the gate");
    return;
  }
  out.value = from_power(gate_sum / static_cast<double>(gate_count), prepared.scale);
  row_of(out, "peak").value = from_db(peak_level.value(), prepared.scale);
  row_of(out, "min").value = from_db(min_level.value(), prepared.scale);
}

void run_am(MeasurementResult &out, MeasurementSpec const & /*spec*/, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  out.unit = "%";
  std::vector<double> voltage;
  voltage.reserve(prepared.power.size());
  for(double const power : prepared.power) {
    voltage.push_back(std::sqrt(power));
  }
  auto const [vmin, vmax] = std::ranges::minmax(voltage);
  double const total = vmax + vmin;
  if(total <= 0) {
    out.warnings.emplace_back("the envelope is zero");
    return;
  }
  row_of(out, "vmax").value = from_power(vmax * vmax, prepared.scale);
  row_of(out, "vmin").value = from_power(vmin * vmin, prepared.scale);
  out.art.levels = {from_power(vmax * vmax, prepared.scale), from_power(vmin * vmin, prepared.scale)};
  out.value = 100.0 * (vmax - vmin) / total;
  // A crossing counts only after the envelope went below the mid level minus a tenth of its span.
  double const mid = total / 2;
  double const band = 0.1 * (vmax - vmin);
  std::vector<double> crossings;
  bool armed = false;
  for(std::size_t i = 1; i < voltage.size(); ++i) {
    if(voltage[i - 1] < mid - band) {
      armed = true;
    }
    if(armed && voltage[i - 1] < mid && voltage[i] >= mid) {
      double const crossing_x = prepared.x[i - 1] + (((mid - voltage[i - 1]) * (prepared.x[i] - prepared.x[i - 1])) / (voltage[i] - voltage[i - 1]));
      crossings.push_back(crossing_x);
      armed = false;
    }
  }
  if(crossings.size() < 2) {
    out.warnings.emplace_back("the envelope holds no two peaks");
    return;
  }
  double const period = (crossings.back() - crossings.front()) / static_cast<double>(crossings.size() - 1);
  row_of(out, "frequency").value = 1.0 / period;
}

} // namespace rfbench::measure
