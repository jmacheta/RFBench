// The zero-span measurements: burst, time gate and AM.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The caveat a burst result carries when its rise or fall is faster than about 1/RBW.
constexpr std::string_view zero_span_caveat = "the envelope is the level filtered by the RBW and read by the channel's detector;"
                                              " rise and fall faster than about 1/RBW are not resolved";

/**
 * The x where the linear power reaches `target` between two adjacent points, interpolated linearly — the 10 % and 90 %
 * points of a burst's rise and fall.
 *
 * @param prepared the prepared channel
 * @param i_below the point whose power is below the target
 * @param i_above the neighbouring point whose power is at or above the target
 * @param target the linear power to reach
 *
 * @return the x of the crossing
 */
double power_crossing(Prepared const &prepared, std::size_t i_below, std::size_t i_above, double target) {
  double const below = prepared.power[i_below];
  double const above = prepared.power[i_above];
  if(above == below) {
    return prepared.x[i_above];
  }
  double const fraction = (target - below) / (above - below);
  return prepared.x[i_below] + (fraction * (prepared.x[i_above] - prepared.x[i_below]));
}

/**
 * The rise's 10 % point: interpolated between the last point below `t10` and the first at or above it, scanning down
 * from `first` within the gap before the burst and up otherwise, never reaching an earlier burst.
 *
 * @param prepared the prepared channel
 * @param first the first on-point's index
 * @param gap_start the first index of the gap before the burst
 * @param last the last on-point's index
 * @param t10 the 10 % point in linear power
 *
 * @return the crossing's x, or nullopt when the rise holds no point below `t10`
 */
