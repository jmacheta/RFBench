// The IQ source of the tests of what is computed from IQ: a schema with one IQ stream, tones and consecutive blocks.
#pragma once

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"

namespace rfbench::iq_test {

using Samples = std::vector<std::complex<float>>;

constexpr double rate = 1.024e6; // 4096 points: 250 Hz bins
constexpr double center = 100e6;

inline device::Schema iq_schema() {
  device::Schema schema;
  for(auto const *id : {"iq.center", "iq.sample_rate"}) {
    device::Parameter parameter{};
    parameter.id = id;
    parameter.tag = id;
    parameter.type = device::Type::real;
    schema.parameters.push_back(parameter);
  }
  device::Parameter rbw{};
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  schema.parameters.push_back(rbw);
  schema.streams.push_back(
      device::Stream{.id = "rx", .label = "RX", .kind = device::StreamKind::iq, .channels = {"rx[1]"}, .group = "", .source = ""});
  return schema;
}

// A tone of the amplitude at `offset` Hz from the center, sample n counted from `first`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the amplitude and the offset, in the order of the comment
inline Samples tone(double amplitude, double offset, std::size_t count, std::size_t first = 0) {
  Samples samples(count);
  for(std::size_t n = 0; n < count; ++n) {
    double const phase = 2 * std::numbers::pi * offset * static_cast<double>(first + n) / rate;
    samples[n] = std::complex<float>(std::polar(amplitude, phase));
  }
  return samples;
}

// The IQ source of a test: consecutive blocks with their sequence numbers and stream time.
struct Source {
  std::uint64_t sequence = 0;
  double time = 0;
  double tuned = center;
  double sample_rate = rate;
  std::string unit;

  device::Frame block(Samples samples) {
    device::Frame frame{};
    frame.stream = "rx";
    frame.sequence = ++sequence;
    frame.settings_sequence = 1;
    double const length = static_cast<double>(samples.size()) / sample_rate;
    frame.x =
        device::Axis{.points = device::Grid{.start = time, .stop = time + length, .count = static_cast<std::uint32_t>(samples.size())}, .unit = "s"};
    time += length;
    frame.provenance = {{"iq.center", tuned}, {"iq.sample_rate", sample_rate}, {"rbw", 1000.0}};
    frame.channels.push_back(device::Channel{.id = "rx[1]", .unit = unit, .data = std::move(samples)});
    return frame;
  }
};

} // namespace rfbench::iq_test
