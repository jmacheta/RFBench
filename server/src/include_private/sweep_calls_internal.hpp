#ifndef RFBENCH_SERVER_SWEEP_CALLS_INTERNAL_HPP
#define RFBENCH_SERVER_SWEEP_CALLS_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "job_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

inline std::optional<device::Parameter> tagged(device::Schema const &schema, char const *tag) {
  auto const *const found = device::find_tagged(schema.parameters, tag);
  return writable(found) ? std::optional{*found} : std::nullopt;
}

// The settings a run may change, and their tags.
constexpr std::array<std::pair<char const *, char const *>, 3> sweep_settings{
    {{"rbw", "spectrum.rbw"}, {"ref_level", "spectrum.ref_level"}, {"attenuation", "spectrum.attenuation"}}};

// Not every one lets its S-parameters be chosen.
inline bool is_vna(device::Schema const &schema) {
  return std::ranges::any_of(schema.parameters, [](device::Parameter const &one) { return one.tag.starts_with("vna."); });
}

// By tag. Not of a network analyzer.
struct Sweeper {
  device::Id start;
  device::Id stop;
  std::optional<device::Parameter> center;
  std::optional<device::Parameter> span;
  std::optional<device::Parameter> points;
  std::optional<device::Parameter> continuous;
  std::map<std::string, device::Id> settings; // by the names above
  std::map<device::Id, device::Id> automatic; // a setting's "auto" switch

  static std::optional<Sweeper> of(device::Schema const &schema) {
    auto const start = tagged(schema, "spectrum.start");
    auto const stop = tagged(schema, "spectrum.stop");
    if(!start || !stop || is_vna(schema)) {
      return std::nullopt;
    }
    Sweeper out{.start = start->id,
                .stop = stop->id,
                .center = tagged(schema, "spectrum.center"),
                .span = tagged(schema, "spectrum.span"),
                .points = tagged(schema, "spectrum.points"),
                .continuous = tagged(schema, "spectrum.continuous"),
                .settings = {},
                .automatic = {}};
    for(auto const &[field, tag] : sweep_settings) {
      if(auto const found = tagged(schema, tag)) {
        out.settings.emplace(field, found->id);
      }
    }
    for(auto const &parameter : schema.parameters) {
      if(!parameter.auto_of.empty() && parameter.type == device::Type::boolean && writable(&parameter)) {
        out.automatic.emplace(parameter.auto_of, parameter.id);
      }
    }
    return out;
  }
};

inline std::size_t length_of(device::Channel const &channel) {
  return std::visit([](auto const &data) { return data.size(); }, channel.data);
}

// A job that sweeps an analyzer with settings of its own.
class DeviceManager::Impl::SweepCalls : protected DeviceManager::Impl::JobCalls {
protected:
  SweepCalls(DeviceManager::Impl &manager, std::shared_ptr<Job> run, Entry entry, Sweeper sweeper)
      : JobCalls(manager, std::move(run)), entry(std::move(entry)), sweeper(std::move(sweeper)) {}

  Result<void> remember(std::vector<device::Id> more = {}) {
    others = std::move(more);
    std::vector<device::Id> ids{sweeper.start, sweeper.stop};
    auto const add = [&](device::Id const &id) {
      ids.push_back(id);
      if(auto const found = sweeper.automatic.find(id); found != sweeper.automatic.end()) {
        ids.push_back(found->second);
      }
    };
    for(auto const &[field, id] : sweeper.settings) {
      add(id);
    }
    for(auto const &parameter : {sweeper.points, sweeper.continuous}) {
      if(parameter) {
        add(parameter->id);
      }
    }
    for(auto const &id : others) {
      add(id);
    }
    auto held = read(entry, ids);
    if(!held) {
      return std::unexpected(held.error());
    }
    before = std::move(*held);
    return {};
  }

  // Off while several settings are written: a write waits for the sweep under way.
  Result<void> set_sweeping(bool on) {
    if(!sweeper.continuous || sweeping == on) {
      return {};
    }
    auto done = set({{sweeper.continuous->id, Value{on}}});
    if(done) {
      sweeping = on;
    }
    return done;
  }

  // The next sweep must have reached its sequence.
  Result<void> set(Values changes, bool restoring = false, device::WriteReport *answered = nullptr) {
    device::WriteReport report;
    if(auto const done = apply(entry, std::move(changes), restoring, &report); !done) {
      return done;
    }
    sequence = std::max(sequence, report.settings_sequence);
    if(answered != nullptr) {
      *answered = std::move(report);
    }
    return {};
  }

  [[nodiscard]] std::optional<Value> held_value(device::Id const &id) const {
    Value const *const value = device::find_value(before, id);
    return value == nullptr || std::holds_alternative<std::monostate>(*value) ? std::nullopt : std::optional{*value};
  }

  [[nodiscard]] bool is_off(device::Id const &id) const {
    auto const value = held_value(id);
    bool const *const enabled = value ? std::get_if<bool>(&*value) : nullptr;
    return enabled != nullptr && !*enabled;
  }

  // The auto switch unless it was off: where the device does not say, a value it reads may be none it can take.
  void put_back(Values &changes, device::Id const &id) const {
    if(auto const found = sweeper.automatic.find(id); found != sweeper.automatic.end() && !is_off(found->second)) {
      changes.emplace_back(found->second, Value{true});
    } else if(auto const value = held_value(id)) {
      changes.emplace_back(id, *value);
    }
  }

