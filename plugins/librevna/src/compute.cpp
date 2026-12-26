#include "compute.hpp"
#include "librevna_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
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

} // namespace

std::vector<ExcitedPort> excited_ports(std::string_view sparameters) {
  if(sparameters == "full") {
    return {{.port = 1, .stage = 0}, {.port = 2, .stage = 1}};
  }
  if(sparameters == "reverse") {
    return {{.port = 2, .stage = 0}};
  }
  return {{.port = 1, .stage = 0}}; // forward, and the copy's default
}

std::vector<std::string> sparameter_channels(std::string_view sparameters) {
  if(sparameters == "full") {
    return {"s11", "s21", "s12", "s22"};
  }
  if(sparameters == "reverse") {
    return {"s12", "s22"};
  }
  return {"s11", "s21"};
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
  std::vector<double> means;
  means.reserve(counts.size());
  for(std::size_t index = 0; index < counts.size(); ++index) {
    means.push_back(counts[index] == 0 || index >= sums.size() ? std::numeric_limits<double>::quiet_NaN()
                                                               : sums[index] / static_cast<double>(counts[index]));
  }
  return means;
}

std::vector<std::vector<std::complex<double>>> mean_complex(std::span<std::vector<std::complex<double>> const> sums,
                                                            std::span<std::uint32_t const> counts) {
  std::vector<std::vector<std::complex<double>>> means;
  for(std::vector<std::complex<double>> const &channel : sums) {
    std::vector<std::complex<double>> averaged;
    averaged.reserve(counts.size());
    for(std::size_t index = 0; index < counts.size(); ++index) {
      averaged.push_back(counts[index] == 0 || index >= channel.size() ? nan_value() : channel[index] / static_cast<double>(counts[index]));
    }
    means.push_back(std::move(averaged));
  }
  return means;
}

void apply_trace_hold(std::string_view mode, std::span<double const> const current, std::vector<float> &held) {
  if(mode == "clear_write" || held.size() != current.size()) {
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
    held.at(index) = mode == "max_hold" ? std::max(held.at(index), value) : std::min(held.at(index), value);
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

void apply_trace_hold(std::string_view mode, std::span<std::complex<double> const> const current, std::vector<std::complex<float>> &held) {
  bool const fresh = mode == "clear_write" || held.size() != current.size();
  held.resize(current.size());
  for(std::size_t index = 0; index < held.size(); ++index) {
    std::complex<float> const value{static_cast<float>(current[index].real()), static_cast<float>(current[index].imag())};
    // A NaN compares false and leaves the hold.
    bool const wins = mode == "max_hold" ? std::abs(value) > std::abs(held[index]) : std::abs(value) < std::abs(held[index]);
    if(fresh || wins || std::isnan(std::abs(held[index]))) {
      held[index] = value;
    }
  }
}

Axis frequency_axis(std::span<double const> frequencies) {
  Axis axis;
  axis.unit = "Hz";
  if(frequencies.size() < 2) {
    axis.points = std::vector<double>{frequencies.begin(), frequencies.end()};
    return axis;
  }
  double const step = (frequencies.back() - frequencies.front()) / static_cast<double>(frequencies.size() - 1);
  bool const uniform = std::ranges::all_of(enumerate(frequencies), [&](auto const &entry) {
    return std::abs(std::get<1>(entry) - (frequencies.front() + (static_cast<double>(std::get<0>(entry)) * step))) <= uniform_tolerance_hz;
  });
  if(uniform) {
    axis.points = Grid{.start = frequencies.front(), .stop = frequencies.back(), .count = static_cast<std::uint32_t>(frequencies.size())};
  } else {
    axis.points = std::vector<double>{frequencies.begin(), frequencies.end()};
  }
  return axis;
}

Axis power_axis(std::span<double const> powers_dbm) {
  Axis axis;
  axis.unit = "dBm";
  if(powers_dbm.size() < 2) {
    axis.points = std::vector<double>{powers_dbm.begin(), powers_dbm.end()};
    return axis;
  }
  double const step = (powers_dbm.back() - powers_dbm.front()) / static_cast<double>(powers_dbm.size() - 1);
  bool const uniform = std::ranges::all_of(enumerate(powers_dbm), [&](auto const &entry) {
    return std::abs(std::get<1>(entry) - (powers_dbm.front() + (static_cast<double>(std::get<0>(entry)) * step))) <= uniform_tolerance_db;
  });
  if(uniform) {
    axis.points = Grid{.start = powers_dbm.front(), .stop = powers_dbm.back(), .count = static_cast<std::uint32_t>(powers_dbm.size())};
  } else {
    axis.points = std::vector<double>{powers_dbm.begin(), powers_dbm.end()};
  }
  return axis;
}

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
