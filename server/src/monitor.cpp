// monitor.start to monitor.delete: the sweeps over their limits, kept as events.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "measure_requests_internal.hpp"
#include "monitor_internal.hpp"
#include "rfbench/device/sigmf.hpp"
#include "rfbench/measure/measurements.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr auto status_period = std::chrono::seconds(1);
// a new event shows at once, but not more often than this
constexpr auto event_period = std::chrono::milliseconds(200);
// monitor.status holds the newest entries; monitor.events all of them
constexpr std::size_t status_events = 1000;
constexpr double default_hysteresis_db = 1;
constexpr double default_hold_s = 2;
constexpr double max_hysteresis_db = 60;
constexpr double max_hold_s = 3600;
// ponytail: a file stops growing here; rotate it if a monitor ever fills it
constexpr std::uintmax_t max_file_bytes = 64U << 20U;

/** A number of 0 to `high`, `fallback` without it; nullopt otherwise. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the value without the key, and the largest
std::optional<double> bounded(nlohmann::json const &params, char const *key, double fallback, double high) {
  auto const found = params.find(key);
  if(found == params.end() || found->is_null()) {
    return fallback;
  }
  if(!found->is_number() || std::isnan(found->get<double>()) || found->get<double>() < 0 || found->get<double>() > high) {
    return std::nullopt;
  }
  return found->get<double>();
}

[[nodiscard]] bool append(std::filesystem::path const &file, std::string const &text) {
  std::ofstream out{file, std::ios::binary | std::ios::app};
  out << text;
  out.close();
  return !out.fail();
}

std::filesystem::path monitor_file(std::string const &name) { return device::recording_path(monitor_directory(), name, monitor_extension); }

/** What the first line of a file says of it. */
nlohmann::json listed_log(std::string const &name) {
  nlohmann::json out{{"name", name}};
  std::ifstream file{monitor_file(name), std::ios::binary};
  std::string line;
  std::getline(file, line);
  auto const header = nlohmann::json::parse(line, nullptr, false);
  for(auto const *const key : {"device", "stream", "started"}) {
    if(header.is_object() && header.contains(key)) {
      out[key] = header[key];
    }
  }
  std::uint64_t entries = 0;
  while(std::getline(file, line)) {
    ++entries;
  }
  std::error_code failed;
  auto const bytes = std::filesystem::file_size(monitor_file(name), failed);
  out.update({{"entries", entries}, {"bytes", failed ? 0 : bytes}});
  return out;
}

nlohmann::json event_json(measure::MonitorEvent const &one) {
  nlohmann::json out{{"id", one.id},
                     {"start", device::format_iso_utc(one.start)},
                     {"end", one.end ? nlohmann::json(device::format_iso_utc(*one.end)) : nlohmann::json{}}};
  if(!one.note.empty()) {
    out["note"] = one.note;
    return out;
  }
  out.update({{"x", one.x}, {"level", one.level}, {"limit", one.limit}, {"margin", one.margin}, {"count", one.count}});
  return out;
}

} // namespace

std::filesystem::path monitor_directory() { return user_data_directory("monitors"); }

bool DeviceMonitor::judge(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema) {
  device::Lock const lock{mutex};
  if(!running) {
    return false;
  }
  auto const corrected = corrections.correct(frame, schema);
  auto const sweep = measure::judge_sweep(*corrected.frame, schema, limits, threshold);
  unit = sweep.unit;
  bool const news = std::exchange(problem, sweep.problem) != sweep.problem;
  ++sweeps;
  store(events.add(sweep));
  auto const now = std::chrono::steady_clock::now();
  if(!news && now - sent < (events.last_id() == sent_id ? std::chrono::milliseconds(status_period) : event_period)) {
    return false;
  }
  sent = now;
  sent_id = events.last_id();
  return true;
}

void DeviceMonitor::stop(std::string const &note) {
  device::Lock const lock{mutex};
  if(!running.exchange(false)) {
    return;
  }
  store(events.end(std::chrono::system_clock::now(), note));
}

void DeviceMonitor::store(std::vector<measure::MonitorEvent> const &finished) {
  if(finished.empty()) {
    return;
  }
  std::error_code failed;
  auto const file = monitor_file(name);
  if(auto const size = std::filesystem::file_size(file, failed); !failed && size > max_file_bytes) {
    log_problem = "the log is full, events are no longer written";
    return;
  }
  std::string text;
  for(auto const &one : finished) {
    auto line = event_json(one);
    line["unit"] = unit;
    text += device::json_text(line) + "\n";
  }
  if(!append(file, text)) {
    log_problem = "the events cannot be written";
  }
}

