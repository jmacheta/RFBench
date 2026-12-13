#ifndef RFBENCH_MEASURE_INTERNAL_HPP
#define RFBENCH_MEASURE_INTERNAL_HPP

#include <cmath>
#include <cstdint>
#include <ranges>
#include <string_view>

// The level scales of doc/measurement.md#trace-processing, shared by the processing and the markers.

namespace rfbench::measure {

using std::views::enumerate;
using std::views::iota;

// How a channel's unit maps to power: a dB unit, watts, volts, or none (plain values).
enum class Scale : std::uint8_t { db, watt, volt, plain };

/**
 * The scale of a unit.
 *
 * @param unit the channel unit
 *
 * @return db for a unit starting with "dB", watt for "W", volt for "V", plain otherwise
 */
inline Scale scale_of(std::string_view unit) {
  if (unit.starts_with("dB")) {
    return Scale::db;
  }
  if (unit == "W") {
    return Scale::watt;
  }
  if (unit == "V") {
    return Scale::volt;
  }
  return Scale::plain;
}

/**
 * A level as linear power (plain values pass through).
 *
 * @param value the level in the unit
 * @param scale the unit's scale
 *
 * @return the power
 */
inline double to_power(double value, Scale scale) {
  switch (scale) {
  case Scale::db:
    return std::pow(10.0, value / 10.0);
  case Scale::volt:
    return value * value;
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return value;
}

/**
 * A linear power back in the unit.
 *
 * @param power the power
 * @param scale the unit's scale
 *
 * @return the level in the unit
 */
inline double from_power(double power, Scale scale) {
  switch (scale) {
  case Scale::db:
    return 10.0 * std::log10(power);
  case Scale::volt:
    return std::sqrt(power);
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return power;
}

/**
 * A level in dB, the scale markers compare in (plain values pass through).
 *
 * @param value the level in the unit
 * @param scale the unit's scale
 *
 * @return the level in dB
 */
inline double to_db(double value, Scale scale) {
  switch (scale) {
  case Scale::watt:
    return 10.0 * std::log10(value);
  case Scale::volt:
    return 20.0 * std::log10(std::abs(value));
  case Scale::db:
  case Scale::plain:
    break;
  }
  return value;
}

/**
 * A level in dB back in the unit.
 *
 * @param level the level in dB
 * @param scale the unit's scale
 *
 * @return the level in the unit
 */
inline double from_db(double level, Scale scale) {
  switch (scale) {
  case Scale::watt:
    return std::pow(10.0, level / 10.0);
  case Scale::volt:
    return std::pow(10.0, level / 20.0);
  case Scale::db:
  case Scale::plain:
    break;
  }
  return level;
}

} // namespace rfbench::measure

#endif
