#ifndef RFBENCH_PLUGIN_RSA_UNITS_HPP
#define RFBENCH_PLUGIN_RSA_UNITS_HPP

#include <algorithm>
#include <cmath>

#include "rfbench/plugins/rsa/rsa_api.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::rsa {

namespace v = vendor;

// The load the levels of the linear units refer to.
constexpr double load_ohm = 50.0;
// dBmV = dBm + 10 log10(load) + 30 dB.
inline double dbmv_offset_db() { return (10.0 * std::log10(load_ohm)) + 30.0; }

// W, V, A.
inline bool unit_is_linear(v::SpectrumVerticalUnits unit) {
  return unit == v::SpectrumVerticalUnit_Watt || unit == v::SpectrumVerticalUnit_Volt || unit == v::SpectrumVerticalUnit_Amp;
}

// dBm is the unit the API holds the reference level in.
inline double from_dbm(double dbm, v::SpectrumVerticalUnits unit) {
  double const watt = std::pow(10.0, (dbm - 30.0) / 10.0);
  switch(unit) {
  case v::SpectrumVerticalUnit_Watt:
    return watt;
  case v::SpectrumVerticalUnit_Volt:
    return std::sqrt(watt * load_ohm);
  case v::SpectrumVerticalUnit_Amp:
    return std::sqrt(watt / load_ohm);
  case v::SpectrumVerticalUnit_dBmV:
    return dbm + dbmv_offset_db();
  default:
    return dbm;
  }
}

// An exact zero is -270 dBm, not the log of it.
inline double dbm_of_watt(double watt) {
  constexpr double floor_w = 1e-30;
  return (10.0 * std::log10(std::max(watt, floor_w))) + 30.0;
}

inline double to_dbm(double level, v::SpectrumVerticalUnits unit) RFBENCH_PRE(!unit_is_linear(unit) || level > 0) {
  switch(unit) {
  case v::SpectrumVerticalUnit_Watt:
    return (10.0 * std::log10(level)) + 30.0;
  case v::SpectrumVerticalUnit_Volt:
    return (10.0 * std::log10(level * level / load_ohm)) + 30.0;
  case v::SpectrumVerticalUnit_Amp:
    return (10.0 * std::log10(level * level * load_ohm)) + 30.0;
  case v::SpectrumVerticalUnit_dBmV:
    return level - dbmv_offset_db();
  default:
    return level;
  }
}

} // namespace rfbench::plugins::rsa

#endif
