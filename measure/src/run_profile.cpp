// A profile from its JSON, its inputs, and the windows it counts.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <set>
#include <string>
#include <utility>

#include "rfbench/measure/run.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

using Json = nlohmann::json;

constexpr std::size_t max_rows = 64; // of steps and of limits
constexpr std::size_t max_sweeps = 1000;

/** The field as a number of `least` or more; nullopt when absent or null. */
std::expected<std::optional<double>, std::string> number_in(Json const &object, char const *key, std::string const &name, double least) {
  auto const found = object.find(key);
  if(found == object.end() || found->is_null()) {
    return std::optional<double>{};
  }
  if(!found->is_number() || !std::isfinite(found->get<double>()) || found->get<double>() < least) {
    return std::unexpected(name + key + " is not a number of " + std::format("{:g}", least) + " or more");
  }
  return std::optional{found->get<double>()};
}

std::expected<std::string, std::string> text_in(Json const &object, char const *key, std::string const &name) {
  auto const found = object.find(key);
  if(found == object.end() || found->is_null()) {
    return std::string{};
  }
  if(!found->is_string()) {
    return std::unexpected(name + key + " is not a text");
  }
  return found->get<std::string>();
}

std::expected<Edge, std::string> edge_in(Json const &object, char const *key, std::string const &name) {
  auto const wrong = std::unexpected(name + key + " is not a number or widths");
  auto const found = object.find(key);
  if(found == object.end()) {
    return wrong;
  }
  if(found->is_number()) {
    return Edge{.hz = found->get<double>()};
  }
  if(!found->is_object()) {
    return wrong;
  }
  auto const widths = found->find("widths");
  auto const least = found->find("at_least");
  if(widths == found->end() || !widths->is_number() || (least != found->end() && !least->is_number())) {
    return wrong;
  }
  return Edge{.hz = least == found->end() ? 0.0 : least->get<double>(), .widths = widths->get<double>()};
}

std::expected<Span, std::string> span_in(Json const &object, std::string const &name) {
  auto from = text_in(object, "from", name);
  if(!from) {
    return std::unexpected(from.error());
  }
  Span out{.from = from->empty() ? std::string{"zero"} : *from};
  if(out.from != "zero" && out.from != "carrier" && out.from != "band") {
    return std::unexpected(name + "from is not zero, carrier or band");
  }
  auto const start = edge_in(object, "start", name);
  auto const stop = edge_in(object, "stop", name);
  if(!start) {
    return std::unexpected(start.error());
  }
  if(!stop) {
    return std::unexpected(stop.error());
  }
  out.start = *start;
  out.stop = *stop;
  // Edges in widths are compared once the width is known.
  if(!out.start.widths && !out.stop.widths && !(out.stop.hz > out.start.hz)) {
    return std::unexpected(name + "start is not below stop");
  }
  return out;
}

std::expected<ProfileLimit, std::string> limit_in(Json const &object, std::string const &name) {
  if(!object.is_object()) {
    return std::unexpected(name + "is not an object");
  }
  auto span = span_in(object, name);
  if(!span) {
    return std::unexpected(span.error());
  }
  ProfileLimit out{.span = std::move(*span)};
  auto const level = object.find("level");
  if(level == object.end() || !level->is_number()) {
    return std::unexpected(name + "level is not a number");
  }
  auto const level_stop = object.find("level_stop");
  if(level_stop != object.end() && !level_stop->is_null() && !level_stop->is_number()) {
    return std::unexpected(name + "level_stop is not a number");
  }
  auto const unit = text_in(object, "unit", name);
  double offset = 0;
  if(unit && *unit == "dBc") {
    out.limit.unit = "dBc";
  } else if(auto const dbuv = unit ? to_dbuv(*unit) : std::nullopt; dbuv && unit->starts_with("dB")) {
    offset = *dbuv - dbuv_per_dbm;
  } else {
    return std::unexpected(name + "unit is not dBm, dBµV, dBmV or dBc");
  }
  out.limit.level = level->get<double>() + offset;
  if(level_stop != object.end() && level_stop->is_number()) {
    out.limit.level_stop = level_stop->get<double>() + offset;
  }
  auto const bandwidth = number_in(object, "bandwidth", name, 0);
  if(!bandwidth) {
    return std::unexpected(bandwidth.error());
  }
  out.limit.bandwidth = *bandwidth;
  return out;
}

