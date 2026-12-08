#include "rfbench/api_json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace rfbench {

namespace {

using nlohmann::ordered_json;
using Settings = RfbenchSpectrumSettings;

constexpr std::array<std::string_view, 4> units{"dbm", "dbfs", "dbmv", "dbuv"};
constexpr std::array<std::string_view, 3> calibrations{"instrument", "user", "relative"};
constexpr std::array<std::string_view, 3> time_sources{"host", "instrument", "gnss"};
constexpr std::array<std::string_view, 9> detectors{"peak",       "negative_peak", "sample", "rms",      "average",
                                                    "quasi_peak", "cispr_average", "normal", "auto_peak"};
constexpr std::array<std::string_view, 4> trace_modes{"clear_write", "max_hold", "min_hold", "average"};
constexpr std::array<std::string_view, 4> triggers{"free_run", "video", "external", "if_power"};
constexpr std::array<std::string_view, 3> references{"internal", "external", "gnss"};
constexpr std::array<std::string_view, 5> flag_names{"overload", "adc_overrange", "uncalibrated", "not_settled", "gap"};

// The settings of each group, in the order of RfbenchSpectrumField; a group of one setting leaves the second name empty.
struct Group {
  std::uint64_t field = 0;
  std::array<std::string_view, 2> names;
};
constexpr std::array<Group, 14> groups{{
    {.field = RFBENCH_SPECTRUM_FREQUENCY, .names = {"center_hz", "span_hz"}},
    {.field = RFBENCH_SPECTRUM_POINTS, .names = {"points"}},
    {.field = RFBENCH_SPECTRUM_RBW, .names = {"rbw_hz", "rbw_auto"}},
    {.field = RFBENCH_SPECTRUM_VBW, .names = {"vbw_hz", "vbw_auto"}},
    {.field = RFBENCH_SPECTRUM_DETECTOR, .names = {"detector"}},
    {.field = RFBENCH_SPECTRUM_TRACE_MODE, .names = {"trace_mode", "average_count"}},
    {.field = RFBENCH_SPECTRUM_REFERENCE_LEVEL, .names = {"reference_level_dbm"}},
    {.field = RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET, .names = {"reference_level_offset_db"}},
    {.field = RFBENCH_SPECTRUM_ATTENUATION, .names = {"attenuation_db", "attenuation_auto"}},
    {.field = RFBENCH_SPECTRUM_PREAMP, .names = {"preamp"}},
    {.field = RFBENCH_SPECTRUM_SWEEP_TIME, .names = {"sweep_time_s", "sweep_time_auto"}},
    {.field = RFBENCH_SPECTRUM_TRIGGER, .names = {"trigger", "trigger_level_dbm"}},
    {.field = RFBENCH_SPECTRUM_INPUT_IMPEDANCE, .names = {"input_impedance_ohm"}},
    {.field = RFBENCH_SPECTRUM_FREQUENCY_REFERENCE, .names = {"frequency_reference", "external_reference_hz"}},
}};

// A setting that is a number; automatic names the switch that a value given without it turns off.
struct Number {
  std::string_view name;
  std::uint64_t field;
  double Settings::*member;
  std::string_view automatic;
  bool Settings::*switch_member;
};
constexpr std::array<Number, 11> numbers{{
    {.name = "center_hz", .field = RFBENCH_SPECTRUM_FREQUENCY, .member = &Settings::center_hz, .automatic = {}, .switch_member = nullptr},
    {.name = "span_hz", .field = RFBENCH_SPECTRUM_FREQUENCY, .member = &Settings::span_hz, .automatic = {}, .switch_member = nullptr},
    {.name = "rbw_hz", .field = RFBENCH_SPECTRUM_RBW, .member = &Settings::rbw_hz, .automatic = "rbw_auto", .switch_member = &Settings::rbw_auto},
    {.name = "vbw_hz", .field = RFBENCH_SPECTRUM_VBW, .member = &Settings::vbw_hz, .automatic = "vbw_auto", .switch_member = &Settings::vbw_auto},
    {.name = "reference_level_dbm",
     .field = RFBENCH_SPECTRUM_REFERENCE_LEVEL,
     .member = &Settings::reference_level_dbm,
     .automatic = {},
     .switch_member = nullptr},
    {.name = "reference_level_offset_db",
     .field = RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET,
     .member = &Settings::reference_level_offset_db,
     .automatic = {},
     .switch_member = nullptr},
    {.name = "attenuation_db",
     .field = RFBENCH_SPECTRUM_ATTENUATION,
     .member = &Settings::attenuation_db,
     .automatic = "attenuation_auto",
     .switch_member = &Settings::attenuation_auto},
    {.name = "sweep_time_s",
     .field = RFBENCH_SPECTRUM_SWEEP_TIME,
     .member = &Settings::sweep_time_s,
     .automatic = "sweep_time_auto",
     .switch_member = &Settings::sweep_time_auto},
    {.name = "trigger_level_dbm",
     .field = RFBENCH_SPECTRUM_TRIGGER,
     .member = &Settings::trigger_level_dbm,
     .automatic = {},
     .switch_member = nullptr},
    {.name = "input_impedance_ohm",
     .field = RFBENCH_SPECTRUM_INPUT_IMPEDANCE,
     .member = &Settings::input_impedance_ohm,
     .automatic = {},
     .switch_member = nullptr},
    {.name = "external_reference_hz",
     .field = RFBENCH_SPECTRUM_FREQUENCY_REFERENCE,
     .member = &Settings::external_reference_hz,
     .automatic = {},
     .switch_member = nullptr},
}};

struct Switch {
  std::string_view name;
  std::uint64_t field;
  bool Settings::*member;
};
constexpr std::array<Switch, 5> switches{{
    {.name = "rbw_auto", .field = RFBENCH_SPECTRUM_RBW, .member = &Settings::rbw_auto},
    {.name = "vbw_auto", .field = RFBENCH_SPECTRUM_VBW, .member = &Settings::vbw_auto},
    {.name = "attenuation_auto", .field = RFBENCH_SPECTRUM_ATTENUATION, .member = &Settings::attenuation_auto},
    {.name = "sweep_time_auto", .field = RFBENCH_SPECTRUM_SWEEP_TIME, .member = &Settings::sweep_time_auto},
    {.name = "preamp", .field = RFBENCH_SPECTRUM_PREAMP, .member = &Settings::preamp},
}};

struct Count {
  std::string_view name;
  std::uint64_t field;
  std::uint32_t Settings::*member;
};
constexpr std::array<Count, 2> counts{{
    {.name = "points", .field = RFBENCH_SPECTRUM_POINTS, .member = &Settings::points},
    {.name = "average_count", .field = RFBENCH_SPECTRUM_TRACE_MODE, .member = &Settings::average_count},
}};

/**
 * Picks the name of an enumeration value.
 *
 * @param names the names, by value
 * @param value the value
 *
 * @return the name, or "unknown"
 */
template <std::size_t Count> [[nodiscard]] std::string_view name_of(std::array<std::string_view, Count> const &names, std::uint32_t value) {
  return value < Count ? names[value] : "unknown";
}

/**
 * Lists the names of the bits that are set.
 *
 * @param names the names, by bit number
 * @param bits the bits
 *
 * @return an array of names
 */
template <std::size_t Count> [[nodiscard]] ordered_json bit_names(std::array<std::string_view, Count> const &names, std::uint32_t bits) {
  ordered_json out = ordered_json::array();
  for(std::uint32_t bit = 0; bit < Count; ++bit) {
    if((bits & (1U << bit)) != 0) {
      out.push_back(names[bit]);
    }
  }
  return out;
}

/**
 * Makes the error of a setting that cannot be taken.
 *
 * @param field the setting's group
 * @param message what is wrong
 *
 * @return the error
 */
[[nodiscard]] std::unexpected<Error> refuse(std::uint64_t field, std::string message) {
  return std::unexpected{Error{.status = RFBENCH_ERROR_INVALID_ARGUMENT, .field = field, .message = std::move(message)}};
}

/**
 * Parses one enumerated setting.
 *
 * @param value the JSON value
 * @param names the names, by value
 * @param out set when the value is one of the names
 *
 * @return whether it is
 */
template <class Enum, std::size_t Count>
[[nodiscard]] bool parse_choice(ordered_json const &value, std::array<std::string_view, Count> const &names, Enum &out) {
  if(!value.is_string()) {
    return false;
  }
  for(std::size_t index = 0; index < Count; ++index) {
    if(names[index] == value.get_ref<std::string const &>()) {
      out = static_cast<Enum>(index);
      return true;
    }
  }
  return false;
}

} // namespace

