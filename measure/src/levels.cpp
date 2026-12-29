#include "rfbench/measure/levels.hpp"

#include <algorithm>

#include "measure_internal.hpp"

namespace rfbench::measure {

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
