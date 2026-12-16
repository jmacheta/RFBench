#ifndef RFBENCH_MEASURE_INTERNAL_HPP
#define RFBENCH_MEASURE_INTERNAL_HPP

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/measure.hpp"

// The level scales of doc/measurement.md#trace-processing and the provenance tag lookups of
// doc/measurement.md#noise-marker, shared by the processing and the markers.

namespace rfbench::measure {

using std::views::enumerate;
using std::views::iota;

// How a channel's unit maps to power: a dB unit, watts, volts, or none (plain values).
enum class Scale : std::uint8_t { db, watt, volt, plain };

/**
 * The scale of a unit.
 *
 * @param unit the channel unit
 *
 * @return db for a unit starting with "dB", watt for "W", volt for "V", plain otherwise
 */
inline Scale scale_of(std::string_view unit) {
  if (unit.starts_with("dB")) {
    return Scale::db;
  }
  if (unit == "W") {
    return Scale::watt;
  }
  if (unit == "V") {
    return Scale::volt;
  }
  return Scale::plain;
}

/**
 * A level as linear power (plain values pass through).
 *
 * @param value the level in the unit
 * @param scale the unit's scale
 *
 * @return the power
 */
inline double to_power(double value, Scale scale) {
  switch (scale) {
  case Scale::db:
    return std::pow(10.0, value / 10.0);
  case Scale::volt:
    return value * value;
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return value;
}

/**
 * A linear power back in the unit.
 *
 * @param power the power
 * @param scale the unit's scale
 *
 * @return the level in the unit
 */
inline double from_power(double power, Scale scale) {
  switch (scale) {
  case Scale::db:
    return 10.0 * std::log10(power);
  case Scale::volt:
    return std::sqrt(power);
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return power;
}

/**
 * A level in dB, the scale markers compare in (plain values pass through).
 *
 * @param value the level in the unit
 * @param scale the unit's scale
 *
 * @return the level in dB
 */
inline double to_db(double value, Scale scale) {
  switch (scale) {
  case Scale::watt:
    return 10.0 * std::log10(value);
  case Scale::volt:
    return 20.0 * std::log10(std::abs(value));
  case Scale::db:
  case Scale::plain:
    break;
  }
  return value;
}

/**
 * A level in dB back in the unit.
 *
 * @param level the level in dB
 * @param scale the unit's scale
 *
 * @return the level in the unit
 */
inline double from_db(double level, Scale scale) {
  switch (scale) {
  case Scale::watt:
    return std::pow(10.0, level / 10.0);
  case Scale::volt:
    return std::pow(10.0, level / 20.0);
  case Scale::db:
  case Scale::plain:
    break;
  }
  return level;
}

/**
 * The parameter of a schema with an id.
 *
 * @param schema the schema
 * @param id the parameter id
 *
 * @return the parameter, or nullptr
 */
inline device::Parameter const *parameter_with_id(device::Schema const &schema, std::string_view id) {
  auto const found = std::ranges::find(schema.parameters, id, &device::Parameter::id);
  return found == schema.parameters.end() ? nullptr : &*found;
}

/**
 * The x values of a frame's axis, one per point.
 *
 * @param axis the x axis
 * @param count the number of points of the channel
 *
 * @return the x values
 */
inline std::vector<double> x_values(device::Axis const &axis, std::size_t count) {
  if (auto const *points = std::get_if<std::vector<double>>(&axis.points); points != nullptr) {
    std::vector<double> out = *points;
    out.resize(count, out.empty() ? 0.0 : out.back());
    return out;
  }
  auto const &grid = std::get<device::Grid>(axis.points);
  double const step = count > 1 ? (grid.stop - grid.start) / static_cast<double>(count - 1) : 0.0;
  std::vector<double> out(count);
  for (auto [index, value] : enumerate(out)) {
    value = grid.start + (static_cast<double>(index) * step);
  }
  return out;
}

/**
 * The parameter of a schema that carries a tag.
 *
 * @param schema the schema
 * @param tag the tag
 *
 * @return the parameter, or nullptr
 */
inline device::Parameter const *tagged(device::Schema const &schema, std::string_view tag) {
  auto const found = std::ranges::find(schema.parameters, tag, &device::Parameter::tag);
  return found == schema.parameters.end() ? nullptr : &*found;
}

/**
 * The provenance value of a parameter id.
 *
 * @param frame the frame
 * @param id the parameter id
 *
 * @return the value, or nullptr when the provenance has none
 */
inline device::Value const *provenance_of(device::Frame const &frame, device::Id const &id) {
  auto const found = std::ranges::find(frame.provenance, id, &std::pair<device::Id, device::Value>::first);
  return found == frame.provenance.end() ? nullptr : &found->second;
}

/**
 * The tag_value of the option of a choice parameter whose id a frame's provenance carries.
 *
 * @param parameter the choice parameter
 * @param frame the frame
 *
 * @return the tag_value, "" when the provenance carries none of the parameter's choices
 */
inline std::string choice_tag_value(device::Parameter const &parameter, device::Frame const &frame) {
  auto const *const value = provenance_of(frame, parameter.id);
  if (value == nullptr || !std::holds_alternative<std::string>(*value)) {
    return {};
  }
  auto const choice = std::ranges::find(parameter.choices, std::get<std::string>(*value), &device::Choice::id);
  return choice == parameter.choices.end() ? std::string{} : choice->tag_value;
}

/**
 * The tag_value of the option of the parameter tagged `tag` whose id a frame's provenance carries.
 *
 * @param frame the frame
 * @param schema the schema
 * @param tag the semantic tag
 *
 * @return the tag_value, "" when the device has no such parameter or the provenance none of its choices
 */
inline std::string tag_value_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = tagged(schema, tag);
  return parameter == nullptr ? std::string{} : choice_tag_value(*parameter, frame);
}

/**
 * The number a frame's provenance carries for the parameter tagged `tag`.
 *
 * @param frame the frame
 * @param schema the schema
 * @param tag the semantic tag
 *
 * @return the number, or nullopt when the device has no such parameter or the provenance none
 */
inline std::optional<double> number_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = tagged(schema, tag);
  if (parameter == nullptr) {
    return std::nullopt;
  }
  auto const *const value = provenance_of(frame, parameter->id);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (auto const *real = std::get_if<double>(value); real != nullptr) {
    return *real;
  }
  if (auto const *integer = std::get_if<std::int64_t>(value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

/**
 * The detector of a channel (doc/measurement.md#noise-marker): the parameter tagged `spectrum.detector` whose id is
 * the channel's own `<id>.detector` when the schema carries one, else the stream's `detector`.
 *
 * @param frame the frame
 * @param schema the schema
 * @param channel the channel's id
 *
 * @return the tag_value, "" when neither parameter's choice the provenance carries
 */
inline std::string detector_of(device::Frame const &frame, device::Schema const &schema, device::Id const &channel) {
  auto const *const own = parameter_with_id(schema, channel + ".detector");
  if (own != nullptr && own->tag == "spectrum.detector") {
    if (auto const tag_value = choice_tag_value(*own, frame); !tag_value.empty()) {
      return tag_value;
    }
  }
  return tag_value_of(frame, schema, "spectrum.detector");
}

/**
 * What the noise density reads from a frame's provenance (doc/measurement.md#noise-marker): the RBW, the ENBW ratio,
 * the stream's detector, the device trace mode and the averaging domain, by their tags.
 *
 * @param frame the frame
 * @param schema the schema
 *
 * @return the inputs; `detector` is per channel and replaced by detector_of at the marker
 */
inline Provenance provenance_inputs(device::Frame const &frame, device::Schema const &schema) {
  return Provenance{.rbw = number_of(frame, schema, "spectrum.rbw"),
                    .enbw_ratio = number_of(frame, schema, "spectrum.enbw_ratio"),
                    .detector = tag_value_of(frame, schema, "spectrum.detector"),
                    .device_trace_mode = tag_value_of(frame, schema, "spectrum.trace_mode"),
                    .average_domain = tag_value_of(frame, schema, "spectrum.average_domain")};
}

/**
 * Checks the limit lines against the rules of doc/measurement.md#limit-lines.
 *
 * @param limits the lines
 * @param markers the stream's markers, for a line referenced to one
 * @param channels the stream's channel ids
 *
 * @return why they are refused, or nullopt when they are valid
 */
[[nodiscard]] std::optional<std::string> check_limits(std::vector<LimitSpec> const &limits,
                                                      std::vector<MarkerSpec> const &markers,
                                                      std::vector<device::Id> const &channels);

} // namespace rfbench::measure

#endif