std::string_view name(RfbenchLevelUnit unit) noexcept { return name_of(units, unit); }

std::string_view name(RfbenchCalibration calibration) noexcept { return name_of(calibrations, calibration); }

std::string_view name(RfbenchTimeSource source) noexcept { return name_of(time_sources, source); }

ordered_json flags_json(std::uint32_t flags) { return bit_names(flag_names, flags); }

ordered_json applied_json(RfbenchSpectrumSettings const &settings) {
  ordered_json out = ordered_json::object();
  auto has = [&](RfbenchSpectrumField field) { return (settings.fields & field) != 0; };
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    out["center_hz"] = settings.center_hz;
    out["span_hz"] = settings.span_hz;
  }
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    out["points"] = settings.points;
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    out["rbw_hz"] = settings.rbw_hz;
    out["rbw_auto"] = settings.rbw_auto;
  }
  if(has(RFBENCH_SPECTRUM_VBW)) {
    out["vbw_hz"] = settings.vbw_hz;
    out["vbw_auto"] = settings.vbw_auto;
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    out["detector"] = name_of(detectors, settings.detector);
  }
  if(has(RFBENCH_SPECTRUM_TRACE_MODE)) {
    out["trace_mode"] = name_of(trace_modes, settings.trace_mode);
    out["average_count"] = settings.average_count;
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL)) {
    out["reference_level_dbm"] = settings.reference_level_dbm;
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET)) {
    out["reference_level_offset_db"] = settings.reference_level_offset_db;
  }
  if(has(RFBENCH_SPECTRUM_ATTENUATION)) {
    out["attenuation_db"] = settings.attenuation_db;
    out["attenuation_auto"] = settings.attenuation_auto;
  }
  if(has(RFBENCH_SPECTRUM_PREAMP)) {
    out["preamp"] = settings.preamp;
  }
  if(has(RFBENCH_SPECTRUM_SWEEP_TIME)) {
    out["sweep_time_s"] = settings.sweep_time_s;
    out["sweep_time_auto"] = settings.sweep_time_auto;
  }
  if(has(RFBENCH_SPECTRUM_TRIGGER)) {
    out["trigger"] = name_of(triggers, settings.trigger);
    out["trigger_level_dbm"] = settings.trigger_level_dbm;
  }
  if(has(RFBENCH_SPECTRUM_INPUT_IMPEDANCE)) {
    out["input_impedance_ohm"] = settings.input_impedance_ohm;
  }
  if(has(RFBENCH_SPECTRUM_FREQUENCY_REFERENCE)) {
    out["frequency_reference"] = name_of(references, settings.frequency_reference);
    out["external_reference_hz"] = settings.external_reference_hz;
  }
  return out;
}

