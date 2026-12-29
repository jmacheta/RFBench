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

#include "run_internal.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double noise_under_limit_db = 12;
constexpr double point_slack = 1e-3; // of the spacing: what a point may miss an edge of a part by
constexpr double narrow_rbws = 10;   // the span of a sweep around an emission, where the device has no zero span
constexpr double bandwidth_slack = 1.01;
constexpr double unbounded_db = std::numeric_limits<double>::infinity();

/** The mean power of the levels at or above `least`, dB. */
double mean_of(std::vector<double> const &levels, double least) {
  double sum = 0;
  std::size_t count = 0;
  for(double const level : levels) {
    if(level >= least) {
      sum += std::pow(10.0, level / 10.0);
      ++count;
    }
  }
  return count == 0 ? std::numeric_limits<double>::quiet_NaN() : 10 * std::log10(sum / static_cast<double>(count));
}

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

class DeviceManager::Impl::RunSequence : private DeviceManager::Impl::SweepCalls {
public:
  RunSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> calls, Entry entry, Sweeper sweeper, device::Schema const &schema,
              std::shared_ptr<MeasurementRun> data)
      : SweepCalls(manager, std::move(calls), std::move(entry), std::move(sweeper)), data(std::move(data)), corrections(this->data->layer),
        detector(tagged(schema, "spectrum.detector")), trace_mode(tagged(schema, "spectrum.trace_mode")), vbw(tagged(schema, "spectrum.vbw")),
        sweep_time(tagged(schema, "spectrum.sweep_time")) {}

  void operator()() {
    auto const result = execute();
    finish_run(result, restore());
  }

