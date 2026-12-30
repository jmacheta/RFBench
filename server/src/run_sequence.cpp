// The thread of a run: each step's sweeps and their judging. The device gets its settings back however the run ends.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "calibration_internal.hpp"
#include "run_internal.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double point_slack = 1e-3; // of the spacing: what a point may miss an edge of a part by
constexpr double narrow_rbws = 10;   // the span of a sweep around an emission, where the device has no zero span
constexpr double most_rise = 1.2;    // of the time left from one sweep to the next

/** The choice of a parameter that stands for `tag_value`. */
std::optional<std::string> choice_for(std::optional<device::Parameter> const &parameter, std::string const &tag_value) {
  if(parameter) {
    for(auto const &choice : parameter->choices) {
      if(choice.tag_value == tag_value) {
        return choice.id;
      }
    }
  }
  return std::nullopt;
}

/** What the choice of that id stands for; the id where it says nothing. */
std::string tag_value_of_choice(device::Parameter const &parameter, std::string const &id) {
  auto const found = std::ranges::find(parameter.choices, id, &device::Choice::id);
  return found == parameter.choices.end() || found->tag_value.empty() ? id : found->tag_value;
}

// One sweep as the run reads it.
struct Swept {
  measure::Trace trace; // x of the frame, levels in dBm
  double rbw = 0;
  double noise_bandwidth = 0;
};

} // namespace

class DeviceManager::Impl::RunSequence {
public:
  RunSequence(DeviceManager::Impl &manager, std::shared_ptr<Job> calls, JobCalls::Entry entry, Sweeper sweeper, device::Schema const &schema,
              std::shared_ptr<MeasurementRun> data)
      : sweeps(manager, std::move(calls), std::move(entry), std::move(sweeper)), data(std::move(data)), corrections(this->data->layer),
        detector(tagged(schema, "spectrum.detector")), trace_mode(tagged(schema, "spectrum.trace_mode")), vbw(tagged(schema, "spectrum.vbw")),
        sweep_time(tagged(schema, "spectrum.sweep_time")), fft_window(tagged(schema, "spectrum.window")) {}

  void operator()() {
    auto const result = JobCalls::guarded([this] { return execute(); });
    finish_run(result, sweeps.restore());
  }

private:
  Result<void> execute() {
    std::vector<device::Id> ids;
    for(auto const &parameter : {detector, trace_mode, vbw, sweep_time, fft_window}) {
      if(parameter) {
        ids.push_back(parameter->id);
      }
    }
    if(auto const done = sweeps.remember(std::move(ids)); !done) {
      return done;
    }
    if(auto const done = plan(); !done) {
      return done;
    }
    swept_at = std::chrono::steady_clock::now();
    for(std::size_t index = 0; index < data->result.steps.size(); ++index) {
      if(!data->result.steps[index].chosen || data->result.steps[index].state == StepState::measured) {
        continue;
      }
      update([&] {
        data->result.steps[index].state = StepState::running;
        data->result.steps[index].sweep = 0;
        current = index;
      });
      step_started = swept_at;
      auto const done = about(index).action == measure::StepAction::remeasure ? remeasure(index) : sweep_step(index);
      if(!done) {
        return done;
      }
      update([&] { data->result.steps[index].state = StepState::measured; });
    }
    return {};
  }

  [[nodiscard]] measure::ProfileStep const &about(std::size_t index) const { return data->result.profile.steps[index]; }

  // A change of what clients see.
  template <class Change> void update(Change change, bool force = true) {
    device::Lock const lock{sweeps.calls.manager.mutex};
    change();
    sweeps.calls.manager.publish_run(*sweeps.entry, force);
  }

  void warn(std::size_t index, std::string const &what) {
    device::Lock const lock{sweeps.calls.manager.mutex};
    if(auto &warnings = data->result.steps[index].warnings; !std::ranges::contains(warnings, what)) {
      warnings.push_back(what);
    }
  }