ordered_json limits_json(SpectrumLimits const &limits) {
  RfbenchSpectrumLimits const &bounds = limits.limits;
  ordered_json out = ordered_json::object();
  auto range = [&](char const *key, RfbenchRange const &value) {
    if(!std::isnan(value.min) && !std::isnan(value.max)) {
      out[key] = {{"min", value.min}, {"max", value.max}};
    }
  };
  auto number = [&](char const *key, double value) {
    if(!std::isnan(value)) {
      out[key] = value;
    }
  };
  out["unit"] = name(bounds.unit);
  range("frequency_hz", bounds.frequency_hz);
  range("span_hz", bounds.span_hz);
  range("points", bounds.points);
  range("rbw_hz", bounds.rbw_hz);
  if(!limits.rbw_values.empty()) {
    out["rbw_values"] = limits.rbw_values;
  }
  range("vbw_hz", bounds.vbw_hz);
  range("reference_level_dbm", bounds.reference_level_dbm);
  range("attenuation_db", bounds.attenuation_db);
  number("attenuation_step_db", bounds.attenuation_step_db);
  out["detectors"] = bit_names(detectors, bounds.detectors);
  out["trace_modes"] = bit_names(trace_modes, bounds.trace_modes);
  ordered_json settable = ordered_json::array();
  for(Group const &group : groups) {
    if((bounds.fields & group.field) != 0) {
      for(std::string_view const setting : group.names) {
        if(!setting.empty()) {
          settable.push_back(setting);
        }
      }
    }
  }
  out["settable"] = std::move(settable);
  number("rbw_enbw_ratio", bounds.rbw_enbw_ratio);
  range("sweep_time_s", bounds.sweep_time_s);
  range("average_count", bounds.average_count);
  if(!limits.points_values.empty()) {
    out["points_values"] = limits.points_values;
  }
  out["triggers"] = bit_names(triggers, bounds.triggers);
  out["frequency_references"] = bit_names(references, bounds.frequency_references);
  return out;
}

