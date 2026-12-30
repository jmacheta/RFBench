#include "rfbench/measure/levels.hpp"

#include <algorithm>

#include "measure_internal.hpp"

namespace rfbench::measure {

namespace {

constexpr double dbuv_per_dbmv = 60;
constexpr double dbuv_per_dbv = 120;
constexpr double dbuv_per_dbw = dbuv_per_dbm + 30;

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

} // namespace rfbench::measure
