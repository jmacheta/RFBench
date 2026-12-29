#ifndef RFBENCH_MEASURE_LEVELS_HPP
#define RFBENCH_MEASURE_LEVELS_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The levels of a spectrum: their unit, their floor and what stands above it.

namespace rfbench::measure {

/** A unit the levels of a stream come in, against dBm. */
class LevelUnit {
public:
  /** nullopt: the unit is no power or voltage, e.g. a field strength or full scale. */
  [[nodiscard]] static std::optional<LevelUnit> of(std::string_view unit);

  [[nodiscard]] double dbm(double value) const;
  [[nodiscard]] double value(double dbm) const;

private:
  LevelUnit(std::string_view unit, double offset) : unit(unit), offset(offset) {}
  std::string unit;
  double offset; // dB from the unit's dB scale to dBm
};

struct Signals {
  double floor = 0;                // the median
  std::vector<std::size_t> points; // the peaks, the highest first
};

/** The peaks at least `clear` dB above the median of `levels` (dB; -inf: no value). */
[[nodiscard]] Signals signals_in(std::vector<double> const &levels, double clear);

} // namespace rfbench::measure

#endif
