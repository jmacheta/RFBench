#ifndef RFBENCH_MEASURE_LEVELS_HPP
#define RFBENCH_MEASURE_LEVELS_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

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

struct SignalPeak {
  double x = 0;
  double level = 0;
};

/** A sweep as the autoset searches it. */
struct Look {
  std::vector<double> axis;
  std::vector<double> levels;    // -inf: no value
  std::vector<SignalPeak> peaks; // the highest first, all clear of the median
  std::string channel;
  std::string unit;
  double floor = 0;
  bool overload = false;
  bool zero = false; // a line at 0 Hz, the receiver's own oscillator, was taken off the peaks

  [[nodiscard]] double spacing() const;
  /** The highest within two points. */
  [[nodiscard]] double level_at(double frequency) const;
  /** Of what stays above half the way down to the median, at most 20 dB below the peak. */
  [[nodiscard]] double width_at(SignalPeak const &peak) const;
};

/** The first channel; nullopt: it is no spectrum in dB of at least 3 points. */
[[nodiscard]] std::optional<Look> look_at(device::Frame const &frame);

} // namespace rfbench::measure

#endif
