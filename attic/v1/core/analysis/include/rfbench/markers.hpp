#ifndef RFBENCH_MARKERS_HPP
#define RFBENCH_MARKERS_HPP

#include <cstddef>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/instrument.hpp"

// Markers and peaks on a trace. Levels are in the trace's unit, which is logarithmic; a value that cannot be known is NaN.
// Every function takes a spectrum.v1 result and reads its spectrum metadata; a result of another class dereferences null.

namespace rfbench {

enum class MarkerType { normal, delta, peak, next_peak, noise, band_power };

// A marker as a client defines it; a trace gives it a value.
struct Marker {
  std::string name;
  MarkerType type;
  double frequency_hz = std::numeric_limits<double>::quiet_NaN(); // normal, delta, noise and band_power
  double span_hz = std::numeric_limits<double>::quiet_NaN();      // band_power: the band around frequency_hz
  std::string reference;                                          // delta: an earlier marker
  std::string after;                                              // next_peak: an earlier marker
};

// What a marker reads on a trace; every number is NaN when the marker has no value there.
struct MarkerValue {
  std::string name;
  double frequency_hz = std::numeric_limits<double>::quiet_NaN();
  double level = std::numeric_limits<double>::quiet_NaN(); // the trace's unit; per Hz for a noise marker, the band's power for band_power
  double delta_hz = std::numeric_limits<double>::quiet_NaN();
  double delta_db = std::numeric_limits<double>::quiet_NaN();
};

// A local maximum of a trace.
struct Peak {
  double frequency_hz;
  double level;
};

/**
 * Checks a list of markers.
 *
 * @param markers the markers
 *
 * @return nothing, or RFBENCH_ERROR_INVALID_ARGUMENT when a name is empty or used twice, a frequency is missing or not finite, a band
 * power's span is not positive, or a reference or after names no earlier marker
 */
[[nodiscard]] std::expected<void, Error> validate(std::vector<Marker> const &markers);

/**
 * Reads valid markers on a trace.
 *
 * @param markers the markers, as validate accepts them
 * @param trace the trace
 * @param enbw_hz the trace's equivalent noise bandwidth, NaN when unknown
 *
 * @return one value per marker. A normal, delta or noise marker takes the point nearest to its frequency, and has no level when the
 * frequency is more than half a point outside the span. A delta marker with no value in its reference has none. A noise marker averages
 * the power of the five points around it and divides by enbw_hz, and has no level without a positive enbw_hz. A peak marker is the
 * highest point, the lowest frequency of a plateau. A band power marker keeps its frequency and integrates the power of its span with
 * enbw_hz, and has no level when the span leaves the trace or enbw_hz is unknown.
 */
[[nodiscard]] std::vector<MarkerValue> evaluate(std::vector<Marker> const &markers, Result const &trace, double enbw_hz);

/**
 * Finds the peaks of a trace: local maxima that rise at least excursion_db above the higher of the two bases on either side, each base
 * being the lowest level before a higher point or the end of the trace. A trace end has no base on its own side, and a plateau is one peak
 * at its middle.
 *
 * @param trace the trace
 * @param count the most peaks to return
 * @param threshold the lowest level a peak may have
 * @param excursion_db the least rise, at least 0
 *
 * @return the peaks, highest first and from the lowest frequency among equals
 */
[[nodiscard]] std::vector<Peak> find_peaks(Result const &trace, std::size_t count, std::optional<double> threshold, double excursion_db);

} // namespace rfbench

#endif
