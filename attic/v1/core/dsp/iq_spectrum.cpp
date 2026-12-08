#include "rfbench/iq_spectrum.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

#include <pocketfft_hdronly.h>

namespace rfbench {

namespace {

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double min_power = 1e-30; // -300 dBFS, so that a level is always finite

/**
 * Converts a power to dB.
 *
 * @param power the linear power
 *
 * @return the level, at least -300 dB
 */
[[nodiscard]] float to_db(double power) { return static_cast<float>(10.0 * std::log10(std::max(power, min_power))); }

/**
 * Fills the points that have no level (NaN) by linear interpolation between their neighbors, or with the nearest level at the ends.
 *
 * @param levels the levels; all become -300 dB when none is known
 */
void interpolate(std::span<float> levels) {
  std::size_t previous = levels.size(); // the last point with a level, none yet
  for(std::size_t index = 0; index <= levels.size(); ++index) {
    if(index < levels.size() && std::isnan(levels[index])) {
      continue;
    }
    std::size_t const first = previous == levels.size() ? 0 : previous + 1;
    for(std::size_t gap = first; gap < index; ++gap) {
      float const before = previous == levels.size() ? (index < levels.size() ? levels[index] : to_db(0.0)) : levels[previous];
      float const after = index < levels.size() ? levels[index] : before;
      float const fraction = previous == levels.size() ? 0.0F : static_cast<float>(gap - previous) / static_cast<float>(index - previous);
      levels[gap] = before + (fraction * (after - before));
    }
    previous = index;
  }
}

} // namespace

std::vector<float> spectrum_power(std::span<std::complex<float> const> samples, std::size_t window_length, std::size_t fft_size, double full_scale) {
  std::size_t const count = samples.size() / window_length;
  std::vector<float> window(window_length);
  for(std::size_t index = 0; index < window_length; ++index) {
    window[index] =
        static_cast<float>(0.5 - (0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(window_length))));
  }
  std::vector<std::complex<float>> spectra(count * fft_size);
  for(std::size_t frame = 0; frame < count; ++frame) {
    for(std::size_t index = 0; index < window_length; ++index) {
      spectra[(frame * fft_size) + index] = samples[(frame * window_length) + index] * window[index];
    }
  }
  constexpr auto element = static_cast<std::ptrdiff_t>(sizeof(std::complex<float>));
  pocketfft::stride_t const stride{static_cast<std::ptrdiff_t>(fft_size) * element, element};
  pocketfft::c2c<float>({count, fft_size}, stride, stride, {1}, pocketfft::FORWARD, spectra.data(), spectra.data(), 1.0F);
  // the window's sum is window_length / 2: a tone at a bin then has the power of full scale squared
  double const scale = 1.0 / (static_cast<double>(count) * std::pow(full_scale * static_cast<double>(window_length) / 2.0, 2.0));
  std::vector<float> powers(fft_size);
  for(std::size_t bin = 0; bin < fft_size; ++bin) {
    double power = 0.0;
    for(std::size_t frame = 0; frame < count; ++frame) {
      power += std::norm(std::complex<double>{spectra[(frame * fft_size) + bin]});
    }
    powers[(bin + (fft_size / 2)) % fft_size] = static_cast<float>(power * scale);
  }
  return powers;
}