  // Writes one window's settings and reads in how many parts it is then swept.
  Result<std::size_t> take_parts(std::size_t index, std::size_t place) {
    measure::Interval const window = data->result.steps[index].windows[place].span;
    if(auto const done = configure(index, data->result.written_rbw(index), window); !done) {
      return std::unexpected(done.error());
    }
    auto const parts = split(index, window);
    if(!parts) {
      return parts;
    }
    auto const rbw = read_setting("rbw");
    if(!rbw) {
      return std::unexpected(rbw.error());
    }
    update(
        [&] {
          data->result.steps[index].windows[place].parts = *parts;
          data->result.steps[index].windows[place].rbw = rbw->value_or(0);
        },
        false);
    return parts;
  }

  // Every window's parts as the device takes them, so that the number of sweeps holds through the run.
  Result<void> plan() {
    for(std::size_t index = 0; index < data->result.steps.size(); ++index) {
      RunStep const &step = data->result.steps[index];
      if(!step.chosen || step.state == StepState::measured) {
        continue;
      }
      std::size_t total = 0;
      for(std::size_t place = 0; place < step.windows.size() && about(index).action != measure::StepAction::remeasure; ++place) {
        auto const begun = std::chrono::steady_clock::now();
        auto const taken = take_parts(index, place);
        update([&] { sweeps.entry->times.add_plan(std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count()); }, false);
        // What the device refuses now fails the step in its turn.
        if(!taken && taken.error().code == Code::cancelled) {
          return std::unexpected(taken.error());
        }
        total += taken.value_or(1) * about(index).conditions.sweeps;
      }
      update(
          [&] {
            data->result.steps[index].sweep = 0;
            data->result.steps[index].sweeps = total;
          },
          false);
    }
    return {};
  }

  // A write of `wanted`, else the setting as it was before the run.
  void set_or_back(Values &changes, std::size_t index, std::optional<device::Id> const &id, std::optional<Value> wanted, char const *name) {
    if(!id) {
      if(wanted) {
        warn(index, std::format("no {} to set", name));
      }
    } else if(wanted) {
      changes.emplace_back(*id, std::move(*wanted));
    } else {
      sweeps.put_back(changes, *id);
    }
  }

  void set_choice(Values &changes, std::size_t index, std::optional<device::Parameter> const &parameter, std::string const &wanted,
                  char const *name) {
    auto const choice = wanted.empty() ? std::nullopt : choice_for(parameter, wanted);
    if(!wanted.empty() && !choice) {
      warn(index, std::format("no {} {}, the device's own is used", wanted, name));
    }
    set_or_back(changes, index, parameter ? std::optional{parameter->id} : std::nullopt, choice ? std::optional{Value{*choice}} : std::nullopt, name);
  }

  // The window and the step's conditions in one write; `rbw` overrides theirs.
  Result<void> configure(std::size_t index, std::optional<double> rbw, measure::Interval window) {
    if(auto const done = sweeps.set_sweeping(false); !done) {
      return done;
    }
    measure::Conditions const &conditions = about(index).conditions;
    auto const number_value = [](std::optional<double> value) { return value ? std::optional{Value{*value}} : std::nullopt; };
    Values changes;
    set_or_back(changes, index, sweeps.setting("rbw"), number_value(rbw), "RBW");
    set_or_back(changes, index, sweeps.setting("attenuation"), number_value(conditions.attenuation), "attenuation");
    std::optional<double> ref_level;
    if(conditions.ref_level) {
      ref_level = level_unit(data->unit).value(*conditions.ref_level);
    }
    set_or_back(changes, index, sweeps.setting("ref_level"), number_value(ref_level), "reference level");
    set_or_back(changes, index, sweep_time ? std::optional{sweep_time->id} : std::nullopt, number_value(conditions.sweep_time), "sweep time");
    set_choice(changes, index, detector, conditions.detector, "detector");
    set_choice(changes, index, trace_mode, choice_for(trace_mode, "clear_write") ? "clear_write" : "", "trace mode");
    // With another window a tone between two points of an FFT reads low, by up to 4 dB.
    if(auto const flat = choice_for(fft_window, "flat_top"); fft_window && flat && sweeps.held_value(fft_window->id)) {
      changes.emplace_back(fft_window->id, Value{*flat});
    }
    auto const video = conditions.vbw_ratio;
    std::optional<double> video_hz;
    if(video && rbw) {
      video_hz = *rbw * *video;
    }
    if(!video || rbw) {
      set_or_back(changes, index, vbw ? std::optional{vbw->id} : std::nullopt, number_value(video_hz), "VBW");
    }
    if(sweeps.sweeper.points) {
      sweeps.put_back(changes, sweeps.sweeper.points->id);
    }
    if(auto const done = sweeps.set_window(window.from, window.to, std::move(changes)); !done) {
      return done;
    }
    if(!video || rbw) {
      return {};
    }
    auto const read_back = read_setting("rbw");
    if(!read_back) {
      return std::unexpected(read_back.error());
    }
    Values late;
    set_or_back(late, index, vbw ? std::optional{vbw->id} : std::nullopt,
                number_value(*read_back ? std::optional{**read_back * *video} : std::nullopt), "VBW");
    return late.empty() ? Result<void>{} : taken(sweeps.set(std::move(late)));
  }

