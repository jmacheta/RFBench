#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <variant>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/levels.hpp"
#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// A level this many dB below the maximum still warns `near`.
constexpr double near_band_db = 10.0;

constexpr std::string_view max_input_tag = "device.max_input_level";

// A swept analyzer shows its own oscillator at 0 Hz, often above the maximum: this many RBW from there say nothing of the input.
constexpr double zero_leakage_rbws = 1.5;

// Below 0 without an RBW.
double leakage_end(device::Frame const &frame, device::Schema const &schema) {
  auto const *const parameter = frame.x.unit == "Hz" ? device::find_tagged(schema.parameters, "spectrum.rbw") : nullptr;
  auto const *const value = parameter == nullptr ? nullptr : device::find_value(frame.provenance, parameter->id);
  auto const rbw = value == nullptr ? std::nullopt : device::as_number(*value);
  return rbw.has_value() ? *rbw * zero_leakage_rbws : -1;
}

} // namespace

std::optional<InputWarning> input_warning(device::Frame const &frame, device::Schema const &schema, device::Values const &values) {
  auto const *const parameter = device::find_tagged(schema.parameters, max_input_tag);
  if(parameter == nullptr) {
    return std::nullopt; // the device carries no maximum
  }
  auto const *const value = device::find_value(values, parameter->id);
  if(value == nullptr) {
    return std::nullopt; // the value is not known yet
  }
  auto const maximum = device::as_number(*value);
  if(!maximum.has_value() || !std::isfinite(*maximum)) {
    return std::nullopt;
  }
  // A complex channel or one whose unit is no power takes no part.
  double const leaks_to = leakage_end(frame, schema);
  std::optional<double> level;
  for(auto const &channel : frame.channels) {
    auto const unit = LevelUnit::of(channel.unit);
    if(!unit.has_value()) {
      continue;
    }
    if(auto const *samples = std::get_if<std::vector<float>>(&channel.data)) {
      auto const coords = x_values(frame.x, samples->size());
      for(auto const [sample, at_x] : std::views::zip(*samples, coords)) {
        if(std::abs(at_x) <= leaks_to || std::isnan(sample)) {
          continue;
        }
        if(double const dbm = unit->dbm(sample); !level.has_value() || dbm > *level) {
          level = dbm;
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
