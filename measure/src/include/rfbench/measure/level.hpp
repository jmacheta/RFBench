#ifndef RFBENCH_MEASURE_LEVEL_HPP
#define RFBENCH_MEASURE_LEVEL_HPP

#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/measurements.hpp"
#include "rfbench/transport/contract.hpp"

// The level calibration of a receiver that reads dB relative to full scale: dBm = dBFS + K(f, gains). Pure functions,
// no I/O.

namespace rfbench::measure {

// K at one frequency with the reference gains, and why it is doubtful ("nonlinear").
struct LevelPoint {
  double hz = 0;
  double k_db = 0;
  std::vector<std::string> flags;

  bool operator==(LevelPoint const &other) const = default;
};

// What one gain element really does at one frequency: per value the change of the reading against the reference value.
struct GainTable {
  std::string element; // the parameter id without a receiver prefix, "gain.lna"
  double hz = 0;
  std::vector<std::pair<double, double>> steps; // (value, delta dB), ascending in value, the reference value at 0

  bool operator==(GainTable const &other) const = default;
};

// The calibration of one receiver and antenna.
struct LevelCurve {
  std::string receiver;                    // the `receiver` value, "" for a device without the choice
  std::string antenna;                     // the `antenna` value, "" for a device without the choice
  std::map<std::string, double> reference; // element id -> the gain the points were measured with
  std::vector<LevelPoint> points;          // ascending in hz
  std::vector<GainTable> gains;            // per element, ascending in hz

  bool operator==(LevelCurve const &other) const = default;
};

struct LevelCalibration {
  std::string name;
  std::string time;   // when it was measured or imported, ISO 8601 UTC
  std::string source; // what gave the known levels
  std::vector<LevelCurve> curves;

  bool operator==(LevelCalibration const &other) const = default;
};

// Whether one channel of a frame reads dBm, and why not.
struct LevelChannel {
  std::string id;
  bool covered = false;
  std::string why;      // "" when covered
  double offset_db = 0; // K at the frame's center frequency, when covered

  bool operator==(LevelChannel const &other) const = default;
};

/**
 * Linear interpolation in an ascending list of (x, y), over log x when asked; nothing is extrapolated.
 *
 * @param points the list
 * @param where the x
 * @param logarithmic whether x counts by its logarithm
 *
 * @return y at x, or nothing outside the list
 */
[[nodiscard]] std::optional<double> interpolate(std::span<std::pair<double, double> const> points, double where, bool logarithmic);

/**
 * K at a frequency with the given gains: the points interpolated in dB over log f, the measured gain steps subtracted.
 * Nothing is extrapolated, in frequency or in gain.
 *
 * @param curve the receiver's curve
 * @param at_hz the frequency
 * @param gains element id -> the current value, the ids of the curve's reference
 *
 * @return dBm - dBFS, or why the point is not calibrated
 */
[[nodiscard]] std::expected<double, std::string> level_k(LevelCurve const &curve, double at_hz, std::map<std::string, double> const &gains);

/**
 * Turns the dBFS channels of a 1-D frame into dBm, each channel on its own: only one whose every point the calibration
 * covers for the receiver, antenna and gains of the frame's provenance. The other channels are left as they are.
 *
 * @param frame the frame, changed in place
 * @param schema the device's schema, for the tags of the center frequency, the receiver and the antenna
 * @param calibration the calibration
 *
 * @return one entry per dBFS channel
 */
std::vector<LevelChannel> apply_level(device::Frame &frame, device::Schema const &schema, LevelCalibration const &calibration);

/**
 * The frequencies at which a frame of this receiver and antenna can read dBm.
 *
 * @param frame a frame with a dBFS channel
 * @param schema the device's schema
 * @param calibration the calibration
 *
 * @return nothing without a dBFS channel or a curve for it
 */
[[nodiscard]] std::optional<Interval> level_range(device::Frame const &frame, device::Schema const &schema, LevelCalibration const &calibration);

/**
 * How far the gain steps measured at a frequency lie from the line between those at two others, one on each side at
 * the same ratio: what a calibration without the middle one would get wrong there.
 *
 * @param low the tables at the lower frequency
 * @param middle the tables at the geometric middle
 * @param high the tables at the upper frequency
 *
 * @return the largest difference in dB over every element and value all three hold, 0 when they share none
 */
[[nodiscard]] double gain_miss(std::span<GainTable const> low, std::span<GainTable const> middle, std::span<GainTable const> high);

// A CW tone in a spectrum: its level and the noise around it (the median of all bins).
struct Tone {
  double peak_db = 0;
  double floor_db = 0;
};

/**
 * The highest bin within a window around the expected frequency.
 *
 * @param frame a spectrum frame of one or more level channels over a frequency grid
 * @param channel the channel's index
 * @param at_hz the expected frequency
 * @param window_hz the half width of the search
 *
 * @return the tone, or nothing when the window holds no bin
 */
[[nodiscard]] std::optional<Tone> find_tone(device::Frame const &frame, std::size_t channel, double at_hz, double window_hz)
    RFBENCH_PRE(window_hz >= 0);

/**
 * Frequencies evenly spaced over log f, both ends included.
 *
 * @param start the first
 * @param stop the last, not below start
 * @param count how many, 1 gives the geometric middle
 *
 * @return the frequencies
 */
[[nodiscard]] std::vector<double> log_grid(double start, double stop, std::size_t const count) RFBENCH_PRE(start > 0 && stop >= start)
    RFBENCH_POST(grid : grid.size() == (count < 2 ? 1 : count));

} // namespace rfbench::measure

#endif