  Result<std::optional<double>> read_setting(char const *field) {
    auto const id = sweeps.setting(field);
    return id ? sweeps.number(*id) : Result<std::optional<double>>{std::nullopt};
  }

  // So many sweeps that the points are no farther apart than half the RBW; the RBW is held then, as an automatic one follows the span.
  Result<std::size_t> split(std::size_t index, measure::Interval window) {
    auto const rbw = read_setting("rbw");
    if(!rbw) {
      return std::unexpected(rbw.error());
    }
    auto const rbw_id = sweeps.setting("rbw");
    if(!rbw_id || !*rbw || !sweeps.sweeper.points) {
      return 1;
    }
    auto const points = sweeps.number(sweeps.sweeper.points->id);
    if(!points) {
      return std::unexpected(points.error());
    }
    auto out = measure::split_sweep(window.to - window.from, **rbw, points->value_or(0), &*sweeps.sweeper.points);
    if(out.too_wide) {
      warn(index, "the points are farther apart than the RBW, a narrow signal may read low or be missed");
    }
    if(about(index).action != measure::StepAction::sweep && out.points && *out.points < points->value_or(0)) {
      out.points.reset(); // a power takes every point it can have
    }
    if(!out.points && out.parts == 1) {
      return 1;
    }
    Values changes{{*rbw_id, Value{**rbw}}};
    if(out.points) {
      changes.emplace_back(sweeps.sweeper.points->id, Value{static_cast<std::int64_t>(*out.points)});
    }
    if(auto const done = sweeps.set(std::move(changes)); !done) {
      return std::unexpected(done.error());
    }
    auto const taken = sweeps.number(sweeps.sweeper.points->id);
    if(!taken) {
      return std::unexpected(taken.error());
    }
    return measure::split_sweep(window.to - window.from, **rbw, taken->value_or(0), nullptr).parts;
  }

  // What the device read back.
  Result<void> report_used(std::size_t index) {
    struct Wanted {
      std::string field;
      device::Id id;
      device::Parameter const *parameter = nullptr; // whose choices its value is one of
    };
    std::vector<Wanted> wanted;
    constexpr std::size_t own = 5; // vbw, sweep time, detector, window, points
    wanted.reserve(sweeps.sweeper.settings.size() + own);
    for(auto const &[field, id] : sweeps.sweeper.settings) {
      wanted.push_back({.field = field, .id = id});
    }
    for(auto const &[field, parameter] :
        {std::pair{"vbw", &vbw}, std::pair{"sweep_time", &sweep_time}, std::pair{"detector", &detector}, std::pair{"window", &fft_window}}) {
      bool const asked = parameter != &sweep_time || about(index).conditions.sweep_time; // else what a device states may not be the real one
      if(*parameter && asked) {
        wanted.push_back({.field = field, .id = (*parameter)->id, .parameter = &**parameter});
      }
    }
    if(sweeps.sweeper.points) {
      wanted.push_back({.field = "points", .id = sweeps.sweeper.points->id, .parameter = &*sweeps.sweeper.points});
    }
    std::vector<device::Id> ids;
    ids.reserve(wanted.size());
    for(auto const &one : wanted) {
      ids.push_back(one.id);
    }
    auto const values = sweeps.last_told(ids);
    if(!values) {
      return std::unexpected(values.error());
    }
    auto const &mode = about(index).conditions.trace_mode;
    nlohmann::json used{{"trace_mode", mode.empty() ? std::string{"clear_write"} : mode}};
    for(auto const &[field, id, parameter] : wanted) {
      auto const *const value = device::find_value(*values, id);
      if(value == nullptr || std::holds_alternative<std::monostate>(*value)) {
        continue;
      }
      if(auto const *const text = std::get_if<std::string>(value); text != nullptr) {
        used[field] = parameter != nullptr ? tag_value_of_choice(*parameter, *text) : *text;
      } else {
        used[field] = device::to_json(*value);
      }
    }
    update([&] { data->result.steps[index].used = std::move(used); }, false);
    return {};
  }

