#ifndef RFBENCH_MEASUREMENTS_HPP
#define RFBENCH_MEASUREMENTS_HPP

#include <cstddef>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/instrument.hpp"

// Measurements, limit lines and trace math on a trace. Levels are in the trace's unit, which is logarithmic; powers are integrated with
// the trace's equivalent noise bandwidth (ENBW). A value that cannot be known is NaN. Every function takes a spectrum.v1 result and
// reads its spectrum metadata; a result of another class dereferences null.

namespace rfbench {

enum class MeasurementType { channel_power, obw, snr };

// A measurement as a client defines it; a trace gives it a value.
struct Measurement {
  std::string name;
  MeasurementType type;
  double center_hz = std::numeric_limits<double>::quiet_NaN();          // channel power; obw: the band analyzed; snr: the signal, else the peak
  double bandwidth_hz = std::numeric_limits<double>::quiet_NaN();       // channel power; obw: the band analyzed; snr: the signal's band
  double percent = 99;                                                  // obw: the share of the power inside the bandwidth
  double x_db = std::numeric_limits<double>::quiet_NaN();               // obw: also the bandwidth where the level is x_db below the peak
  double noise_hz = std::numeric_limits<double>::quiet_NaN();           // snr: the middle of the noise band
  double noise_bandwidth_hz = std::numeric_limits<double>::quiet_NaN(); // snr: the noise band, else bandwidth_hz, else the ENBW
};

// What a measurement reads on a trace: the fields of its type, NaN where it has no value, and error when it has none at all.
struct MeasurementValue {
  std::string name;
  std::string error{};
  double power = std::numeric_limits<double>::quiet_NaN();        // channel power, obw: in the trace's unit
  double density = std::numeric_limits<double>::quiet_NaN();      // channel power: per Hz
  double noise_floor = std::numeric_limits<double>::quiet_NaN();  // channel power: the trace's noise floor over the bandwidth
  bool is_near_noise_floor = false;                               // channel power: less than 10 dB above noise_floor
  double bandwidth_hz = std::numeric_limits<double>::quiet_NaN(); // obw
  double start_hz = std::numeric_limits<double>::quiet_NaN();
  double stop_hz = std::numeric_limits<double>::quiet_NaN();
  double x_db_bandwidth_hz = std::numeric_limits<double>::quiet_NaN();
  double x_db_start_hz = std::numeric_limits<double>::quiet_NaN();
  double x_db_stop_hz = std::numeric_limits<double>::quiet_NaN();
  double signal = std::numeric_limits<double>::quiet_NaN(); // snr
  double signal_hz = std::numeric_limits<double>::quiet_NaN();
  double noise = std::numeric_limits<double>::quiet_NaN();
  double snr_db = std::numeric_limits<double>::quiet_NaN();
};

// A point of a limit line.
struct LimitPoint {
  double frequency_hz;
  double level;
};

// A limit line: levels between its points are interpolated linearly in frequency; two points at one frequency make a step.
struct LimitLine {
  std::string name;
  bool is_upper = true; // the trace must stay at or below it; a lower line, at or above it
  std::vector<LimitPoint> points;
};

// A span of failing points.
struct LimitRange {
  double start_hz;
  double stop_hz;
};

// A limit line's test of a trace; only the points within the line's frequencies are tested.
struct LimitValue {
  std::string name;
  bool is_pass = true;
  double margin_db = std::numeric_limits<double>::quiet_NaN(); // the least distance to the line, negative where it fails; NaN with no point
  double margin_hz = std::numeric_limits<double>::quiet_NaN(); // where it is
  std::size_t failed_points = 0;
  std::vector<LimitRange> failures{}; // the first max_limit_failures spans of failing points
};

inline constexpr std::size_t max_limit_failures = 100;

/**
 * Integrates the power of a trace over a band: the mean power of the points in it times the bandwidth over the ENBW.
 *
 * @param trace the trace
 * @param center_hz the band's middle
 * @param bandwidth_hz the band's width, positive
 * @param enbw_hz the trace's equivalent noise bandwidth, NaN when unknown
 *
 * @return the power in the trace's unit, or why there is none: an unknown ENBW, or a band that leaves the trace by more than half a point
 */
[[nodiscard]] std::expected<double, std::string> band_power(Result const &trace, double center_hz, double bandwidth_hz, double enbw_hz);

/**
 * Estimates the noise floor of a trace as the level that a tenth of its points lie below.
 *
 * @param trace the trace
 *
 * @return the level of one point, NaN for an empty trace
 */
[[nodiscard]] double noise_floor(Result const &trace);

/**
 * Checks a list of measurements.
 *
 * @param measurements the measurements
 *
 * @return nothing, or RFBENCH_ERROR_INVALID_ARGUMENT when a name is empty or used twice, or a parameter is missing or out of range
 */
[[nodiscard]] std::expected<void, Error> validate(std::vector<Measurement> const &measurements);

/**
 * Reads valid measurements on a trace.
 *
 * @param measurements the measurements, as validate accepts them
 * @param trace the trace
 * @param enbw_hz the trace's equivalent noise bandwidth, NaN when unknown
 *
 * @return one value per measurement. Channel power integrates its band. OBW finds the band holding percent of the power of the band
 * analyzed (the whole trace without one), with the x dB bandwidth around its highest point. SNR is the signal's power, or the level of its
 * point without a bandwidth, over the power in the noise band.
 */
[[nodiscard]] std::vector<MeasurementValue> evaluate(std::vector<Measurement> const &measurements, Result const &trace, double enbw_hz);

/**
 * Checks a list of limit lines.
 *
 * @param lines the lines
 *
 * @return nothing, or RFBENCH_ERROR_INVALID_ARGUMENT when a name is empty or used twice, a line has fewer than two points, a number is not
 * finite or the frequencies fall
 */
[[nodiscard]] std::expected<void, Error> validate(std::vector<LimitLine> const &lines);

/**
 * Tests a trace against valid limit lines; at a step the stricter level holds.
 *
 * @param lines the lines, as validate accepts them
 * @param trace the trace
 *
 * @return one value per line
 */
[[nodiscard]] std::vector<LimitValue> evaluate(std::vector<LimitLine> const &lines, Result const &trace);

/**
 * Subtracts a reference trace in dB and adds an offset.
 *
 * @param trace the trace
 * @param reference the reference, nullptr for the offset alone
 * @param offset_db the offset
 *
 * @return the trace with the new levels, or nothing when the reference has other frequencies or another number of points
 */
[[nodiscard]] std::optional<Result> apply_math(Result const &trace, Result const *reference, double offset_db);

} // namespace rfbench

#endif