double enbw_hz(Trace const &trace, double rbw_enbw_ratio) {
  bool const has_rbw = (trace.applied.fields & RFBENCH_SPECTRUM_RBW) != 0;
  return has_rbw ? trace.applied.rbw_hz * rbw_enbw_ratio : std::numeric_limits<double>::quiet_NaN();
}

ordered_json trace_header_json(Trace const &trace, double rbw_enbw_ratio) {
  ordered_json out;
  out["start_hz"] = trace.start_hz;
  out["stop_hz"] = trace.stop_hz;
  out["unit"] = name(trace.unit);
  out["calibration"] = name(trace.calibration);
  if(!std::isnan(trace.level_accuracy_db)) {
    out["level_accuracy_db"] = trace.level_accuracy_db;
  }
  if(double const enbw = enbw_hz(trace, rbw_enbw_ratio); !std::isnan(enbw)) {
    out["enbw_hz"] = enbw;
  }
  out["flags"] = flags_json(trace.flags);
  out["start_ns"] = std::to_string(trace.start_ns);
  out["end_ns"] = std::to_string(trace.end_ns);
  if(trace.end_ns > trace.start_ns) {
    out["sweep_time_s"] = static_cast<double>(trace.end_ns - trace.start_ns) / 1e9;
  }
  out["applied"] = applied_json(trace.applied);
  if(!trace.negative_levels.empty()) {
    out["negative_levels"] = true;
  }
  return out;
}

ordered_json trace_json(Trace const &trace, double rbw_enbw_ratio) {
  ordered_json out = trace_header_json(trace, rbw_enbw_ratio);
  out["levels"] = trace.levels;
  if(!trace.negative_levels.empty()) {
    out["negative_levels"] = trace.negative_levels;
  }
  return out;
}

std::expected<std::vector<Marker>, Error> parse_markers(ordered_json const &markers) {
  static constexpr std::array<std::string_view, 6> types{"normal", "delta", "peak", "next_peak", "noise", "band_power"};
  auto const refuse_marker = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  if(!markers.is_array()) {
    return refuse_marker("markers must be an array");
  }
  std::vector<Marker> parsed;
  for(ordered_json const &item : markers) {
    auto const text_of = [&](char const *key) { return item.contains(key) && item[key].is_string() ? item[key].get<std::string>() : std::string{}; };
    auto const type = std::ranges::find(types, text_of("type"));
    if(!item.is_object() || type == types.end()) {
      return refuse_marker("a marker is an object with a type of normal, delta, peak, next_peak, noise or band_power");
    }
    Marker marker{
        .name = text_of("name"), .type = static_cast<MarkerType>(type - types.begin()), .reference = text_of("reference"), .after = text_of("after")};
    for(auto const &[key, number] : {std::pair{"frequency_hz", &marker.frequency_hz}, std::pair{"span_hz", &marker.span_hz}}) {
      if(item.contains(key)) {
        if(!item[key].is_number()) {
          return refuse_marker(std::string{key} + " must be a number");
        }
        *number = item[key].get<double>();
      }
    }
    parsed.push_back(std::move(marker));
  }
  return validate(parsed).transform([&] { return std::move(parsed); });
}