  // One sweep with the client's corrections, in dBm.
  Result<Swept> sweep(std::size_t index) {
    auto const taken = sweeps.take_sweep();
    if(!taken) {
      return std::unexpected(taken.error());
    }
    auto const &frame = *taken;
    std::shared_ptr<device::Schema const> schema;
    std::optional<measure::InputWarning> near;
    {
      device::Lock const lock{sweeps.calls.manager.mutex};
      schema = std::make_shared<device::Schema const>(sweeps.entry->cache.schema);
      near = measure::input_warning(*frame, *schema, sweeps.entry->cache.values);
    }
    if(near) {
      warn(index, near->state == measure::InputState::over ? "the input level is above the maximum safe input"
                                                           : "the input level is near the maximum safe input");
    }
    if(frame->overload) {
      warn(index, "input overload, the ADC clipped");
    }
    if(frame->uncalibrated) {
      warn(index, "the device marks the sweep uncalibrated");
    }
    auto const corrected = corrections.correct(frame, *schema);
    for(auto const &warning : corrected.warnings) {
      warn(index, warning);
    }
    auto const &channel = corrected.frame->channels.front();
    auto const *const values = std::get_if<std::vector<float>>(&channel.data);
    auto const unit = measure::LevelUnit::of(channel.unit);
    if(values == nullptr || !unit) {
      return failed(Code::invalid_argument, "the sweep is no level in " + data->unit + " but in " + channel.unit);
    }
    Swept out{.trace = {.x = frequencies_of(*corrected.frame, values->size()), .level = {}}};
    out.trace.level.reserve(values->size());
    for(float const value : *values) {
      out.trace.level.push_back(unit->dbm(static_cast<double>(value)));
    }
    auto const provenance = [&](char const *tag) -> std::optional<double> {
      auto const *const parameter = device::find_tagged(schema->parameters, tag);
      auto const *const value = parameter == nullptr ? nullptr : device::find_value(frame->provenance, parameter->id);
      return value == nullptr ? std::nullopt : device::as_number(*value);
    };
    auto const rbw = provenance("spectrum.rbw");
    if(!rbw && out.trace.x.size() > 1) {
      warn(index, "no RBW in the provenance, the point spacing is used");
    }
    out.rbw = rbw.value_or(out.trace.x.size() > 1 ? out.trace.x[1] - out.trace.x[0] : 1);
    out.noise_bandwidth = out.rbw * provenance("spectrum.enbw_ratio").value_or(1);
    return out;
  }

  // The limits as the step `index` reads them.
  [[nodiscard]] measure::JudgeRules rules_of(std::size_t index, double rbw, double noise_bandwidth) const {
    return {.limits = data->result.limits,
            .reference = data->result.reference(),
            .asked_rbw = data->result.asked_rbw(index).value_or(0),
            .rbw = rbw,
            .noise_bandwidth = noise_bandwidth};
  }

