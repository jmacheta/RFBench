#include "compute.hpp"
#include "librevna_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::uint8_t source_port1 = 0x01; // PacketConstants.h:42
constexpr std::uint8_t source_port2 = 0x02;
constexpr std::uint8_t source_reference = 0x10;
constexpr double uniform_tolerance_hz = 1.0;  // a frequency list this close to a grid is one
constexpr double uniform_tolerance_db = 0.02; // a power list this close to a grid is one
constexpr double seconds_from_us = 1e-6;      // the device's zero-span times are in µs

[[nodiscard]] std::complex<double> nan_value() { return {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()}; }

[[nodiscard]] std::uint8_t port_mask(std::uint8_t port) RFBENCH_PRE(port == 1 || port == 2) { return port == 2 ? source_port2 : source_port1; }

// A grid when the values lie on one within the tolerance, else the list.
[[nodiscard]] Axis axis_of(std::span<double const> values, std::string unit, double tolerance) {
  Axis axis{.points = std::vector<double>{values.begin(), values.end()}, .unit = std::move(unit)};
  if(values.size() < 2) {
    return axis;
  }
  double const step = (values.back() - values.front()) / static_cast<double>(values.size() - 1);
  bool const uniform = std::ranges::all_of(enumerate(values), [&](auto const &entry) {
    return std::abs(std::get<1>(entry) - (values.front() + (static_cast<double>(std::get<0>(entry)) * step))) <= tolerance;
  });
  if(uniform) {
    axis.points = Grid{.start = values.front(), .stop = values.back(), .count = static_cast<std::uint32_t>(values.size())};
  }
  return axis;
}

template <class T>
[[nodiscard]] std::vector<T> means_of(std::span<T const> sums, std::span<std::uint32_t const> counts, T none)
    RFBENCH_PRE(sums.size() == counts.size()) {
  std::vector<T> means;
  means.reserve(counts.size());
  for(auto const &[sum, count] : std::views::zip(sums, counts)) {
    means.push_back(count == 0 ? none : sum / static_cast<double>(count));
  }
  return means;
}

} // namespace

std::span<ExcitedPort const> excited_ports(SParameterSet set) {
  static constexpr std::array<ExcitedPort, 1> forward{{{.port = 1, .stage = 0}}};
  static constexpr std::array<ExcitedPort, 2> full{{{.port = 1, .stage = 0}, {.port = 2, .stage = 1}}};
  static constexpr std::array<ExcitedPort, 1> reverse{{{.port = 2, .stage = 0}}};
  switch(set) {
  case SParameterSet::full:
    return full;
  case SParameterSet::reverse:
    return reverse;
  case SParameterSet::forward:
    break;
  }
  return forward;
}

std::vector<std::string> sparameter_channels(SParameterSet set) {
  std::vector<std::string> channels;
  for(ExcitedPort const &excited : excited_ports(set)) {
    std::string const from = std::to_string(excited.port);
    channels.push_back("s1" + from);
    channels.push_back("s2" + from);
  }
  return channels;
}

std::vector<std::complex<double>> sparameters_of(VnaDatapoint const &point, std::span<ExcitedPort const> const ports) {
  std::vector<std::complex<double>> values;
  for(ExcitedPort const &excited : ports) {
    auto const reference = receiver_value(point, excited.stage, port_mask(excited.port) | source_reference);
    for(std::uint8_t const port : {std::uint8_t{1}, std::uint8_t{2}}) {
      auto const input = receiver_value(point, excited.stage, port_mask(port));
      values.push_back(input.value_or(nan_value()) / reference.value_or(nan_value()));
    }
  }
  return values;
}

float to_dbm(float linear) { return static_cast<float>(20.0 * std::log10(static_cast<double>(linear))); }

std::vector<double> mean_per_point(std::span<double const> sums, std::span<std::uint32_t const> const counts) {
  return means_of(sums, counts, std::numeric_limits<double>::quiet_NaN());
}

std::vector<std::vector<std::complex<double>>> mean_complex(std::span<std::vector<std::complex<double>> const> sums,
                                                            std::span<std::uint32_t const> counts) {
  std::vector<std::vector<std::complex<double>>> means;
  for(std::vector<std::complex<double>> const &channel : sums) {
    means.push_back(means_of(std::span{channel}, counts, nan_value()));
  }
  return means;
}

void apply_trace_hold(TraceMode mode, std::span<double const> const current, std::vector<float> &held) {
  if(mode == TraceMode::clear_write || held.size() != current.size()) {
    held.assign(current.begin(), current.end()); // the first cycle fills the hold; clear_write overwrites every cycle
    return;
  }
  for(std::size_t index = 0; index < held.size(); ++index) {
    auto const value = static_cast<float>(current[index]);
    if(std::isnan(value)) {
      continue; // a point no pass carried keeps what the hold has
    }
    if(std::isnan(held.at(index))) {
      held.at(index) = value; // a point the first cycle lost
      continue;
    }
    held.at(index) = mode == TraceMode::max_hold ? std::max(held.at(index), value) : std::min(held.at(index), value);
  }
}

void average_levels(std::span<double const> const current, std::int64_t sweeps, std::vector<float> &held) {
  if(sweeps <= 1 || held.size() != current.size()) {
    held.assign(current.begin(), current.end());
    return;
  }
  for(std::size_t index = 0; index < held.size(); ++index) {
    double const mean = static_cast<double>(held[index]) * static_cast<double>(held[index]);
    double const power = current[index] * current[index];
    if(std::isnan(mean)) {
      held[index] = static_cast<float>(current[index]);
    } else if(!std::isnan(power)) {
      held[index] = static_cast<float>(std::sqrt(mean + ((power - mean) / static_cast<double>(sweeps))));
    }
  }
}

void apply_trace_hold(TraceMode mode, std::span<std::complex<double> const> const current, std::vector<std::complex<float>> &held) {
  bool const fresh = mode == TraceMode::clear_write || held.size() != current.size();
  held.resize(current.size());
  for(std::size_t index = 0; index < held.size(); ++index) {
    std::complex<float> const value{static_cast<float>(current[index].real()), static_cast<float>(current[index].imag())};
    // A NaN compares false and leaves the hold.
    bool const wins = mode == TraceMode::max_hold ? std::abs(value) > std::abs(held[index]) : std::abs(value) < std::abs(held[index]);
    if(fresh || wins || std::isnan(std::abs(held[index]))) {
      held[index] = value;
    }
  }
}

Axis frequency_axis(std::span<double const> frequencies) { return axis_of(frequencies, "Hz", uniform_tolerance_hz); }

Axis power_axis(std::span<double const> powers_dbm) { return axis_of(powers_dbm, "dBm", uniform_tolerance_db); }

Axis time_axis(std::span<double const> times_us) {
  Axis axis;
  axis.unit = "s";
  std::vector<double> seconds;
  seconds.reserve(times_us.size());
  for(double const &microseconds : times_us) {
    seconds.push_back(microseconds * seconds_from_us);
  }
  axis.points = std::move(seconds);
  return axis;
}

} // namespace rfbench::plugins::librevna
