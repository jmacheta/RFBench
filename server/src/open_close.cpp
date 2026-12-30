#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "job_internal.hpp"

namespace rfbench::server {

class DeviceManager::Impl::DeviceEvents final : public device::RunnerEvents {
public:
  DeviceEvents(Impl &manager, DeviceEntry &entry) : manager(manager), entry(entry) {}

  void schema(device::Schema schema, device::Values values, std::uint64_t settings_sequence) override {
    manager.on_schema(entry, std::move(schema), std::move(values), settings_sequence);
  }
  void values(device::Values values, std::uint64_t settings_sequence) override { manager.on_values(entry, std::move(values), settings_sequence); }
  void frame(std::shared_ptr<device::Frame const> frame) override { manager.on_frame(entry, std::move(frame)); }
  void acquire_started() override { manager.on_acquire_started(entry); }
  void busy(std::optional<steady_time> until, std::string note) override { manager.on_busy(entry, until, std::move(note)); }
  void unresponsive(std::optional<steady_time> since) override { manager.on_unresponsive(entry, since); }
  void progress(device::OperationId operation, double fraction, std::string note) override {
    manager.on_progress(entry, operation, fraction, std::move(note));
  }
  void closed(std::optional<device::Error> reason) override { manager.on_closed(entry, std::move(reason)); }

private:
  Impl &manager;
  DeviceEntry &entry;
};

// Logs to the device's watchers and, while the open runs, to the client that asked.
class DeviceManager::Impl::PluginHost final : public device::Host {
public:
  PluginHost(Impl &manager, std::weak_ptr<DeviceEntry> entry, std::string plugin, std::weak_ptr<Client> client)
      : manager(manager), entry(std::move(entry)), plugin(std::move(plugin)), opening(std::move(client)) {}

  void log(device::Level level, std::string message) override {
    logging::plugin_log(plugin, level, message); // the logger writes outside the manager mutex
    if(level == device::Level::trace) {
      return; // device traffic stays in the server log
    }
    manager.send_log(entry.lock(), level_name(level), std::move(message), opening);
  }

  [[nodiscard]] device::Level log_level() const override { return logging::level(); }

  [[nodiscard]] std::filesystem::path data_directory() const override {
    std::call_once(data_once, [this] { directory = user_data_directory(plugin); });
    return directory;
  }

  // Under the manager mutex: send_log reads `opening` under it, and a plugin thread may still be logging.
  void open_finished() {
    device::Lock const lock{manager.mutex};
    opening.reset();
  }

private:
  Impl &manager;
  std::weak_ptr<DeviceEntry> entry;
  std::string plugin;
  std::optional<std::weak_ptr<Client>> opening;
  mutable std::once_flag data_once;
  mutable std::filesystem::path directory;
};

// Reports to the clients that asked, and returns close once the server shuts down.
class DeviceManager::Impl::OpenProgress final : public device::Progress {
public:
  OpenProgress(Impl &manager, std::shared_ptr<DeviceEntry> entry) : manager(manager), entry(std::move(entry)) {}

  void report(double fraction, std::string_view note) override {
    manager.send_opening(entry, {{"fraction", fraction_json(fraction)}, {"until", nlohmann::json{}}}, std::string{note});
  }

  void busy_until(steady_time expected_end, std::string_view note) override {
    manager.send_opening(entry, {{"fraction", nlohmann::json{}}, {"until", manager.until_json(expected_end)}}, std::string{note});
  }

  void not_busy() override {}