nlohmann::json DeviceMonitor::status() {
  device::Lock const lock{mutex};
  auto const held = events.events();
  nlohmann::json listed = nlohmann::json::array();
  for(std::size_t index = held.size() - std::min(held.size(), status_events); index < held.size(); ++index) {
    listed.push_back(event_json(held[index]));
  }
  auto const &bins = events.timeline();
  nlohmann::json margins = nlohmann::json::array();
  nlohmann::json states = nlohmann::json::array();
  for(auto const &margin : bins.margins) {
    margins.push_back(margin ? nlohmann::json(*margin) : nlohmann::json{});
    auto const state = measure::line_state(margin, measure::line_close_db);
    states.push_back(state ? nlohmann::json(std::string{measure::line_state_name(*state)}) : nlohmann::json{});
  }
  nlohmann::json lines = nlohmann::json::array();
  for(auto const &line : limits) {
    lines.push_back(line.id);
  }
  return {{"stream", stream},
          {"state", running ? "running" : "stopped"},
          {"name", name},
          {"started", device::format_iso_utc(started)},
          {"unit", unit},
          {"threshold", threshold ? nlohmann::json(*threshold) : nlohmann::json{}},
          {"limits", std::move(lines)},
          {"hysteresis_db", hysteresis_db},
          {"hold_s", hold_s},
          {"sweeps", sweeps},
          {"problem", log_problem.empty() ? problem : log_problem},
          {"events", std::move(listed)},
          {"total", held.size()},
          {"dropped", events.dropped()},
          {"timeline",
           {{"start", device::format_iso_utc(bins.start)}, {"bin_s", bins.bin_s}, {"margins", std::move(margins)}, {"states", std::move(states)}}}};
}

nlohmann::json DeviceMonitor::all_events() {
  device::Lock const lock{mutex};
  nlohmann::json out = nlohmann::json::array();
  for(auto const &one : events.events()) {
    out.push_back(event_json(one));
  }
  return out;
}

nlohmann::json DeviceManager::Impl::monitor_event(DeviceEntry const &entry) {
  return event("monitor.status", {{"device", entry.id}, {"monitor", entry.monitor == nullptr ? nlohmann::json{} : entry.monitor->status()}});
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the refusals of one request stay in one ordered list
Answer DeviceManager::Impl::monitor_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->monitor != nullptr && entry->monitor->running) {
    return refused("busy", entry->id + " is being monitored");
  }
  auto const named = params.find("stream");
  auto const stream =
      swept_stream(entry->cache.schema, named != params.end() && named->is_string() ? named->get<std::string>() : std::string{}, entry->id);
  if(!stream) {
    return std::unexpected(stream.error());
  }
  auto const held = entry->measures.find(std::pair{client, (*stream)->id});
  auto layer = held == entry->measures.end() ? measure::Settings{} : held->second.settings();
  auto limits = layer.limits;
  if(auto const given = params.find("limits"); given != params.end() && !given->is_null()) {
    nlohmann::json const only{{"limits", *given}};
    auto parsed = parse_settings({.json = only, .scope = ""}, (*stream)->channels);
    if(!parsed) {
      return refused("bad_request", parsed.error());
    }
    limits = std::move(parsed->limits);
  }
  if(std::ranges::any_of(limits, [](auto const &line) { return line.relative && line.reference != "ref_level"; })) {
    return refused("bad_request", "a monitor takes no line relative to a marker");
  }
  std::optional<double> threshold;
  if(auto const given = params.find("threshold"); given != params.end() && !given->is_null()) {
    if(!given->is_number() || !limits.empty()) {
      return refused("bad_request", limits.empty() ? "threshold is not a number" : "a threshold applies only without limit lines");
    }
    threshold = given->get<double>();
  }
  if(limits.empty() && !threshold) {
    return refused("bad_request", "give a limit line or a threshold");
  }
  auto const hysteresis = bounded(params, "hysteresis_db", default_hysteresis_db, max_hysteresis_db);
  auto const hold = bounded(params, "hold_s", default_hold_s, max_hold_s);
  if(!hysteresis) {
    return refused("bad_request", "hysteresis_db is not within 0-60");
  }
  if(!hold) {
    return refused("bad_request", "hold_s is not within 0-3600");
  }
  auto monitor = std::make_shared<DeviceMonitor>(std::move(layer), *hysteresis, *hold);
  monitor->stream = (*stream)->id;
  monitor->limits = std::move(limits);
  monitor->threshold = threshold;
  monitor->started = std::chrono::system_clock::now();
  auto const directory = monitor_directory();
  monitor->name = unused_file_name(directory, entry->serial.empty() ? entry->id : entry->serial, {monitor_extension});
  nlohmann::json lines = nlohmann::json::array();
  for(auto const &line : monitor->limits) {
    lines.push_back(file_json(line));
  }
  nlohmann::json const header{{"device", entry->label},
                              {"stream", monitor->stream},
                              {"started", device::format_iso_utc(monitor->started)},
                              {"limits", std::move(lines)},
                              {"threshold", threshold ? nlohmann::json(*threshold) : nlohmann::json{}},
                              {"hysteresis_db", *hysteresis},
                              {"hold_s", *hold}};
  if(!append(monitor_file(monitor->name), device::json_text(header) + "\n")) {
    return refused("io_error", "the events cannot be written");
  }
  std::string const name = monitor->name;
  entry->monitor = std::move(monitor);
  entry->runner->watch(); // the device keeps acquiring, watched or not
  push_to_watchers(*entry, monitor_event(*entry));
  return nlohmann::json{{"name", name}};
}

