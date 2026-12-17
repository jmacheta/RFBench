// The ripple tables of doc/measurement.md#ripple-limits: the settings check and the per-frame evaluation — the
// peak-to-peak of each band's points in the table's format.

#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t max_tables = 8;
constexpr std::size_t max_bands = 64;
constexpr std::uint8_t last_trace = 6;
constexpr double infinity = std::numeric_limits<double>::infinity();

/**
 * The level of one channel point in a table's format: the value for a real channel, the format value for a complex
 * one; nullopt for a non-finite level or a point the channel does not hold.
 *
 * @param channel the channel the points come from
 * @param point the point's index
 * @param format the table's format
 * @param levels the channel's group delay in s for the `delay` format or its unwrapped phase in ° for `unwrap`,
 * empty otherwise
 *
 * @return the level, or nullopt
 */
std::optional<double> ripple_level(device::Channel const &channel, std::size_t point, SFormat format,
                                   std::vector<double> const &levels) {
  if (auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    double const value = (*values)[point];
    return std::isfinite(value) ? std::optional<double>{value} : std::nullopt;
  }
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if (values == nullptr || point >= values->size()) {
    return std::nullopt;
  }
  if (format == SFormat::delay || format == SFormat::unwrap) {
    if (point >= levels.size()) {
      return std::nullopt;
    }
    double const level = levels[point];
    return std::isfinite(level) ? std::optional<double>{level} : std::nullopt;
  }
  auto const &value = (*values)[point];
  return format_level(std::complex<double>{value.real(), value.imag()}, format);
}

/**
 * The result of one ripple band: the peak-to-peak of the points inside its edges in the format's level, passed when it
 * stays at or below the max (doc/measurement.md#ripple-limits).
 *
 * @param band the band
 * @param coords the frame's x values
 * @param channel the channel the points come from
 * @param format the table's format
 * @param levels the channel's group delay in s for the `delay` format or its unwrapped phase in ° for `unwrap`,
 * empty otherwise
 *
 * @return the band's result, and whether it held a point
 */
std::pair<RippleBandResult, bool> ripple_band(RippleBandSpec const &band, std::vector<double> const &coords,
                                              device::Channel const &channel, SFormat format,
                                              std::vector<double> const &levels) {
  RippleBandResult entry{.f1 = band.f1, .f2 = band.f2, .max = band.max};
  double low = 0;
  double high = 0;
  bool any = false;
  for (auto [point, at_x] : enumerate(coords)) {
    if (at_x < band.f1 || at_x > band.f2) {
      continue;
    }
    auto const value = ripple_level(channel, static_cast<std::size_t>(point), format, levels);
    if (!value.has_value()) {
      continue;
    }
    if (!any) {
      low = high = value.value();
      any = true;
    }
    low = std::min(low, value.value());
    high = std::max(high, value.value());
  }
  if (!any) {
    entry.reason = "the band holds no points";
    return {entry, false};
  }
  // A band holding an SWR of +∞ measures an infinite ripple, even when every one of its points is +∞
  // (doc/measurement.md#ripple-limits).
  entry.measured = high == infinity ? infinity : high - low;
  entry.passed = entry.measured.value() <= band.max;
  return {entry, true};
}

} // namespace

std::optional<std::string> check_ripple(std::vector<RippleTableSpec> const &tables,
                                        std::optional<std::pair<double, double>> const &window) {
  if (tables.size() > max_tables) {
    return "more than 8 ripple tables";
  }
  std::set<std::string> ids;
  for (auto const &table : tables) {
    if (table.id.empty() || !ids.insert(table.id).second) {
      return "a ripple id is empty or used twice";
    }
    std::string const prefix = "ripple " + table.id + ": ";
    if (table.trace_no < 1 || table.trace_no > last_trace) {
      return prefix + "trace_no is not within 1-6";
    }
    if (table.bands.empty()) {
      return prefix + "a table needs at least one band";
    }
    if (table.bands.size() > max_bands) {
      return prefix + "a table holds more than 64 bands";
    }
    for (auto [index, band] : enumerate(table.bands)) {
      if (!std::isfinite(band.f1) || !std::isfinite(band.f2) || !std::isfinite(band.max)) {
        return prefix + "bands are not {f1, f2, max} numbers";
      }
      if (!(band.f1 < band.f2)) {
        return prefix + "a band needs f1 below f2";
      }
      if (band.max < 0) {
        return prefix + "the max ripple is not a number of at least 0";
      }
      if (window.has_value() && (band.f2 < window->first || band.f1 > window->second)) {
        return prefix + "band " + std::to_string(index + 1) + " is outside the span";
      }
    }
  }
  return std::nullopt;
}

std::optional<RippleReport> evaluate_ripple(device::Frame const &frame, std::vector<RippleTableSpec> const &tables,
                                            std::vector<std::optional<std::size_t>> const &places,
                                            DelayAperture const &aperture) {
  if (tables.empty()) {
    return std::nullopt;
  }
  RippleReport report;
  for (auto [index, table] : enumerate(tables)) {
    RippleTableResult result;
    result.id = table.id;
    result.name = table.name;
    report.tables.push_back(std::move(result));
    RippleTableResult &out = report.tables.back();
    auto const place = places[static_cast<std::size_t>(index)];
    if (!place.has_value() || place.value() >= frame.channels.size()) {
      out.reason = "the table's trace delivers no channel";
      continue;
    }
    device::Channel const &channel = frame.channels[place.value()];
    bool const complex_channel = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    if (!complex_channel && table.format != SFormat::logmag) {
      out.reason = "the format needs a complex channel";
      continue;
    }
    out.unit = complex_channel ? std::string{s_format_unit(table.format)} : channel.unit;
    std::vector<double> const coords = x_values(frame.x, data_points(channel));
    // A `delay` table measures the stream's group delay, an `unwrap` table the channel's unwrapped phase
    // (doc/measurement.md#group-delay, #ripple-limits).
    std::vector<double> levels;
    if (complex_channel && table.format == SFormat::delay) {
      levels = group_delay(channel, coords, aperture);
    } else if (complex_channel && table.format == SFormat::unwrap) {
      levels = unwrapped_phase(channel);
    }
    bool evaluated = false;
    bool failed = false;
    for (auto const &band : table.bands) {
      auto [entry, held] = ripple_band(band, coords, channel, table.format, levels);
      evaluated = evaluated || held;
      failed = failed || (held && !entry.passed);
      out.bands.push_back(std::move(entry));
    }
    if (!evaluated) {
      out.reason = "no band holds a point";
      continue;
    }
    out.evaluated = true;
    out.passed = !failed;
    if (failed) {
      report.passed = false;
    }
  }
  return report;
}

} // namespace rfbench::measure