ordered_json markers_json(std::vector<MarkerValue> const &values) {
  ordered_json out = ordered_json::array();
  for(MarkerValue const &value : values) {
    ordered_json &item = out.emplace_back(ordered_json{{"name", value.name}});
    for(auto const &[key, number] : {std::pair{"frequency_hz", value.frequency_hz}, std::pair{"level", value.level},
                                     std::pair{"delta_hz", value.delta_hz}, std::pair{"delta_db", value.delta_db}}) {
      if(!std::isnan(number)) {
        item[key] = number;
      }
    }
  }
  return out;
}

std::expected<std::vector<Measurement>, Error> parse_measurements(ordered_json const &measurements) {
  static constexpr std::array<std::string_view, 3> types{"channel_power", "obw", "snr"};
  auto const refuse_measurement = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  if(!measurements.is_array()) {
    return refuse_measurement("measurements must be an array");
  }
  std::vector<Measurement> parsed;
  for(ordered_json const &item : measurements) {
    auto const type = item.is_object() && item.contains("type") && item["type"].is_string()
                          ? std::ranges::find(types, item["type"].get<std::string>())
                          : types.end();
    if(type == types.end()) {
      return refuse_measurement("a measurement is an object with a type of channel_power, obw or snr");
    }
    Measurement measurement{.name = item.contains("name") && item["name"].is_string() ? item["name"].get<std::string>() : std::string{},
                            .type = static_cast<MeasurementType>(type - types.begin())};
    for(auto const &[key, number] :
        {std::pair{"center_hz", &measurement.center_hz}, std::pair{"bandwidth_hz", &measurement.bandwidth_hz},
         std::pair{"percent", &measurement.percent}, std::pair{"x_db", &measurement.x_db}, std::pair{"noise_hz", &measurement.noise_hz},
         std::pair{"noise_bandwidth_hz", &measurement.noise_bandwidth_hz}}) {
      if(item.contains(key)) {
        if(!item[key].is_number()) {
          return refuse_measurement(std::string{key} + " must be a number");
        }
        *number = item[key].get<double>();
      }
    }
    parsed.push_back(std::move(measurement));
  }
  return validate(parsed).transform([&] { return std::move(parsed); });
}

ordered_json measurements_json(std::vector<MeasurementValue> const &values) {
  ordered_json out = ordered_json::array();
  for(MeasurementValue const &value : values) {
    ordered_json &item = out.emplace_back(ordered_json{{"name", value.name}});
    if(!value.error.empty()) {
      item["error"] = value.error;
      continue;
    }
    for(auto const &[key, number] :
        {std::pair{"power", value.power}, std::pair{"density", value.density}, std::pair{"noise_floor", value.noise_floor},
         std::pair{"bandwidth_hz", value.bandwidth_hz}, std::pair{"start_hz", value.start_hz}, std::pair{"stop_hz", value.stop_hz},
         std::pair{"x_db_bandwidth_hz", value.x_db_bandwidth_hz}, std::pair{"x_db_start_hz", value.x_db_start_hz},
         std::pair{"x_db_stop_hz", value.x_db_stop_hz}, std::pair{"signal", value.signal}, std::pair{"signal_hz", value.signal_hz},
         std::pair{"noise", value.noise}, std::pair{"snr_db", value.snr_db}}) {
      if(std::isfinite(number)) {
        item[key] = number;
      }
    }
    if(item.contains("noise_floor")) {
      item["near_noise_floor"] = value.is_near_noise_floor;
    }
  }
  return out;
}