Answer DeviceManager::Impl::monitor_stop(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->monitor == nullptr || !entry->monitor->running) {
    return refused("bad_request", "no monitor is running");
  }
  entry->monitor->stop();
  entry->runner->unwatch();
  push_to_watchers(*entry, monitor_event(*entry));
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::monitor_clear(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->monitor != nullptr) {
    if(entry->monitor->running) {
      return refused("busy", "stop the monitor first");
    }
    entry->monitor.reset();
    push_to_watchers(*entry, monitor_event(*entry));
  }
  return nlohmann::json::object();
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): a request as the others, for do_run_of
Answer DeviceManager::Impl::monitor_events(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry,
                                           nlohmann::json const & /*params*/) {
  return nlohmann::json{{"events", entry->monitor == nullptr ? nlohmann::json::array() : entry->monitor->all_events()}};
}

// On the runner's thread, without the manager mutex.
void DeviceManager::Impl::judge(DeviceEntry &entry, Judging const &sweep) {
  if(!sweep.monitor->judge(sweep.frame, *sweep.schema)) {
    return;
  }
  device::Lock const lock{mutex};
  if(entry.monitor == sweep.monitor) {
    push_to_watchers(entry, monitor_event(entry));
  }
}

// The device is gone: what is open ends now, and its watchers learn it before they learn that it closed.
void DeviceManager::Impl::end_monitor(DeviceEntry &entry, bool lost) {
  std::shared_ptr<DeviceMonitor> monitor;
  {
    device::Lock const lock{mutex};
    monitor = entry.monitor;
  }
  if(monitor == nullptr || !monitor->running) {
    return;
  }
  monitor->stop(lost ? "device lost" : "device closed");
  device::Lock const lock{mutex};
  push_to_watchers(entry, monitor_event(entry));
}

bool DeviceManager::Impl::being_monitored(std::string const &name) const {
  return std::ranges::any_of(
      devices, [&](auto const &held) { return held.second->monitor && held.second->monitor->running && held.second->monitor->name == name; });
}

// Reads every file, so it runs on the worker pool.
void DeviceManager::Impl::do_monitor_logs(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log) {
  post([this, who, id, log] {
    nlohmann::json listed = nlohmann::json::array();
    std::error_code failed;
    std::vector<std::string> names;
    for(std::filesystem::directory_iterator entry{monitor_directory(), failed}, end; !failed && entry != end; entry.increment(failed)) {
      std::u8string const stem = entry->path().stem().u8string();
      std::string name{stem.begin(), stem.end()};
      if(entry->path().extension() == monitor_extension && device::is_safe_file_name(name)) {
        names.push_back(std::move(name));
      }
    }
    std::ranges::sort(names);
    for(auto const &name : names) {
      listed.push_back(listed_log(name));
    }
    {
      device::Lock const lock{mutex};
      for(auto &one : listed) {
        one["active"] = being_monitored(one["name"].get<std::string>());
      }
    }
    reply(who, id, nlohmann::json{{"logs", std::move(listed)}}, log);
  });
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request id and params, as every handler takes them
void DeviceManager::Impl::do_monitor_delete(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params,
                                            RequestLog const &log) {
  auto const given = params.find("name");
  std::string const name = given != params.end() && given->is_string() ? given->get<std::string>() : std::string{};
  std::error_code failed;
  if(!device::is_safe_file_name(name) || !std::filesystem::is_regular_file(monitor_file(name), failed)) {
    reply_error(who, id, "bad_request", "there is no monitor log of that name", "", log);
    return;
  }
  bool active = false;
  {
    device::Lock const lock{mutex};
    active = being_monitored(name);
    if(!active) {
      std::filesystem::remove(monitor_file(name), failed);
    }
  }
  if(active) {
    reply_error(who, id, "busy", name + " is being written", "", log);
  } else if(failed) {
    reply_error(who, id, "io_error", "the log cannot be deleted: " + failed.message(), "", log);
  } else {
    reply(who, id, nlohmann::json::object(), log);
  }
}

} // namespace rfbench::server