std::expected<Conditions, std::string> conditions_in(Json const &step, std::string const &step_name) {
  Conditions out;
  auto const found = step.find("conditions");
  if(found == step.end() || found->is_null()) {
    return out;
  }
  std::string const name = step_name + "conditions.";
  if(!found->is_object()) {
    return std::unexpected(step_name + "conditions is not an object");
  }
  constexpr double any = -1e300;
  struct Number {
    char const *key;
    std::optional<double> Conditions::*value;
    double least;
  };
  constexpr std::array<Number, 5> numbers{{{.key = "rbw", .value = &Conditions::rbw, .least = 1},
                                           {.key = "vbw_ratio", .value = &Conditions::vbw_ratio, .least = 1e-6},
                                           {.key = "sweep_time", .value = &Conditions::sweep_time, .least = 1e-9},
                                           {.key = "attenuation", .value = &Conditions::attenuation, .least = 0},
                                           {.key = "ref_level", .value = &Conditions::ref_level, .least = any}}};
  for(auto const &one : numbers) {
    auto const value = number_in(*found, one.key, name, one.least);
    if(!value) {
      return std::unexpected(value.error());
    }
    out.*one.value = *value;
  }
  auto const detector = text_in(*found, "detector", name);
  auto const trace_mode = text_in(*found, "trace_mode", name);
  if(!detector || !trace_mode) {
    return std::unexpected(!detector ? detector.error() : trace_mode.error());
  }
  out.detector = *detector;
  out.trace_mode = *trace_mode;
  if(!out.trace_mode.empty() && out.trace_mode != "clear_write" && out.trace_mode != "max_hold" && out.trace_mode != "average") {
    return std::unexpected(name + "trace_mode is not clear_write, max_hold or average");
  }
  if(auto const sweeps = found->find("sweeps"); sweeps != found->end() && !sweeps->is_null()) {
    if(!sweeps->is_number_integer() || sweeps->get<std::int64_t>() < 1 || sweeps->get<std::int64_t>() > std::int64_t{max_sweeps}) {
      return std::unexpected(name + "sweeps is not within 1-1000");
    }
    out.sweeps = sweeps->get<std::size_t>();
  }
  if(auto const zero = found->find("zero_span"); zero != found->end() && !zero->is_null()) {
    if(!zero->is_boolean()) {
      return std::unexpected(name + "zero_span is not true or false");
    }
    out.zero_span = zero->get<bool>();
  }
  return out;
}

std::expected<ProfileStep, std::string> step_in(Json const &object, std::size_t place) {
  auto const id = object.is_object() ? object.find("id") : object.end();
  if(!object.is_object() || id == object.end() || !id->is_string() || id->get<std::string>().empty()) {
    return std::unexpected(std::format("step {}: id is missing", place));
  }
  ProfileStep out{.id = id->get<std::string>()};
  std::string const name = "step " + out.id + ": ";
  auto const label = text_in(object, "name", name);
  auto const action = text_in(object, "action", name);
  if(!label || !action) {
    return std::unexpected(!label ? label.error() : action.error());
  }
  out.name = *label;
  auto conditions = conditions_in(object, name);
  if(!conditions) {
    return std::unexpected(conditions.error());
  }
  out.conditions = std::move(*conditions);
  if(*action == "remeasure") {
    out.action = StepAction::remeasure;
    auto const within = number_in(object, "within", name, 0);
    if(!within) {
      return std::unexpected(within.error());
    }
    out.within = within->value_or(out.within);
    return out;
  }
  if(*action != "sweep" && *action != "power") {
    return std::unexpected(name + "action is not power, sweep or remeasure");
  }
  out.action = *action == "power" ? StepAction::power : StepAction::sweep;
  auto span = span_in(object, name);
  if(!span) {
    return std::unexpected(span.error());
  }
  out.span = std::move(*span);
  return out;
}

/** The array of a key, at most max_rows. */
std::expected<Json, std::string> rows_in(Json const &profile, char const *key) {
  auto const found = profile.find(key);
  if(found == profile.end()) {
    return Json::array();
  }
  if(!found->is_array() || found->size() > max_rows) {
    return std::unexpected(std::format("profile: {} is not a list of at most {}", key, max_rows));
  }
  return *found;
}

} // namespace

std::expected<Profile, std::string> parse_profile(Json const &profile) {
  if(!profile.is_object()) {
    return std::unexpected("profile is not an object");
  }
  Profile out;
  for(char const *key : {"standard", "version", "test"}) {
    auto const part = text_in(profile, key, "profile: ");
    if(!part) {
      return std::unexpected(part.error());
    }
    if(!part->empty()) {
      out.title += (out.title.empty() ? "" : " ") + *part;
    }
  }
  auto const limits = rows_in(profile, "limits");
  auto const steps = rows_in(profile, "steps");
  if(!limits || !steps) {
    return std::unexpected(!limits ? limits.error() : steps.error());
  }
  for(Json const &one : *limits) {
    auto limit = limit_in(one, std::format("limit {}: ", out.limits.size() + 1));
    if(!limit) {
      return std::unexpected(limit.error());
    }
    out.limits.push_back(std::move(*limit));
  }
  std::set<std::string> ids;
  for(Json const &one : *steps) {
    auto step = step_in(one, out.steps.size() + 1);
    if(!step) {
      return std::unexpected(step.error());
    }
    if(!ids.insert(step->id).second) {
      return std::unexpected("step " + step->id + ": the id is used twice");
    }
    out.steps.push_back(std::move(*step));
  }
  if(out.steps.empty()) {
    return std::unexpected("profile: there are no steps");
  }
  return out;
}

