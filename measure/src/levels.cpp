#include "rfbench/measure/levels.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

#include "measure_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::measure {

namespace {

constexpr double dbuv_per_dbmv = 60;
constexpr double dbuv_per_dbv = 120;
constexpr double dbuv_per_dbw = dbuv_per_dbm + 30;
constexpr double clear_db = 15; // a signal stands so far above the median of the sweep
constexpr std::size_t most_candidates = 20;

} // namespace

std::optional<double> to_dbuv(std::string_view unit) {
  if(unit == "dBm") {
    return dbuv_per_dbm;
  }
  if(unit == "dBµV") {
    return 0;
  }
  if(unit == "dBmV") {
    return dbuv_per_dbmv;
  }
  if(unit == "dBV" || unit == "V") {
    return dbuv_per_dbv;
  }
  if(unit == "W") {
    return dbuv_per_dbw;
  }
  return std::nullopt;
}

std::optional<LevelUnit> LevelUnit::of(std::string_view unit) {
  auto const dbuv = to_dbuv(unit);
  if(!dbuv) {
    return std::nullopt;
  }
  return LevelUnit{unit, *dbuv - dbuv_per_dbm};
}

double LevelUnit::dbm(double value) const { return to_db(value, scale_of(unit)) + offset; }

double LevelUnit::value(double dbm) const { return from_db(dbm - offset, scale_of(unit)); }

Signals signals_in(std::vector<double> const &levels, double clear) {
  Signals out;
  if(levels.empty()) {
    return out;
  }
  auto sorted = levels;
  auto const middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
  std::ranges::nth_element(sorted, middle);
  out.floor = *middle;
  for(Peak const &peak : peaks_of(levels)) {
    if(peak.level < out.floor + clear) {
      break;
    }
    out.points.push_back((peak.first + peak.last) / 2);
  }
  return out;
}

double Look::spacing() const { return axis.size() < 2 ? 0 : (axis.back() - axis.front()) / static_cast<double>(axis.size() - 1); }

double Look::level_at(double frequency) const {
  double best = floor;
  for(std::size_t point = 0; point < axis.size(); ++point) {
    if(std::abs(axis[point] - frequency) <= 2 * spacing()) {
      best = std::max(best, levels[point]);
    }
  }
  return best;
}

double Look::width_at(SignalPeak const &peak) const {
  double const edge = std::max(peak.level - 20, (peak.level + floor) / 2);
  auto const top = static_cast<std::size_t>(std::ranges::find(axis, peak.x) - axis.begin());
  RFBENCH_ASSERT(top < axis.size());
  std::size_t low = top;
  std::size_t high = top;
  while(low > 0 && levels[low - 1] > edge) {
    --low;
  }
  while(high + 1 < levels.size() && levels[high + 1] > edge) {
    ++high;
  }
  return axis[high] - axis[low] + spacing();
}

std::optional<Look> look_at(device::Frame const &frame) {
  if(frame.channels.empty()) {
    return std::nullopt;
  }
  auto const &channel = frame.channels.front();
  auto const *const levels = std::get_if<std::vector<float>>(&channel.data);
  if(levels == nullptr || levels->size() < 3 || !channel.unit.starts_with("dB")) {
    return std::nullopt;
  }
  auto const *const listed = std::get_if<std::vector<double>>(&frame.x.points);
  if(listed != nullptr && listed->size() != levels->size()) {
    return std::nullopt;
  }
  Look out{.axis = x_values(frame.x, levels->size()),
           .levels = {levels->begin(), levels->end()},
           .peaks = {},
           .channel = channel.id,
           .unit = channel.unit,
           .floor = 0,
           .overload = frame.overload,
           .zero = false};
  std::ranges::replace_if(out.levels, [](double level) { return !std::isfinite(level); }, -std::numeric_limits<double>::infinity());
  auto const found = signals_in(out.levels, clear_db);
  out.floor = found.floor;
  for(std::size_t const point : found.points | std::views::take(most_candidates)) {
    out.peaks.push_back({.x = out.axis[point], .level = out.levels[point]});
  }
  return out;
}

} // namespace rfbench::measure