  [[nodiscard]] device::StopReason stop_requested() const override {
    return manager.shutting_down ? device::StopReason::close : device::StopReason::none;
  }

private:
  Impl &manager;
  std::shared_ptr<DeviceEntry> entry;
};

// To the watchers of the entry and, while its open runs, to the client that asked.
void DeviceManager::Impl::send_log(std::shared_ptr<DeviceEntry> const &entry, std::string level, std::string message,
                                   std::optional<std::weak_ptr<Client>> const &opening) {
  if(entry == nullptr) {
    return;
  }
  device::Lock const lock{mutex};
  nlohmann::json const text = event("device.log", {{"device", entry->id}, {"level", std::move(level)}, {"message", std::move(message)}});
  push_to_watchers(*entry, text);
  if(opening) {
    if(auto const client = opening->lock()) {
      client->queue->push_text(text);
    }
  }
}

// To every client that asked for this device.
void DeviceManager::Impl::send_opening(std::shared_ptr<DeviceEntry> const &entry, nlohmann::json params, std::string note) {
  device::Lock const lock{mutex};
  auto const found = devices.find(entry->id);
  if(found == devices.end() || found->second != entry) {
    return;
  }
  params["address"] = entry->address;
  params["note"] = std::move(note);
  nlohmann::json const text = event("device.opening", std::move(params));
  for(auto const &waiter : entry->opening) {
    if(auto const client = waiter.who.lock()) {
      client->queue->push_text(text);
    }
  }
}

// One that has disconnected does not count.
void DeviceManager::Impl::add_user(DeviceEntry &entry, std::weak_ptr<Client> const &who) const {
  if(auto const client = who.lock(); client != nullptr && clients.contains(client->id)) {
    entry.users.insert(client->id);
  }
}

// The opens of one driver run one at a time.
std::shared_ptr<device::Mutex> DeviceManager::Impl::open_mutex(std::string const &plugin) {
  device::Lock const lock{mutex};
  auto const found = open_mutexes.find(plugin);
  if(found != open_mutexes.end()) {
    return found->second;
  }
  auto const created = std::make_shared<device::Mutex>();
  open_mutexes.emplace(plugin, created);
  return created;
}

// The open device's id at once, or a waiter of the open still running.
QueuedAnswer DeviceManager::Impl::answer_open(Caller const &caller, DeviceEntry &entry) const {
  if(caller.who.expired()) {
    return {};
  }
  add_user(entry, caller.who);
  if(entry.ready()) {
    return queue_reply(caller, nlohmann::json{{"device", entry.id}});
  }
  entry.opening.push_back(caller); // answered with that open's result
  return {};
}

/**
 * <plugin>_<serial>, every character outside [A-Za-z0-9_-] as '-'; without a serial the id the address got before, or a
 * counter per plugin. A taken id gets _2, _3.
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): plugin, serial and address are the parts of the id; wrapper types add noise
std::string DeviceManager::Impl::next_device_id(std::string const &plugin, std::string const &serial, std::string const &address) {
  auto const taken = [this](std::string const &id) RFBENCH_REQUIRES(mutex) {
    auto const found = devices.find(id);
    return found != devices.end() && !found->second->dead;
  };
  if(serial.empty()) {
    if(auto const known = address_ids.find(address); known != address_ids.end() && !taken(known->second)) {
      return known->second;
    }
    std::uint64_t &counter = device_counters[plugin];
    std::string id = plugin + "_" + std::to_string(++counter);
    while(taken(id)) {
      id = plugin + "_" + std::to_string(++counter);
    }
    address_ids[address] = id;
    return id;
  }
  std::string cleaned;
  cleaned.reserve(serial.size());
  for(char const character : serial) {
    cleaned += ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
                character == '_' || character == '-')
                   ? character
                   : '-';
  }
  std::string base = plugin;
  base += '_';
  base += cleaned;
  std::string id = base;
  for(std::uint64_t suffix = 2; taken(id); ++suffix) {
    id = base;
    id += '_';
    id += std::to_string(suffix);
  }
  return id;
}

// The table takes the entry, and the request waits for its result.
std::shared_ptr<DeviceEntry> DeviceManager::Impl::start_open(Caller const &caller, std::string const &address,
                                                             std::shared_ptr<device::PluginLibrary> const &library, std::string const &plugin) {
  auto entry = std::make_shared<DeviceEntry>();
  entry->address = address;
  entry->plugin = plugin;
  entry->library = library;
  if(device::Found const *const found = discovered_of(address)) {
    entry->label = found->label;
    entry->serial = found->serial;
  }
  entry->id = next_device_id(plugin, entry->serial, address);
  entry->events = std::make_shared<DeviceEvents>(*this, *entry);
  devices.insert_or_assign(entry->id, entry);
  by_address.emplace(address, entry);
  entry->opening.push_back(caller);
  add_user(*entry, caller.who);
  return entry;
}

void DeviceManager::Impl::open_request(MethodCall const &call) {
  auto const address = call.params.find("address");
  if(address == call.params.end() || !address->is_string()) {
    reply(call.caller, refused("bad_request", "there is no address"));
    return;
  }
  do_open(call.caller, address->get<std::string>());
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive device.open handler; extracting it risks changing the message order
void DeviceManager::Impl::do_open(Caller const &caller, std::string const &address) {
  auto const parsed = device::parse_address(address);
  if(!parsed) {
    reply(caller, std::unexpected(Refusal::of(parsed.error())));
    return;
  }
  std::shared_ptr<DeviceEntry> entry;
  QueuedAnswer answered;
  std::shared_ptr<device::PluginLibrary> probe; // set when the serial of the address must be asked of the plugin first
  bool handled = false;                         // answered, or recorded as the waiter of an open still running
  auto const retry = [this, caller, address] { do_open(caller, address); };
  {
    device::Lock const lock{mutex};
    auto const found_library = loaded_plugins.find(parsed->plugin);
    if(found_library == loaded_plugins.end()) {
      answered = queue_reply(caller, refused("invalid_argument", "there is no plugin named " + parsed->plugin));
    } else {
      auto const held = by_address.find(address);
      if(held != by_address.end()) {
        auto const open = held->second.lock();
        if(open != nullptr && open->closing) {
          open->after_close.emplace_back(retry); // once the old runner has closed and device.closed is out
          handled = true;
        } else if(open != nullptr && !open->dead) {
          answered = answer_open(caller, *open);
          handled = true;
        } else {
          by_address.erase(held); // the device that held the address is gone
        }
      }
      if(!handled && !caller.who.expired() && discovered_of(address) == nullptr && !probed.contains(address)) {
        probe = found_library->second;
        handled = true;
      }
      if(!handled && !caller.who.expired()) {
        // One device reachable at two addresses answers with the open one's id.
        std::string const serial = discovered_of(address) != nullptr ? discovered_of(address)->serial : std::string{};
        if(!serial.empty()) {
          for(auto const &[device_id, open] : devices) {
            if(open->dead) {
              continue;
            }
            std::string const open_serial =
                open->serial.empty() && discovered_of(open->address) != nullptr ? discovered_of(open->address)->serial : open->serial;
            if(open->plugin == parsed->plugin && open_serial == serial) {
              if(open->closing) {
                open->after_close.emplace_back(retry);
              } else {
                answered = answer_open(caller, *open);
              }
              handled = true;
              break;
            }
          }
        }
        if(!handled) {
          entry = start_open(caller, address, found_library->second, parsed->plugin);
        }
      }
    }
  }
  write_answer(answered);
  if(probe != nullptr) {
    pool.post([this, address, probe, retry] {
      probe_serial(address, probe);
      retry();
    });
  }
  if(entry != nullptr) {
    pool.post([this, entry] { run_open(entry); });
  }
}

// A worker's task.
void DeviceManager::Impl::run_open(std::shared_ptr<DeviceEntry> const &entry) {
  std::shared_ptr<device::Mutex> const guard = open_mutex(entry->plugin);
  device::Lock const opened{*guard};
  std::weak_ptr<Client> opening_client;
  {
    device::Lock const lock{mutex};
    if(!entry->opening.empty()) {
      opening_client = entry->opening.front().who;
    }
  }
  auto host = std::make_unique<PluginHost>(*this, entry, entry->plugin, std::move(opening_client));
  OpenProgress progress{*this, entry};
  device::Result<std::unique_ptr<device::Device>> device;
  try {
    device = entry->library->driver().open(entry->address, *host, progress);
  } catch(std::exception const &e) {
    device = std::unexpected(device::Error{.code = device::Code::device_error, .message = e.what(), .id = std::string{}});
  } catch(...) {
    device = std::unexpected(device::Error{.code = device::Code::device_error, .message = "the plugin threw while opening", .id = std::string{}});
  }
  host->open_finished();
  if(!device) {
    fail_open(entry, device.error());
    return;
  }
  {
    device::Lock const lock{mutex};
    entry->runner = std::make_shared<device::DeviceRunner>(entry->library, std::move(*device), std::move(host), *entry->events, clock, watchdog);
  }
}

// Answers everyone who asked with the error.
void DeviceManager::Impl::fail_open(std::shared_ptr<DeviceEntry> const &entry, device::Error const &error) {
  std::vector<Caller> waiters;
  {
    device::Lock const lock{mutex};
    auto const found = devices.find(entry->id);
    if(found != devices.end() && found->second == entry) {
      devices.erase(found);
      by_address.erase(entry->address);
      waiters.swap(entry->opening);
    }
  }
  for(auto const &waiter : waiters) {
    reply(waiter, std::unexpected(Refusal::of(error)));
  }
}

// Closes the device when nobody else uses it, or with `force`. The entry keeps its id and address until the runner has closed
// on the worker pool; an open of that device waits for it (finish_close).
QueuedAnswer DeviceManager::Impl::do_close(MethodCall const &call, std::shared_ptr<DeviceEntry> const &entry) {
  auto const force = call.params.find("force");
  if(force != call.params.end() && !force->is_boolean()) {
    return queue_reply(call.caller, refused("bad_request", "force is not a boolean"));
  }
  entry->users.erase(call.client);
  if(!entry->users.empty() && (force == call.params.end() || !force->get<bool>())) {
    if(entry->watchers.erase(call.client) > 0) {
      entry->runner->unwatch();
      queue_of(call.caller.who)->forget(entry->id);
    }
    drop_measures(*entry, call.client);
    return queue_reply(call.caller, nlohmann::json{{"closed", false}, {"users", entry->users.size()}});
  }
  entry->closing = true;
  if(auto const closer = call.caller.who.lock()) {
    entry->closer = closer->id;
  }
  if(entry->recording) {
    entry->recorder->stop("the device was closed");
  }
  QueuedAnswer answered = queue_reply(call.caller, nlohmann::json{{"closed", true}});
  answered.note = "closed " + entry->id + " " + entry->address + " " + entry->label;
  // The task holds the entry until close() has returned, so the runner cannot outlive it.
  pool.post([this, entry] {
    if(entry->runner != nullptr) {
      entry->runner->close(); // sends device.closed to the watchers
      entry->iq_jobs.clear(); // no frame comes any more; joined without the mutex
      drop_recorder(*entry);
    }
    finish_close(entry);
  });
  return answered;
}

// The entry leaves the table, and the opens that waited for it run.
void DeviceManager::Impl::finish_close(std::shared_ptr<DeviceEntry> const &entry) {
  std::vector<std::function<void()>> waiting;
  {
    device::Lock const lock{mutex};
    if(auto const found = devices.find(entry->id); found != devices.end() && found->second == entry) {
      devices.erase(found);
    }
    if(auto const address = by_address.find(entry->address); address != by_address.end() && address->second.lock() == entry) {
      by_address.erase(address);
    }
    waiting.swap(entry->after_close);
  }
  for(auto const &open : waiting) {
    open();
  }
}

// No error for the client that asked; every other watcher is told that another client closed it.
void DeviceManager::Impl::push_closed(DeviceEntry const &entry, std::optional<device::Error> const &reason) {
  nlohmann::json const asked = reason.has_value() ? device::to_json(*reason) : nlohmann::json(nullptr);
  nlohmann::json const other =
      !reason.has_value() && entry.closer.has_value()
          ? device::to_json(device::Error{.code = device::Code::cancelled, .message = "closed by another client", .id = std::string{}})
          : asked;
  for(ClientId const &watcher : entry.watchers) {
    if(auto const found = clients.find(watcher); found != clients.end()) {
      found->second->queue->forget(entry.id);
      found->second->queue->push_text(event("device.closed", {{"device", entry.id}, {"reason", watcher == entry.closer ? asked : other}}));
    }
  }
}

// The device closed itself: everyone who asked to open is answered with the error, and a worker closes the runner.
void DeviceManager::Impl::on_closed(DeviceEntry &entry, std::optional<device::Error> reason) {
  end_monitor(entry, reason.has_value());
  std::vector<Caller> waiters;
  std::shared_ptr<DeviceEntry> held;
  std::string closed;
  bool closing = false; // device.close is closing it, and finish_close takes it out
  {
    device::Lock const lock{mutex};
    auto const found = devices.find(entry.id);
    if(found != devices.end() && found->second.get() == &entry) {
      held = found->second;
    }
    entry.dead = true;
    if(entry.recording) {
      entry.recorder->stop("the device closed");
    }
    if(entry.job != nullptr) {
      entry.job->lose(entry.id);
    }
    closing = entry.closing;
    push_closed(entry, reason);
    if(reason.has_value()) {
      closed = "closed " + entry.id + " " + entry.address + " " + entry.label + ": " + std::string{device::enum_name(reason->code)} + ": " +
               reason->message;
      waiters.swap(entry.opening);
    }
  }
  if(!closed.empty()) {
    logging::server_log(device::Level::warning, closed);
  }
  if(reason.has_value()) {
    for(auto const &waiter : waiters) {
      reply(waiter, std::unexpected(Refusal::of(*reason)));
    }
  }
  if(reason.has_value() && held != nullptr && !closing) {
    pool.post([this, held] {
      {
        device::Lock const lock{mutex};
        // A reopen may have taken the id and the address over already; only this entry's own rows go.
        if(auto const found = devices.find(held->id); found != devices.end() && found->second == held) {
          devices.erase(found);
        }
        if(auto const address = by_address.find(held->address); address != by_address.end() && address->second.lock() == held) {
          by_address.erase(address);
        }
      }
      // The task holds the entry until close() has returned.
      if(held->runner != nullptr) {
        held->runner->close();
        held->iq_jobs.clear();
        drop_recorder(*held);
      }
    });
  }
}

} // namespace rfbench::server
