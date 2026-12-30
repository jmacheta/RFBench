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

#include "jobs_internal.hpp"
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

nlohmann::json step_json(MeasurementRun const &run, std::size_t index, measure::LevelUnit const &unit) {
  RFBENCH_ASSERT(index < run.result.steps.size() && run.result.steps.size() == run.result.profile.steps.size());
  RunStep const &step = run.result.steps[index];
  auto const &about = run.result.profile.steps[index];
  nlohmann::json windows = nlohmann::json::array();
  std::vector<measure::Interval> spans;
  for(RunWindow const &window : step.windows) {
    spans.push_back(window.span);
    windows.push_back({{"start", window.span.from}, {"stop", window.span.to}});
  }
  auto const [worst, passed] = run.result.step_verdict(index);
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
  for(measure::LimitPiece const &piece : run.result.limit_pieces()) {
    out.push_back({{"from", piece.from},
                   {"to", piece.to},
                   {"y", unit.value(piece.y)},
                   {"y2", unit.value(piece.y2)},
                   {"step", run.result.profile.steps[piece.step].id},
                   {"margin", optional_json(piece.margin)},
                   {"state", piece.state ? nlohmann::json(std::string{measure::line_state_name(*piece.state)}) : nlohmann::json{}}});
  }
  return out;
}