std::expected<std::vector<LimitLine>, Error> parse_limits(ordered_json const &lines) {
  auto const refuse_line = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  if(!lines.is_array()) {
    return refuse_line("limits must be an array");
  }
  std::vector<LimitLine> parsed;
  for(ordered_json const &item : lines) {
    std::string const type = item.is_object() && item.contains("type") && item["type"].is_string() ? item["type"].get<std::string>() : "";
    if(type != "upper" && type != "lower") {
      return refuse_line("a limit line is an object with a type of upper or lower");
    }
    LimitLine line{.name = item.contains("name") && item["name"].is_string() ? item["name"].get<std::string>() : std::string{},
                   .is_upper = type == "upper",
                   .points = {}};
    if(!item.contains("points") || !item["points"].is_array()) {
      return refuse_line("limit line " + line.name + " needs points");
    }
    for(ordered_json const &point : item["points"]) {
      if(!point.is_object() || !point.contains("frequency_hz") || !point["frequency_hz"].is_number() || !point.contains("level") ||
         !point["level"].is_number()) {
        return refuse_line("a point of limit line " + line.name + " is an object with the numbers frequency_hz and level");
      }
      line.points.push_back({.frequency_hz = point["frequency_hz"].get<double>(), .level = point["level"].get<double>()});
    }
    parsed.push_back(std::move(line));
  }
  return validate(parsed).transform([&] { return std::move(parsed); });
}

ordered_json limits_json(std::vector<LimitValue> const &values) {
  ordered_json out = ordered_json::array();
  for(LimitValue const &value : values) {
    ordered_json &item = out.emplace_back(ordered_json{{"name", value.name}, {"pass", value.is_pass}});
    if(!std::isnan(value.margin_db)) {
      item["margin_db"] = value.margin_db;
      item["margin_hz"] = value.margin_hz;
    }
    item["failed_points"] = value.failed_points;
    ordered_json &failures = item["failures"] = ordered_json::array();
    for(LimitRange const &range : value.failures) {
      failures.push_back({{"start_hz", range.start_hz}, {"stop_hz", range.stop_hz}});
    }
  }
  return out;
}

ordered_json peaks_json(std::vector<Peak> const &peaks) {
  ordered_json out = ordered_json::array();
  for(Peak const &peak : peaks) {
    out.push_back({{"frequency_hz", peak.frequency_hz}, {"level", peak.level}});
  }
  return out;
}

std::expected<RfbenchSpectrumSettings, Error> parse_settings(ordered_json const &settings, RfbenchSpectrumSettings const &current) {
  if(!settings.is_object()) {
    return refuse(0, "settings must be an object");
  }
  Settings request = current;
  request.fields = 0;
  for(auto const &[key, value] : settings.items()) {
    if(key == "start_hz" || key == "stop_hz") {
      if(!value.is_number()) {
        return refuse(RFBENCH_SPECTRUM_FREQUENCY, key + " must be a number");
      }
      continue; // below, together
    }
    bool known = false;
    for(Number const &setting : numbers) {
      if(setting.name == key) {
        if(!value.is_number()) {
          return refuse(setting.field, key + " must be a number");
        }
        request.*setting.member = value.get<double>();
        if(setting.switch_member != nullptr && !settings.contains(setting.automatic)) {
          request.*setting.switch_member = false;
        }
        request.fields |= setting.field;
        known = true;
      }
    }
    for(Switch const &setting : switches) {
      if(setting.name == key) {
        if(!value.is_boolean()) {
          return refuse(setting.field, key + " must be true or false");
        }
        request.*setting.member = value.get<bool>();
        request.fields |= setting.field;
        known = true;
      }
    }
    for(Count const &setting : counts) {
      if(setting.name == key) {
        double const number = value.is_number() ? value.get<double>() : -1.0;
        if(number < 0 || number > std::numeric_limits<std::uint32_t>::max() || number != std::floor(number)) {
          return refuse(setting.field, key + " must be a whole number");
        }
        request.*setting.member = static_cast<std::uint32_t>(number);
        request.fields |= setting.field;
        known = true;
      }
    }
    std::uint64_t field = 0;
    bool chosen = false;
    if(key == "detector") {
      field = RFBENCH_SPECTRUM_DETECTOR;
      chosen = parse_choice(value, detectors, request.detector);
    } else if(key == "trace_mode") {
      field = RFBENCH_SPECTRUM_TRACE_MODE;
      chosen = parse_choice(value, trace_modes, request.trace_mode);
    } else if(key == "trigger") {
      field = RFBENCH_SPECTRUM_TRIGGER;
      chosen = parse_choice(value, triggers, request.trigger);
    } else if(key == "frequency_reference") {
      field = RFBENCH_SPECTRUM_FREQUENCY_REFERENCE;
      chosen = parse_choice(value, references, request.frequency_reference);
    } else if(!known) {
      return refuse(0, "unknown setting " + key);
    }
    if(field != 0 && !chosen) {
      return refuse(field, key + " has no value " + value.dump());
    }
    request.fields |= field;
  }
  bool const has_start = settings.contains("start_hz");
  bool const has_stop = settings.contains("stop_hz");
  if(has_start || has_stop) {
    if(settings.contains("center_hz") || settings.contains("span_hz")) {
      return refuse(RFBENCH_SPECTRUM_FREQUENCY, "start_hz and stop_hz replace center_hz and span_hz");
    }
    double const start_hz = has_start ? settings["start_hz"].get<double>() : current.center_hz - (current.span_hz / 2);
    double const stop_hz = has_stop ? settings["stop_hz"].get<double>() : current.center_hz + (current.span_hz / 2);
    request.center_hz = (start_hz + stop_hz) / 2;
    request.span_hz = stop_hz - start_hz;
    request.fields |= RFBENCH_SPECTRUM_FREQUENCY;
  }
  return request;
}

