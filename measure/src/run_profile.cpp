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

/** The error of the first of them that has one. */
template <class First, class... Rest> std::string first_error(First const &first, Rest const &...rest) {
  if constexpr(sizeof...(rest) > 0) {
    if(first) {
      return first_error(rest...);
    }
  }
  return first.error();
}

constexpr std::size_t max_rows = 64; // of steps and of limits
constexpr std::size_t max_sweeps = 1000;
constexpr double any = -1e300; // no lower bound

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
  if(out.from != "zero" && out.from != "carrier" && out.from != "channel" && out.from != "band") {
    return std::unexpected(name + "from is not zero, carrier, channel or band");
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

/** A bandwidth: a number of 1 Hz or more, or widths; nullopt when absent or null. */
std::expected<std::optional<Edge>, std::string> bandwidth_in(Json const &object, char const *key, std::string const &name) {
  auto const found = object.find(key);
  if(found == object.end() || found->is_null()) {
    return std::optional<Edge>{};
  }
  auto const edge = edge_in(object, key, name);
  if(!edge) {
    return std::unexpected(edge.error());
  }
  if(!edge->widths && !(edge->hz >= 1)) {
    return std::unexpected(name + key + " is not 1 Hz or more");
  }
  return std::optional{*edge};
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
  auto const bandwidth = bandwidth_in(object, "bandwidth", name);
  auto const or_dbc = number_in(object, "or_dbc", name, any);
  auto const or_dbm = number_in(object, "or_dbm", name, any);
  if(!bandwidth || !or_dbc || !or_dbm) {
    return std::unexpected(first_error(bandwidth, or_dbc, or_dbm));
  }
  if(*or_dbc && out.limit.unit == "dBc") {
    return std::unexpected(name + "or_dbc goes with an absolute unit");
  }
  if(*or_dbm && out.limit.unit != "dBc") {
    return std::unexpected(name + "or_dbm goes with dBc");
  }
  out.bandwidth = *bandwidth;
  out.or_dbc = *or_dbc;
  out.or_dbm = *or_dbm;
  return out;
}

/** The conditions with each {"input": id} replaced by that input's value. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): told apart by their names
std::expected<Json, std::string> with_inputs(Json conditions, Json const &inputs, std::string const &name) {
  for(auto const &[key, value] : conditions.items()) {
    if(!value.is_object() || !value.contains("input")) {
      continue;
    }
    Json const &input = value.at("input");
    if(!input.is_string() || !inputs.is_object() || !inputs.contains(input.get<std::string>())) {
      return std::unexpected(name + key + " names an input that is not given");
    }
    value = inputs.at(input.get<std::string>());
  }
  return conditions;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as above
std::expected<Conditions, std::string> conditions_in(Json const &step, Json const &inputs, std::string const &step_name) {
  Conditions out;
  auto const given = step.find("conditions");
  if(given == step.end() || given->is_null()) {
    return out;
  }
  std::string const name = step_name + "conditions.";
  if(!given->is_object()) {
    return std::unexpected(step_name + "conditions is not an object");
  }
  auto const found = with_inputs(*given, inputs, name);
  if(!found) {
    return std::unexpected(found.error());
  }
  auto const rbw = bandwidth_in(*found, "rbw", name);
  if(!rbw) {
    return std::unexpected(rbw.error());
  }
  out.rbw = *rbw;
  struct Number {
    char const *key;
    std::optional<double> Conditions::*value;
    double least;
  };
  constexpr std::array<Number, 4> numbers{{{.key = "vbw_ratio", .value = &Conditions::vbw_ratio, .least = 1e-6},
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

std::expected<std::optional<Exclusion>, std::string> exclusion_in(Json const &step, std::string const &name) {
  auto const found = step.find("exclude");
  if(found == step.end() || found->is_null()) {
    return std::optional<Exclusion>{};
  }
  auto const from = found->is_object() ? text_in(*found, "from", name + "exclude.") : std::expected<std::string, std::string>{};
  if(!from || (*from != "carrier" && *from != "band")) {
    return std::unexpected(name + "exclude.from is not carrier or band");
  }
  Json const whole{{"exclude", *found}};
  auto const beyond = edge_in(whole, "exclude", name);
  if(!beyond) {
    return std::unexpected(beyond.error());
  }
  return std::optional{Exclusion{.from = *from, .beyond = *beyond}};
}

/** What only a remeasure, an obw or a power step has. */
std::expected<void, std::string> action_fields_in(Json const &object, ProfileStep &out, std::string const &name) {
  auto const within = number_in(object, "within", name, 0);
  auto const on_above = number_in(object, "on_above", name, any);
  auto const percent = number_in(object, "percent", name, 0);
  auto const inside = text_in(object, "inside", name);
  if(!within || !on_above || !percent) {
    return std::unexpected(first_error(within, on_above, percent));
  }
  if(!inside || (!inside->empty() && *inside != "width" && *inside != "channel" && *inside != "band")) {
    return std::unexpected(name + "inside is not width, channel or band");
  }
  out.within = within->value_or(out.within);
  out.on_above = *on_above;
  out.percent = percent->value_or(out.percent);
  out.inside = *inside;
  if(out.percent <= 0 || out.percent >= 100) {
    return std::unexpected(name + "percent is not between 0 and 100");
  }
  auto const least = bandwidth_in(object, "min_width", name);
  if(!least) {
    return std::unexpected(least.error());
  }
  out.min_width = *least;
  if(auto const highest = object.find("highest"); highest != object.end() && !highest->is_null()) {
    if(!highest->is_boolean()) {
      return std::unexpected(name + "highest is not true or false");
    }
    out.highest = highest->get<bool>();
  }
  return {};
}

std::expected<ProfileStep, std::string> step_in(Json const &object, Json const &inputs, std::size_t place) {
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
  auto conditions = conditions_in(object, inputs, name);
  if(!conditions) {
    return std::unexpected(conditions.error());
  }
  out.conditions = std::move(*conditions);
  if(auto const done = action_fields_in(object, out, name); !done) {
    return std::unexpected(done.error());
  }
  auto exclude = exclusion_in(object, name);
  if(!exclude) {
    return std::unexpected(exclude.error());
  }
  out.exclude = std::move(*exclude);
  if(*action == "remeasure") {
    out.action = StepAction::remeasure;
    return out;
  }
  if(*action != "sweep" && *action != "power" && *action != "obw") {
    return std::unexpected(name + "action is not power, sweep, remeasure or obw");
  }
  constexpr std::array<std::pair<std::string_view, StepAction>, 3> actions{
      {{"power", StepAction::power}, {"sweep", StepAction::sweep}, {"obw", StepAction::obw}}};
  out.action = std::ranges::find(actions, *action, &std::pair<std::string_view, StepAction>::first)->second;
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

/** The inputs' ranges, of the profile's field descriptions. */
std::expected<std::vector<InputRange>, std::string> ranges_in(Json const &profile) {
  auto const rows = rows_in(profile, "inputs");
  if(!rows) {
    return std::unexpected(rows.error());
  }
  std::vector<InputRange> out;
  for(Json const &one : *rows) {
    auto const id = one.is_object() ? text_in(one, "id", "profile: inputs.") : std::expected<std::string, std::string>{};
    if(!id || id->empty()) {
      return std::unexpected("profile: inputs: id is missing");
    }
    auto const least = number_in(one, "min", "input " + *id + ": ", any);
    auto const most = number_in(one, "max", "input " + *id + ": ", any);
    auto const above = number_in(one, "above", "input " + *id + ": ", any);
    auto const below = number_in(one, "below", "input " + *id + ": ", any);
    if(!least || !most || !above || !below) {
      return std::unexpected(first_error(least, most, above, below));
    }
    out.push_back({.id = *id, .min = *least, .max = *most, .above = *above, .below = *below});
  }
  return out;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the profile and the values of its inputs
std::expected<Profile, std::string> parse_profile(Json const &profile, Json const &inputs) {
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
    auto step = step_in(one, inputs, out.steps.size() + 1);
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
  auto ranges = ranges_in(profile);
  if(!ranges) {
    return std::unexpected(ranges.error());
  }
  out.inputs = std::move(*ranges);
  return out;
}

namespace {

std::optional<std::string> outside_range(Profile const &profile, Json const &inputs) {
  for(InputRange const &range : profile.inputs) {
    auto const value = inputs.is_object() ? inputs.find(range.id) : inputs.end();
    if(value == inputs.end() || !value->is_number()) {
      continue;
    }
    if(range.min && value->get<double>() < *range.min) {
      return std::format("inputs: {} is below {:g}", range.id, *range.min);
    }
    if(range.max && value->get<double>() > *range.max) {
      return std::format("inputs: {} is above {:g}", range.id, *range.max);
    }
    if(range.above && value->get<double>() <= *range.above) {
      return std::format("inputs: {} is not above {:g}", range.id, *range.above);
    }
    if(range.below && value->get<double>() >= *range.below) {
      return std::format("inputs: {} is not below {:g}", range.id, *range.below);
    }
  }
  return std::nullopt;
}

/** The origins a profile counts from, and whether it counts in widths. */
struct Needs {
  std::set<std::string> from;
  bool widths = false;

  void edge(Edge const &one) { widths = widths || one.widths.has_value(); }
  void span(Span const &one) {
    from.insert(one.from);
    edge(one.start);
    edge(one.stop);
  }
  void step(ProfileStep const &one) {
    for(auto const &bandwidth : {one.conditions.rbw, one.min_width}) {
      if(bandwidth) {
        edge(*bandwidth);
      }
    }
    if(one.action != StepAction::remeasure) {
      span(one.span);
    }
    if(one.exclude) {
      from.insert(one.exclude->from);
      edge(one.exclude->beyond);
    }
    if(!one.inside.empty()) {
      if(one.inside != "width") {
        from.insert(one.inside == "band" ? "band" : "carrier");
      }
      widths = widths || one.inside != "band";
    }
  }
};

/** What the profile counts from and the inputs do not give. */
std::optional<std::string> missing_input(Profile const &profile, RunInputs const &inputs) {
  Needs needs;
  for(ProfileLimit const &limit : profile.limits) {
    needs.span(limit.span);
    if(limit.bandwidth) {
      needs.edge(*limit.bandwidth);
    }
  }
  for(ProfileStep const &step : profile.steps) {
    needs.step(step);
  }
  auto const &[from, widths] = needs;
  bool const channel = from.contains("channel");
  if((channel || from.contains("carrier")) && !inputs.carrier) {
    return "inputs: carrier is required";
  }
  if((channel || widths) && !(inputs.width.value_or(0) > 0)) {
    return "inputs: width is required";
  }
  if(from.contains("band") && (!inputs.band_start || !inputs.band_stop || !(*inputs.band_stop > *inputs.band_start))) {
    return "inputs: band_start and band_stop are required";
  }
  return std::nullopt;
}

} // namespace

Json inputs_with_defaults(Json const &profile, Json inputs) {
  auto const described = profile.is_object() ? profile.find("inputs") : profile.end();
  if(!inputs.is_object() || described == profile.end() || !described->is_array()) {
    return inputs;
  }
  for(Json const &one : *described) {
    auto const id = one.is_object() ? one.find("id") : one.end();
    if(one.is_object() && id != one.end() && id->is_string() && one.contains("default") && !inputs.contains(id->get<std::string>())) {
      inputs[id->get<std::string>()] = one.at("default");
    }
  }
  return inputs;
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
  if(auto const why = outside_range(profile, inputs); why) {
    return std::unexpected(*why);
  }
  if(auto const why = missing_input(profile, out); why) {
    return std::unexpected(*why);
  }
  return out;
}

namespace {

/** What a span counted from other than zero goes outwards from: below `from`, above `to`. */
Interval anchor_of(std::string const &from, RunInputs const &inputs) {
  if(from == "band") {
    return {.from = inputs.band_start.value_or(0), .to = inputs.band_stop.value_or(0)};
  }
  double const carrier = inputs.carrier.value_or(0);
  double const half = from == "channel" ? inputs.width.value_or(0) / 2 : 0;
  return {.from = carrier - half, .to = carrier + half};
}

} // namespace

double edge_hz(Edge const &edge, RunInputs const &inputs) {
  return edge.widths ? std::max(*edge.widths * inputs.width.value_or(0), edge.hz) : edge.hz;
}

std::vector<Interval> windows_of_span(Span const &span, RunInputs const &inputs) {
  double const start = edge_hz(span.start, inputs);
  double const stop = edge_hz(span.stop, inputs);
  std::vector<Interval> out;
  if(span.from == "zero") {
    out = {{.from = start, .to = stop}};
  } else {
    auto const [low, high] = anchor_of(span.from, inputs);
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

std::vector<Interval> windows_of_step(ProfileStep const &step, RunInputs const &inputs) {
  auto windows = windows_of_span(step.span, inputs);
  if(!step.exclude) {
    return windows;
  }
  double const beyond = edge_hz(step.exclude->beyond, inputs);
  bool const band = step.exclude->from == "band";
  double const low = (band ? inputs.band_start : inputs.carrier).value_or(0) - beyond;
  double const high = (band ? inputs.band_stop : inputs.carrier).value_or(0) + beyond;
  std::vector<Interval> out;
  for(Interval const &window : windows) {
    for(Interval const part :
        {Interval{.from = window.from, .to = std::min(window.to, low)}, Interval{.from = std::max(window.from, high), .to = window.to}}) {
      if(part.to > part.from) {
        out.push_back(part);
      }
    }
  }
  return out;
}

std::vector<RunLimit> resolve_limits(Profile const &profile, RunInputs const &inputs) {
  std::vector<RunLimit> out;
  for(auto const &[span, limit, per, or_dbc, or_dbm] : profile.limits) {
    std::optional<double> const bandwidth = per ? std::optional{edge_hz(*per, inputs)} : std::nullopt;
    double const start = edge_hz(span.start, inputs);
    double const stop = edge_hz(span.stop, inputs);
    auto const add = [&](double low, double high, double level, std::optional<double> level_stop) {
      if(high > low) {
        out.push_back({.limit = {.start = low, .stop = high, .level = level, .level_stop = level_stop, .unit = limit.unit, .bandwidth = bandwidth},
                       .or_dbc = or_dbc,
                       .or_dbm = or_dbm});
      }
    };
    if(span.from == "zero") {
      add(start, stop, limit.level, limit.level_stop);
      continue;
    }
    auto const [low, high] = anchor_of(span.from, inputs);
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
  if(step.action == StepAction::obw) {
    return "Occupied bandwidth";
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
