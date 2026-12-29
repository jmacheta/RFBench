// The requests of a run, its status event and its result stream.

#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "measure_requests_internal.hpp"
#include "run_internal.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr auto status_period = std::chrono::milliseconds(200);
constexpr double no_top_hz = 1e12;

constexpr std::array<char const *, 5> step_states{"off", "waiting", "running", "measured", "failed"};
constexpr std::array<char const *, 5> run_states{"running", "stopping", "stopped", "done", "failed"};

nlohmann::json optional_json(std::optional<double> value) { return value ? nlohmann::json(*value) : nlohmann::json{}; }
nlohmann::json optional_json(std::optional<bool> value) { return value ? nlohmann::json(*value) : nlohmann::json{}; }

// The verdicts of the run: false with any failure, true when every chosen sweep step passed.
struct Verdict {
  std::optional<bool> passed;
  std::size_t judged = 0;
  std::size_t total = 0;
};

Verdict verdict_of(MeasurementRun const &run) {
  Verdict out;
  std::size_t chosen = 0;
  std::size_t passing = 0;
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    if(!run.judges(index)) {
      continue;
    }
    ++out.total;
    chosen += run.steps[index].chosen ? 1U : 0U;
    auto const passed = run.passed(index);
    out.judged += passed ? 1U : 0U;
    passing += passed == true ? 1U : 0U;
    if(passed == false) {
      out.passed = false;
    }
  }
  if(!out.passed && chosen > 0 && passing == chosen) {
    out.passed = true;
  }
  return out;
}

nlohmann::json step_json(MeasurementRun const &run, std::size_t index, measure::LevelUnit const &unit) {
  RunStep const &step = run.steps[index];
  auto const &about = run.profile.steps[index];
  nlohmann::json windows = nlohmann::json::array();
  std::vector<measure::Interval> spans;
  for(RunWindow const &window : step.windows) {
    spans.push_back(window.span);
    windows.push_back({{"start", window.span.from}, {"stop", window.span.to}});
  }
  std::optional<measure::Finding> worst;
  std::optional<bool> passed = run.passed(index);
  if(run.judges(index)) {
    worst = run.worst(index);
  } else if(about.action == measure::StepAction::remeasure) {
    for(RunEmission const &emission : run.emissions) {
      if(emission.final && (!worst || emission.found.margin < worst->margin)) {
        worst = emission.found;
      }
    }
    if(worst && step.state == StepState::measured) {
      passed = worst->margin >= 0;
    }
  }
  nlohmann::json out{{"id", about.id},
                     {"name", measure::step_name(about, spans)},
                     {"windows", std::move(windows)},
                     {"state", step_states[static_cast<std::size_t>(step.state)]},
                     {"sweep", step.sweep},
                     {"sweeps", step.sweeps},
                     {"passed", optional_json(passed)},
                     {"margin", optional_json(worst ? std::optional{worst->margin} : std::nullopt)},
                     {"at", optional_json(worst ? std::optional{worst->x} : std::nullopt)},
                     {"used", step.used},
                     {"warnings", step.warnings}};
  if(step.power) {
    out["value"] = unit.value(*step.power);
  }
  if(step.occupied) {
    out["value"] = *step.occupied;
  }
  return out;
}

// The limit lines over each sweep step's windows, in the stream's unit.
nlohmann::json limits_json(MeasurementRun const &run, measure::LevelUnit const &unit) {
  nlohmann::json out = nlohmann::json::array();
  auto const reference = run.reference();
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    if(run.profile.steps[index].action != measure::StepAction::sweep || !run.steps[index].chosen) {
      continue;
    }
    for(RunWindow const &window : run.steps[index].windows) {
      for(auto [place, one] : enumerate(run.limits)) {
        auto const &[limit, or_dbc] = one;
        double const low = std::max(window.span.from, limit.start);
        double const high = std::min(window.span.to, limit.stop);
        if(!(high > low) || (limit.unit == "dBc" && !reference)) {
          continue;
        }
        auto const level = [&](double at_x) {
          double const own = limit.level_at(at_x) + (limit.unit == "dBc" ? *reference : 0);
          return or_dbc && reference ? std::max(own, *reference + *or_dbc) : own;
        };
        // An emission stands for its piece, with the level measured last.
        std::optional<double> margin;
        for(RunEmission const &emission : run.emissions) {
          if(emission.step == index && emission.found.x >= low && emission.found.x <= high) {
            double const own = level(emission.found.x) - emission.found.level;
            margin = std::min(margin.value_or(own), own);
          }
        }
        if(!margin && static_cast<std::size_t>(place) < window.margins.size()) {
          margin = window.margins[static_cast<std::size_t>(place)];
        }
        auto const state = measure::line_state(margin, run.within());
        out.push_back({{"from", low},
                       {"to", high},
                       {"y", unit.value(level(low))},
                       {"y2", unit.value(level(high))},
                       {"step", run.profile.steps[index].id},
                       {"margin", optional_json(margin)},
                       {"state", state ? nlohmann::json(std::string{measure::line_state_name(*state)}) : nlohmann::json{}}});
      }
    }
  }
  return out;
}

