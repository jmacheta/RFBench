// The input level warning: the frame's highest `dBm` level against the device's maximum safe input, the server's
// per-frame check that carries the `input_warning` header field.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <variant>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace rfbench::measure {
namespace {

// The near band: a level this many dB below the maximum still warns `near`.
constexpr double near_band_db = 10.0;

// The tag of the schema parameter that carries the device's maximum safe input.
constexpr std::string_view max_input_tag = "device.max_input_level";

} // namespace

std::optional<InputWarning> input_warning(device::Frame const &frame, device::Schema const &schema, device::Values const &values) {
  auto const *const parameter = device::find_tagged(schema.parameters, max_input_tag);
  if(parameter == nullptr) {
    return std::nullopt; // the device carries no maximum: no frame of it is ever warned
  }
  auto const *const value = device::find_value(values, parameter->id);
  if(value == nullptr) {
    return std::nullopt; // the value is not known yet
  }
  auto const maximum = device::as_number(*value);
  if(!maximum.has_value() || !std::isfinite(*maximum)) {
    return std::nullopt;
  }
  // The frame's highest level: the maximum of its `dBm` real channels, as the device reports them; a complex or
  // another-unit channel takes no part.
  std::optional<double> level;
  for(auto const &channel : frame.channels) {
    if(channel.unit != "dBm") {
      continue;
    }
    if(auto const *samples = std::get_if<std::vector<float>>(&channel.data)) {
      for(float const sample : *samples) {
        if(!level.has_value() || sample > *level) {
          level = sample;
        }
      }
    }
  }
  if(!level.has_value()) {
    return std::nullopt;
  }
  if(*level >= *maximum) {
    return InputWarning{.state = InputState::over, .level = *level, .max = *maximum};
  }
  if(*level >= *maximum - near_band_db) {
    return InputWarning{.state = InputState::near, .level = *level, .max = *maximum};
  }
  return std::nullopt;
}

} // namespace rfbench::measure