  // One sweep answered: timed, counted, and the time left.
  void count(std::size_t index, std::size_t turn, double span, double rbw) {
    auto const now = std::chrono::steady_clock::now();
    double const took = std::chrono::duration<double>(now - swept_at).count();
    swept_at = now;
    if(turn == 0 && about(index).conditions.sweeps > 1) {
      first_took = took;
    } else {
      sweeps.entry->times.add(span, rbw, took);
    }
    if(turn == 1) {
      sweeps.entry->times.add_change(std::max(0.0, first_took - took));
    }
    ++data->result.steps[index].sweep;
    data->result.steps[index].sweeps = std::max(data->result.steps[index].sweeps, data->result.steps[index].sweep);
    double const mean = std::chrono::duration<double>(now - step_started).count() / static_cast<double>(data->result.steps[index].sweep);
    double left = 0;
    for(std::size_t other = 0; other < data->result.steps.size(); ++other) {
      RunStep const &step = data->result.steps[other];
      if(!step.chosen || step.state == StepState::measured) {
        continue;
      }
      auto const unswept = static_cast<double>(step.sweeps - std::min(step.sweep, step.sweeps));
      auto const whole = measure::step_seconds(data->result, other, sweeps.entry->times);
      bool const part = about(other).action != measure::StepAction::remeasure && step.sweeps > 0; // else what is left to remeasure
      left += whole ? *whole * (part ? unswept / static_cast<double>(step.sweeps) : 1) : mean * unswept;
    }
    // ponytail: a longer estimate is taken over at most 20 % per sweep, so that the time left does not jump
    auto const before = data->seconds_left.value_or(0);
    data->seconds_left = before > 0 ? std::min(left, before * most_rise) : left;
  }

  // The parts of one window, each combined over the step's sweeps; the window's trace grows with each sweep.
  Result<double> sweep_window(std::size_t index, std::size_t place) {
    measure::Interval const window = data->result.steps[index].windows[place].span;
    measure::Conditions const &conditions = about(index).conditions;
    if(auto const done = configure(index, data->result.written_rbw(index), window); !done) {
      return std::unexpected(done.error());
    }
    auto const parts = split(index, window);
    if(!parts) {
      return std::unexpected(parts.error());
    }
    if(auto const done = report_used(index); !done) {
      return std::unexpected(done.error());
    }
    double noise_bandwidth = 0;
    measure::Trace done_parts;
    std::optional<measure::Finding> done_worst;
    std::vector<std::optional<double>> done_margins;
    double const width = (window.to - window.from) / static_cast<double>(*parts);
    for(std::size_t part = 0; part < *parts; ++part) {
      bool const last = part + 1 == *parts;
      double const low = window.from + (width * static_cast<double>(part));
      double const high = last ? window.to : low + width;
      if(*parts > 1) {
        if(auto const done = sweeps.set_window(low, high); !done) {
          return std::unexpected(done.error());
        }
      }
      if(auto const done = sweeps.set_sweeping(true); !done) {
        return std::unexpected(done.error());
      }
      measure::Hold hold;
      measure::Trace own;
      std::optional<measure::Finding> worst;
      std::vector<std::optional<double>> margins;
      for(std::size_t turn = 0; turn < conditions.sweeps; ++turn) {
        auto const swept = sweep(index);
        if(!swept) {
          return std::unexpected(swept.error());
        }
        noise_bandwidth = swept->noise_bandwidth;
        check_reach(index, swept->trace, {.from = low, .to = high});
        auto const kept = clip(swept->trace, {.from = low, .to = high}, last);
        own.x = kept.x;
        hold.add(kept.level, conditions.trace_mode);
        own.level = hold.levels();
        measure::Trace joined = done_parts;
        joined.x.insert(joined.x.end(), own.x.begin(), own.x.end());
        joined.level.insert(joined.level.end(), own.level.begin(), own.level.end());
        // The window is judged whole at its end; meanwhile part by part.
        if(about(index).action == measure::StepAction::sweep) {
          auto const judged = measure::judge_trace(own, rules_of(index, swept->rbw, noise_bandwidth));
          worst = measure::worst_of(judged);
          margins = done_margins;
          measure::take_smallest(margins, judged.margins);
          if(done_worst && (!worst || done_worst->margin < worst->margin)) {
            worst = done_worst;
          }
        }
        update(
            [&] {
              RunWindow &held = data->result.steps[index].windows[place];
              held.trace = std::move(joined);
              held.worst = worst;
              held.margins = margins;
              held.rbw = swept->rbw;
              count(index, turn, high - low, swept->rbw);
            },
            false);
      }
      done_worst = worst;
      done_margins = margins;
      done_parts.x.insert(done_parts.x.end(), own.x.begin(), own.x.end());
      done_parts.level.insert(done_parts.level.end(), own.level.begin(), own.level.end());
    }
    return noise_bandwidth;
  }