nlohmann::json run_json(MeasurementRun const &run) {
  auto const unit = level_unit(run.unit);
  nlohmann::json steps = nlohmann::json::array();
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    steps.push_back(step_json(run, index, unit));
  }
  nlohmann::json emissions = nlohmann::json::array();
  for(RunEmission const &one : run.emissions) {
    emissions.push_back({{"id", one.id},
                         {"x", one.found.x},
                         {"level", unit.value(one.found.level)},
                         {"limit", unit.value(one.found.limit)},
                         {"margin", one.found.margin},
                         {"step", run.profile.steps[one.step].id},
                         {"stage", one.final ? "final" : "prescan"},
                         {"harmonic", one.harmonic}});
  }
  auto const verdict = verdict_of(run);
  return {{"state", run_states[static_cast<std::size_t>(run.state)]},
          {"title", run.profile.title},
          {"profile", run.profile_json},
          {"inputs", run.inputs_json},
          {"passed", optional_json(verdict.passed)},
          {"judged", verdict.judged},
          {"total", verdict.total},
          {"seconds_left", optional_json(run.seconds_left)},
          {"problem", run.problem},
          {"unit", run.unit},
          {"steps", std::move(steps)},
          {"limits", limits_json(run, unit)},
          {"emissions", std::move(emissions)},
          {"warnings", run.warnings}};
}

/** The result trace in the stream's unit, without the header's time and sequences; nullptr while nothing was swept. */
std::shared_ptr<device::Frame> result_frame(MeasurementRun const &run, device::Id const &channel) {
  std::vector<measure::Trace const *> traces;
  for(RunStep const &step : run.steps) {
    for(RunWindow const &window : step.windows) {
      traces.push_back(&window.trace);
    }
  }
  auto result = measure::result_trace(traces);
  auto const unit = measure::LevelUnit::of(run.unit);
  if(result.x.empty() || !unit) {
    return nullptr;
  }
  std::vector<float> data;
  data.reserve(result.level.size());
  for(double const level : result.level) {
    data.push_back(static_cast<float>(unit->value(level)));
  }
  auto frame = std::make_shared<device::Frame>();
  frame->stream = run.stream + std::string{run_suffix};
  frame->x = device::Axis{.points = std::move(result.x), .unit = "Hz"};
  frame->channels.push_back(device::Channel{.id = channel, .unit = run.unit, .data = std::move(data)});
  return frame;
}

/** The chosen steps of `params.steps`, every step without it; a refusal for an unknown id. */
std::expected<std::optional<std::vector<bool>>, std::string> chosen_steps(nlohmann::json const &params, measure::Profile const &profile) {
  auto const steps = params.find("steps");
  if(steps == params.end() || steps->is_null()) {
    return std::optional<std::vector<bool>>{};
  }
  if(!steps->is_array()) {
    return std::unexpected("steps is not a list of ids");
  }
  std::vector<bool> out(profile.steps.size(), false);
  for(auto const &id : *steps) {
    auto const found = std::ranges::find_if(profile.steps, [&id](auto const &step) { return id == step.id; });
    if(found == profile.steps.end()) {
      return std::unexpected("there is no step " + (id.is_string() ? id.get<std::string>() : id.dump()));
    }
    out[static_cast<std::size_t>(found - profile.steps.begin())] = true;
  }
  return std::optional{std::move(out)};
}

