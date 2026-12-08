#include "rfbench/markers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/instrument.hpp"
#include "rfbench/measurements.hpp"

namespace rfbench {

namespace {

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double default_excursion_db = 6.0;
constexpr std::ptrdiff_t noise_radius = 2; // points on each side of a noise marker's point

/**
 * Gives the frequency of a point.
 *
 * @param trace the trace
 * @param index the point
 *
 * @return its frequency
 */
[[nodiscard]] double frequency_at(Result const &trace, std::size_t index) {
  return trace.levels().size() < 2 ? trace.spectrum()->start_hz
                                   : trace.spectrum()->start_hz + (trace.spectrum()->stop_hz - trace.spectrum()->start_hz) *
                                                                      static_cast<double>(index) / static_cast<double>(trace.levels().size() - 1);
}

/**
 * Finds the point nearest to a frequency.
 *
 * @param trace the trace
 * @param frequency_hz the frequency
 *
 * @return the point, or nothing when the frequency is more than half a point outside the span or the trace is empty
 */
[[nodiscard]] std::optional<std::size_t> nearest_point(Result const &trace, double frequency_hz) {
  std::size_t const count = trace.levels().size();
  if(count == 0 || !std::isfinite(frequency_hz)) {
    return std::nullopt;
  }
  if(count == 1) {
    return std::abs(frequency_hz - trace.spectrum()->start_hz) <= (trace.spectrum()->stop_hz - trace.spectrum()->start_hz) / 2
               ? std::optional<std::size_t>{0}
               : std::nullopt;
  }
  double const index = std::round((frequency_hz - trace.spectrum()->start_hz) / (trace.spectrum()->stop_hz - trace.spectrum()->start_hz) *
                                  static_cast<double>(count - 1));
  return index < 0 || index > static_cast<double>(count - 1) ? std::nullopt : std::optional{static_cast<std::size_t>(index)};
}

/**
 * Reads the point nearest to a frequency.
 *
 * @param trace the trace
 * @param name the marker's name
 * @param frequency_hz the frequency
 *
 * @return the point's frequency and level, or the name and the frequency asked for when the trace does not reach it
 */
[[nodiscard]] MarkerValue read_point(Result const &trace, std::string const &name, double frequency_hz) {
  MarkerValue value{.name = name, .frequency_hz = frequency_hz};
  if(std::optional<std::size_t> const index = nearest_point(trace, frequency_hz); index.has_value()) {
    value.frequency_hz = frequency_at(trace, *index);
    value.level = trace.levels()[*index];
  }
  return value;
}

/**
 * Averages the power of the points around one and divides by the bandwidth.
 *
 * @param trace the trace
 * @param index the middle point
 * @param enbw_hz the equivalent noise bandwidth
 *
 * @return the level per Hz in the trace's unit
 */
[[nodiscard]] double noise_level(Result const &trace, std::size_t index, double enbw_hz) {
  auto const middle = static_cast<std::ptrdiff_t>(index);
  std::ptrdiff_t const first = std::max<std::ptrdiff_t>(middle - noise_radius, 0);
  std::ptrdiff_t const last = std::min<std::ptrdiff_t>(middle + noise_radius, static_cast<std::ptrdiff_t>(trace.levels().size()) - 1);
  double power = 0;
  for(std::ptrdiff_t point = first; point <= last; ++point) {
    power += std::pow(10.0, static_cast<double>(trace.levels()[static_cast<std::size_t>(point)]) / 10);
  }
  return 10 * std::log10(power / static_cast<double>(last - first + 1)) - 10 * std::log10(enbw_hz);
}

/**
 * Tells whether a peak comes after a point in the order of a peak table: higher first, then the lower frequency first.
 *
 * @param peak the peak
 * @param frequency_hz the point's frequency
 * @param level the point's level
 *
 * @return whether the peak is listed after the point
 */
[[nodiscard]] bool is_after(Peak const &peak, double frequency_hz, double level) {
  return peak.level < level || (peak.level == level && peak.frequency_hz > frequency_hz);
}

} // namespace

std::expected<void, Error> validate(std::vector<Marker> const &markers) {
  auto const refuse = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  for(std::size_t index = 0; index < markers.size(); ++index) {
    Marker const &marker = markers[index];
    if(marker.name.empty()) {
      return refuse("a marker needs a name");
    }
    auto const earlier = markers.begin() + static_cast<std::ptrdiff_t>(index);
    auto const names = [&](std::string const &name) {
      return std::any_of(markers.begin(), earlier, [&](Marker const &other) { return other.name == name; });
    };
    if(names(marker.name)) {
      return refuse("marker " + marker.name + " is defined twice");
    }
    bool const has_frequency = marker.type == MarkerType::normal || marker.type == MarkerType::delta || marker.type == MarkerType::noise ||
                               marker.type == MarkerType::band_power;
    if(has_frequency && !std::isfinite(marker.frequency_hz)) {
      return refuse("marker " + marker.name + " needs a frequency_hz");
    }
    if(marker.type == MarkerType::band_power && !(marker.span_hz > 0 && std::isfinite(marker.span_hz))) {
      return refuse("marker " + marker.name + " needs a positive span_hz");
    }
    if(marker.type == MarkerType::delta && !names(marker.reference)) {
      return refuse("marker " + marker.name + " needs a reference that is defined before it");
    }
    if(marker.type == MarkerType::next_peak && !names(marker.after)) {
      return refuse("marker " + marker.name + " needs an after that is defined before it");
    }
  }
  return {};
}

std::vector<MarkerValue> evaluate(std::vector<Marker> const &markers, Result const &trace, double enbw_hz) {
  std::vector<MarkerValue> values;
  values.reserve(markers.size());
  auto const earlier = [&](std::string const &name) -> MarkerValue const & {
    return *std::ranges::find(values, name, &MarkerValue::name); // validate guarantees it is there
  };
  std::vector<Peak> peaks; // found when a next_peak needs it
  for(Marker const &marker : markers) {
    MarkerValue value{.name = marker.name};
    switch(marker.type) {
    case MarkerType::normal:
      value = read_point(trace, marker.name, marker.frequency_hz);
      break;
    case MarkerType::delta: {
      value = read_point(trace, marker.name, marker.frequency_hz);
      MarkerValue const &reference = earlier(marker.reference);
      if(!std::isnan(value.level) && !std::isnan(reference.level)) {
        value.delta_hz = value.frequency_hz - reference.frequency_hz;
        value.delta_db = value.level - reference.level;
      } else {
        value.level = nan;
      }
      break;
    }
    case MarkerType::peak:
      if(!trace.levels().empty()) {
        auto const highest = std::ranges::max_element(trace.levels()); // the first of equal levels
        auto const index = static_cast<std::size_t>(highest - trace.levels().begin());
        value.frequency_hz = frequency_at(trace, index);
        value.level = *highest;
      }
      break;
    case MarkerType::next_peak: {
      if(peaks.empty()) {
        peaks = find_peaks(trace, trace.levels().size(), std::nullopt, default_excursion_db);
      }
      MarkerValue const &after = earlier(marker.after);
      auto const next = std::ranges::find_if(peaks, [&](Peak const &peak) { return is_after(peak, after.frequency_hz, after.level); });
      if(!std::isnan(after.level) && next != peaks.end()) {
        value.frequency_hz = next->frequency_hz;
        value.level = next->level;
      }
      break;
    }
    case MarkerType::noise: {
      value = read_point(trace, marker.name, marker.frequency_hz);
      std::optional<std::size_t> const index = nearest_point(trace, marker.frequency_hz);
      value.level = index.has_value() && enbw_hz > 0 ? noise_level(trace, *index, enbw_hz) : nan;
      break;
    }
    case MarkerType::band_power:
      value.frequency_hz = marker.frequency_hz;
      value.level = band_power(trace, marker.frequency_hz, marker.span_hz, enbw_hz).value_or(nan);
      break;
    }
    values.push_back(std::move(value));
  }
  return values;
}

std::vector<Peak> find_peaks(Result const &trace, std::size_t count, std::optional<double> threshold, double excursion_db) {
  auto const levels = trace.levels();
  std::vector<Peak> peaks;
  for(std::size_t first = 0; first < levels.size();) {
    std::size_t last = first; // the plateau of equal levels from first to last
    while(last + 1 < levels.size() && levels[last + 1] == levels[first]) {
      ++last;
    }
    std::size_t const next = last + 1;
    bool const is_whole = first == 0 && next == levels.size(); // a flat trace has no peak
    bool const is_top = !is_whole && (first == 0 || levels[first - 1] < levels[first]) && (next == levels.size() || levels[next] < levels[first]);
    if(is_top && (!threshold.has_value() || levels[first] >= *threshold)) {
      // each side's base is the lowest level before a higher point; a side with no points has none
      constexpr float no_base = -std::numeric_limits<float>::infinity();
      float left_base = no_base;
      float low = levels[first];
      for(std::size_t left = first; left > 0 && levels[left - 1] <= levels[first]; --left) {
        low = std::min(low, levels[left - 1]);
        left_base = low;
      }
      float right_base = no_base;
      low = levels[first];
      for(std::size_t right = next; right < levels.size() && levels[right] <= levels[first]; ++right) {
        low = std::min(low, levels[right]);
        right_base = low;
      }
      float const base = std::max(left_base, right_base);
      if(static_cast<double>(levels[first]) - static_cast<double>(base) >= excursion_db) {
        peaks.push_back({.frequency_hz = frequency_at(trace, (first + last) / 2), .level = levels[first]});
      }
    }
    first = next;
  }
  // ponytail: each peak walks to a higher point, quadratic on a long descending staircase; use a stack of bases if that shows
  std::ranges::stable_sort(peaks, [](Peak const &a, Peak const &b) { return a.level > b.level; });
  peaks.resize(std::min(peaks.size(), count));
  return peaks;
}

} // namespace rfbench
