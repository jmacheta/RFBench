#include <algorithm>
#include <chrono>
#include <iterator>
#include <utility>

#include "rfbench/device/helpers.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {

std::optional<Sweeper> Sweeper::of(device::Schema const &schema) {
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

Result<void> DeviceManager::Impl::SweepCalls::remember(std::vector<device::Id> more) {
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
  auto held = calls.read(entry, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  before = std::move(*held);
  return {};
}

Result<void> DeviceManager::Impl::SweepCalls::set_sweeping(bool enabled) {
  if(!sweeper.continuous || sweeping == enabled) {
    return {};
  }
  auto const done = set({{sweeper.continuous->id, Value{enabled}}});
  if(done) {
    sweeping = enabled;
  }
  return taken(done);
}

Result<device::WriteReport> DeviceManager::Impl::SweepCalls::set(Values changes, When when) {
  auto report = calls.write(entry, std::move(changes), Accept::coerced, when);
  if(report) {
    sequence = std::max(sequence, report->settings_sequence);
  }
  return report;
}

std::optional<Value> DeviceManager::Impl::SweepCalls::held_value(device::Id const &id) const {
  Value const *const value = device::find_value(before, id);
  return value == nullptr || std::holds_alternative<std::monostate>(*value) ? std::nullopt : std::optional{*value};
}

bool DeviceManager::Impl::SweepCalls::is_off(device::Id const &id) const {
  auto const value = held_value(id);
  bool const *const enabled = value ? std::get_if<bool>(&*value) : nullptr;
  return enabled != nullptr && !*enabled;
}

void DeviceManager::Impl::SweepCalls::put_back(Values &changes, device::Id const &id) const {
  if(auto const found = sweeper.automatic.find(id); found != sweeper.automatic.end() && !is_off(found->second)) {
    changes.emplace_back(found->second, Value{true});
  } else if(auto const value = held_value(id)) {
    changes.emplace_back(id, *value);
  }
}

// A device that does not take a start above the stop it still has gets the edges again the other way round.
Result<void> DeviceManager::Impl::SweepCalls::set_window(double start, double stop, Values changes, When when) {
  if(start == stop && sweeper.center && sweeper.span) {
    changes.emplace_back(sweeper.center->id, Value{start});
    changes.emplace_back(sweeper.span->id, Value{0.0});
    return taken(set(std::move(changes), when));
  }
  changes.emplace_back(sweeper.start, Value{start});
  changes.emplace_back(sweeper.stop, Value{stop});
  auto const report = set(std::move(changes), when);
  if(!report || std::ranges::all_of(report->results, [](auto const &one) { return one.outcome == device::Outcome::applied; })) {
    return taken(report);
  }
  auto const now = calls.read(entry, {sweeper.start, sweeper.stop}, when);
  if(!now) {
    return std::unexpected(now.error());
  }
  if(number_in(*now, sweeper.start) == start && number_in(*now, sweeper.stop) == stop) {
    return {};
  }
  return taken(set({{sweeper.stop, Value{stop}}, {sweeper.start, Value{start}}}, when));
}

Result<Values> DeviceManager::Impl::SweepCalls::last_told(std::vector<device::Id> const &ids) {
  Values out;
  std::vector<device::Id> unknown;
  {
    device::Lock const lock{calls.manager.mutex};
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
  auto more = calls.read(entry, std::move(unknown));
  if(more) {
    std::ranges::move(*more, std::back_inserter(out));
    return out;
  }
  return more;
}

Result<std::optional<double>> DeviceManager::Impl::SweepCalls::number(device::Id const &id) {
  auto const values = last_told({id});
  if(!values) {
    return std::unexpected(values.error());
  }
  return number_in(*values, id);
}

std::optional<device::Id> DeviceManager::Impl::SweepCalls::setting(char const *field) const {
  auto const found = sweeper.settings.find(field);
  return found == sweeper.settings.end() ? std::nullopt : std::optional{found->second};
}

Result<std::shared_ptr<device::Frame const>> DeviceManager::Impl::SweepCalls::take_sweep() {
  double seconds = 0;
  device::Id sweep_time;
  {
    device::Lock const lock{calls.manager.mutex};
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
    auto const frames = calls.take_frames(deadline, entry->id + " delivered no sweep with the new settings");
    if(!frames) {
      device::Lock const lock{calls.run->mutex};
      if(auto const grows = calls.run->arrived + patience; frames.error().code == Code::timeout && grows > std::chrono::steady_clock::now()) {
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

std::string DeviceManager::Impl::SweepCalls::restore() {
  if(before.empty()) {
    return {};
  }
  return calls.restore_with([&](auto const &report) {
    calls.tell_client("operation.progress",
                      {{"operation", calls.run->operation}, {"fraction", nullptr}, {"note", "putting the settings back once the sweep has ended"}});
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
    if(start && stop && *start <= *stop) {
      report(set_window(*start, *stop, std::move(changes), When::restoring));
      return;
    }
    put_back(changes, sweeper.start);
    put_back(changes, sweeper.stop);
    if(!changes.empty()) {
      report(set(std::move(changes), When::restoring));
    }
  });
}

} // namespace rfbench::server