/** Why a limit in dBc would judge nothing: no chosen power step before the chosen sweeps. */
std::optional<std::string> check_reference(MeasurementRun const &run) {
  auto const relative = [](auto const &one) { return one.limit.unit == "dBc" || one.or_dbc.has_value(); };
  if(std::ranges::none_of(run.limits, relative) || run.reference()) {
    return std::nullopt;
  }
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    auto const action = run.profile.steps[index].action;
    if(run.steps[index].chosen && action == measure::StepAction::power) {
      return std::nullopt;
    }
    if(run.steps[index].chosen && action == measure::StepAction::sweep) {
      break;
    }
  }
  auto const place = std::ranges::find_if(run.profile.limits, relative);
  return std::format("limit {}: a limit in dBc needs a power step before the sweeps", place - run.profile.limits.begin() + 1);
}

/** The windows of every step within the overall one and what the device sweeps. */
void plan_windows(MeasurementRun &run, measure::Interval overall, measure::Interval reach) {
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    auto const &about = run.profile.steps[index];
    if(about.action == measure::StepAction::remeasure) {
      continue;
    }
    for(measure::Interval window : measure::windows_of_step(about, run.inputs)) {
      window = {.from = std::max(window.from, overall.from), .to = std::min(window.to, overall.to)};
      if(!(window.to > window.from)) {
        continue;
      }
      measure::Interval const within{.from = std::max(window.from, reach.from), .to = std::min(window.to, reach.to)};
      if(within.from != window.from || within.to != window.to) {
        run.steps[index].clipped = std::format("the device sweeps {:g} to {:g} Hz only", reach.from, reach.to);
        run.steps[index].warnings = {run.steps[index].clipped};
        run.steps[index].covered = false;
      }
      if(within.to > within.from) {
        run.steps[index].windows.push_back({.span = within, .trace = {}, .worst = {}});
      }
    }
  }
}

measure::Interval reach_of(device::Schema const &schema, device::Id const &start) {
  measure::Interval out{.from = 0, .to = no_top_hz};
  auto const *const parameter = device::find_parameter(schema.parameters, start);
  if(parameter != nullptr && !parameter->ranges.empty()) {
    out = {.from = parameter->ranges.front().min, .to = parameter->ranges.back().max};
  }
  return out;
}

/** What the stream's levels are in: of its last sweep with the client's corrections, else of the device's level unit. */
std::string unit_of(device::Schema const &schema, device::Values const &values, std::shared_ptr<device::Frame const> const &last,
                    measure::Settings const &layer) {
  if(last != nullptr) {
    measure::Processor corrections{layer};
    auto const corrected = corrections.correct(last, schema);
    if(corrected.frame != nullptr && !corrected.frame->channels.empty()) {
      return corrected.frame->channels.front().unit;
    }
  }
  if(auto const *const parameter = device::find_tagged(schema.parameters, "spectrum.level_unit"); parameter != nullptr) {
    auto const *const value = device::find_value(values, parameter->id);
    auto const *const id = value == nullptr ? nullptr : std::get_if<std::string>(value);
    for(auto const &choice : parameter->choices) {
      if(id != nullptr && choice.id == *id) {
        return choice.tag_value;
      }
    }
  }
  auto const *const reference = device::find_tagged(schema.parameters, "spectrum.ref_level");
  return reference == nullptr ? std::string{"dBm"} : reference->unit;
}