  static double spacing_of(measure::Trace const &trace) {
    return trace.x.size() > 1 ? (trace.x.back() - trace.x.front()) / static_cast<double>(trace.x.size() - 1) : 0;
  }

  void check_reach(std::size_t index, measure::Trace const &trace, measure::Interval part) {
    double const spacing = spacing_of(trace);
    if(trace.x.empty() || trace.x.front() - part.from > spacing || part.to - trace.x.back() > spacing) {
      warn(index,
           trace.x.empty() ? std::string{"a sweep has no points"} : std::format("only {:g} to {:g} Hz was swept", trace.x.front(), trace.x.back()));
      update([&] { data->result.steps[index].covered = false; }, false);
    }
  }

  // The points a part answers for: its upper edge is the next part's.
  static measure::Trace clip(measure::Trace const &trace, measure::Interval part, bool last) {
    double const slack = point_slack * spacing_of(trace);
    measure::Trace out;
    for(std::size_t point = 0; point < trace.x.size(); ++point) {
      double const at_x = trace.x[point];
      if(at_x >= part.from - slack && (at_x < part.to - slack || (last && at_x <= part.to + slack))) {
        out.x.push_back(at_x);
        out.level.push_back(trace.level[point]);
      }
    }
    return out;
  }

  // The window of a sweep step judged whole; what it finds joins `found`.
  void judge_window(std::size_t index, std::size_t place, double noise_bandwidth, std::vector<measure::Finding> &found) {
    RunWindow const &window = data->result.steps[index].windows[place];
    auto const rules = rules_of(index, window.rbw, noise_bandwidth);
    auto const trace = measure::judge_trace(window.trace, rules);
    auto const emissions = measure::emissions_of(trace, rules, data->result.within(), data->layer.excursion);
    update(
        [&] {
          data->result.steps[index].windows[place].worst = measure::worst_of(trace);
          data->result.steps[index].windows[place].margins = trace.margins;
          data->result.steps[index].windows[place].beyond = emissions.beyond;
          data->result.steps[index].covered = data->result.steps[index].covered && !trace.gaps;
        },
        false);
    if(trace.gaps) {
      warn(index, "no level at points of a limit");
    }
    if(emissions.beyond) {
      warn(index, std::format("more than {} emissions, the rest is judged as swept", measure::max_emissions));
    }
    if(trace.wide) {
      warn(index, "the RBW is wider than the reference bandwidth, noise is corrected, tones are not");
    }
    if(measure::noise_near_limit(trace)) {
      warn(index, "noise less than 12 dB below the limit");
    }
    for(measure::Finding one : emissions.found) {
      if(data->result.sweeps_single(index)) { // the sum over the bandwidth is flat around a tone: its frequency is that of the highest point read
        one.x = measure::peak_near(window.trace, one.x, rules.asked_rbw / 2);
      }
      found.push_back(one);
    }
  }