std::vector<Segment> plan_segments(double low_hz, double high_hz, double usable_hz, double dc_hz, RfbenchRange frequency_hz) {
  double const width_hz = high_hz - low_hz;
  if(width_hz <= (usable_hz / 2) - dc_hz) {
    // the range lies beside DC, which stays outside it
    double const center_hz = low_hz - dc_hz >= frequency_hz.min || std::isnan(frequency_hz.min) ? low_hz - dc_hz : high_hz + dc_hz;
    return {{.center_hz = center_hz, .low_hz = low_hz, .high_hz = high_hz}};
  }
  // a segment covers at most one side of DC, so its exclusion falls on the edge of the tile above, where the next pair covers it
  auto const count = std::max<std::size_t>(1U, static_cast<std::size_t>(std::ceil(width_hz / ((usable_hz / 2) + dc_hz))));
  double const tile_hz = width_hz / static_cast<double>(count);
  std::vector<Segment> segments;
  for(std::size_t index = 0; index < count; index += 2) {
    double const first_hz = low_hz + (static_cast<double>(index) * tile_hz);
    bool const last = index + 1 == count;
    double const middle_hz = last ? (first_hz + high_hz) / 2 : first_hz + tile_hz;
    segments.push_back({.center_hz = middle_hz - dc_hz, .low_hz = first_hz, .high_hz = middle_hz + (2 * dc_hz)});
    segments.push_back({.center_hz = middle_hz + dc_hz, .low_hz = middle_hz - (2 * dc_hz), .high_hz = last ? high_hz : first_hz + (2 * tile_hz)});
  }
  return segments;
}

PointDetector::PointDetector(double start_hz, double stop_hz, std::uint32_t points)
    : start_hz{start_hz}, step_hz{(stop_hz - start_hz) / (points - 1)}, points(points, Point{}) {}

void PointDetector::add(std::span<float const> powers, double rate_hz, double center_hz, Segment const &segment, double dc_hz) {
  double const bin_hz = rate_hz / static_cast<double>(powers.size());
  double const first_hz = center_hz - (bin_hz * static_cast<double>(powers.size() / 2));
  for(std::size_t bin = 0; bin < powers.size(); ++bin) {
    double const frequency_hz = first_hz + (bin_hz * static_cast<double>(bin));
    if(frequency_hz < segment.low_hz || frequency_hz >= segment.high_hz || std::abs(frequency_hz - center_hz) < dc_hz) {
      continue;
    }
    double const index = std::round((frequency_hz - start_hz) / step_hz);
    if(index < 0 || index >= static_cast<double>(points.size())) {
      continue;
    }
    Point &point = points[static_cast<std::size_t>(index)];
    float const power = powers[bin];
    double const distance_hz = std::abs(frequency_hz - (start_hz + (index * step_hz)));
    if(point.count == 0) {
      point = {.max = power, .min = power, .first = power, .last = power, .sample = power, .sample_distance_hz = distance_hz, .sum = 0.0, .count = 0};
    }
    point.max = std::max(point.max, power);
    point.min = std::min(point.min, power);
    point.last = power;
    if(distance_hz < point.sample_distance_hz) {
      point.sample = power;
      point.sample_distance_hz = distance_hz;
    }
    point.sum += power;
    ++point.count;
  }
}

void PointDetector::finish(RfbenchDetector detector, std::span<float> levels, std::span<float> negative_levels) const {
  bool const negative = detector == RFBENCH_DETECTOR_AUTO_PEAK && !negative_levels.empty();
  for(std::size_t index = 0; index < points.size(); ++index) {
    Point const &point = points[index];
    if(point.count == 0) {
      levels[index] = static_cast<float>(nan);
      if(negative) {
        negative_levels[index] = static_cast<float>(nan);
      }
      continue;
    }
    double power = point.max;
    switch(detector) {
    case RFBENCH_DETECTOR_NEGATIVE_PEAK:
      power = point.min;
      break;
    case RFBENCH_DETECTOR_SAMPLE:
      power = point.sample;
      break;
    case RFBENCH_DETECTOR_RMS:
    case RFBENCH_DETECTOR_AVERAGE:
      power = point.sum / point.count;
      break;
    case RFBENCH_DETECTOR_NORMAL:
      // noise rises and falls within a point
      power = point.max > point.first && point.max > point.last && index % 2 == 1 ? point.min : point.max;
      break;
    default:
      break;
    }
    levels[index] = to_db(power);
    if(negative) {
      negative_levels[index] = to_db(point.min);
    }
  }
  interpolate(levels);
  if(negative) {
    interpolate(negative_levels);
  }
}

std::size_t good_fft_size(std::size_t length) { return pocketfft::detail::util::good_size_cmplx(length); }

} // namespace rfbench