/** The device's trace stream a run sweeps, or why it has none. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a stream's id and a device's
std::expected<device::Stream const *, Refusal> swept_stream(device::Schema const &schema, device::Id const &id, std::string const &device) {
  auto const stream = std::ranges::find(schema.streams, id, &device::Stream::id);
  if(stream == schema.streams.end() || stream->kind != device::StreamKind::trace || !stream->source.empty()) {
    return refused("bad_request", "stream names no trace stream of " + device);
  }
  if(!Sweeper::of(schema) || device::find_tagged(schema.parameters, "vna.parameters") != nullptr) {
    return refused("unsupported", device + " has no swept spectrum with a start and a stop it can set");
  }
  return std::to_address(stream);
}

} // namespace

void DeviceManager::Impl::add_run_streams(device::Schema &schema) {
  if(!Sweeper::of(schema) || device::find_tagged(schema.parameters, "vna.parameters") != nullptr) {
    return;
  }
  std::vector<device::Stream> added;
  for(auto const &stream : schema.streams) {
    if(stream.kind != device::StreamKind::trace || !stream.source.empty() || stream.channels.empty()) {
      continue;
    }
    device::Stream result = stream;
    result.id += run_suffix;
    result.label = "Result";
    result.source = stream.id;
    result.channels = {stream.channels.front()};
    result.channel_labels.clear();
    added.push_back(std::move(result));
  }
  std::ranges::move(added, std::back_inserter(schema.streams));
}

nlohmann::json DeviceManager::Impl::run_event(DeviceEntry const &entry) {
  return event("run.status", {{"device", entry.id}, {"run", entry.measurement == nullptr ? nlohmann::json{} : run_json(*entry.measurement)}});
}

void DeviceManager::Impl::send_result(DeviceEntry &entry, std::optional<ClientId> const &only) {
  if(entry.measurement == nullptr || !entry.cache.has_schema) {
    return;
  }
  MeasurementRun &run = *entry.measurement;
  auto const stream = std::ranges::find(entry.cache.schema.streams, run.stream + std::string{run_suffix}, &device::Stream::id);
  if(stream == entry.cache.schema.streams.end()) {
    return;
  }
  auto frame = result_frame(run, stream->channels.front());
  if(frame == nullptr) {
    return;
  }
  frame->sequence = ++run.frames;
  frame->settings_sequence = entry.cache.settings_sequence;
  frame->time = std::chrono::system_clock::now();
  frame->time_start = frame->time;
  frame->provenance = {{device::Id{"run.title"}, device::Value{run.profile.title}},
                       {device::Id{"run.state"}, device::Value{std::string{run_states[static_cast<std::size_t>(run.state)]}}},
                       {device::Id{"run.time"}, device::Value{device::format_iso_utc(frame->time)}}};
  entry.last_frames[frame->stream] = frame;
  // A null "extra": the result gets no input warning.
  Outgoing outgoing{.frame = frame, .schema = entry.cache.schema, .extra = std::optional<nlohmann::json>{std::in_place}};
  for(ClientId const &watcher : entry.watchers) {
    if(!only || watcher == *only) {
      send_frame(entry, watcher, outgoing);
    }
  }
}

// ponytail: a change inside the period goes out with the next one; a timer if a long sweep must not hide it
void DeviceManager::Impl::publish_run(DeviceEntry &entry, bool force) {
  auto const now = std::chrono::steady_clock::now();
  if(entry.measurement == nullptr) {
    push_to_watchers(entry, run_event(entry));
    return;
  }
  if(force || now - entry.measurement->status_sent >= status_period) {
    entry.measurement->status_sent = now;
    push_to_watchers(entry, run_event(entry));
  }
  if(force || now - entry.measurement->frame_sent >= status_period) {
    entry.measurement->frame_sent = now;
    send_result(entry);
  }
}

Answer DeviceManager::Impl::run_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto const name = params.find("stream");
  auto const stream =
      swept_stream(entry->cache.schema, name != params.end() && name->is_string() ? name->get<std::string>() : std::string{}, entry->id);
  if(!stream) {
    return std::unexpected(stream.error());
  }
  auto run = std::make_shared<MeasurementRun>();
  run->stream = (*stream)->id;
  run->profile_json = params.value("profile", nlohmann::json{});
  run->inputs_json = measure::inputs_with_defaults(run->profile_json, params.value("inputs", nlohmann::json::object()));
  auto profile = measure::parse_profile(run->profile_json, run->inputs_json);
  if(!profile) {
    return refused("bad_request", profile.error());
  }
  run->profile = std::move(*profile);
  auto const inputs = measure::parse_inputs(run->profile, run->inputs_json);
  if(!inputs) {
    return refused("bad_request", inputs.error());
  }
  run->inputs = *inputs;
  run->limits = measure::resolve_limits(run->profile, run->inputs);
  auto const chosen = chosen_steps(params, run->profile);
  if(!chosen) {
    return refused("bad_request", chosen.error());
  }
  run->steps.resize(run->profile.steps.size());
  for(std::size_t index = 0; *chosen && index < run->steps.size(); ++index) {
    run->steps[index].chosen = (**chosen)[index];
    run->steps[index].state = (**chosen)[index] ? StepState::waiting : StepState::off;
  }
  if(auto why = check_reference(*run); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  measure::Interval overall{.from = 0, .to = no_top_hz};
  for(auto const &[key, edge] : {std::pair{"start", &overall.from}, std::pair{"stop", &overall.to}}) {
    if(auto const found = params.find(key); found != params.end() && !found->is_null()) {
      if(!found->is_number()) {
        return refused("bad_request", std::string{key} + " is not a number");
      }
      *edge = found->get<double>();
    }
  }
  auto const sweeper = Sweeper::of(entry->cache.schema);
  RFBENCH_ASSERT(sweeper.has_value());
  plan_windows(*run, overall, reach_of(entry->cache.schema, sweeper->start));
  if(std::ranges::none_of(run->steps, [](RunStep const &step) { return step.chosen && !step.windows.empty(); })) {
    return refused("bad_request", "the overall window leaves nothing to measure");
  }
  auto const held = entry->measures.find(std::pair{client, run->stream});
  run->layer = held == entry->measures.end() ? measure::Settings{} : held->second.settings();
  auto const last = entry->last_raw.find(run->stream);
  run->unit = unit_of(entry->cache.schema, entry->cache.values, last == entry->last_raw.end() ? nullptr : last->second, run->layer);
  bool const absolute = std::ranges::any_of(run->limits, [](measure::RunLimit const &one) { return one.limit.unit != "dBc"; });
  if(!measure::LevelUnit::of(run->unit) && absolute) {
    return refused("bad_request", std::format("{} reads in {}, the limits need dBm", entry->id, run->unit));
  }
  entry->measurement = std::move(run);
  launch_run(entry);
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::run_continue(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->measurement == nullptr) {
    return refused("bad_request", "there is no run");
  }
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  MeasurementRun &run = *entry->measurement;
  if(auto const stream = swept_stream(entry->cache.schema, run.stream, entry->id); !stream) {
    return std::unexpected(stream.error());
  }
  auto const named = chosen_steps(params, run.profile);
  if(!named) {
    return refused("bad_request", named.error());
  }
  auto const again = [&](std::size_t index) {
    return *named ? static_cast<bool>((**named)[index]) : run.steps[index].chosen && run.steps[index].state != StepState::measured;
  };
  if(std::ranges::none_of(iota(std::size_t{0}, run.steps.size()), again)) {
    return refused("bad_request", "every chosen step is measured");
  }
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    if(!again(index)) {
      continue;
    }
    RunStep &step = run.steps[index];
    step.chosen = true;
    step.reset();
    std::erase_if(run.emissions, [index](RunEmission const &one) { return one.step == index; });
    if(run.profile.steps[index].action == measure::StepAction::remeasure) {
      for(RunEmission &one : run.emissions) {
        one.final = false;
      }
    }
  }
  // New emissions of a repeated sweep are measured again too.
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    if(run.profile.steps[index].action == measure::StepAction::remeasure && run.steps[index].chosen) {
      run.steps[index].state = StepState::waiting;
    }
  }
  if(auto why = check_reference(run); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  launch_run(entry);
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::run_stop(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->measurement == nullptr || (entry->measurement->state != RunState::running && entry->measurement->state != RunState::stopping)) {
    return refused("bad_request", "no run is under way");
  }
  RFBENCH_ASSERT(entry->calibrating != nullptr);
  entry->measurement->state = RunState::stopping;
  entry->calibrating->cancel();
  publish_run(*entry, true);
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::run_clear(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->measurement != nullptr) {
    if(entry->measurement->state == RunState::running || entry->measurement->state == RunState::stopping) {
      return refused("busy", "stop the run first");
    }
    entry->last_frames.erase(entry->measurement->stream + std::string{run_suffix});
    entry->measurement.reset();
    publish_run(*entry, true);
  }
  return nlohmann::json::object();
}

} // namespace rfbench::server
