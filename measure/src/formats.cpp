// The VNA formats: the protocol names, the formats of one complex point, the unwrapped phase and the group delay over
// an aperture.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The protocol names of the formats.
constexpr std::array<std::pair<std::string_view, SFormat>, 8> format_names{{
    {"logmag", SFormat::logmag},
    {"phase", SFormat::phase},
    {"delay", SFormat::delay},
    {"swr", SFormat::swr},
    {"mag", SFormat::mag},
    {"re", SFormat::re},
    {"im", SFormat::im},
    {"unwrap", SFormat::unwrap},
}};

// The unit each format's values carry.
constexpr std::array<std::pair<SFormat, std::string_view>, 8> format_units{{
    {SFormat::logmag, "dB"},
    {SFormat::phase, "°"},
    {SFormat::delay, "s"},
    {SFormat::swr, ""},
    {SFormat::mag, ""},
    {SFormat::re, ""},
    {SFormat::im, ""},
    {SFormat::unwrap, "°"},
}};

constexpr double infinity = std::numeric_limits<double>::infinity();

// A full circle in degrees and the radian-to-degree factor.
constexpr double degrees_per_cycle = 360.0;
constexpr double radians_to_degrees = 180.0 / std::numbers::pi;

} // namespace

std::optional<SFormat> s_format(std::string_view name) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(format_names, name, &std::pair<std::string_view, SFormat>::first);
  return found == format_names.end() ? std::nullopt : std::optional<SFormat>{found->second};
}

std::string_view s_format_name(SFormat format) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(format_names, format, &std::pair<std::string_view, SFormat>::second);
  return found == format_names.end() ? std::string_view{"logmag"} : found->first;
}

std::string_view s_format_unit(SFormat format) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(format_units, format, &std::pair<SFormat, std::string_view>::first);
  return found == format_units.end() ? std::string_view{""} : found->second;
}

std::vector<double> unwrapped_phase(device::Channel const &channel) {
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr) {
    return {};
  }
  std::vector<double> out(values->size());
  double offset = 0;
  double previous = 0;
  bool started = false;
  for(auto [index, value] : enumerate(*values)) {
    if(!std::isfinite(value.real()) || !std::isfinite(value.imag())) {
      // A non-finite point is NaN at that point only; the unwrap continues from the last finite one, so the phases and
      // the delays after it stay finite.
      out[static_cast<std::size_t>(index)] = NAN;
      continue;
    }
    double const wrapped = std::atan2(value.imag(), value.real()) * radians_to_degrees;
    if(started) {
      offset -= degrees_per_cycle * std::round((wrapped - previous) / degrees_per_cycle);
    }
    previous = wrapped;
    started = true;
    out[static_cast<std::size_t>(index)] = wrapped + offset;
  }
  return out;
}

std::optional<double> format_level(std::complex<double> const &value, SFormat format) {
  double const squared = (value.real() * value.real()) + (value.imag() * value.imag());
  double const magnitude = std::sqrt(squared);
  double out = 0;
  switch(format) {
  case SFormat::logmag:
    out = 10.0 * std::log10(squared);
    break;
  case SFormat::mag:
    out = magnitude;
    break;
  case SFormat::phase:
    out = std::atan2(value.imag(), value.real()) * radians_to_degrees;
    break;
  case SFormat::swr:
    out = magnitude >= 1.0 ? infinity : (1.0 + magnitude) / (1.0 - magnitude);
    break;
  case SFormat::re:
    out = value.real();
    break;
  case SFormat::im:
    out = value.imag();
    break;
  case SFormat::unwrap:
  case SFormat::delay:
    // A single point holds neither an unwrapped phase nor a group delay; the callers read the trace's arrays.
    return std::nullopt;
  }
  // SWR at |Γ| ≥ 1 is +∞, a level that takes part and fails every upper limit and ripple max; every other non-finite
  // value stays out.
  if(format == SFormat::swr && out == infinity) {
    return std::optional<double>{infinity};
  }
  return std::isfinite(out) ? std::optional<double>{out} : std::nullopt;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): reference impedance, delay and unwrapped phase are distinct; a wrapper type adds noise