ordered_json descriptor_json(SettingDescriptor const &descriptor) {
  static constexpr std::array<std::string_view, 5> types{"bool", "integer", "number", "choice", "text"};
  ordered_json out{{"name", descriptor.name},
                   {"label", descriptor.label},
                   {"help", descriptor.help},
                   {"unit", descriptor.unit},
                   {"type", name_of(types, descriptor.type)},
                   {"read_only", (descriptor.flags & RFBENCH_SETTING_READ_ONLY) != 0},
                   {"output", (descriptor.flags & RFBENCH_SETTING_OUTPUT) != 0}};
  if((descriptor.type == RFBENCH_VALUE_INTEGER || descriptor.type == RFBENCH_VALUE_NUMBER) && !std::isnan(descriptor.range.min) &&
     !std::isnan(descriptor.range.max)) {
    out["range"] = {{"min", descriptor.range.min}, {"max", descriptor.range.max}};
  }
  if(descriptor.type == RFBENCH_VALUE_CHOICE) {
    out["choices"] = descriptor.choices;
  }
  return out;
}

ordered_json value_json(RfbenchValue const &value) {
  switch(value.type) {
  case RFBENCH_VALUE_BOOL:
    return value.boolean;
  case RFBENCH_VALUE_INTEGER:
    return value.integer;
  case RFBENCH_VALUE_NUMBER:
    return std::isnan(value.number) ? ordered_json(nullptr) : ordered_json(value.number);
  case RFBENCH_VALUE_CHOICE:
  case RFBENCH_VALUE_TEXT:
    return std::string{value.text, strnlen(value.text, sizeof(value.text))};
  }
  return nullptr;
}

