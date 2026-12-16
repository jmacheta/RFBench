// The input level warning of doc/measurement.md#input-warning: the frame's highest `dBm` level against the device's
// maximum safe input, the server's per-frame check that carries the `input_warning` header field.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <variant>

#include "rfbench/measure/measure.hpp"

namespace rfbench::measure {
namespace {

// The near band of doc/measurement.md#input-warning: a level this many dB below the maximum still warns `near`.
constexpr double near_band_db = 10.0;

// The tag of the schema parameter that carries the device's maximum safe input (device model §5).
constexpr std::string_view max_input_tag = "device.max_input_level";

// A Value as a finite double, when it carries one.
std::optional<double> as_double(device::Value const &value) {
  if (auto const *real = std::get_if<double>(&value)) {
    return std::isfinite(*real) ? std::optional<double>{*real} : std::nullopt;
  }
  if (std::get_if<std::int64_t>(&value) != nullptr) {
    return static_cast<double>(std::get<std::int64_t>(value));
  }
  return std::nullopt;
}

} // namespace

std::optional<InputWarning> input_warning(device::Frame const &frame, device::Schema const &schema,
                                          device::Values const &values) {
  auto const tagged = std::ranges::find_if(schema.parameters,
                                           [](auto const &parameter) { return parameter.tag == max_input_tag; });
  if (tagged == schema.parameters.end()) {
    return std::nullopt; // the device carries no maximum: no frame of it is ever warned
  }
  auto const entry = std::ranges::find_if(values, [&](auto const &held) { return held.first == tagged->id; });
  if (entry == values.end()) {
    return std::nullopt; // the value is not known yet
  }
  auto const maximum = as_double(entry->second);
  if (!maximum.has_value()) {
    return std::nullopt;
  }
  // The frame's highest level: the maximum of its `dBm` real channels, as the device reports them
  // (doc/measurement.md#input-warning); a complex or another-unit channel takes no part.
  std::optional<double> level;
  for (auto const &channel : frame.channels) {
    if (channel.unit != "dBm") {
      continue;
    }
    if (auto const *samples = std::get_if<std::vector<float>>(&channel.data)) {
      for (float const sample : *samples) {
        if (!level.has_value() || sample > *level) {
          level = sample;
        }
      }
    }
  }
  if (!level.has_value()) {
    return std::nullopt;
  }
  if (*level >= *maximum) {
    return InputWarning{.state = InputState::over, .level = *level, .max = *maximum};
  }
  if (*level >= *maximum - near_band_db) {
    return InputWarning{.state = InputState::near, .level = *level, .max = *maximum};
  }
  return std::nullopt;
}

} // namespace rfbench::measure