PointFormats point_formats(std::complex<double> const &gamma, double reference_ohm, double delay, double unwrap) {
  PointFormats out;
  out.re = gamma.real();
  out.im = gamma.imag();
  double const squared = (out.re * out.re) + (out.im * out.im);
  double const magnitude = std::sqrt(squared);
  out.mag = magnitude;
  out.logmag = 10.0 * std::log10(squared);
  out.rl = -10.0 * std::log10(squared);
  out.phase = std::atan2(out.im, out.re) * radians_to_degrees;
  out.unwrap = unwrap;
  out.swr = magnitude >= 1.0 ? infinity : (1.0 + magnitude) / (1.0 - magnitude);
  // Z = Z0·(1 + Γ) / (1 − Γ), computed as Z0·(1 + Γ)(1 − Γ*) / |1 − Γ|².
  double const denominator = ((1.0 - out.re) * (1.0 - out.re)) + (out.im * out.im);
  if(denominator == 0.0) {
    // Γ = 1: Z infinite, Y zero.
    out.z_r = out.z_x = out.z_mag = infinity;
  } else {
    out.z_r = (reference_ohm * (1.0 - squared)) / denominator;
    out.z_x = (reference_ohm * 2 * out.im) / denominator;
    out.z_mag = std::hypot(out.z_r, out.z_x);
    double const z_squared = out.z_mag * out.z_mag;
    if(z_squared == 0.0) {
      // Γ = −1: Z zero, Y infinite.
      out.g = out.b = infinity;
      out.y_mag = infinity;
    } else {
      // Y = 1/Z = Z* / |Z|².
      out.g = out.z_r / z_squared;
      out.b = -out.z_x / z_squared;
      out.y_mag = 1.0 / out.z_mag;
    }
  }
  out.delay = delay;
  return out;
}

std::vector<double> group_delay(device::Channel const &channel, std::vector<double> const &freqs, DelayAperture const &aperture) {
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr) {
    return {};
  }
  std::size_t const count = values->size();
  // A channel whose size differs from the frequency axis holds no window to slope.
  if(freqs.size() != count) {
    return {};
  }
  std::vector<double> const phase = unwrapped_phase(channel);
  std::vector<double> out(count);
  // An axis that does not ascend has no slope: every delay is NaN.
  if(std::ranges::adjacent_find(freqs, [](double const left, double const right) { return right < left; }) != freqs.end()) {
    std::ranges::fill(out, NAN);
    return out;
  }
  std::size_t low = 0;
  std::size_t high = 0;
  for(auto index : iota(std::size_t{0}, count)) {
    if(aperture.hz) {
      // Both window ends only move forward while the frequencies ascend.
      double const half = aperture.value / 2.0;
      while(freqs[index] - freqs[low] > half) {
        ++low;
      }
      while(high + 1 < count && (freqs[high + 1] - freqs[index]) <= half) {
        ++high;
      }
      if(high == low) {
        // An aperture narrower than one point step holds a single point: clamp it to ±1 point, so the delay stays
        // finite instead of NaN everywhere.
        low = index >= 1 ? index - 1 : 0;
        high = high + 1 < count ? high + 1 : count - 1;
      }
    } else {
      auto const points = static_cast<std::size_t>(std::lround(aperture.value));
      low = index >= points ? index - points : 0;
      high = std::min(count - 1, index + points);
    }
    double const freq_step = freqs[high] - freqs[low];
    out[index] = freq_step == 0.0 ? NAN : -((phase[high] - phase[low]) / (degrees_per_cycle * freq_step));
  }
  return out;
}

std::vector<double> format_levels(device::Channel const &channel, SFormat format, std::vector<double> const &freqs, DelayAperture const &aperture) {
  if(format == SFormat::delay) {
    return group_delay(channel, freqs, aperture);
  }
  return format == SFormat::unwrap ? unwrapped_phase(channel) : std::vector<double>{};
}

/**
 * The level of one channel point in the scale the line compares in: the value for a real channel, the point's value
 * in the line's format for a complex one; nullopt for a non-finite level.
 *
 * @param channel the channel
 * @param index the point's index
 * @param format the line's format, for a complex channel
 * @param levels the channel's group delay in s for the `delay` format or its unwrapped phase in ° for `unwrap`;
 * empty for any other format
 *
 * @return the level, or nullopt
 */
std::optional<double> point_level(device::Channel const &channel, std::size_t index, SFormat format, std::vector<double> const &levels) {
  if(auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    double const value = (*values)[index];
    return std::isfinite(value) ? std::optional<double>{value} : std::nullopt;
  }
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr || index >= values->size()) {
    return std::nullopt;
  }
  if(format == SFormat::delay || format == SFormat::unwrap) {
    if(index >= levels.size()) {
      return std::nullopt;
    }
    double const level = levels[index];
    return std::isfinite(level) ? std::optional<double>{level} : std::nullopt;
  }
  auto const value = (*values)[index];
  return format_level(std::complex<double>{value.real(), value.imag()}, format);
}

} // namespace rfbench::measure
