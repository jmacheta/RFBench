// The server core (doc/server.md): the plugin loader, discovery, open and close on the worker pool, one DeviceRunner per
// device, the control holders, the watcher sets, the per-device cache and the dispatch of every protocol method.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/transport/usb_serial.hpp"
#include "rfbench/server/device_manager.hpp"

namespace rfbench::server {
namespace {

// How long one discovery round may take (doc/server.md).
constexpr auto discover_deadline = std::chrono::seconds(5);
// The threads that run discovery, Driver::open and DeviceRunner::close.
constexpr std::size_t worker_count = 4;

using steady_time = std::chrono::steady_clock::time_point;

/**
 * Writes a time the way the protocol does: ISO 8601 UTC with microseconds.
 *
 * @param time the time on the system clock
 *
 * @return "2026-12-10T10:42:54.123456Z"
 */
std::string iso_utc(std::chrono::system_clock::time_point const &time) {
  auto const total_micros = std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
  auto const floor_div = [](std::int64_t value, std::int64_t divisor) {
    auto const quotient = value / divisor;
    return value % divisor != 0 && (value < 0) != (divisor < 0) ? quotient - 1 : quotient;
  };
  auto const days = floor_div(total_micros, 86400000000LL);
  auto const rest = total_micros - days * 86400000000LL; // [0, 86400 s) in microseconds
  std::int64_t year = 0;
  std::int64_t month = 0;
  std::int64_t day = 0;
  {
    auto const z = days + 719468;
    auto const era = floor_div(z, 146097);
    auto const day_of_era = z - era * 146097;
    auto const year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    year = year_of_era + era * 400;
    auto const day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    auto const mp = (5 * day_of_year + 2) / 153;
    day = day_of_year - (153 * mp + 2) / 5 + 1;
    month = mp + (mp < 10 ? 3 : -9);
    year += month <= 2;
  }
  char text[96]; // wide enough for any int64 field, so snprintf cannot truncate
  std::snprintf(text, sizeof(text), "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%06lldZ",
                static_cast<long long>(year), static_cast<long long>(month), static_cast<long long>(day),
                static_cast<long long>(rest / 3600000000LL), static_cast<long long>((rest / 60000000LL) % 60),
                static_cast<long long>((rest / 1000000LL) % 60), static_cast<long long>(rest % 1000000LL));
  return text;
}

// The name of a Code as the protocol spells it.
std::string code_name(device::Code code) {
  switch (code) {
  case device::Code::invalid_argument:
    return "invalid_argument";
  case device::Code::unsupported:
    return "unsupported";
  case device::Code::busy:
    return "busy";
  case device::Code::timeout:
    return "timeout";
  case device::Code::cancelled:
    return "cancelled";
  case device::Code::device_error:
    return "device_error";
  case device::Code::disconnected:
    return "disconnected";
  case device::Code::io_error:
    return "io_error";
  }
  return "device_error";
}

// The name of a Level as the device.log event spells it.
std::string level_name(device::Level level) {
  switch (level) {
  case device::Level::debug:
    return "debug";
  case device::Level::info:
    return "info";
  case device::Level::warning:
    return "warning";
  case device::Level::error:
    return "error";
  }
  return "info";
}

// One event of the protocol: {"event": name, "params": ...}.
nlohmann::json event(std::string_view name, nlohmann::json params) {
  return nlohmann::json{{"event", std::string(name)}, {"params", std::move(params)}};
}

// A busy or unresponsive time: the UTC of a steady-clock point, null for "no end in sight".
nlohmann::json until_of(std::optional<steady_time> until, steady_time const &steady_base,
                        std::chrono::system_clock::time_point const &system_base) {
  if (!until) {
    return nullptr;
  }
  if (*until == steady_time::max()) {
    return nullptr;
  }
  auto const span = std::chrono::duration_cast<std::chrono::system_clock::duration>(*until - steady_base);
  return iso_utc(system_base + span);
}

// The name of an Outcome as the protocol spells it.
std::string outcome_name(device::Outcome outcome) {
  switch (outcome) {
  case device::Outcome::applied:
    return "applied";
  case device::Outcome::coerced:
    return "coerced";
  case device::Outcome::rejected:
    return "rejected";
  }
  return "rejected";
}

// A parameter of a schema, or null when the device does not have it.
device::Parameter const *find_parameter(device::Schema const &schema, std::string const &id) {
  auto const found = std::find_if(schema.parameters.begin(), schema.parameters.end(),
                                  [&](device::Parameter const &parameter) { return parameter.id == id; });
  return found == schema.parameters.end() ? nullptr : &*found;
}

// One argument of one action of a schema, or null.
device::Parameter const *find_argument(device::Schema const &schema, std::string const &action, std::string const &id) {
  auto const held = std::find_if(schema.actions.begin(), schema.actions.end(),
                                 [&](device::Action const &one) { return one.id == action; });
  if (held == schema.actions.end()) {
    return nullptr;
  }
  auto const argument = std::find_if(held->arguments.begin(), held->arguments.end(),
                                     [&](device::Parameter const &one) { return one.id == id; });
  return argument == held->arguments.end() ? nullptr : &*argument;
}

// The device of a device.values message, when it is one; the send queue merges those per id.
std::string const *values_device(nlohmann::json const &message) {
  if (!message.is_object()) {
    return nullptr;
  }
  auto const name = message.find("event");
  if (name == message.end() || !name->is_string() || *name != "device.values") {
    return nullptr;
  }
  auto const params = message.find("params");
  if (params == message.end() || !params->is_object()) {
    return nullptr;
  }
  auto const device = params->find("device");
  if (device == params->end() || !device->is_string()) {
    return nullptr;
  }
  return &device->get_ref<std::string const &>();
}

} // namespace

void SendQueue::push_text(nlohmann::json message) {
  std::lock_guard lock{mutex_};
  if (closed_) {
    return;
  }
  std::string const *const device_id = values_device(message);
  // Merge only when both this and the last queued message are device.values carrying a values object.
  nlohmann::json const *values = nullptr;
  if (device_id != nullptr) {
    auto const &params = message.at("params");
    if (params.contains("values") && params["values"].is_object()) {
      values = &params["values"];
    }
  }
  if (values != nullptr && !text_.empty()) {
    nlohmann::json &last = text_.back();
    if (std::string const *const last_device = values_device(last); last_device != nullptr && *last_device == *device_id) {
      auto &last_values = last["params"]["values"];
      if (last_values.is_object()) {
        for (auto const &[id, value] : values->items()) {
          last_values[id] = value;
        }
        if (message.at("params").contains("settings_sequence")) {
          last["params"]["settings_sequence"] = message.at("params").at("settings_sequence"); // the newest value wins
        }
        cv_.notify_one();
        return;
      }
    }
  }
  text_.push_back(std::move(message));
  cv_.notify_one();
}

void SendQueue::push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame) {
  std::lock_guard lock{mutex_};
  if (closed_) {
    return;
  }
  auto const mode = modes_.find(std::make_pair(device, stream));
  if (mode == modes_.end() || mode->second == "none") {
    return; // the client does not want this stream
  }
  for (auto &waiting : frames_) {
    if (waiting.device == device && waiting.stream == stream) {
      waiting.bytes = std::move(frame); // latest: a newer frame replaces the unsent one
      cv_.notify_one();
      return;
    }
  }
  frames_.push_back(Frame{device, stream, std::move(frame)});
  cv_.notify_one();
}

