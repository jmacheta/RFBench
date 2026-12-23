#ifndef RFBENCH_MEASURE_INTERNAL_HPP
#define RFBENCH_MEASURE_INTERNAL_HPP

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/measure.hpp"

// The level scales of the trace processing and the provenance tag lookups of the noise marker, shared by the processing
// and the markers.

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
  if(unit.starts_with("dB")) {
    return Scale::db;
  }
  if(unit == "W") {
    return Scale::watt;
  }
  if(unit == "V") {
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
  switch(scale) {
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
  switch(scale) {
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
  switch(scale) {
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
  switch(scale) {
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
 * The number of values an x axis holds.
 *
 * @param axis the x axis
 *
 * @return the point count
 */
inline std::uint64_t axis_points(device::Axis const &axis) {
  if(auto const *points = std::get_if<std::vector<double>>(&axis.points); points != nullptr) {
    return points->size();
  }
  return std::get<device::Grid>(axis.points).count;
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
  if(auto const *points = std::get_if<std::vector<double>>(&axis.points); points != nullptr) {
    std::vector<double> out = *points;
    out.resize(count, out.empty() ? 0.0 : out.back());
    return out;
  }
  auto const &grid = std::get<device::Grid>(axis.points);
  double const step = count > 1 ? (grid.stop - grid.start) / static_cast<double>(count - 1) : 0.0;
  std::vector<double> out(count);
  for(auto [index, value] : enumerate(out)) {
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
  if(value == nullptr || !std::holds_alternative<std::string>(*value)) {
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
  if(parameter == nullptr) {
    return std::nullopt;
  }
  auto const *const value = provenance_of(frame, parameter->id);
  if(value == nullptr) {
    return std::nullopt;
  }
  if(auto const *real = std::get_if<double>(value); real != nullptr) {
    return *real;
  }
  if(auto const *integer = std::get_if<std::int64_t>(value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

/**
 * The detector of a channel: the parameter tagged `spectrum.detector` whose id is the channel's own `<id>.detector`
 * when the schema carries one, else the stream's `detector`.
 *
 * @param frame the frame
 * @param schema the schema
 * @param channel the channel's id
 *
 * @return the tag_value, "" when neither parameter's choice the provenance carries
 */
inline std::string detector_of(device::Frame const &frame, device::Schema const &schema, device::Id const &channel) {
  auto const *const own = parameter_with_id(schema, channel + ".detector");
  if(own != nullptr && own->tag == "spectrum.detector") {
    if(auto const tag_value = choice_tag_value(*own, frame); !tag_value.empty()) {
      return tag_value;
    }
  }
  return tag_value_of(frame, schema, "spectrum.detector");
}

/**
 * What the device's own trace mode does on one channel: the channel's `<id>.mode`, else the stream's.
 *
 * @param frame the frame
 * @param schema the schema
 * @param channel the channel's id
 *
 * @return the tag_value, "" when the device has none
 */
inline std::string device_mode_of(device::Frame const &frame, device::Schema const &schema, device::Id const &channel) {
  auto const *const own = parameter_with_id(schema, channel + ".mode");
  if(own != nullptr && own->tag == "spectrum.trace_mode") {
    return choice_tag_value(*own, frame);
  }
  return tag_value_of(frame, schema, "spectrum.trace_mode");
}

/**
 * What the noise density reads from a frame's provenance: the RBW, the ENBW ratio, the stream's detector, the device
 * trace mode and the averaging domain, by their tags.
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
 * Checks the limit lines against the limit-line rules.
 *
 * @param limits the lines
 * @param markers the stream's markers, for a line referenced to one
 * @param channels the stream's channel ids
 *
 * @return why they are refused, or nullopt when they are valid
 */
[[nodiscard]] std::optional<std::string> check_limits(std::vector<LimitSpec> const &limits, std::vector<MarkerSpec> const &markers,
                                                      std::vector<device::Id> const &channels);

/**
 * Checks the ripple tables against the ripple rules.
 *
 * @param tables the tables
 * @param window the device's last frame's x range (first, last); nullopt: the span rule is not checked
 *
 * @return why they are refused, or nullopt when they are valid
 */
[[nodiscard]] std::optional<std::string> check_ripple(std::vector<RippleTableSpec> const &tables,
                                                      std::optional<std::pair<double, double>> const &window);

// The number of values a channel holds.
inline std::size_t data_points(device::Channel const &channel) {
  if(auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    return values->size();
  }
  return std::get<std::vector<std::complex<float>>>(channel.data).size();
}

/**
 * The unwrapped phase of a complex channel in degrees: every step between neighbours larger than 180° is taken as the
 * short way round, so the result is continuous and starts at the first finite value; a non-finite point is NaN at that
 * point only and the unwrap continues from the last finite one.
 *
 * @param channel the channel
 *
 * @return the unwrapped phase, empty for a real channel
 */
[[nodiscard]] std::vector<double> unwrapped_phase(device::Channel const &channel);

/**
 * The value of one complex point in a format. The delay and unwrapped-phase levels are the callers' own arrays
 * (group_delay, unwrapped_phase), so format_level returns nullopt for both.
 *
 * @param value the point's value
 * @param format the format
 *
 * @return the value — +∞ for an SWR at |Γ| ≥ 1, which takes part — or nullopt for a non-finite one and for the
 * delay and unwrapped phase, whose arrays the callers read
 */
[[nodiscard]] std::optional<double> format_level(std::complex<double> const &value, SFormat format);

/**
 * The reference impedance Z0 of a frame's formats: the parameter tagged `vna.impedance` in the provenance, else 50 Ω —
 * no plugin carries the tag today.
 *
 * @param frame the frame
 * @param schema the device's schema, for the tag
 *
 * @return Z0 in ohms
 */
inline double z0_of(device::Frame const &frame, device::Schema const &schema) { return number_of(frame, schema, "vna.impedance").value_or(50.0); }

/**
 * Whether a channel id names a reflection S-parameter (`s11`, `s22`): the two digits equal. A transmission (`s21`,
 * `s12`) has different digits; any other id is no reflection.
 *
 * @param id the channel id
 *
 * @return true for `s11` and `s22`
 */
inline bool is_reflection_id(std::string_view id) { return id.size() == 3 && (id[0] == 's' || id[0] == 'S') && id[1] == id[2]; }

// A local maximum: a run of equal levels whose neighbours, or the trace edge, are lower.
struct Peak {
  std::size_t first = 0;
  std::size_t last = 0;
  double level = 0;
};

/**
 * The local maxima of a level sequence, highest first, then by x.
 *
 * @param levels the levels in the unit's dB scale, one per point
 *
 * @return the peaks
 */
inline std::vector<Peak> peaks_of(std::vector<double> const &levels) {
  std::vector<Peak> peaks;
  std::size_t const count = levels.size();
  std::size_t first = 0;
  while(first < count) {
    std::size_t last = first;
    while(last + 1 < count && levels[last + 1] == levels[first]) {
      ++last;
    }
    double const level = levels[first];
    bool const left_lower = first == 0 || levels[first - 1] < level;
    bool const right_lower = last + 1 == count || levels[last + 1] < level;
    // A point without a value reads as -inf and is no peak.
    if(left_lower && right_lower && level > -std::numeric_limits<double>::infinity()) {
      peaks.push_back(Peak{.first = first, .last = last, .level = level});
    }
    first = last + 1;
  }
  std::ranges::stable_sort(peaks, [](Peak const &first_peak, Peak const &second_peak) { return first_peak.level > second_peak.level; });
  return peaks;
}

/**
 * Whether a peak stands out by the excursion: on each side the level falls at least `excursion` dB below it before it
 * rises above it again or the trace ends; a side without points does not count. A point without a value (-inf) ends its
 * side like the end of the trace.
 *
 * @param levels the levels in the unit's dB scale, one per point
 * @param peak the peak
 * @param excursion the peak excursion, dB
 *
 * @return true when the peak counts
 */
inline bool stands_out(std::vector<double> const &levels, Peak const &peak, double excursion) {
  double const floor = peak.level - excursion;
  auto const falls = [&levels, &peak, floor](auto indices) {
    for(std::size_t const index : indices) {
      if(levels[index] <= floor) {
        return true;
      }
      if(levels[index] > peak.level) {
        return false;
      }
    }
    return std::ranges::empty(indices);
  };
  auto const has_value = [&levels](std::size_t index) { return levels[index] > -std::numeric_limits<double>::infinity(); };
  return falls(iota(std::size_t{0}, peak.first) | std::views::reverse | std::views::take_while(has_value)) &&
         falls(iota(peak.last + 1, levels.size()) | std::views::take_while(has_value));
}

// The log-averaging correction: the mean of the logarithm of an exponentially distributed power sits 2.51 dB below the
// logarithm of its mean.
inline constexpr double log_average_correction = 2.51;

/**
 * The noise density correction C: the detector, the device trace mode and averaging and the layer-2 trace mode decide
 * it; the reasons it carries no correction go to `warnings` in the order the rules name them.
 *
 * @param prov the frame's provenance inputs
 * @param mode the layer-2 trace mode of the trace whose channel is read
 * @param warnings where the reasons go
 *
 * @return the correction in dB, or nullopt when the rule carries none
 */
inline std::optional<double> noise_correction(Provenance const &prov, TraceMode mode, std::vector<std::string> &warnings) {
  bool const held =
      mode == TraceMode::max_hold || mode == TraceMode::min_hold || prov.device_trace_mode == "max_hold" || prov.device_trace_mode == "min_hold";
  if(held) {
    warnings.emplace_back("held trace");
    return std::nullopt;
  }
  if(prov.detector != "sample" && prov.detector != "rms") {
    warnings.emplace_back("detector " + (prov.detector.empty() ? std::string{"unknown"} : prov.detector) + " has no noise correction");
    return std::nullopt;
  }
  double correction = 0;
  if(prov.device_trace_mode == "average") {
    if(prov.average_domain == "power") {
      correction = 0;
    } else if(prov.average_domain == "log") {
      correction = log_average_correction;
    } else if(prov.average_domain.empty()) {
      warnings.emplace_back("the device average has no averaging domain in the provenance");
      return std::nullopt;
    } else {
      warnings.emplace_back("the device average's domain " + prov.average_domain + " has no noise correction");
      return std::nullopt;
    }
  } else if(mode == TraceMode::average) {
    correction = 0; // layer 2 averages in power
  } else {
    correction = prov.detector == "sample" ? log_average_correction : 0;
  }
  return correction;
}

/**
 * Checks a transducer chain against the layer-2 rules.
 *
 * @param chain the factors
 *
 * @return why it is refused, or nullopt when it is valid
 */
[[nodiscard]] std::optional<std::string> check_transducers(std::vector<TransducerSpec> const &chain);

/**
 * Checks the port extension and the fixtures against the layer-2 rules.
 *
 * @param extension the port extension
 * @param fixtures the fixtures
 *
 * @return why they are refused, or nullopt when they are valid
 */
[[nodiscard]] std::optional<std::string> check_deembed(ExtensionSpec const &extension, std::vector<FixtureSpec> const &fixtures);

/**
 * Checks the measurement against the measurement and layer-2 rules.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt when it is valid
 */
[[nodiscard]] std::optional<std::string> check_measurement(MeasurementSpec const &spec);

/**
 * The measurement's result on one frame: the ten kinds read the processed frame's first channel, before the trace math.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the tags of the provenance
 * @param spec the measurement, already checked
 * @param mode the layer-2 trace mode of the trace whose channel is the frame's first
 * @param excursion the stream's peak excursion, dB, for the peak table
 *
 * @return the result, carrying the warnings when the frame gives none
 */
[[nodiscard]] MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema, MeasurementSpec const &spec,
                                                     TraceMode mode, double excursion);

/**
 * The time domain of one frame's complex channels: the low-pass or band-pass transform for the header's `time_domain`,
 * and — when the gate is on — the gated response transformed back to frequency. The gated S of each complex channel, in
 * the frame's channel order, replaces the channel's data for every later step; a channel the gate leaves holds nullopt.
 *
 * @param frame the processed frame, its complex channels the transform's input
 * @param spec the time domain settings, mode not off and already checked
 * @param gated out: the gated S per complex channel, in frame order, nullopt where the gate leaves the channel
 *
 * @return the result for the header; `reason` set and no values when the grid or the time range is refused
 */
[[nodiscard]] TimeDomainResult time_domain_of(device::Frame const &frame, TimeDomainSpec const &spec,
                                              std::vector<std::optional<std::vector<std::complex<float>>>> &gated);

} // namespace rfbench::measure

#endif