private:
  Result<void> execute() {
    std::vector<device::Id> ids;
    for(auto const &parameter : {detector, trace_mode, vbw, sweep_time}) {
      if(parameter) {
        ids.push_back(parameter->id);
      }
    }
    if(auto const done = remember(std::move(ids)); !done) {
      return done;
    }
    estimate();
    started = std::chrono::steady_clock::now();
    for(std::size_t index = 0; index < data->steps.size(); ++index) {
      if(!data->steps[index].chosen || data->steps[index].state == StepState::measured) {
        continue;
      }
      update([&] {
        data->steps[index].state = StepState::running;
        data->steps[index].sweep = 0;
        current = index;
      });
      auto const done = about(index).action == measure::StepAction::remeasure ? remeasure(index) : sweep_step(index);
      if(!done) {
        return done;
      }
      update([&] { data->steps[index].state = StepState::measured; });
    }
    return {};
  }

  [[nodiscard]] measure::ProfileStep const &about(std::size_t index) const { return data->profile.steps[index]; }

  // A change of what clients see.
  template <class Change> void update(Change change, bool force = true) {
    device::Lock const lock{manager.mutex};
    change();
    manager.publish_run(*entry, force);
  }

  void warn(std::size_t index, std::string const &what) {
    device::Lock const lock{manager.mutex};
    if(auto &warnings = data->steps[index].warnings; !std::ranges::contains(warnings, what)) {
      warnings.push_back(what);
    }
  }

  // The sweeps each waiting step is expected to take.
  void estimate() {
    double points = 0;
    if(sweeper.points) {
      device::Lock const lock{manager.mutex};
      auto const *const value = device::find_value(entry->cache.values, sweeper.points->id);
      points = value == nullptr ? 0 : device::as_number(*value).value_or(0);
    }
    update([&] {
      for(std::size_t index = 0; index < data->steps.size(); ++index) {
        RunStep &step = data->steps[index];
        if(!step.chosen || step.state == StepState::measured) {
          continue;
        }
        step.sweep = 0;
        step.sweeps = 0;
        if(about(index).action == measure::StepAction::remeasure) {
          continue;
        }
        for(RunWindow const &window : step.windows) {
          auto const split = measure::split_sweep(window.span.to - window.span.from, asked_rbw(index).value_or(0), points,
                                                  sweeper.points ? &*sweeper.points : nullptr);
          step.sweeps += split.parts * about(index).conditions.sweeps;
        }
      }
    });
  }

  // A write of `wanted`, else the setting as it was before the run.
  void set_or_back(Values &changes, std::size_t index, std::optional<device::Id> const &id, std::optional<Value> wanted, char const *name) {
    if(!id) {
      if(wanted) {
        warn(index, std::format("{} has no {} to set", entry->id, name));
      }
    } else if(wanted) {
      changes.emplace_back(*id, std::move(*wanted));
    } else {
      put_back(changes, *id);
    }
  }

  void set_choice(Values &changes, std::size_t index, std::optional<device::Parameter> const &parameter, std::string const &wanted,
                  char const *name) {
    auto const choice = wanted.empty() ? std::nullopt : choice_for(parameter, wanted);
    if(!wanted.empty() && !choice) {
      warn(index, std::format("{} has no {} {}, its own is used", entry->id, wanted, name));
    }
    set_or_back(changes, index, parameter ? std::optional{parameter->id} : std::nullopt, choice ? std::optional{Value{*choice}} : std::nullopt, name);
  }

  // The window and the step's conditions in one write; `rbw` overrides theirs.
  Result<void> configure(std::size_t index, std::optional<double> rbw, measure::Interval window) {
    measure::Conditions const &conditions = about(index).conditions;
    auto const number_value = [](std::optional<double> value) { return value ? std::optional{Value{*value}} : std::nullopt; };
    Values changes;
    set_or_back(changes, index, setting("rbw"), number_value(rbw), "RBW");
    set_or_back(changes, index, setting("attenuation"), number_value(conditions.attenuation), "attenuation");
    std::optional<double> ref_level;
    if(conditions.ref_level) {
      ref_level = level_unit(data->unit).value(*conditions.ref_level);
    }
    set_or_back(changes, index, setting("ref_level"), number_value(ref_level), "reference level");
    set_or_back(changes, index, sweep_time ? std::optional{sweep_time->id} : std::nullopt, number_value(conditions.sweep_time), "sweep time");
    set_choice(changes, index, detector, conditions.detector, "detector");
    set_choice(changes, index, trace_mode, choice_for(trace_mode, "clear_write") ? "clear_write" : "", "trace mode");
    auto const video = conditions.vbw_ratio;
    std::optional<double> video_hz;
    if(video && rbw) {
      video_hz = *rbw * *video;
    }
    if(!video || rbw) {
      set_or_back(changes, index, vbw ? std::optional{vbw->id} : std::nullopt, number_value(video_hz), "VBW");
    }
    if(sweeper.points) {
      put_back(changes, sweeper.points->id);
    }
    if(auto const done = set_window(window.from, window.to, std::move(changes)); !done) {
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
    return late.empty() ? Result<void>{} : set(std::move(late));
  }

  Result<std::optional<double>> read_setting(char const *field) {
    auto const id = setting(field);
    return id ? number(*id) : Result<std::optional<double>>{std::nullopt};
  }

  // So many sweeps that the points are no farther apart than half the RBW; the RBW is held then, as an automatic one follows the span.
  Result<std::size_t> split(std::size_t index, measure::Interval window) {
    auto const rbw = read_setting("rbw");
    if(!rbw) {
      return std::unexpected(rbw.error());
    }
    auto const rbw_id = setting("rbw");
    if(!rbw_id || !*rbw || !sweeper.points) {
      return 1;
    }
    auto const points = number(sweeper.points->id);
    if(!points) {
      return std::unexpected(points.error());
    }
    auto out = measure::split_sweep(window.to - window.from, **rbw, points->value_or(0), &*sweeper.points);
    if(out.too_wide) {
      warn(index, "the points are farther apart than the RBW, a narrow signal may read low or be missed");
    }
    if(!out.points && out.parts == 1) {
      return 1;
    }
    Values changes{{*rbw_id, Value{**rbw}}};
    if(out.points) {
      changes.emplace_back(sweeper.points->id, Value{static_cast<std::int64_t>(*out.points)});
    }
    if(auto const done = set(std::move(changes)); !done) {
      return std::unexpected(done.error());
    }
    auto const taken = number(sweeper.points->id);
    if(!taken) {
      return std::unexpected(taken.error());
    }
    return measure::split_sweep(window.to - window.from, **rbw, taken->value_or(0), nullptr).parts;
  }

  // What the device read back.
  Result<void> report_used(std::size_t index) {
    std::vector<std::pair<std::string, device::Id>> wanted;
    wanted.reserve(sweeper.settings.size() + 4); // vbw, sweep time, detector, points
    for(auto const &[field, id] : sweeper.settings) {
      wanted.emplace_back(field, id);
    }
    for(auto const &[field, parameter] : {std::pair{"vbw", &vbw}, std::pair{"sweep_time", &sweep_time}, std::pair{"detector", &detector}}) {
      if(*parameter) {
        wanted.emplace_back(field, (*parameter)->id);
      }
    }
    if(sweeper.points) {
      wanted.emplace_back("points", sweeper.points->id);
    }
    std::vector<device::Id> ids;
    ids.reserve(wanted.size());
    for(auto const &[field, id] : wanted) {
      ids.push_back(id);
    }
    auto const values = read(entry, ids);
    if(!values) {
      return std::unexpected(values.error());
    }
    auto const &mode = about(index).conditions.trace_mode;
    nlohmann::json used{{"trace_mode", mode.empty() ? std::string{"clear_write"} : mode}};
    for(auto const &[field, id] : wanted) {
      auto const *const value = device::find_value(*values, id);
      if(value == nullptr || std::holds_alternative<std::monostate>(*value)) {
        continue;
      }
      if(auto const *const text = std::get_if<std::string>(value); text != nullptr) {
        used[field] = detector ? tag_value_of_choice(*detector, *text) : *text;
      } else {
        used[field] = device::to_json(*value);
      }
    }
    update([&] { data->steps[index].used = std::move(used); }, false);
    return {};
  }

  // One sweep with the client's corrections, in dBm.
  Result<Swept> sweep(std::size_t index) {
    auto const taken = take_sweep();
    if(!taken) {
      return std::unexpected(taken.error());
    }
    auto const &frame = *taken;
    std::shared_ptr<device::Schema const> schema;
    std::optional<measure::InputWarning> near;
    {
      device::Lock const lock{manager.mutex};
      schema = std::make_shared<device::Schema const>(entry->cache.schema);
      near = measure::input_warning(*frame, *schema, entry->cache.values);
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

  [[nodiscard]] std::optional<double> asked_rbw(std::size_t index) const {
    auto const &rbw = about(index).conditions.rbw;
    return rbw ? std::optional{measure::edge_hz(*rbw, data->inputs)} : std::nullopt;
  }

  // The limits as the step `index` reads them.
  [[nodiscard]] measure::JudgeRules rules_of(std::size_t index, double rbw, double noise_bandwidth) const {
    return {.limits = data->limits,
            .reference = data->reference(),
            .asked_rbw = asked_rbw(index).value_or(0),
            .rbw = rbw,
            .noise_bandwidth = noise_bandwidth};
  }

  // One sweep answered: counted, and the time left from those before.
  void count(std::size_t index) {
    ++data->steps[index].sweep;
    data->steps[index].sweeps = std::max(data->steps[index].sweeps, data->steps[index].sweep);
    ++taken;
    double left = 0;
    for(RunStep const &step : data->steps) {
      if(step.chosen && step.state != StepState::measured) {
        left += static_cast<double>(step.sweeps - std::min(step.sweep, step.sweeps));
      }
    }
    double const spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    data->seconds_left = std::round(spent / static_cast<double>(taken) * left);
  }

  // The parts of one window, each combined over the step's sweeps; the window's trace grows with each sweep.
  Result<double> sweep_window(std::size_t index, std::size_t place) {
    measure::Interval const window = data->steps[index].windows[place].span;
    measure::Conditions const &conditions = about(index).conditions;
    if(auto const done = configure(index, asked_rbw(index), window); !done) {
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
        if(auto const done = set_window(low, high); !done) {
          return std::unexpected(done.error());
        }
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
          take_smallest(margins, judged.margins);
          if(done_worst && (!worst || done_worst->margin < worst->margin)) {
            worst = done_worst;
          }
        }
        update(
            [&] {
              RunWindow &held = data->steps[index].windows[place];
              held.trace = std::move(joined);
              held.worst = worst;
              held.margins = margins;
              held.rbw = swept->rbw;
              count(index);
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
      update([&] { data->steps[index].covered = false; }, false);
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

  static void take_smallest(std::vector<std::optional<double>> &into, std::vector<std::optional<double>> const &more) {
    into.resize(more.size());
    for(std::size_t place = 0; place < more.size(); ++place) {
      if(more[place]) {
        into[place] = std::min(into[place].value_or(*more[place]), *more[place]);
      }
    }
  }

  Result<void> sweep_step(std::size_t index) {
    bool const judged = about(index).action == measure::StepAction::sweep;
    std::vector<measure::Finding> found;
    for(std::size_t place = 0; place < data->steps[index].windows.size(); ++place) {
      auto const noise_bandwidth = sweep_window(index, place);
      if(!noise_bandwidth) {
        return std::unexpected(noise_bandwidth.error());
      }
      RunWindow const &window = data->steps[index].windows[place];
      if(about(index).action == measure::StepAction::power) {
        auto const power = measure::window_power(window.trace, window.span, *noise_bandwidth);
        if(!power) {
          warn(index, "no power in the window");
        }
        update([&] { data->steps[index].power = power; }, false);
      }
      if(!judged) {
        continue;
      }
      auto const rules = rules_of(index, window.rbw, *noise_bandwidth);
      auto const trace = measure::judge_trace(window.trace, rules);
      update(
          [&] {
            data->steps[index].windows[place].worst = measure::worst_of(trace);
            data->steps[index].windows[place].margins = trace.margins;
          },
          false);
      if(trace.wide) {
        warn(index, "the RBW is wider than the reference bandwidth, noise is corrected, tones are not");
      }
      if(auto const margin = measure::noise_margin(trace); margin && *margin < noise_under_limit_db) {
        warn(index, "noise less than 12 dB below the limit");
      }
      std::ranges::copy(measure::emissions_of(trace, rules, data->within(), data->layer.excursion), std::back_inserter(found));
    }
    if(about(index).action == measure::StepAction::obw) {
      measure_occupied(index);
    }
    std::ranges::stable_sort(found, {}, &measure::Finding::x);
    update([&] {
      for(auto const &one : found) {
        auto const carrier = data->inputs.carrier.value_or(0);
        data->emissions.push_back({.id = data->next_emission++,
                                   .step = index,
                                   .found = one,
                                   .prescan_margin = one.margin,
                                   .harmonic = measure::harmonic_of(one.x, carrier, data->steps[index].windows.front().rbw)});
      }
    });
    return {};
  }

  // The occupied bandwidth over the step's windows, and whether it lies in what `inside` names.
  void measure_occupied(std::size_t index) {
    measure::ProfileStep const &step = about(index);
    measure::Trace joined;
    for(RunWindow const &window : data->steps[index].windows) {
      joined.x.insert(joined.x.end(), window.trace.x.begin(), window.trace.x.end());
      joined.level.insert(joined.level.end(), window.trace.level.begin(), window.trace.level.end());
    }
    auto const found = measure::occupied_window(joined, step.percent);
    if(!found) {
      warn(index, "no power in the window");
      return;
    }
    measure::RunInputs const &inputs = data->inputs;
    std::optional<bool> fits;
    if(step.inside == "width") {
      fits = found->to - found->from <= inputs.width.value_or(0);
    } else if(step.inside == "channel") {
      double const half = inputs.width.value_or(0) / 2;
      fits = found->from >= inputs.carrier.value_or(0) - half && found->to <= inputs.carrier.value_or(0) + half;
    } else if(step.inside == "band") {
      fits = found->from >= inputs.band_start.value_or(0) && found->to <= inputs.band_stop.value_or(0);
    }
    update([&] {
      data->steps[index].occupied = found->to - found->from;
      data->steps[index].fits = fits;
    });
  }

  [[nodiscard]] bool has_zero_span() const {
    return sweeper.center && sweeper.span && std::ranges::any_of(sweeper.span->ranges, [](device::Range const &one) { return one.min <= 0; });
  }

  Result<void> remeasure(std::size_t index) {
    measure::ProfileStep const &step = about(index);
    std::vector<std::uint32_t> pending;
    for(RunEmission const &one : data->emissions) {
      if(!one.final && one.prescan_margin < step.within) {
        pending.push_back(one.id);
      }
    }
    update([&] { data->steps[index].sweeps = pending.size() * step.conditions.sweeps; });
    for(auto const id : pending) {
      if(auto const done = measure_again(index, id); !done) {
        return done;
      }
    }
    return {};
  }

  Result<void> measure_again(std::size_t index, std::uint32_t id) {
    measure::Conditions const &conditions = about(index).conditions;
    auto const emission = std::ranges::find(data->emissions, id, &RunEmission::id);
    double const at_x = emission->found.x;
    auto rules = rules_of(emission->step, 0, 0);
    auto const bandwidth = measure::bandwidth_at(rules, at_x);
    // What the step asks, else the limit's reference bandwidth, else what the prescan used.
    double const prescan_rbw = data->steps[emission->step].windows.front().rbw;
    double const rbw = asked_rbw(index).value_or(bandwidth.value_or(prescan_rbw));
    bool const zero_span = conditions.zero_span && has_zero_span();
    if(conditions.zero_span && !zero_span) {
      warn(index, entry->id + " has no zero span, a narrow sweep is used");
    }
    double const half = zero_span ? 0 : std::max(narrow_rbws * rbw, 2 * bandwidth.value_or(0)) / 2;
    if(auto const done = configure(index, rbw, {.from = std::max(at_x - half, 0.0), .to = at_x + half}); !done) {
      return done;
    }
    if(auto const done = report_used(index); !done) {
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
      update([&] { count(index); }, false);
    }
    rules = rules_of(emission->step, last.rbw, last.noise_bandwidth);
    last.trace.level = hold.levels();
    double level = -std::numeric_limits<double>::infinity();
    if(zero_span) {
      if(bandwidth && last.rbw * bandwidth_slack < *bandwidth) {
        warn(index, "the RBW is below the reference bandwidth, final levels read low");
      }
      if(bandwidth && last.rbw > *bandwidth * bandwidth_slack) {
        warn(index, "the RBW is wider than the reference bandwidth, final levels of noise read high");
      }
      auto const &used = data->steps[index].used;
      double const top = std::ranges::max(last.trace.level);
      level = used.value("detector", std::string{}) == "peak" ? top : mean_of(last.trace.level, top + about(index).on_above.value_or(-unbounded_db));
    } else {
      auto const judged = measure::judge_trace(last.trace, rules);
      double const near = std::max(last.rbw, bandwidth.value_or(0) / 2);
      for(std::size_t point = 0; point < judged.x.size(); ++point) {
        if(std::abs(judged.x[point] - at_x) <= near && judged.level[point] > level) {
          level = judged.level[point];
        }
      }
    }
    auto const limit = measure::limit_at(rules, at_x);
    if(!limit || !std::isfinite(level)) {
      warn(index, std::format("no final level at {:g} Hz", at_x));
      return {};
    }
    update([&] {
      emission->found = {.x = at_x, .level = level, .limit = *limit, .margin = *limit - level};
      emission->final = true;
    });
    return {};
  }

  // The device is free again, and the last state goes out.
  void finish_run(Result<void> const &result, std::string const &restore_problem) {
    device::Lock const lock{manager.mutex};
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
      if(auto &step = data->steps[*current]; step.state == StepState::running) {
        step.state = stopped ? StepState::waiting : StepState::failed;
      }
    }
    logging::server_log(result || stopped ? device::Level::info : device::Level::warning,
                        "run of " + entry->id + ": " + (result ? std::string{"done"} : result.error().message));
    if(entry->calibrating == run) {
      entry->calibrating.reset();
    }
    if(entry->runner != nullptr && !entry->dead) {
      entry->runner->unwatch();
    }
    manager.publish_run(*entry, true);
    run->finished = true;
  }

  std::shared_ptr<MeasurementRun> data;
  measure::Processor corrections; // the transducer chain and level offset of the client that started the run
  std::optional<device::Parameter> detector;
  std::optional<device::Parameter> trace_mode;
  std::optional<device::Parameter> vbw;
  std::optional<device::Parameter> sweep_time;
  std::optional<std::size_t> current; // the step that runs
  std::chrono::steady_clock::time_point started;
  std::size_t taken = 0; // sweeps since `started`
};

void DeviceManager::Impl::launch_run(std::shared_ptr<DeviceEntry> const &entry) {
  RFBENCH_ASSERT(entry->measurement != nullptr && entry->calibrating == nullptr);
  MeasurementRun &data = *entry->measurement;
  data.state = RunState::running;
  data.problem.clear();
  data.warnings.clear();
  data.seconds_left.reset();
  auto calls = std::make_shared<CalibrationRun>(); // no client: a run goes on when its starter leaves
  calls->vna = entry->id;
  calls->operation = "of " + entry->id;
  calls->kind = "measurement run";
  calls->corrected = true;
  {
    device::Lock const lock{calls->mutex};
    calls->stream = data.stream;
  }
  entry->calibrating = calls;
  entry->runner->watch(); // the sweeps run while the device is watched
  publish_run(*entry, true);
  auto sweeper = Sweeper::of(entry->cache.schema);
  RFBENCH_ASSERT(sweeper.has_value());
  // The thread needs the mutex for its first event, so the answer is queued before that.
  calibrations.emplace_back(calls, std::jthread{RunSequence{*this, calls, entry, std::move(*sweeper), entry->cache.schema, entry->measurement}});
}

} // namespace rfbench::server