std::expected<RfbenchValue, Error> parse_value(ordered_json const &value, SettingDescriptor const &descriptor) {
  auto const refuse_value = [&](std::string const &what) {
    return std::unexpected{Error{.status = RFBENCH_ERROR_INVALID_ARGUMENT, .field = 0, .message = descriptor.name + " " + what}};
  };
  if((descriptor.flags & RFBENCH_SETTING_READ_ONLY) != 0) {
    return refuse_value("is read-only");
  }
  RfbenchValue parsed = make_value(descriptor.type);
  switch(descriptor.type) {
  case RFBENCH_VALUE_BOOL:
    if(!value.is_boolean()) {
      return refuse_value("takes true or false");
    }
    parsed.boolean = value.get<bool>();
    break;
  case RFBENCH_VALUE_INTEGER:
    if(!value.is_number_integer()) {
      return refuse_value("takes an integer");
    }
    parsed.integer = value.get<std::int64_t>();
    break;
  case RFBENCH_VALUE_NUMBER:
    if(!value.is_number()) {
      return refuse_value("takes a number");
    }
    parsed.number = value.get<double>();
    break;
  case RFBENCH_VALUE_CHOICE:
    if(!value.is_string() || !std::ranges::contains(descriptor.choices, value.get_ref<std::string const &>())) {
      return refuse_value("takes one of its choices");
    }
    [[fallthrough]];
  case RFBENCH_VALUE_TEXT:
    if(!value.is_string() || value.get_ref<std::string const &>().size() >= sizeof(parsed.text)) {
      return refuse_value("takes a string of less than " + std::to_string(sizeof(parsed.text)) + " bytes");
    }
    std::ranges::copy(value.get_ref<std::string const &>(), parsed.text);
    break;
  }
  return parsed;
}

std::string_view setting_name(std::uint64_t field) noexcept {
  for(Group const &group : groups) {
    if(group.field == field) {
      return group.names[0];
    }
  }
  return {};
}

namespace {

// The signal source's settings by name.
constexpr std::array<std::pair<std::string_view, RfbenchSignalSourceField>, 3> source_names{{
    {"frequency_hz", RFBENCH_SOURCE_FREQUENCY},
    {"level_dbm", RFBENCH_SOURCE_LEVEL},
    {"output_on", RFBENCH_SOURCE_OUTPUT},
}};

} // namespace

ordered_json source_limits_json(RfbenchSignalSourceLimits const &limits) {
  auto const range = [](RfbenchRange const &r) { return ordered_json{{"min", r.min}, {"max", r.max}}; };
  ordered_json json = ordered_json::object();
  if((limits.fields & RFBENCH_SOURCE_FREQUENCY) != 0) {
    json["frequency_hz"] = range(limits.frequency_hz);
  }
  if((limits.fields & RFBENCH_SOURCE_LEVEL) != 0) {
    json["level_dbm"] = range(limits.level_dbm);
  }
  return json;
}

ordered_json source_json(RfbenchSignalSourceSettings const &settings) {
  ordered_json json = ordered_json::object();
  if((settings.fields & RFBENCH_SOURCE_FREQUENCY) != 0 && std::isfinite(settings.frequency_hz)) {
    json["frequency_hz"] = settings.frequency_hz;
  }
  if((settings.fields & RFBENCH_SOURCE_LEVEL) != 0 && std::isfinite(settings.level_dbm)) {
    json["level_dbm"] = settings.level_dbm;
  }
  json["output_on"] = settings.output_on;
  return json;
}

std::expected<RfbenchSignalSourceSettings, Error> parse_source(ordered_json const &settings) {
  if(!settings.is_object()) {
    return refuse(0, "settings must be an object");
  }
  RfbenchSignalSourceSettings request = make_source_settings();
  for(auto const &[key, value] : settings.items()) {
    auto const found = std::ranges::find(source_names, key, &std::pair<std::string_view, RfbenchSignalSourceField>::first);
    if(found == source_names.end()) {
      return refuse(0, "the signal source has no setting " + key);
    }
    if(found->second == RFBENCH_SOURCE_OUTPUT ? !value.is_boolean() : !value.is_number()) {
      return refuse(found->second, key + (found->second == RFBENCH_SOURCE_OUTPUT ? " must be true or false" : " must be a number"));
    }
    request.fields |= found->second;
    if(found->second == RFBENCH_SOURCE_FREQUENCY) {
      request.frequency_hz = value.get<double>();
    } else if(found->second == RFBENCH_SOURCE_LEVEL) {
      request.level_dbm = value.get<double>();
    } else {
      request.output_on = value.get<bool>();
    }
  }
  return request;
}

std::string_view source_setting_name(std::uint64_t field) noexcept {
  auto const found = std::ranges::find(source_names, field, &std::pair<std::string_view, RfbenchSignalSourceField>::second);
  return found == source_names.end() ? std::string_view{} : found->first;
}

} // namespace rfbench