  Result<void> sweep_step(std::size_t index) {
    bool const judged = about(index).action == measure::StepAction::sweep;
    bool const single = data->result.sweeps_single(index);
    if(single && about(index).conditions.trace_mode == "max_hold") {
      warn(index, "summed from 10 kHz, a pulsed signal may read high");
    }
    std::vector<measure::Finding> found;
    for(std::size_t place = 0; place < data->result.steps[index].windows.size(); ++place) {
      auto const noise_bandwidth = sweep_window(index, place);
      if(!noise_bandwidth) {
        return std::unexpected(noise_bandwidth.error());
      }
      RunWindow const &window = data->result.steps[index].windows[place];
      if(about(index).action == measure::StepAction::power) {
        auto const power =
            about(index).highest ? measure::highest_level(window.trace) : measure::window_power(window.trace, window.span, *noise_bandwidth);
        if(!power) {
          warn(index, "no power in the window");
        }
        update([&] { data->result.steps[index].power = power; }, false);
      }
      if(!judged) {
        continue;
      }
      judge_window(index, place, *noise_bandwidth, found);
    }
    if(about(index).action == measure::StepAction::obw) {
      measure_occupied(index);
    }
    std::ranges::stable_sort(found, {}, &measure::Finding::x);
    update([&] {
      for(auto const &one : found) {
        auto const carrier = data->result.inputs.carrier.value_or(0);
        data->result.emissions.push_back({.id = data->next_emission++,
                                          .step = index,
                                          .found = one,
                                          .prescan_margin = one.margin,
                                          .harmonic = measure::harmonic_of(one.x, carrier, data->result.steps[index].windows.front().rbw)});
      }
    });
    return {};
  }

  // The occupied bandwidth over the step's windows, and whether it lies in what `inside` names.
  void measure_occupied(std::size_t index) {
    measure::ProfileStep const &step = about(index);
    measure::Trace joined;
    for(RunWindow const &window : data->result.steps[index].windows) {
      joined.x.insert(joined.x.end(), window.trace.x.begin(), window.trace.x.end());
      joined.level.insert(joined.level.end(), window.trace.level.begin(), window.trace.level.end());
    }
    auto const found = step.down_db ? measure::window_below_peak(joined, *step.down_db) : measure::occupied_window(joined, step.percent);
    if(!found) {
      warn(index, step.down_db ? std::format("the level does not fall {:g} dB inside the window", *step.down_db) : "no power in the window");
      return;
    }
    auto const fits = measure::fits_inside(step, *found, data->result.inputs);
    update([&] {
      data->result.steps[index].occupied = found->to - found->from;
      data->result.steps[index].fits = fits;
    });
  }

  [[nodiscard]] bool has_zero_span() const {
    return sweeps.sweeper.center && sweeps.sweeper.span &&
           std::ranges::any_of(sweeps.sweeper.span->ranges, [](device::Range const &one) { return one.min <= 0; });
  }

  Result<void> remeasure(std::size_t index) {
    measure::ProfileStep const &step = about(index);
    auto const pending = measure::to_remeasure(data->result, index);
    update([&] { data->result.steps[index].sweeps = pending.size() * step.conditions.sweeps; });
    for(auto const id : pending) {
      if(auto const done = measure_again(index, id); !done) {
        return done;
      }
    }
    return {};
  }

  Result<void> measure_again(std::size_t index, std::uint32_t id) {
    measure::Conditions const &conditions = about(index).conditions;
    auto const emission = std::ranges::find(data->result.emissions, id, &RunEmission::id);
    double const at_x = emission->found.x;
    auto rules = rules_of(emission->step, 0, 0);
    auto const bandwidth = measure::bandwidth_at(rules, at_x);
    // What the step asks, else the limit's reference bandwidth, else what the prescan counted in.
    double const prescan_rbw = data->result.sweeps_single(emission->step) ? data->result.asked_rbw(emission->step).value_or(0)
                                                                          : data->result.steps[emission->step].windows.front().rbw;
    double const rbw = data->result.asked_rbw(index).value_or(bandwidth.value_or(prescan_rbw));
    bool const zero_span = conditions.zero_span && has_zero_span();
    if(conditions.zero_span && !zero_span) {
      warn(index, "no zero span, a narrow sweep is used");
    }
    double const half = zero_span ? 0 : std::max(narrow_rbws * rbw, 2 * bandwidth.value_or(0)) / 2;
    if(auto const done = configure(index, rbw, {.from = std::max(at_x - half, 0.0), .to = at_x + half}); !done) {
      return done;
    }
    if(auto const done = report_used(index).and_then([this] { return sweeps.set_sweeping(true); }); !done) {
      return done;
    }
    measure::Hold hold;
    Swept last;
    for(std::size_t turn = 0; turn < conditions.sweeps; ++turn) {
      auto swept = sweep(index);
      if(!swept) {
        return std::unexpected(swept.error());
      }
      last = std::move(*swept);
      hold.add(last.trace.level, conditions.trace_mode);
      update([&] { count(index, turn, 2 * half, last.rbw); }, false);
    }
    rules = rules_of(emission->step, last.rbw, last.noise_bandwidth);
    last.trace.level = hold.levels();
    auto const final = measure::final_level(
        last.trace, rules, at_x,
        {.zero_span = zero_span, .detector = data->result.steps[index].used.value("detector", std::string{}), .on_above = about(index).on_above});
    for(auto const &warning : final.warnings) {
      warn(index, warning);
    }
    if(!final.found) {
      warn(index, std::format("no final level at {:g} Hz", at_x));
      return {};
    }
    update([&] {
      emission->found = *final.found;
      emission->final = true;
    });
    return {};
  }