void SendQueue::set_streams(std::string const &device, std::map<device::Id, std::string> modes, bool only_new) {
  std::lock_guard lock{mutex_};
  for (auto const &[stream, mode] : modes) {
    if (only_new && modes_.contains({device, stream})) {
      continue;
    }
    modes_[{device, stream}] = mode;
    if (mode == "none") {
      std::erase_if(frames_, [&](Frame const &frame) { return frame.device == device && frame.stream == stream; });
    }
  }
}

bool SendQueue::wants(std::string const &device, device::Id const &stream) const {
  std::lock_guard lock{mutex_};
  auto const found = modes_.find(std::make_pair(device, stream));
  return found != modes_.end() && found->second != "none";
}

std::optional<Outgoing> SendQueue::pop(std::chrono::milliseconds timeout) {
  std::unique_lock lock{mutex_};
  cv_.wait_for(lock, timeout, [this] { return closed_ || !text_.empty() || !frames_.empty(); });
  if (closed_) {
    return std::nullopt;
  }
  if (!text_.empty()) {
    Outgoing out{std::move(text_.front())};
    text_.pop_front();
    return out;
  }
  if (frames_.empty()) {
    return std::nullopt; // the wait ran out
  }
  Frame next = std::move(frames_.front());
  frames_.pop_front();
  return Outgoing{std::move(next.bytes)};
}

void SendQueue::close() {
  {
    std::lock_guard lock{mutex_};
    closed_ = true;
    text_.clear();
    frames_.clear();
  }
  cv_.notify_all();
}

class DeviceManager::Impl {
public:
  // One connected client and its queue.
  struct Client {
    ClientId id;
    std::shared_ptr<SendQueue> queue;
    bool greeted = false;
  };

  // What the manager remembers of one device: the last schema, the merged values and the last busy state.
  struct Cache {
    device::Schema schema;
    bool has_schema = false;
    device::Values values;
    std::uint64_t settings_sequence = 1;
    std::optional<steady_time> busy_until;
    std::string busy_note;
    std::optional<steady_time> unresponsive_since;
  };

  // A request waiting for the result of a device.open.
  struct OpenWaiter {
    nlohmann::json id;
    std::weak_ptr<Client> client;
  };

  // An action the manager started: oN for the protocol, the runner's id for cancel, and its client.
  struct Operation {
    std::string id;
    device::OperationId runner_op = 0;
    std::string device;
    ClientId client;
  };

  struct DeviceEntry;

  // The RunnerEvents of one device; it refers to its entry by reference (doc/server.md).
  class DeviceEvents final : public device::RunnerEvents {
  public:
    DeviceEvents(Impl &manager, DeviceEntry &entry) : manager_(manager), entry_(entry) {}

    void schema(device::Schema schema, device::Values values, std::uint64_t settings_sequence) override {
      manager_.on_schema(entry_, std::move(schema), std::move(values), settings_sequence);
    }
    void values(device::Values values, std::uint64_t settings_sequence) override {
      manager_.on_values(entry_, std::move(values), settings_sequence);
    }
    void frame(std::shared_ptr<device::Frame const> frame) override { manager_.on_frame(entry_, std::move(frame)); }
    void busy(std::optional<steady_time> until, std::string note) override {
      manager_.on_busy(entry_, until, std::move(note));
    }
    void unresponsive(std::optional<steady_time> since) override { manager_.on_unresponsive(entry_, since); }
    void progress(device::OperationId operation, double fraction, std::string note) override {
      manager_.on_progress(entry_, operation, fraction, std::move(note));
    }
    void closed(std::optional<device::Error> reason) override { manager_.on_closed(entry_, std::move(reason)); }

  private:
    Impl &manager_;
    DeviceEntry &entry_;
  };

  // The Host of one open attempt: it logs to the device's watchers and, while the open runs, to the client that asked.
  class PluginHost final : public device::Host {
  public:
    PluginHost(Impl &manager, std::string device_id, std::string plugin, std::weak_ptr<Client> client)
      : manager_(manager), device_id_(std::move(device_id)), plugin_(std::move(plugin)), opening_(std::move(client)) {}

    void log(device::Level level, std::string message) override {
      manager_.send_log(device_id_, level_name(level), std::move(message), opening_);
    }

    [[nodiscard]] std::filesystem::path data_directory() const override {
      std::call_once(data_once_, [this] {
        char const *const xdg = std::getenv("XDG_DATA_HOME");
        char const *const home = std::getenv("HOME");
        std::filesystem::path base;
        if (xdg != nullptr && *xdg != '\0') {
          base = xdg;
        } else if (home != nullptr) {
          base = std::filesystem::path{home} / ".local" / "share";
        }
        directory_ = base / "rfbench" / plugin_;
        std::error_code ignored;
        std::filesystem::create_directories(directory_, ignored);
      });
      return directory_;
    }

    // The open is answered or failed: its logs go to the watchers of the device. Under the manager mutex, because
    // send_log reads opening_ under it and a plugin thread may still be logging (device model §4.1).
    void open_finished() {
      std::lock_guard lock{manager_.mutex_};
      opening_.reset();
    }

  private:
    Impl &manager_;
    std::string device_id_;
    std::string plugin_;
    std::optional<std::weak_ptr<Client>> opening_;
    mutable std::once_flag data_once_;
    mutable std::filesystem::path directory_;
  };

  // One open device: its runner, its events, its watchers, its controller and its cache.
  struct DeviceEntry {
    std::string id;     // d1, d2, ...
    std::string address;
    std::string plugin;
    std::string label;
    std::string serial; // from the last discovery, for the plugin and serial match of device.open
    std::shared_ptr<DeviceEvents> events;
    // Null until the first schema event; declared after the events, so that closing the runner still finds them alive.
    std::shared_ptr<device::DeviceRunner> runner;
    std::set<ClientId> watchers;
    std::optional<ClientId> controller;
    Cache cache;
    std::vector<OpenWaiter> opening;
    std::shared_ptr<device::PluginLibrary> library;
    bool dead = false; // the device closed itself; no request joins it any more

    // A device answers requests only once its first schema event filled the cache, and none after it closed itself
    // (doc/server.md).
    [[nodiscard]] bool ready() const { return runner != nullptr && cache.has_schema && !dead; }
  };

  // The runners' clock; declared first so that it outlives every runner and its thread.
  device::SteadyClock clock_;
  // The pairing the steady times of the plugins are converted with when they are encoded.
  steady_time steady_base_;
  std::chrono::system_clock::time_point system_base_;

  std::vector<std::string> configured_;
  std::map<std::string, std::shared_ptr<device::PluginLibrary>> plugins_; // plugin name -> the loaded module
  std::vector<std::string> plugin_order_;

  std::mutex mutex_;
  std::map<ClientId, std::shared_ptr<Client>> clients_;
  std::map<std::string, std::shared_ptr<DeviceEntry>> devices_;    // device id -> entry
  std::map<std::string, std::weak_ptr<DeviceEntry>> by_address_;   // address -> entry, open or being opened
  std::map<std::string, device::Found> discovered_;                // address -> what the last discovery said
  // Keyed by the operation's protocol id (oN), set before run(), so the done callback can always find and erase it.
  std::map<std::string, std::shared_ptr<Operation>> operations_;
  std::uint64_t next_client_ = 1;
  std::uint64_t next_device_ = 1;
  std::uint64_t next_operation_ = 1;
  std::atomic<bool> shutting_down_{false}; // read without the mutex by the Progress of a running open