std::expected<RunInputs, std::string> parse_inputs(Profile const &profile, Json const &inputs) {
  RunInputs out;
  struct Input {
    char const *key;
    std::optional<double> RunInputs::*value;
  };
  constexpr std::array<Input, 4> known{{{.key = "carrier", .value = &RunInputs::carrier},
                                        {.key = "width", .value = &RunInputs::width},
                                        {.key = "band_start", .value = &RunInputs::band_start},
                                        {.key = "band_stop", .value = &RunInputs::band_stop}}};
  for(auto const &one : known) {
    auto const value = number_in(inputs.is_object() ? inputs : Json::object(), one.key, "inputs: ", 0);
    if(!value) {
      return std::unexpected(value.error());
    }
    out.*one.value = *value;
  }
  std::vector<Span> spans;
  for(auto const &limit : profile.limits) {
    spans.push_back(limit.span);
  }
  for(auto const &step : profile.steps) {
    if(step.action != StepAction::remeasure) {
      spans.push_back(step.span);
    }
  }
  for(Span const &span : spans) {
    if(span.from == "carrier" && !out.carrier) {
      return std::unexpected("inputs: carrier is required");
    }
    if((span.start.widths || span.stop.widths) && !(out.width.value_or(0) > 0)) {
      return std::unexpected("inputs: width is required");
    }
    if(span.from == "band" && (!out.band_start || !out.band_stop || !(*out.band_stop > *out.band_start))) {
      return std::unexpected("inputs: band_start and band_stop are required");
    }
  }
  return out;
}

namespace {

double edge_hz(Edge const &edge, RunInputs const &inputs) {
  return edge.widths ? std::max(*edge.widths * inputs.width.value_or(0), edge.hz) : edge.hz;
}

} // namespace

std::vector<Interval> windows_of_span(Span const &span, RunInputs const &inputs) {
  double const start = edge_hz(span.start, inputs);
  double const stop = edge_hz(span.stop, inputs);
  std::vector<Interval> out;
  if(span.from == "zero") {
    out = {{.from = start, .to = stop}};
  } else {
    bool const band = span.from == "band";
    double const low = band ? inputs.band_start.value_or(0) : inputs.carrier.value_or(0);
    double const high = band ? inputs.band_stop.value_or(0) : inputs.carrier.value_or(0);
    out = {{.from = low - stop, .to = low - start}, {.from = high + start, .to = high + stop}};
    if(out[0].to >= out[1].from) {
      out = {{.from = out[0].from, .to = out[1].to}};
    }
  }
  for(Interval &window : out) {
    window.from = std::max(window.from, 0.0);
  }
  std::erase_if(out, [](Interval const &window) { return !(window.to > window.from); });
  return out;
}

std::vector<Limit> resolve_limits(Profile const &profile, RunInputs const &inputs) {
  std::vector<Limit> out;
  for(auto const &[span, limit] : profile.limits) {
    double const start = edge_hz(span.start, inputs);
    double const stop = edge_hz(span.stop, inputs);
    auto const add = [&](double low, double high, double level, std::optional<double> level_stop) {
      if(high > low) {
        out.push_back(
            {.start = low, .stop = high, .level = level, .level_stop = level_stop, .unit = limit.unit, .bandwidth = limit.bandwidth});
      }
    };
    if(span.from == "zero") {
      add(start, stop, limit.level, limit.level_stop);
      continue;
    }
    bool const band = span.from == "band";
    double const low = band ? inputs.band_start.value_or(0) : inputs.carrier.value_or(0);
    double const high = band ? inputs.band_stop.value_or(0) : inputs.carrier.value_or(0);
    // Below, the far edge comes first.
    double const far = limit.level_stop.value_or(limit.level);
    add(low - stop, low - start, far, limit.level_stop ? std::optional{limit.level} : std::nullopt);
    add(high + start, high + stop, limit.level, limit.level_stop);
  }
  return out;
}

namespace {

std::pair<double, char const *> scaled(double frequency) {
  if(frequency >= 1e9) {
    return {frequency / 1e9, "GHz"};
  }
  if(frequency >= 1e6) {
    return {frequency / 1e6, "MHz"};
  }
  return {frequency / 1e3, "kHz"};
}

} // namespace

std::string step_name(ProfileStep const &step, std::vector<Interval> const &windows) {
  if(!step.name.empty()) {
    return step.name;
  }
  if(step.action == StepAction::power) {
    return "Carrier";
  }
  if(step.action == StepAction::remeasure) {
    return "Final";
  }
  if(windows.empty()) {
    return step.id;
  }
  auto const [low, low_unit] = scaled(windows.front().from);
  auto const [high, high_unit] = scaled(windows.back().to);
  return std::string_view{low_unit} == high_unit ? std::format("{:g}–{:g} {}", low, high, high_unit)
                                                 : std::format("{:g} {}–{:g} {}", low, low_unit, high, high_unit);
}

} // namespace rfbench::measure