  // Both edges in one write with the other changes, so that no sweep runs with half of them. A device that does not take a
  // start above the stop it still has gets the edges again the other way round.
  Result<void> set_window(double start, double stop, Values changes = {}, bool restoring = false) RFBENCH_PRE(start <= stop) {
    if(start == stop && sweeper.center && sweeper.span) {
      changes.emplace_back(sweeper.center->id, Value{start});
      changes.emplace_back(sweeper.span->id, Value{0.0});
      return set(std::move(changes), restoring);
    }
    changes.emplace_back(sweeper.start, Value{start});
    changes.emplace_back(sweeper.stop, Value{stop});
    device::WriteReport report;
    if(auto const done = set(changes, restoring, &report); !done) {
      return done;
    }
    if(std::ranges::all_of(report.results, [](auto const &one) { return one.outcome == device::Outcome::applied; })) {
      return {};
    }
    auto const now = read(entry, {sweeper.start, sweeper.stop}, restoring);
    if(!now) {
      return std::unexpected(now.error());
    }
    if(number_in(*now, sweeper.start) == start && number_in(*now, sweeper.stop) == stop) {
      return {};
    }
    return set({{sweeper.stop, Value{stop}}, {sweeper.start, Value{start}}}, restoring);
  }

  // As the device last told them; a read would wait for the sweep under way.
  Result<Values> last_told(std::vector<device::Id> const &ids) {
    Values out;
    std::vector<device::Id> unknown;
    {
      device::Lock const lock{manager.mutex};
      for(auto const &id : ids) {
        if(auto const *const value = device::find_value(entry->cache.values, id); value != nullptr) {
          out.emplace_back(id, *value);
        } else {
          unknown.push_back(id);
        }
      }
    }
    if(unknown.empty()) {
      return out;
    }
    auto more = read(entry, std::move(unknown));
    if(more) {
      std::ranges::move(*more, std::back_inserter(out));
      return out;
    }
    return more;
  }

  Result<std::optional<double>> number(device::Id const &id) {
    auto const values = last_told({id});
    if(!values) {
      return std::unexpected(values.error());
    }
    return number_in(*values, id);
  }

  [[nodiscard]] std::optional<device::Id> setting(char const *field) const {
    auto const found = sweeper.settings.find(field);
    return found == sweeper.settings.end() ? std::nullopt : std::optional{found->second};
  }

  // With the settings written last.
  Result<std::shared_ptr<device::Frame const>> take_sweep() {
    double seconds = 0;
    device::Id sweep_time;
    {
      device::Lock const lock{manager.mutex};
      if(auto const *const found = device::find_tagged(entry->cache.schema.parameters, "spectrum.sweep_time"); found != nullptr) {
        sweep_time = found->id;
      }
    }
    if(!sweep_time.empty()) {
      auto const value = number(sweep_time);
      if(!value) {
        return std::unexpected(value.error());
      }
      seconds = value->value_or(0);
    }
    // A device averages or holds over several sweeps: four times one, and the time a call may take.
    auto const patience = call_timeout + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(4 * seconds));
    auto deadline = std::chrono::steady_clock::now() + patience;
    for(;;) {
      auto const frames = take_frames(deadline, entry->id + " delivered no sweep with the new settings");
      if(!frames) {
        device::Lock const lock{run->mutex};
        if(auto const grows = run->arrived + patience; frames.error().code == Code::timeout && grows > std::chrono::steady_clock::now()) {
          deadline = grows; // a long sweep under way
          continue;
        }
        return std::unexpected(frames.error());
      }
      for(auto const &frame : *frames) {
        if(frame->complete && frame->settings_sequence >= sequence && !frame->channels.empty()) {
          return frame;
        }
      }
    }
  }

  // Returns what could not be restored.
  std::string restore() {
    if(before.empty()) {
      return {};
    }
    return restore_with([&](auto const &report) {
      tell_client("operation.progress",
                  {{"operation", run->operation}, {"fraction", nullptr}, {"note", "putting the settings back once the sweep has ended"}});
      Values changes;
      for(auto const &id : others) {
        put_back(changes, id);
      }
      for(auto const &[field, id] : sweeper.settings) {
        put_back(changes, id);
      }
      for(auto const &parameter : {sweeper.points, sweeper.continuous}) {
        if(parameter) {
          put_back(changes, parameter->id);
        }
      }
      auto const start = number_in(before, sweeper.start);
      auto const stop = number_in(before, sweeper.stop);
      if(start && stop) {
        report(set_window(*start, *stop, std::move(changes), true));
      }
    });
  }

  Entry entry;
  Sweeper sweeper;
  Values before;
  std::vector<device::Id> others; // what the run changes beside the sweeper's settings
  std::uint64_t sequence = 0;     // of the last write
  std::optional<bool> sweeping;   // what was written last
};

// run_requests.cpp
/** The device's trace stream a run or a monitor sweeps, or why it has none. */
[[nodiscard]] std::expected<device::Stream const *, Refusal> swept_stream(device::Schema const &schema, device::Id const &id,
                                                                          std::string const &device);

} // namespace rfbench::server

#endif