  // The worker pool: discovery, Driver::open and DeviceRunner::close.
  std::vector<std::jthread> workers_;
  std::deque<std::function<void()>> tasks_;
  std::mutex pool_mutex_;
  std::condition_variable pool_cv_;
  bool pool_stopping_ = false;

  // One mutex per plugin around Driver::open; opens of one driver run one at a time (device model §4.1).
  std::map<std::string, std::shared_ptr<std::mutex>> open_mutexes_;

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;

  Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured)
    : steady_base_(clock_.now()), system_base_(std::chrono::system_clock::now()), configured_(std::move(configured)) {
    std::vector<std::filesystem::path> dirs = std::move(plugin_dirs);
    std::sort(dirs.begin(), dirs.end());
    for (std::filesystem::path const &dir : dirs) {
      std::vector<std::filesystem::path> modules;
      std::error_code ignored;
      for (auto const &entry : std::filesystem::directory_iterator{dir, ignored}) {
        if (entry.is_regular_file() && entry.path().filename().string().starts_with("rfbench_plugin_") &&
            entry.path().filename().string().ends_with(".so")) {
          modules.push_back(entry.path());
        }
      }
      std::sort(modules.begin(), modules.end());
      for (std::filesystem::path const &module : modules) {
        auto library = device::PluginLibrary::load(module);
        if (!library) {
          std::fprintf(stderr, "rfbench: %s\n", library.error().message.c_str()); // a module that fails to load is skipped
          continue;
        }
        std::string const name{(*library)->driver().name()};
        plugins_.emplace(name, std::move(*library));
        plugin_order_.push_back(name);
      }
    }
    for (std::size_t i = 0; i < worker_count; ++i) {
      workers_.emplace_back([this] { worker_loop(); });
    }
  }

  ~Impl() {
    {
      std::lock_guard lock{mutex_};
      shutting_down_ = true;
    }
    stop_workers();
    std::vector<std::shared_ptr<DeviceEntry>> entries;
    {
      std::lock_guard lock{mutex_};
      for (auto &[id, entry] : devices_) {
        entries.push_back(std::move(entry));
      }
      devices_.clear();
      by_address_.clear();
    }
    for (auto const &entry : entries) {
      if (entry->runner != nullptr) {
        entry->runner->close(); // the destructor took the entry out of the table, so it closes the runner
      }
    }
    std::lock_guard lock{mutex_};
    for (auto &[id, client] : clients_) {
      client->queue->close();
    }
    clients_.clear();
  }

  [[nodiscard]] std::vector<std::string> plugins() const { return plugin_order_; }

  [[nodiscard]] ClientId connect() {
    std::lock_guard lock{mutex_};
    auto const id = "c" + std::to_string(next_client_++);
    clients_.emplace(id, std::make_shared<Client>(Client{id, std::make_shared<SendQueue>(), false}));
    return id;
  }

  [[nodiscard]] std::shared_ptr<SendQueue> queue(ClientId const &client) {
    std::lock_guard lock{mutex_};
    auto const found = clients_.find(client);
    return found == clients_.end() ? nullptr : found->second->queue;
  }

  // The worker pool: a task runs to completion; stop() lets the threads end once the queue is empty.
  void post(std::function<void()> task) {
    {
      std::lock_guard lock{pool_mutex_};
      if (pool_stopping_) {
        return;
      }
      tasks_.push_back(std::move(task));
    }
    pool_cv_.notify_one();
  }

  void worker_loop() {
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock lock{pool_mutex_};
        pool_cv_.wait(lock, [this] { return pool_stopping_ || !tasks_.empty(); });
        if (tasks_.empty()) {
          return;
        }
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      task();
    }
  }

  void stop_workers() {
    {
      std::lock_guard lock{pool_mutex_};
      pool_stopping_ = true;
    }
    pool_cv_.notify_all();
    for (auto &worker : workers_) {
      if (worker.joinable()) {
        worker.join();
      }
    }
    workers_.clear();
  }

  // The queue of a client, or null when it is gone; a response to a client that left is dropped here.
  [[nodiscard]] std::shared_ptr<SendQueue> queue_of(std::weak_ptr<Client> const &who) {
    auto const client = who.lock();
    return client != nullptr ? client->queue : nullptr;
  }

  void reply(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json result) {
    if (auto const queue = queue_of(who)) {
      queue->push_text(nlohmann::json{{"id", id}, {"result", std::move(result)}});
    }
  }

  // An event to one client; nothing when it is gone.
  void reply_event(std::weak_ptr<Client> const &who, nlohmann::json message) {
    if (auto const queue = queue_of(who)) {
      queue->push_text(std::move(message));
    }
  }

  void reply_error(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string code, std::string message,
                   std::string target = "") {
    auto const queue = queue_of(who);
    if (!queue) {
      return;
    }
    nlohmann::json body{{"code", std::move(code)}, {"message", std::move(message)}};
    if (!target.empty()) {
      body["target"] = std::move(target);
    }
    queue->push_text(nlohmann::json{{"id", id}, {"error", std::move(body)}});
  }

  // Queues an event for every watcher of the entry; the mutex must be held.
  void push_to_watchers(DeviceEntry const &entry, nlohmann::json message) {
    for (ClientId const &watcher : entry.watchers) {
      auto const found = clients_.find(watcher);
      if (found != clients_.end()) {
        found->second->queue->push_text(message);
      }
    }
  }

  // A device.values of the values given.
  [[nodiscard]] nlohmann::json values_event(DeviceEntry const &entry, device::Values const &values,
                                            std::uint64_t sequence) {
    return event("device.values", {{"device", entry.id}, {"values", device::to_json(values)}, {"settings_sequence", sequence}});
  }

  // Puts the values into the cache, one entry per id, and moves the settings sequence with them.
  void merge_values(Cache &cache, device::Values const &values, std::uint64_t sequence) {
    for (auto const &[id, value] : values) {
      auto const found = std::find_if(cache.values.begin(), cache.values.end(),
                                      [&](auto const &held) { return held.first == id; });
      if (found == cache.values.end()) {
        cache.values.emplace_back(id, value);
      } else {
        found->second = value;
      }
    }
    if (sequence != 0) {
      cache.settings_sequence = sequence;
    }
  }

  // A device.log: to the watchers of the device and, while its open runs, to the client that asked to open.
  void send_log(std::string const &device_id, std::string level, std::string message,
                std::optional<std::weak_ptr<Client>> const &opening) {
    std::lock_guard lock{mutex_};
    auto const found = devices_.find(device_id);
    nlohmann::json const text = event("device.log", {{"device", device_id}, {"level", std::move(level)}, {"message", std::move(message)}});
    if (found != devices_.end()) {
      push_to_watchers(*found->second, text);
    }
    if (opening) {
      if (auto const client = opening->lock()) {
        client->queue->push_text(text);
      }
    }
  }

  // devices.discover runs on the worker pool: one task per driver, one shared deadline, and the answer when the last one
  // is back.
  void do_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id) {
    post([this, who, id] { discover_round(who, id); });
  }

  void discover_round(std::weak_ptr<Client> const &who, nlohmann::json const &id) {
    std::vector<std::string> open_addresses;
    {
      std::lock_guard lock{mutex_};
      for (auto const &[address, held] : by_address_) {
        if (!held.expired()) {
          open_addresses.push_back(address);
        }
      }
    }
    device::DiscoveryContext context;
    context.serial_ports = transport::list_usb_serial_ports();
    context.usb = transport::list_usb_devices();
    context.configured = configured_;
    context.open = std::move(open_addresses);
    context.deadline = clock_.now() + discover_deadline;

    auto const found = std::make_shared<std::vector<device::Found>>();
    auto const found_mutex = std::make_shared<std::mutex>();
    auto const remaining = std::make_shared<std::atomic<std::size_t>>(plugins_.size());
    if (plugins_.empty()) {
      finish_discover(who, id, found);
      return;
    }
    for (auto const &[name, library] : plugins_) {
      post([this, who, id, context, library, found, found_mutex, remaining] {
        try {
          auto const result = library->driver().discover(context);
          std::lock_guard lock{*found_mutex};
          found->insert(found->end(), result.begin(), result.end());
        } catch (...) {
          // A driver that throws leaves its devices unlisted; the round still answers.
        }
        if (--*remaining == 0) {
          finish_discover(who, id, found);
        }
      });
    }
  }

  void finish_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                       std::shared_ptr<std::vector<device::Found>> const &found) {
    nlohmann::json devices = nlohmann::json::array();
    {
      std::lock_guard lock{mutex_};
      std::map<std::string, device::Found> round;
      for (auto const &item : *found) {
        round[item.address] = item;
        nlohmann::json listed{{"address", item.address}, {"label", item.label}, {"serial", item.serial}, {"in_use", item.in_use}};
        auto const held = by_address_.find(item.address);
        listed["open"] = held != by_address_.end() && !held->second.expired();
        devices.push_back(std::move(listed));
      }
      discovered_ = std::move(round); // what the last round found is what the manager remembers
    }
    reply(who, id, nlohmann::json{{"devices", std::move(devices)}});
  }

  // A fraction the plugin does not know is null in the protocol.
  [[nodiscard]] nlohmann::json fraction_json(double fraction) {
    return std::isnan(fraction) ? nlohmann::json{} : nlohmann::json{fraction};
  }

  // A steady time of a plugin as the protocol's UTC, null for time_point::max() and for no end at all.
  [[nodiscard]] nlohmann::json until_json(std::optional<steady_time> until) const {
    return until_of(until, steady_base_, system_base_);
  }

  // What the last discovery said about an address; the mutex must be held.
  [[nodiscard]] device::Found const *discovered_of(std::string const &address) {
    auto const found = discovered_.find(address);
    return found == discovered_.end() ? nullptr : &found->second;
  }


  // The Progress of a Driver::open: it reports to the clients that asked, and returns close once the server shuts down.
  class OpenProgress final : public device::Progress {
  public:
    OpenProgress(Impl &manager, std::shared_ptr<DeviceEntry> entry) : manager_(manager), entry_(std::move(entry)) {}

    void report(double fraction, std::string_view note) override {
      manager_.send_opening(entry_,
                            {{"fraction", manager_.fraction_json(fraction)}, {"until", nlohmann::json{}}},
                            std::string{note});
    }

    void busy_until(steady_time expected_end, std::string_view note) override {
      manager_.send_opening(entry_,
                            {{"fraction", nlohmann::json{}}, {"until", manager_.until_json(expected_end)}},
                            std::string{note});
    }

    void not_busy() override {}

    [[nodiscard]] device::StopReason stop_requested() const override {
      return manager_.shutting_down_ ? device::StopReason::close : device::StopReason::none;
    }

  private:
    Impl &manager_;
    std::shared_ptr<DeviceEntry> entry_;
  };

  // A device.opening to every client that asked for this device.
  void send_opening(std::shared_ptr<DeviceEntry> const &entry, nlohmann::json params, std::string note) {
    std::lock_guard lock{mutex_};
    auto const found = devices_.find(entry->id);
    if (found == devices_.end()) {
      return;
    }
    params["address"] = entry->address;
    params["note"] = std::move(note);
    nlohmann::json const text = event("device.opening", std::move(params));
    for (auto const &waiter : found->second->opening) {
      if (auto const client = waiter.client.lock()) {
        client->queue->push_text(text);
      }
    }
  }

  // One mutex per plugin, so that the opens of one driver run one at a time (device model §4.1).
  [[nodiscard]] std::shared_ptr<std::mutex> open_mutex(std::string const &plugin) {
    std::lock_guard lock{mutex_};
    auto const found = open_mutexes_.find(plugin);
    if (found != open_mutexes_.end()) {
      return found->second;
    }
    auto const created = std::make_shared<std::mutex>();
    open_mutexes_.emplace(plugin, created);
    return created;
  }

  // A second device.open of an address that is open: its id at once, or the waiter of the open still running.
  void answer_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, DeviceEntry &entry) {
    if (entry.ready()) {
      reply(who, id, nlohmann::json{{"device", entry.id}});
      return;
    }
    entry.opening.push_back(OpenWaiter{id, who}); // answered with that open's result
  }

  void do_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address) {
    auto const parsed = device::parse_address(address);
    if (!parsed) {
      reply_error(who, id, code_name(parsed.error().code), parsed.error().message, parsed.error().id);
      return;
    }
    std::shared_ptr<DeviceEntry> entry;
    {
      std::lock_guard lock{mutex_};
      auto const library = plugins_.find(parsed->plugin);
      if (library == plugins_.end()) {
        reply_error(who, id, "invalid_argument", "there is no plugin named " + parsed->plugin);
        return;
      }
      auto const held = by_address_.find(address);
      if (held != by_address_.end()) {
        auto const open = held->second.lock();
        if (open != nullptr && !open->dead) {
          answer_open(who, id, *open);
          return;
        }
        by_address_.erase(held); // the device that held the address is gone
      }
      std::string const serial = discovered_of(address) != nullptr ? discovered_of(address)->serial : std::string{};
      if (!serial.empty()) {
        for (auto const &[device_id, open] : devices_) {
          if (open->dead) {
            continue;
          }
          std::string const open_serial =
              open->serial.empty() && discovered_of(open->address) != nullptr ? discovered_of(open->address)->serial : open->serial;
          if (open->plugin == parsed->plugin && open_serial == serial) {
            answer_open(who, id, *open); // one device reachable at two addresses
            return;
          }
        }
      }
      entry = std::make_shared<DeviceEntry>();
      entry->id = "d" + std::to_string(next_device_++);
      entry->address = address;
      entry->plugin = parsed->plugin;
      entry->library = library->second;
      if (device::Found const *const found = discovered_of(address)) {
        entry->label = found->label;
      }
      entry->serial = serial;
      entry->events = std::make_shared<DeviceEvents>(*this, *entry);
      devices_.emplace(entry->id, entry);
      by_address_.emplace(address, entry);
      entry->opening.push_back(OpenWaiter{id, who});
    }
    post([this, entry] { run_open(entry); });
  }

  // The worker task of one open: Driver::open under the plugin's mutex, then the runner.
  void run_open(std::shared_ptr<DeviceEntry> const &entry) {
    std::shared_ptr<std::mutex> const guard = open_mutex(entry->plugin);
    std::lock_guard const opened{*guard};
    std::weak_ptr<Client> opening_client;
    {
      std::lock_guard lock{mutex_};
      if (!entry->opening.empty()) {
        opening_client = entry->opening.front().client;
      }
    }
    auto host = std::make_unique<PluginHost>(*this, entry->id, entry->plugin, std::move(opening_client));
    OpenProgress progress{*this, entry};
    device::Result<std::unique_ptr<device::Device>> device;
    try {
      device = entry->library->driver().open(entry->address, *host, progress);
    } catch (std::exception const &e) {
      device = std::unexpected(device::Error{device::Code::device_error, e.what(), std::string{}});
    } catch (...) {
      device = std::unexpected(device::Error{device::Code::device_error, "the plugin threw while opening", std::string{}});
    }
    host->open_finished();
    if (!device) {
      fail_open(entry, device.error());
      return;
    }
    {
      std::lock_guard lock{mutex_};
      entry->runner = std::make_shared<device::DeviceRunner>(entry->library, std::move(*device), std::move(host),
                                                             *entry->events, clock_);
    }
  }

  // Takes an entry that never came up out of the table and answers everyone who asked with the error.
  void fail_open(std::shared_ptr<DeviceEntry> const &entry, device::Error const &error) {
    std::vector<OpenWaiter> waiters;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(entry->id);
      if (found != devices_.end() && found->second == entry) {
        devices_.erase(found);
        by_address_.erase(entry->address);
        waiters.swap(entry->opening);
      }
    }
    for (auto const &waiter : waiters) {
      reply_error(waiter.client, waiter.id, code_name(error.code), error.message, error.id);
    }
  }

  // device.close: the entry leaves the table at once; the runner closes on the worker pool, which keeps it alive.
  void do_close(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id) {
    std::shared_ptr<DeviceEntry> entry;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(device_id);
      entry = found == devices_.end() || !found->second->ready() ? nullptr : found->second;
      if (entry == nullptr) {
        reply_error(who, id, "no_such_device", "there is no device " + device_id);
        return;
      }
      auto const caller = who.lock();
      if (entry->controller.has_value() && (caller == nullptr || *entry->controller != caller->id)) {
        reply_error(who, id, "not_controller", "the device is controlled by " + *entry->controller);
        return;
      }
      devices_.erase(found);
      by_address_.erase(entry->address);
    }
    // The pool is still running here: shutdown stops accepting and civetweb before ~DeviceManager stops the pool
    // (doc/server.md), so no close request is in flight when the pool stops and this post cannot be dropped.
    post([entry] {
      if (entry->runner != nullptr) {
        entry->runner->close();
      }
    });
    reply(who, id, nlohmann::json::object());
  }

  // The delivery modes a client wants: the kind's default, then what it asked for.
  [[nodiscard]] std::map<device::Id, std::string> watch_modes(DeviceEntry const &entry, nlohmann::json const &params,
                                                              std::string &why) {
    std::map<device::Id, std::string> modes;
    for (auto const &stream : entry.cache.schema.streams) {
      modes.emplace(stream.id, stream.kind == device::StreamKind::iq ? std::string{"none"} : std::string{"latest"});
    }
    auto const streams = params.find("streams");
    if (streams == params.end()) {
      return modes;
    }
    if (!streams->is_object()) {
      why = "streams is not an object";
      return {};
    }
    for (auto const &[stream, mode] : streams->items()) {
      if (!mode.is_string()) {
        why = "the mode of " + stream + " is not a string";
        return {};
      }
      std::string const text = mode.get<std::string>();
      if (text != "latest" && text != "all" && text != "none") {
        why = "the mode of " + stream + " is not latest, all or none";
        return {};
      }
      modes[stream] = text;
    }
    return modes;
  }

  void do_watch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                std::string const &device_id, nlohmann::json const &params) {
    std::shared_ptr<SendQueue> queue;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(device_id);
      if (found == devices_.end() || !found->second->ready()) {
        reply_error(who, id, "no_such_device", "there is no device " + device_id);
        return;
      }
      DeviceEntry &entry = *found->second;
      auto const held = clients_.find(client);
      if (held == clients_.end()) {
        return;
      }
      queue = held->second->queue;
      std::string why;
      auto const modes = watch_modes(entry, params, why);
      if (!why.empty()) {
        reply_error(who, id, "bad_request", why);
        return;
      }
      queue->set_streams(device_id, modes);
      bool const first = entry.watchers.insert(client).second;
      reply(who, id, nlohmann::json::object());
      if (first) { // a client that watches again only changes its stream choices
        if (entry.cache.has_schema) {
          queue->push_text(event("device.schema", {{"device", device_id}, {"schema", device::to_json(entry.cache.schema)}}));
          queue->push_text(values_event(entry, entry.cache.values, entry.cache.settings_sequence));
        }
        if (entry.cache.busy_until.has_value()) {
          queue->push_text(event("device.busy", {{"device", device_id}, {"busy", true},
                                                 {"until", until_json(entry.cache.busy_until)}, {"note", entry.cache.busy_note}}));
        }
        if (entry.cache.unresponsive_since.has_value()) {
          queue->push_text(
              event("device.unresponsive", {{"device", device_id}, {"since", until_json(entry.cache.unresponsive_since)}}));
        }
        entry.runner->watch(); // the runner reads every value and starts the acquire loop
      }
    }
  }

  void do_unwatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                  std::string const &device_id) {
    std::lock_guard lock{mutex_};
    auto const found = devices_.find(device_id);
    if (found == devices_.end() || !found->second->ready()) {
      reply_error(who, id, "no_such_device", "there is no device " + device_id);
      return;
    }
    DeviceEntry &entry = *found->second;
    if (entry.watchers.erase(client) > 0) {
      entry.runner->unwatch(); // the runner's watch count follows the watcher set, one per client
    }
    reply(who, id, nlohmann::json::object());
  }

  void do_take_control(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                       std::string const &device_id) {
    std::lock_guard lock{mutex_};
    auto const found = devices_.find(device_id);
    if (found == devices_.end() || !found->second->ready()) {
      reply_error(who, id, "no_such_device", "there is no device " + device_id);
      return;
    }
    DeviceEntry &entry = *found->second;
    if (!clients_.contains(client)) {
      return;
    }
    if (entry.controller.has_value() && *entry.controller != client) {
      reply_error(who, id, "busy", "the device is controlled by " + *entry.controller);
      return;
    }
    entry.controller = client;
    reply(who, id, nlohmann::json::object());
    push_to_watchers(entry, event("device.control", {{"device", device_id}, {"controller", client}}));
  }

  void do_release_control(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                          std::string const &device_id) {
    std::lock_guard lock{mutex_};
    auto const found = devices_.find(device_id);
    if (found == devices_.end() || !found->second->ready()) {
      reply_error(who, id, "no_such_device", "there is no device " + device_id);
      return;
    }
    DeviceEntry &entry = *found->second;
    if (entry.controller.has_value() && *entry.controller != client) {
      reply_error(who, id, "not_controller", "the device is controlled by " + *entry.controller);
      return;
    }
    entry.controller.reset();
    reply(who, id, nlohmann::json::object());
    push_to_watchers(entry, event("device.control", {{"device", device_id}, {"controller", nullptr}}));
  }

  // device.read: the controller's reads and every refresh read the device; the others are answered from the cache.
  void do_read(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
               nlohmann::json const &params) {
    std::shared_ptr<DeviceEntry> entry;
    std::vector<device::Id> ids;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(device_id);
      if (found == devices_.end() || !found->second->ready()) {
        reply_error(who, id, "no_such_device", "there is no device " + device_id);
        return;
      }
      entry = found->second;
      if (auto const asked = params.find("ids"); asked != params.end()) {
        if (!asked->is_array()) {
          reply_error(who, id, "bad_request", "ids is not an array");
          return;
        }
        for (auto const &item : *asked) {
          if (!item.is_string()) {
            reply_error(who, id, "bad_request", "an entry of ids is not a string");
            return;
          }
          ids.push_back(item.get<std::string>());
        }
      }
      bool const refresh = params.contains("refresh") && params["refresh"].is_boolean() && params["refresh"].get<bool>();
      auto const caller = who.lock();
      bool const from_device = refresh || (entry->controller.has_value() && caller != nullptr && *entry->controller == caller->id);
      if (!from_device) {
        device::Values cached;
        for (auto const &[vid, value] : entry->cache.values) {
          if (ids.empty() || std::find(ids.begin(), ids.end(), vid) != ids.end()) {
            cached.emplace_back(vid, value);
          }
        }
        reply(who, id, nlohmann::json{{"values", device::to_json(cached)}});
        return;
      }
      entry->runner->read(std::move(ids), [this, who, id, entry](device::Result<device::Values> result) {
        if (!result) {
          reply_error(who, id, code_name(result.error().code), result.error().message, result.error().id);
          return;
        }
        nlohmann::json differing = nlohmann::json::object();
        {
          std::lock_guard lock{mutex_};
          for (auto const &[vid, value] : *result) {
            auto const held = std::find_if(entry->cache.values.begin(), entry->cache.values.end(),
                                           [&](auto const &item) { return item.first == vid; });
            if (held == entry->cache.values.end() || device::to_json(held->second) != device::to_json(value)) {
              differing[vid] = device::to_json(value);
            }
          }
          merge_values(entry->cache, *result, entry->cache.settings_sequence);
          if (!differing.empty()) {
            push_to_watchers(*entry, event("device.values",
                                           {{"device", entry->id}, {"values", std::move(differing)},
                                            {"settings_sequence", entry->cache.settings_sequence}}));
          }
        }
        reply(who, id, nlohmann::json{{"values", device::to_json(*result)}});
      });
    }
  }

  // One requested change: either a result the manager answers itself or the place of the device's result.
  struct WriteSlot {
    std::string id;
    std::optional<nlohmann::json> rejected;
  };

  void do_write(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                nlohmann::json const &params) {
    std::shared_ptr<DeviceEntry> entry;
    std::vector<WriteSlot> slots;
    device::Values changes;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(device_id);
      if (found == devices_.end() || !found->second->ready()) {
        reply_error(who, id, "no_such_device", "there is no device " + device_id);
        return;
      }
      entry = found->second;
      auto const caller = who.lock();
      if (!entry->controller.has_value() || caller == nullptr || *entry->controller != caller->id) {
        reply_error(who, id, "not_controller", "the device is controlled by " +
                                                   (entry->controller.has_value() ? *entry->controller : std::string{"nobody"}));
        return;
      }
      auto const asked = params.find("changes");
      if (asked == params.end() || !asked->is_array()) {
        reply_error(who, id, "bad_request", "changes is not an array");
        return;
      }
      for (auto const &change : *asked) {
        if (!change.is_array() || change.size() != 2 || !change[0].is_string()) {
          reply_error(who, id, "bad_request", "a change is not an [id, value] pair");
          return;
        }
        std::string const vid = change[0].get<std::string>();
        auto const rejected = [](std::string const &parameter_id, std::string message) {
          nlohmann::json body{
              {"id", parameter_id}, {"outcome", "rejected"}, {"value", nullptr}, {"message", std::move(message)}};
          return std::optional<nlohmann::json>{std::move(body)};
        };
        device::Parameter const *const parameter = find_parameter(entry->cache.schema, vid);
        if (parameter == nullptr) {
          slots.push_back(WriteSlot{vid, rejected(vid, "not a parameter of this device")});
          continue;
        }
        if (parameter->access == device::Access::read) {
          slots.push_back(WriteSlot{vid, rejected(vid, "read-only")});
          continue;
        }
        auto const value = device::value_from_json(change[1], parameter->type);
        if (!value) {
          slots.push_back(WriteSlot{vid, rejected(vid, value.error().message)});
          continue;
        }
        slots.push_back(WriteSlot{vid, std::nullopt});
        changes.emplace_back(vid, std::move(*value));
      }
      if (changes.empty()) { // every entry was refused: the device is not called
        nlohmann::json results = nlohmann::json::array();
        for (auto const &slot : slots) {
          results.push_back(*slot.rejected);
        }
        reply(who, id, nlohmann::json{{"results", std::move(results)}, {"changed", nlohmann::json::object()},
                                      {"settings_sequence", entry->cache.settings_sequence}});
        return;
      }
      entry->runner->write(std::move(changes), [this, who, id, entry, slots = std::move(slots)](
                                                   device::Result<device::WriteReport> result) {
        if (!result) {
          reply_error(who, id, code_name(result.error().code), result.error().message, result.error().id);
          return;
        }
        nlohmann::json results = nlohmann::json::array();
        std::size_t next = 0;
        for (auto const &slot : slots) {
          if (slot.rejected.has_value()) {
            results.push_back(*slot.rejected);
            continue;
          }
          if (next >= result->results.size()) { // a plugin that reports fewer results than it was asked for
            results.push_back(nlohmann::json{{"id", slot.id}, {"outcome", "rejected"}, {"value", nullptr},
                                             {"message", "the device reported no result"}});
            continue;
          }
          device::WriteResult const &applied = result->results[next++];
          results.push_back(nlohmann::json{{"id", applied.id},
                                           {"outcome", outcome_name(applied.outcome)},
                                           {"value", device::to_json(applied.value)},
                                           {"message", applied.message}});
        }
        reply(who, id, nlohmann::json{{"results", std::move(results)},
                                      {"changed", device::to_json(result->changed)},
                                      {"settings_sequence", result->settings_sequence}});
      });
    }
  }

  // device.run: the manager gives the action an oN and records it, so that its progress and its done reach that client.
  void do_run(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
              std::string const &device_id, nlohmann::json const &params) {
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(device_id);
      if (found == devices_.end() || !found->second->ready()) {
        reply_error(who, id, "no_such_device", "there is no device " + device_id);
        return;
      }
      DeviceEntry &entry = *found->second;
      auto const caller = who.lock();
      if (!entry.controller.has_value() || caller == nullptr || *entry.controller != caller->id) {
        reply_error(who, id, "not_controller", "the device is controlled by " +
                                                   (entry.controller.has_value() ? *entry.controller : std::string{"nobody"}));
        return;
      }
      auto const action = params.find("action");
      if (action == params.end() || !action->is_string()) {
        reply_error(who, id, "bad_request", "there is no action");
        return;
      }
      std::string const name = action->get<std::string>();
      device::Values arguments;
      if (auto const asked = params.find("arguments"); asked != params.end()) {
        if (!asked->is_object()) {
          reply_error(who, id, "bad_request", "arguments is not an object");
          return;
        }
        for (auto const &[argument, value] : asked->items()) {
          device::Parameter const *const parameter = find_argument(entry.cache.schema, name, argument);
          auto const converted = parameter != nullptr ? device::value_from_json(value, parameter->type)
                                                      : device::value_from_json(value);
          if (!converted) {
            reply_error(who, id, code_name(converted.error().code), converted.error().message, converted.error().id);
            return;
          }
          arguments.emplace_back(argument, std::move(*converted));
        }
      }
      auto operation = std::make_shared<Operation>();
      operation->id = "o" + std::to_string(next_operation_++);
      operation->client = client;
      operation->device = device_id;
      // Recorded before run() under its protocol id, so that a done callback already running finds and erases it.
      operations_.emplace(operation->id, operation);
      operation->runner_op = entry.runner->run(
          name, std::move(arguments), [this, who, operation](device::Result<device::Values> result) {
            {
              std::lock_guard lock{mutex_};
              operations_.erase(operation->id);
            }
            if (result) {
              reply_event(who, event("operation.done",
                                     {{"operation", operation->id}, {"result", device::to_json(*result)}}));
            } else {
              reply_event(who, event("operation.done",
                                     {{"operation", operation->id}, {"error", device::to_json(result.error())}}));
            }
          });
      reply(who, id, nlohmann::json{{"operation", operation->id}}); // queued before the mutex is released (doc/server.md)
    }
  }

  void do_cancel(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params) {
    std::shared_ptr<Operation> operation;
    {
      std::lock_guard lock{mutex_};
      auto const asked = params.find("operation");
      if (asked == params.end() || !asked->is_string()) {
        reply_error(who, id, "bad_request", "there is no operation");
        return;
      }
      std::string const wanted = asked->get<std::string>();
      if (auto const found = operations_.find(wanted); found != operations_.end()) {
        operation = found->second;
      }
      if (operation == nullptr) {
        reply_error(who, id, "bad_request", "there is no operation " + wanted);
        return;
      }
      auto const found = devices_.find(operation->device);
      if (found == devices_.end() || !found->second->ready()) {
        reply_error(who, id, "no_such_device", "there is no device " + operation->device);
        return;
      }
      DeviceEntry &entry = *found->second;
      auto const caller = who.lock();
      if (!entry.controller.has_value() || caller == nullptr || *entry.controller != caller->id) {
        reply_error(who, id, "not_controller", "the device is controlled by " +
                                                   (entry.controller.has_value() ? *entry.controller : std::string{"nobody"}));
        return;
      }
      entry.runner->cancel(operation->runner_op);
    }
    reply(who, id, nlohmann::json::object());
  }

  // The runner's schema event: the cache takes the schema and the values, and everyone who asked to open is answered.
  void on_schema(DeviceEntry &entry, device::Schema schema, device::Values values, std::uint64_t sequence) {
    std::vector<OpenWaiter> waiters;
    {
      std::lock_guard lock{mutex_};
      entry.cache.schema = std::move(schema);
      entry.cache.has_schema = true;
      merge_values(entry.cache, values, sequence);
      if (entry.label.empty()) {
        entry.label = entry.cache.schema.device_label;
      }
      waiters.swap(entry.opening);
      std::string why;
      auto const defaults = watch_modes(entry, nlohmann::json::object(), why);
      for (auto const &client : entry.watchers) { // a schema with new streams: the watchers get their kind defaults
        auto const held = clients_.find(client);
        if (held != clients_.end()) {
          held->second->queue->set_streams(entry.id, defaults, true);
        }
      }
      push_to_watchers(entry, event("device.schema", {{"device", entry.id}, {"schema", device::to_json(entry.cache.schema)}}));
      push_to_watchers(entry, values_event(entry, entry.cache.values, entry.cache.settings_sequence));
    }
    for (auto const &waiter : waiters) {
      reply(waiter.client, waiter.id, nlohmann::json{{"device", entry.id}});
    }
  }

  void on_values(DeviceEntry &entry, device::Values values, std::uint64_t sequence) {
    std::lock_guard lock{mutex_};
    merge_values(entry.cache, values, sequence);
    push_to_watchers(entry, values_event(entry, values, entry.cache.settings_sequence));
  }

  // One frame is encoded once and its bytes are shared by every client that receives the stream.
  void on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame) {
    std::lock_guard lock{mutex_};
    if (entry.watchers.empty()) {
      return;
    }
    bool wanted = false;
    for (ClientId const &watcher : entry.watchers) {
      auto const client = clients_.find(watcher);
      if (client != clients_.end() && client->second->queue->wants(entry.id, frame->stream)) {
        wanted = true;
        break;
      }
    }
    if (!wanted) {
      return;
    }
    auto const bytes = std::make_shared<std::string const>(device::encode_frame(*frame, entry.id));
    for (ClientId const &watcher : entry.watchers) {
      auto const client = clients_.find(watcher);
      if (client != clients_.end()) {
        client->second->queue->push_frame(entry.id, frame->stream, bytes);
      }
    }
  }

  void on_busy(DeviceEntry &entry, std::optional<steady_time> until, std::string note) {
    std::lock_guard lock{mutex_};
    entry.cache.busy_until = until;
    entry.cache.busy_note = std::move(note);
    push_to_watchers(entry, event("device.busy", {{"device", entry.id},
                                                  {"busy", until.has_value()},
                                                  {"until", until_json(until)},
                                                  {"note", entry.cache.busy_note}}));
  }

  void on_unresponsive(DeviceEntry &entry, std::optional<steady_time> since) {
    std::lock_guard lock{mutex_};
    entry.cache.unresponsive_since = since;
    push_to_watchers(entry, event("device.unresponsive", {{"device", entry.id}, {"since", until_json(since)}}));
  }

  // The progress of an action goes to the client that started it; the sweep's progress goes to the watchers.
  void on_progress(DeviceEntry &entry, device::OperationId operation, double fraction, std::string note) {
    std::lock_guard lock{mutex_};
    if (operation == 0) {
      push_to_watchers(entry, event("device.progress",
                                    {{"device", entry.id}, {"fraction", fraction_json(fraction)}, {"note", std::move(note)}}));
      return;
    }
    for (auto const &[id, held] : operations_) {
      if (held->device != entry.id || held->runner_op != operation) {
        continue;
      }
      auto const client = clients_.find(held->client);
      if (client == clients_.end()) {
        return;
      }
      client->second->queue->push_text(event("operation.progress",
                                             {{"operation", held->id},
                                              {"fraction", fraction_json(fraction)},
                                              {"note", std::move(note)}}));
      return;
    }
  }

  // The device closed itself: the watchers hear it, everyone who asked to open is answered with the error, and a worker
  // takes the entry out and closes the runner.
  void on_closed(DeviceEntry &entry, std::optional<device::Error> reason) {
    std::vector<OpenWaiter> waiters;
    std::shared_ptr<DeviceEntry> held;
    {
      std::lock_guard lock{mutex_};
      auto const found = devices_.find(entry.id);
      if (found != devices_.end() && found->second.get() == &entry) {
        held = found->second;
      }
      entry.dead = true;
      push_to_watchers(entry, event("device.closed",
                                    {{"device", entry.id},
                                     {"reason", reason.has_value() ? device::to_json(*reason) : nlohmann::json{}}}));
      if (reason.has_value()) {
        waiters.swap(entry.opening);
      }
    }
    for (auto const &waiter : waiters) {
      reply_error(waiter.client, waiter.id, code_name(reason->code), reason->message, reason->id);
    }
    if (reason.has_value() && held != nullptr) {
      post([this, held] {
        bool removed = false;
        {
          std::lock_guard lock{mutex_};
          if (auto const found = devices_.find(held->id); found != devices_.end() && found->second == held) {
            devices_.erase(found);
            // Another open of the address may have taken it over; only this entry's mapping goes.
            if (auto const address = by_address_.find(held->address);
                address != by_address_.end() && !address->second.expired() && address->second.lock() == held) {
              by_address_.erase(address);
            }
            removed = true;
          }
        }
        // Only the one that took the entry out closes it, and the task holds it until close() has returned.
        if (removed && held->runner != nullptr) {
          held->runner->close();
        }
      });
    }
  }

  // hello: the first request of a connection; it answers with the client id, the protocol and the loaded plugins.
  void do_hello(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                nlohmann::json const &params) {
    if (auto const protocol = params.find("protocol"); protocol != params.end()) {
      if (!protocol->is_number_integer() || protocol->get<int>() != 1) {
        reply_error(who, id, "unsupported", "this server speaks protocol 1");
        return;
      }
    }
    {
      std::lock_guard lock{mutex_};
      if (auto const found = clients_.find(client); found != clients_.end()) {
        found->second->greeted = true;
      }
    }
    nlohmann::json names = nlohmann::json::array();
    for (std::string const &name : plugin_order_) {
      names.push_back(name);
    }
    reply(who, id, nlohmann::json{{"server", std::string("rfbench ") + RFBENCH_VERSION},
                                  {"protocol", 1},
                                  {"client", client},
                                  {"plugins", std::move(names)}});
  }

  // devices.list: the open devices, without an open that has not answered yet.
  void do_list(std::weak_ptr<Client> const &who, nlohmann::json const &id) {
    nlohmann::json devices = nlohmann::json::array();
    {
      std::lock_guard lock{mutex_};
      for (auto const &[device_id, entry] : devices_) {
        if (!entry->ready()) {
          continue;
        }
        devices.push_back(nlohmann::json{{"device", device_id},
                                         {"address", entry->address},
                                         {"label", entry->label},
                                         {"controller", entry->controller.has_value() ? nlohmann::json(*entry->controller)
                                                                                     : nlohmann::json{}}});
      }
    }
    reply(who, id, nlohmann::json{{"devices", std::move(devices)}});
  }

  // One method of the protocol; anything else is bad_request.
  void dispatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                std::string const &method, nlohmann::json const &params) {
    if (method == "devices.discover") {
      do_discover(who, id);
      return;
    }
    if (method == "devices.list") {
      do_list(who, id);
      return;
    }
    if (method == "device.open") {
      auto const address = params.find("address");
      if (address == params.end() || !address->is_string()) {
        reply_error(who, id, "bad_request", "there is no address");
        return;
      }
      do_open(who, id, address->get<std::string>());
      return;
    }
    if (method == "operation.cancel") {
      do_cancel(who, id, params);
      return;
    }
    auto const device = params.find("device");
    if (device == params.end() || !device->is_string()) {
      reply_error(who, id, "bad_request", "there is no device");
      return;
    }
    std::string const device_id = device->get<std::string>();
    if (method == "device.close") {
      do_close(who, id, device_id);
      return;
    }
    if (method == "device.watch") {
      do_watch(client, who, id, device_id, params);
      return;
    }
    if (method == "device.unwatch") {
      do_unwatch(client, who, id, device_id);
      return;
    }
    if (method == "device.take_control") {
      do_take_control(client, who, id, device_id);
      return;
    }
    if (method == "device.release_control") {
      do_release_control(client, who, id, device_id);
      return;
    }
    if (method == "device.read") {
      do_read(who, id, device_id, params);
      return;
    }
    if (method == "device.write") {
      do_write(who, id, device_id, params);
      return;
    }
    if (method == "device.run") {
      do_run(client, who, id, device_id, params);
      return;
    }
    reply_error(who, id, "bad_request", "there is no method " + method);
  }

  void request(ClientId const &client, nlohmann::json const &message) {
    std::shared_ptr<Client> self;
    {
      std::lock_guard lock{mutex_};
      auto const found = clients_.find(client);
      if (found == clients_.end()) {
        return; // the client is gone
      }
      self = found->second;
    }
    std::weak_ptr<Client> const who{self};
    if (!message.is_object()) {
      reply_error(who, nlohmann::json{}, "bad_request", "the message is not a JSON object");
      return;
    }
    auto const id_it = message.find("id");
    auto const method_it = message.find("method");
    if (id_it == message.end() || method_it == message.end() || !method_it->is_string()) {
      // A message that cannot be answered gets the error with the id null (doc/protocol.md).
      reply_error(who, nlohmann::json{}, "bad_request", "the message has no id or no method");
      return;
    }
    nlohmann::json const id = *id_it;
    std::string const method = method_it->get<std::string>();
    nlohmann::json params = nlohmann::json::object();
    if (auto const given = message.find("params"); given != message.end() && given->is_object()) {
      params = *given;
    }
    {
      std::lock_guard lock{mutex_};
      if (!self->greeted && method != "hello") {
        reply_error(who, id, "bad_request", "hello comes first");
        return;
      }
    }
    if (method == "hello") {
      do_hello(client, who, id, params);
      return;
    }
    dispatch(client, who, id, method, params);
  }

  // A client that went away: out of every watcher set, its control released, its queue closed.
  void disconnect(ClientId const &client) {
    std::shared_ptr<Client> self;
    {
      std::lock_guard lock{mutex_};
      auto const found = clients_.find(client);
      if (found == clients_.end()) {
        return;
      }
      self = found->second;
      clients_.erase(found);
      for (auto &[device_id, entry] : devices_) {
        if (entry->watchers.erase(client) > 0) {
          entry->runner->unwatch();
        }
        if (entry->controller.has_value() && *entry->controller == client) {
          entry->controller.reset();
          push_to_watchers(*entry, event("device.control", {{"device", device_id}, {"controller", nullptr}}));
        }
      }
    }
    self->queue->close(); // the sender of P4b ends with it
  }
};

DeviceManager::DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured)
  : impl_(std::make_unique<Impl>(std::move(plugin_dirs), std::move(configured))) {}

DeviceManager::~DeviceManager() = default;

std::vector<std::string> DeviceManager::plugins() const {
  return impl_->plugins();
}

ClientId DeviceManager::connect() {
  return impl_->connect();
}

std::shared_ptr<SendQueue> DeviceManager::queue(ClientId const &client) {
  return impl_->queue(client);
}

void DeviceManager::request(ClientId const &client, nlohmann::json const &message) {
  impl_->request(client, message);
}

void DeviceManager::disconnect(ClientId const &client) {
  impl_->disconnect(client);
}

} // namespace rfbench::server