nlohmann::json run_json(MeasurementRun const &run) {
  auto const unit = level_unit(run.unit);
  nlohmann::json steps = nlohmann::json::array();
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    steps.push_back(step_json(run, index, unit));
  }
  nlohmann::json emissions = nlohmann::json::array();
  for(RunEmission const &one : run.result.emissions) {
    emissions.push_back({{"id", one.id},
                         {"x", one.found.x},
                         {"level", unit.value(one.found.level)},
                         {"limit", unit.value(one.found.limit)},
                         {"margin", one.found.margin},
                         {"passed", one.found.passed()},
                         {"step", run.result.profile.steps[one.step].id},
                         {"stage", one.final ? "final" : "prescan"},
                         {"harmonic", one.harmonic}});
  }
  auto const verdict = run.result.verdict();
  return {{"state", run_states[static_cast<std::size_t>(run.state)]},
          {"title", run.result.profile.title},
          {"rbw", run.result.single ? "single" : "profile"},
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
  for(RunStep const &step : run.result.steps) {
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

/** Takes `params.rbw` into the run; why it cannot. Without it the run keeps what it had. */
std::optional<std::string> choose_rbw(MeasurementRun &run, nlohmann::json const &params, auto const &swept) {
  auto const found = params.find("rbw");
  if(found != params.end() && !found->is_null()) {
    if(*found != "profile" && *found != "single") {
      return R"(rbw is "profile" or "single")";
    }
    run.result.single = *found == "single";
  }
  auto const allows = [&](std::size_t index) { return swept(index) && run.result.takes_single_rbw(index); };
  if(run.result.single && std::ranges::none_of(iota(std::size_t{0}, run.result.steps.size()), allows)) {
    return "no chosen step can be swept with a single RBW";
  }
  return std::nullopt;
}

/** Why a limit in dBc would judge nothing: no chosen power step before the chosen sweeps. */
std::optional<std::string> check_reference(MeasurementRun const &run) {
  auto const place = run.result.limit_without_reference();
  return place ? std::optional{std::format("limit {}: a limit in dBc needs a power step before the sweeps", *place + 1)} : std::nullopt;
}

/** The windows of every step within the overall one and what the device sweeps. */
void plan_windows(MeasurementRun &run, measure::Interval overall, measure::Interval reach) {
  measure::Interval const judged{.from = std::max(overall.from, reach.from), .to = std::min(overall.to, reach.to)};
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    auto const &about = run.result.profile.steps[index];
    RunStep &step = run.result.steps[index];
    if(about.action == measure::StepAction::remeasure) {
      continue;
    }
    // The carrier's power is the reference wherever the overall window lies.
    measure::Interval const within = about.action == measure::StepAction::power ? reach : judged;
    for(measure::Interval const window : measure::windows_of_step(about, run.result.inputs)) {
      measure::Interval const span{.from = std::max(window.from, within.from), .to = std::min(window.to, within.to)};
      if(span.to > span.from) {
        step.windows.push_back({.span = span, .trace = {}, .worst = {}});
      }
    }
    if(step.windows.empty()) {
      step.chosen = false;
      step.state = StepState::off;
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

struct Readable {
  measure::Interval reach;
  std::shared_ptr<device::Frame const> last; // as a sweep within reach reads
};

/** Where a sweep has levels: with a level calibration, its range. */
Readable readable_of(device::Schema const &schema, device::Id const &start, std::shared_ptr<device::Frame const> last,
                     measure::LevelCalibration const *level) {
  Readable out{.reach = reach_of(schema, start), .last = std::move(last)};
  auto const range = out.last == nullptr || level == nullptr ? std::nullopt : measure::level_range(*out.last, schema, *level);
  if(!range) {
    return out;
  }
  out.reach = {.from = std::max(out.reach.from, range->from), .to = std::min(out.reach.to, range->to)};
  auto shown = std::make_shared<device::Frame>(*out.last);
  std::ranges::for_each(shown->channels, [](device::Channel &one) { one.unit = one.unit == "dBFS" ? "dBm" : one.unit; });
  out.last = std::move(shown);
  return out;
}

} // namespace

/** The device's trace stream a run sweeps, or why it has none. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a stream's id and a device's
std::expected<device::Stream const *, Refusal> swept_stream(device::Schema const &schema, device::Id const &id, std::string const &device) {
  auto const swept = swept_streams(schema);
  if(swept.empty()) {
    return refused("unsupported", device + " has no swept spectrum with a start and a stop it can set");
  }
  if(!std::ranges::contains(swept, id)) {
    return refused("bad_request", "stream names no trace stream of " + device);
  }
  auto const stream = std::ranges::find(schema.streams, id, &device::Stream::id);
  return std::to_address(stream);
}

namespace {

/** The run `params` ask for, with its windows, or why there is none. It changes nothing. */
std::expected<std::shared_ptr<MeasurementRun>, Refusal> planned_run(device::Schema const &schema, std::shared_ptr<device::Frame const> last,
                                                                    measure::LevelCalibration const *level, device::Id const &stream,
                                                                    nlohmann::json const &params) {
  auto run = std::make_shared<MeasurementRun>();
  run->stream = stream;
  run->profile_json = params.value("profile", nlohmann::json{});
  run->inputs_json = measure::inputs_with_defaults(run->profile_json, params.value("inputs", nlohmann::json::object()));
  auto profile = measure::parse_profile(run->profile_json, run->inputs_json);
  if(!profile) {
    return refused("bad_request", profile.error());
  }
  run->result.profile = std::move(*profile);
  auto const inputs = measure::parse_inputs(run->result.profile, run->inputs_json);
  if(!inputs) {
    return refused("bad_request", inputs.error());
  }
  run->result.inputs = *inputs;
  run->result.limits = measure::resolve_limits(run->result.profile, run->result.inputs);
  auto const chosen = chosen_steps(params, run->result.profile);
  if(!chosen) {
    return refused("bad_request", chosen.error());
  }
  run->result.steps.resize(run->result.profile.steps.size());
  for(std::size_t index = 0; *chosen && index < run->result.steps.size(); ++index) {
    run->result.steps[index].chosen = (**chosen)[index];
    run->result.steps[index].state = (**chosen)[index] ? StepState::waiting : StepState::off;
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
  auto const sweeper = Sweeper::of(schema);
  RFBENCH_ASSERT(sweeper.has_value());
  run->result.zero_span =
      sweeper->center && sweeper->span && std::ranges::any_of(sweeper->span->ranges, [](device::Range const &one) { return one.min <= 0; });
  auto const readable = readable_of(schema, sweeper->start, std::move(last), level);
  plan_windows(*run, overall, readable.reach);
  if(std::ranges::none_of(run->result.steps, [](RunStep const &step) { return step.chosen && !step.windows.empty(); })) {
    return refused("bad_request", "the overall window leaves nothing to measure");
  }
  if(auto why = check_reference(*run); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  auto const chosen_one = [&run](std::size_t index) { return run->result.steps[index].chosen; };
  if(auto why = choose_rbw(*run, params, chosen_one); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  return run;
}

/** The windows' parts and RBW as far as the device's settings tell, without writing them. */
void plan_parts(MeasurementRun &run, device::Schema const &schema, device::Values const &values) {
  auto const value_of = [&](char const *tag) -> double {
    auto const *const parameter = device::find_tagged(schema.parameters, tag);
    auto const *const value = parameter == nullptr ? nullptr : device::find_value(values, parameter->id);
    return value == nullptr ? 0 : device::as_number(*value).value_or(0);
  };
  auto const sweeper = Sweeper::of(schema);
  RFBENCH_ASSERT(sweeper.has_value());
  double const points = value_of("spectrum.points");
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    RunStep &step = run.result.steps[index];
    step.sweeps = 0;
    for(RunWindow &window : step.windows) {
      auto const rbw = run.result.written_rbw(index);
      window.rbw = rbw.value_or(value_of("spectrum.rbw"));
      window.parts = measure::split_sweep(window.span.to - window.span.from, window.rbw, points, sweeper->points ? &*sweeper->points : nullptr).parts;
      if(step.chosen) {
        step.sweeps += window.parts * run.result.profile.steps[index].conditions.sweeps;
      }
    }
  }
}

/** Of all chosen steps; null while nothing is known. */
nlohmann::json total_seconds(MeasurementRun const &run, measure::SweepTimes const &times) {
  double out = 0;
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    if(!run.result.steps[index].chosen) {
      continue;
    }
    auto const seconds = measure::step_seconds(run.result, index, times);
    if(!seconds) {
      return nullptr;
    }
    out += *seconds;
    if(run.result.profile.steps[index].action != measure::StepAction::remeasure) {
      out += times.plan_seconds() * static_cast<double>(run.result.steps[index].windows.size());
    }
  }
  return out;
}

} // namespace

void add_run_streams(device::Schema &schema) {
  std::vector<device::Stream> added;
  for(auto const &id : swept_streams(schema)) {
    device::Stream result = *std::ranges::find(schema.streams, id, &device::Stream::id);
    result.id += run_suffix;
    result.label = "Result";
    result.source = id;
    result.channels = {result.channels.front()};
    result.channel_labels.clear();
    added.push_back(std::move(result));
  }
  std::ranges::move(added, std::back_inserter(schema.streams));
}

nlohmann::json run_event(DeviceEntry const &entry) {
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
  frame->provenance = {{device::Id{"run.title"}, device::Value{run.result.profile.title}},
                       {device::Id{"run.state"}, device::Value{std::string{run_states[static_cast<std::size_t>(run.state)]}}},
                       {device::Id{"run.time"}, device::Value{device::format_iso_utc(frame->time)}}};
  entry.last_frames[frame->stream] = frame;
  // A null "extra": the result gets no input warning.
  FrameToSend outgoing{.frame = frame, .schema = entry.cache.schema, .extra = std::optional<nlohmann::json>{std::in_place}};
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

namespace {

std::shared_ptr<device::Frame const> last_raw_of(DeviceEntry const &entry, device::Id const &stream) {
  auto const found = entry.last_raw.find(stream);
  return found == entry.last_raw.end() ? nullptr : found->second;
}

// The run a request's stream and fields ask for.
auto planned_for(DeviceEntry const &entry, nlohmann::json const &params)
    -> decltype(planned_run(entry.cache.schema, nullptr, entry.level.get(), device::Id{}, params)) {
  auto const stream = swept_stream(entry.cache.schema, text_of(params, "stream"), entry.id);
  if(!stream) {
    return std::unexpected(stream.error());
  }
  return planned_run(entry.cache.schema, last_raw_of(entry, (*stream)->id), entry.level.get(), (*stream)->id, params);
}

// Of the run's levels, in the client's layer on the stream.
void set_unit(DeviceEntry &entry, ClientId const &client, MeasurementRun &run) {
  auto const sweeper = Sweeper::of(entry.cache.schema);
  RFBENCH_ASSERT(sweeper.has_value());
  auto const readable = readable_of(entry.cache.schema, sweeper->start, last_raw_of(entry, run.stream), entry.level.get());
  auto const held = entry.measures.find(std::pair{client, run.stream});
  run.layer = held == entry.measures.end() ? measure::Settings{} : held->second.settings();
  run.unit = unit_of(entry.cache.schema, entry.cache.values, readable.last, run.layer);
}

} // namespace

Answer DeviceManager::Impl::run_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto planned = planned_for(*entry, params);
  if(!planned) {
    return std::unexpected(planned.error());
  }
  auto run = std::move(*planned);
  set_unit(*entry, client, *run);
  bool const absolute = std::ranges::any_of(run->result.limits, [](measure::RunLimit const &one) { return one.limit.unit != "dBc"; });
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
  // a copy takes the changes: a refusal leaves the results as they were
  auto next = std::make_shared<MeasurementRun>(*entry->measurement);
  MeasurementRun &run = *next;
  if(auto const stream = swept_stream(entry->cache.schema, run.stream, entry->id); !stream) {
    return std::unexpected(stream.error());
  }
  auto const named = chosen_steps(params, run.result.profile);
  if(!named) {
    return refused("bad_request", named.error());
  }
  auto const again = [&](std::size_t index) {
    if(run.result.steps[index].windows.empty() && run.result.profile.steps[index].action != measure::StepAction::remeasure) {
      return false; // out of the device's range or the overall window
    }
    return *named ? static_cast<bool>((**named)[index]) : run.result.steps[index].chosen && run.result.steps[index].state != StepState::measured;
  };
  if(std::ranges::none_of(iota(std::size_t{0}, run.result.steps.size()), again)) {
    return refused("bad_request", "every chosen step is measured");
  }
  auto const kept = [&](std::size_t index) { return run.result.steps[index].chosen || again(index); };
  if(auto why = choose_rbw(run, params, kept); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    if(!again(index)) {
      continue;
    }
    RunStep &step = run.result.steps[index];
    step.chosen = true;
    step.reset();
    std::erase_if(run.result.emissions, [index](RunEmission const &one) { return one.step == index; });
    if(run.result.profile.steps[index].action == measure::StepAction::remeasure) {
      for(RunEmission &one : run.result.emissions) {
        one.final = false;
      }
    }
  }
  // New emissions of a repeated sweep are measured again too.
  for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
    if(run.result.profile.steps[index].action == measure::StepAction::remeasure && run.result.steps[index].chosen) {
      run.result.steps[index].state = StepState::waiting;
    }
  }
  if(auto why = check_reference(run); why.has_value()) {
    return refused("bad_request", std::move(*why));
  }
  entry->measurement = std::move(next);
  launch_run(entry);
  return nlohmann::json::object();
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): a handler like the others
Answer DeviceManager::Impl::run_estimate(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  auto const planned = planned_for(*entry, params);
  if(!planned) {
    return std::unexpected(planned.error());
  }
  MeasurementRun &run = **planned;
  set_unit(*entry, client, run);
  bool const asked = run.result.single;
  auto const per_step = [&] {
    nlohmann::json out = nlohmann::json::array();
    for(std::size_t index = 0; index < run.result.steps.size(); ++index) {
      if(!run.result.steps[index].chosen) {
        continue;
      }
      auto const seconds = measure::step_seconds(run.result, index, entry->times);
      out.push_back({{"id", run.result.profile.steps[index].id}, {"sweeps", run.result.steps[index].sweeps}, {"seconds", optional_json(seconds)}});
    }
    return out;
  };
  run.result.single = false;
  plan_parts(run, entry->cache.schema, entry->cache.values);
  auto steps = per_step();
  auto const seconds = total_seconds(run, entry->times);
  nlohmann::json single;
  auto const allows = [&run](std::size_t index) { return run.result.steps[index].chosen && run.result.takes_single_rbw(index); };
  if(std::ranges::any_of(iota(std::size_t{0}, run.result.steps.size()), allows)) {
    run.result.single = true;
    plan_parts(run, entry->cache.schema, entry->cache.values);
    // Not from a guess: a sweep at so narrow an RBW has to be timed first.
    bool timed = true;
    for(std::size_t const index : iota(std::size_t{0}, run.result.steps.size())) {
      timed = timed && (!allows(index) || std::ranges::all_of(run.result.steps[index].windows, [&entry](RunWindow const &window) {
                return entry->times.reaches((window.span.to - window.span.from) / static_cast<double>(window.parts), measure::single_rbw);
              }));
    }
    single = {{"seconds", timed ? total_seconds(run, entry->times) : nlohmann::json{}}, {"rbw_hz", measure::single_rbw}};
    if(asked) {
      steps = per_step();
    }
  }
  bool const better = single.is_object() && single["seconds"].is_number() && seconds.is_number() && single["seconds"] <= seconds;
  run.result.single = asked;
  plan_parts(run, entry->cache.schema, entry->cache.values);
  return nlohmann::json{{"steps", std::move(steps)},
                        {"seconds", seconds},
                        {"single", std::move(single)},
                        {"suggested", better ? "single" : "profile"},
                        {"limits", limits_json(run, level_unit(run.unit))}};
}

Answer DeviceManager::Impl::run_stop(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->measurement == nullptr || (entry->measurement->state != RunState::running && entry->measurement->state != RunState::stopping)) {
    return refused("bad_request", "no run is under way");
  }
  RFBENCH_ASSERT(entry->job != nullptr);
  entry->measurement->state = RunState::stopping;
  entry->job->cancel();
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

// Outside a run one sweep per settings is timed, against the one before it; a run times its own.
void DeviceManager::Impl::time_sweep(DeviceEntry &entry, device::Frame const &frame) const {
  auto const setting = [&entry](char const *tag, device::Values const &values) -> std::optional<device::Value> {
    auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, tag);
    auto const *const value = parameter == nullptr ? nullptr : device::find_value(values, parameter->id);
    return value == nullptr ? std::nullopt : std::optional{*value};
  };
  auto const continuous = setting("spectrum.continuous", entry.cache.values);
  bool const *const running = continuous ? std::get_if<bool>(&*continuous) : nullptr;
  // Single sweeps are apart by whoever asks for them.
  if(entry.job != nullptr || !frame.complete || frame.x.unit != "Hz" || running == nullptr || !*running) {
    entry.sweep_before.reset();
    return;
  }
  auto const now = clock.now();
  auto const before = std::exchange(entry.sweep_before, std::pair{frame.settings_sequence, now});
  if(!before || before->first != frame.settings_sequence || entry.timed_sequence == frame.settings_sequence) {
    return;
  }
  auto const rbw = setting("spectrum.rbw", frame.provenance);
  if(frame.channels.empty()) {
    return;
  }
  auto const count = std::visit([](auto const &data) { return data.size(); }, frame.channels.front().data);
  auto const points = frequencies_of(frame, count);
  if(!rbw || points.size() < 2) {
    return;
  }
  entry.timed_sequence = frame.settings_sequence;
  entry.times.add(points.back() - points.front(), device::as_number(*rbw).value_or(0), std::chrono::duration<double>(now - before->second).count());
}

} // namespace rfbench::server