std::optional<double> rise_ten_x(Prepared const &prepared, std::size_t first, std::size_t gap_start, std::size_t last, double t10) {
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

/**
 * The rise's 90 % point: the first point at or above `t90` and the crossing before it, scanning up from `first`.
 *
 * @param prepared the prepared channel
 * @param first the first on-point's index
 * @param last the last on-point's index
 * @param t90 the 90 % point in linear power
 *
 * @return the crossing's x, or nullopt when the rise holds no point at or above `t90`
 */
std::optional<double> rise_ninety_x(Prepared const &prepared, std::size_t first, std::size_t last, double t90) {
  for(std::size_t j = first; j <= last; ++j) {
    if(prepared.power[j] >= t90) {
      return j > 0 ? std::optional<double>{power_crossing(prepared, j - 1, j, t90)} : std::nullopt;
    }
  }
  return std::nullopt;
}

/**
 * The first burst's rise and fall: the 10 % and 90 % points of the linear power step from the off level to the burst's
 * mean on-level power, interpolated between the points, and the rise and fall times between them; the fall is searched
 * from the burst's end — backwards inside it when its last on-point is already below the 90 % point — so ripple on the
 * top is not taken as the fall.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param first the first on-point's index of the first burst
 * @param last the last on-point's index of the first burst
 * @param gap_start the first index of the gap before the burst
 * @param fall_bound the last index searched for the fall, before the next burst
 * @param off_power the off level in linear power
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): gap_start and fall_bound name different indices; a wrapper type adds noise
void burst_edges(MeasurementResult &out, Prepared const &prepared, std::size_t first, std::size_t last, std::size_t gap_start, std::size_t fall_bound,
                 double off_power) {
  double on_sum = 0;
  for(std::size_t i = first; i <= last; ++i) {
    on_sum += prepared.power[i];
  }
  double const step = (on_sum / static_cast<double>(last - first + 1)) - off_power;
  if(step <= 0) {
    return;
  }
  double const t10 = off_power + (0.1 * step);
  double const t90 = off_power + (0.9 * step);
  std::optional<double> const t10_x = rise_ten_x(prepared, first, gap_start, last, t10);
  std::optional<double> const t90_x = rise_ninety_x(prepared, first, last, t90);
  if(t10_x.has_value()) {
    out.rise_points.push_back(BurstPoint{.x = t10_x.value(), .level = from_power(t10, prepared.scale)});
  }
  if(t90_x.has_value()) {
    out.rise_points.push_back(BurstPoint{.x = t90_x.value(), .level = from_power(t90, prepared.scale)});
  }
  if(t10_x.has_value() && t90_x.has_value()) {
    out.rise_time = t90_x.value() - t10_x.value();
  } else {
    out.warnings.emplace_back("the first burst's rise is not inside the window");
  }
  // The fall is searched from the burst's end onward; when the burst's last on-point already sits below the 90 %
  // point the crossing is searched backwards inside the burst, never past it.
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
    out.warnings.emplace_back("the first burst's fall is not inside the window");
    return;
  }
  double const f90_x = power_crossing(prepared, f90_at.value(), f90_at.value() - 1, t90);
  out.fall_points.push_back(BurstPoint{.x = f90_x, .level = from_power(t90, prepared.scale)});
  std::optional<double> f10_x;
  for(std::size_t k = f90_at.value(); k <= fall_bound; ++k) {
    if(prepared.power[k] < t10) {
      f10_x = power_crossing(prepared, k, k - 1, t10);
      out.fall_points.push_back(BurstPoint{.x = f10_x.value(), .level = from_power(t10, prepared.scale)});
      break;
    }
  }
  if(f10_x.has_value()) {
    out.fall_time = f10_x.value() - f90_x;
  } else {
    out.warnings.emplace_back("the first burst's fall is not inside the window");
  }
}

/**
 * The mean of the linear power over the off-points outside the rise and fall ramp intervals: the points between the 10
 * % and 90 % crossings of each edge are ramp, not off level.
 *
 * @param prepared the prepared channel
 * @param off_points the off-points' indices
 * @param out the result whose rise_points and fall_points give the ramp intervals
 *
 * @return the mean and how many points it averaged, or nullopt when no off-point lies outside the ramps
 */
std::optional<std::pair<double, std::size_t>> off_level_excluding_ramps(Prepared const &prepared, std::vector<std::size_t> const &off_points,
                                                                        MeasurementResult const &out) {
  double sum = 0;
  std::size_t count = 0;
  for(std::size_t const point : off_points) {
    double const time = prepared.x[point];
    bool const in_rise = out.rise_points.size() == 2 && time > out.rise_points[0].x && time < out.rise_points[1].x;
    bool const in_fall = out.fall_points.size() == 2 && time > out.fall_points[0].x && time < out.fall_points[1].x;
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

// The frame split at the on/off threshold: the on-periods, the complete ones and their places, the off-points and the
// power sums.
struct ThresholdSplit {
  std::vector<std::pair<std::size_t, std::size_t>> periods;
  std::vector<std::pair<std::size_t, std::size_t>> complete;
  std::vector<std::size_t> complete_at;
  std::vector<std::size_t> off_points;
  double on_sum = 0;
  double off_sum = 0;
  std::size_t on_count = 0;
};

/**
 * The frame split at the on/off threshold: a point at or above it opens or continues an on-period, one below it minus
 * 1 dB closes the period, and the on-periods touching neither window edge are the complete ones.
 *
 * @param prepared the prepared channel
 * @param threshold_power the on/off threshold in linear power
 *
 * @return the on-periods, the complete ones and their places, the off-points and the power sums
 */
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
  return split;
}

} // namespace

/**
 * The burst / power versus time measurement: the on/off threshold, the burst power over the on-periods, the off level,
 * the first burst's rise and fall and width, and the period, repetition frequency and duty cycle when at least two
 * bursts are in the window.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param prov the frame's provenance inputs, for the RBW of the caveat
 * @param spec the measurement
 */
void run_burst(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, MeasurementSpec const &spec) {
  std::size_t const point_count = prepared.power.size();
  // The on/off threshold in linear power: the absolute level when given, else `db` dB below the peak.
  double const peak_power = *std::ranges::max_element(prepared.power);
  double const threshold_power =
      spec.threshold.has_value() ? to_power(spec.threshold.value(), prepared.scale) : peak_power * std::pow(10.0, -spec.db / 10.0);
  out.threshold = from_power(threshold_power, prepared.scale);
  ThresholdSplit const split = split_at_threshold(prepared, threshold_power);
  // A window whose points are all on carries no off-point: a reason, never bursts of noise.
  if(split.periods.empty() || split.off_points.empty()) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  double off_power = split.off_sum / static_cast<double>(split.off_points.size());
  std::size_t off_adj_count = 0;
  double width = 0;
  if(!split.complete.empty()) {
    auto const [first, last] = split.complete.front();
    std::size_t const gap_start = split.complete_at.front() > 0 ? split.periods[split.complete_at.front() - 1].second + 1 : 0;
    std::size_t const fall_bound = split.complete.size() > 1 ? split.complete[1].first - 1 : point_count - 1;
    // The width spans the burst's threshold crossings, interpolated at both edges; the right crossing sits between
    // the last on-point and the next, so a band point at the burst's end cannot extrapolate it.
    std::size_t last_on = last;
    while(prepared.power[last_on] < threshold_power) {
      --last_on;
    }
    width = power_crossing(prepared, last_on + 1, last_on, threshold_power) - power_crossing(prepared, first - 1, first, threshold_power);
    burst_edges(out, prepared, first, last, gap_start, fall_bound, off_power);
    if(auto const adjusted = off_level_excluding_ramps(prepared, split.off_points, out); adjusted.has_value()) {
      off_power = adjusted->first;
      off_adj_count = adjusted->second;
    }
  }
  // The mean burst power must stand at least `db` above the off level, else the window carries the reason and no
  // number, never bursts of noise.
  if(split.on_sum / static_cast<double>(split.on_count) < off_power * std::pow(10.0, spec.db / 10.0)) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  out.value = from_power(split.on_sum / static_cast<double>(split.on_count), prepared.scale);
  for(auto const &[start, end] : split.periods) {
    out.on_periods.push_back(BurstPeriod{.start = prepared.x[start], .end = prepared.x[end]});
  }
  if(off_adj_count > 0) {
    out.off_level = from_power(off_power, prepared.scale);
  }
  if(split.complete.empty()) {
    out.warnings.emplace_back("the bursts touch the window's edge");
    return;
  }
  out.width = width;
  // The period, repetition frequency and duty cycle need at least two complete bursts; with fewer they are not guessed.
  if(split.complete.size() < 2) {
    out.warnings.emplace_back("needs two bursts");
  } else {
    double period_sum = 0;
    for(std::size_t k = 1; k < split.complete.size(); ++k) {
      period_sum += prepared.x[split.complete[k].first] - prepared.x[split.complete[k - 1].first];
    }
    double const period = period_sum / static_cast<double>(split.complete.size() - 1);
    out.period = period;
    out.frequency = 1.0 / period;
    out.duty_cycle = 100.0 * width / period;
  }
  // The caveat rides along only when a measured rise or fall is faster than about 1/RBW; the reasons come first.
  if(prov.rbw.has_value()) {
    double const one_over_rbw = 1.0 / prov.rbw.value();
    if((out.rise_time.has_value() && out.rise_time.value() < one_over_rbw) || (out.fall_time.has_value() && out.fall_time.value() < one_over_rbw)) {
      out.warnings.emplace_back(zero_span_caveat);
    }
  }
}

/**
 * The time gate: the mean, peak and minimum power inside `gate_start`…`gate_stop`, a missing edge reading as the whole
 * window.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_gate(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  double const start = spec.gate_start.value_or(prepared.x_min);
  double const stop = spec.gate_stop.value_or(prepared.x_max);
  double gate_sum = 0;
  std::size_t gate_count = 0;
  std::optional<double> peak_level;
  std::optional<double> min_level;
  for(auto [index, time] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if(time < start || time > stop) {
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
  out.peak = from_db(peak_level.value(), prepared.scale);
  out.min = from_db(min_level.value(), prepared.scale);
}

/**
 * The AM modulation depth: m = (Vmax − Vmin) / (Vmax + Vmin) of the voltage envelope in %, and the modulation frequency
 * from the envelope's period.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 */
void run_am(MeasurementResult &out, Prepared const &prepared) {
  // The voltage envelope: the linear power's square root, the level converted from the power unit to voltage.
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
  out.vmax = from_power(vmax * vmax, prepared.scale);
  out.vmin = from_power(vmin * vmin, prepared.scale);
  out.value = 100.0 * (vmax - vmin) / total;
  // The modulation frequency: 1 over the period of the rising crossings of the mid level, interpolated between the
  // points; a crossing counts only after the envelope went below the mid level minus a tenth of its span.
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
  out.frequency = 1.0 / period;
}

} // namespace rfbench::measure