  // The device is free again, and the last state goes out.
  void finish_run(Result<void> const &result, std::string const &restore_problem) {
    device::Lock const lock{sweeps.calls.manager.mutex};
    bool const stopped = !result && result.error().code == Code::cancelled;
    data->state = result ? RunState::done : stopped ? RunState::stopped : RunState::failed; // NOLINT(readability-avoid-nested-conditional-operator)
    if(!result && !stopped) {
      data->problem = result.error().message;
    }
    if(!restore_problem.empty()) {
      data->warnings.push_back("not restored: " + restore_problem);
    }
    data->seconds_left = result ? std::optional{0.0} : std::nullopt;
    if(!result && current) {
      if(auto &step = data->result.steps[*current]; step.state == StepState::running) {
        step.state = stopped ? StepState::waiting : StepState::failed;
      }
    }
    logging::server_log(result || stopped ? device::Level::info : device::Level::warning,
                        "run of " + sweeps.entry->id + ": " + (result ? std::string{"done"} : result.error().message));
    if(sweeps.entry->job == sweeps.calls.run) {
      sweeps.entry->job.reset();
    }
    if(sweeps.entry->runner != nullptr && !sweeps.entry->dead) {
      sweeps.entry->runner->unwatch();
    }
    sweeps.calls.manager.publish_run(*sweeps.entry, true);
    sweeps.calls.run->finished = true;
  }

  SweepCalls sweeps;
  std::shared_ptr<MeasurementRun> data;
  measure::Processor corrections; // the transducer chain and level offset of the client that started the run
  std::optional<device::Parameter> detector;
  std::optional<device::Parameter> trace_mode;
  std::optional<device::Parameter> vbw;
  std::optional<device::Parameter> sweep_time;
  std::optional<device::Parameter> fft_window;
  std::optional<std::size_t> current;             // the step that runs
  std::chrono::steady_clock::time_point swept_at; // the last sweep
  std::chrono::steady_clock::time_point step_started;
  double first_took = 0; // the first sweep of a window, with the move to it
};

void DeviceManager::Impl::launch_run(std::shared_ptr<DeviceEntry> const &entry) {
  RFBENCH_ASSERT(entry->measurement != nullptr && entry->job == nullptr);
  MeasurementRun &data = *entry->measurement;
  data.state = RunState::running;
  data.problem.clear();
  data.warnings.clear();
  data.seconds_left.reset();
  prune_jobs();
  // no client: a run goes on when its starter leaves
  auto calls = std::make_shared<Job>(JobNames{.client = "", .device = entry->id, .operation = "of " + entry->id},
                                     JobKind{.kind = "measurement run", .stream = data.stream, .corrected = true});
  entry->job = calls;
  entry->runner->watch(); // the sweeps run while the device is watched
  publish_run(*entry, true);
  auto sweeper = Sweeper::of(entry->cache.schema);
  RFBENCH_ASSERT(sweeper.has_value());
  // The thread needs the mutex for its first event, so the answer is queued before that.
  jobs.emplace_back(calls, std::jthread{RunSequence{*this, calls, entry, std::move(*sweeper), entry->cache.schema, entry->measurement}});
}

} // namespace rfbench::server
