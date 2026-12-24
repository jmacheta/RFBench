// The server core: the plugin loader, the client table, the request dispatch and the worker pool that runs discovery,
// Driver::open and DeviceRunner::close. The other concerns live in their own files: discovery.cpp, open_close.cpp,
// watch.cpp, write_action.cpp, measure_requests.cpp, record.cpp, request_log.cpp and send_queue.cpp.

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/host/hosted.hpp"
#include "server_internal.hpp"

namespace rfbench::server {

namespace {
#ifdef _WIN32
constexpr std::string_view module_suffix = ".dll";
#else
constexpr std::string_view module_suffix = ".so";
#endif
} // namespace

DeviceManager::Impl::Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
                          PluginHosting const &hosting, std::chrono::milliseconds stats_period_)
    : steady_base(clock.now()), system_base(std::chrono::system_clock::now()), watchdog(watchdog), configured(std::move(configured)),
      stats_period(stats_period_) {
  std::vector<std::filesystem::path> dirs = std::move(plugin_dirs);
  std::ranges::sort(dirs);
  for(std::filesystem::path const &dir : dirs) {
    std::vector<std::filesystem::path> modules;
    std::error_code ignored;
    for(auto const &entry : std::filesystem::directory_iterator{dir, ignored}) {
      if(entry.is_regular_file() && entry.path().filename().string().starts_with("rfbench_plugin_") && entry.path().extension() == module_suffix) {
        modules.push_back(entry.path());
      }
    }
    std::ranges::sort(modules);
    for(std::filesystem::path const &module : modules) {
      // a hosted module is named by its file and never loaded here
      std::string const hosted_name = module.stem().string().substr(std::string_view{"rfbench_plugin_"}.size());
      auto const override_of = hosting.overrides.find(hosted_name);
      std::error_code missing;
      bool const hosted = override_of != hosting.overrides.end()
                              ? override_of->second
                              : std::filesystem::exists(std::filesystem::path{module}.replace_extension(".host"), missing);
      if(hosted && !hosting.program.empty()) {
        loaded_plugins.emplace(hosted_name, device::PluginLibrary::adopt(std::make_unique<host::HostedDriver>(hosted_name, module, hosting.program)));
        plugin_order.push_back(hosted_name);
        continue;
      }
      auto library = device::PluginLibrary::load(module);
      if(!library) {
        logging::server_log(device::Level::warning, library.error().message); // a module that fails to load is skipped
        continue;
      }
      std::string const name{(*library)->driver().name()};
      loaded_plugins.emplace(name, std::move(*library));
      plugin_order.push_back(name);
    }
  }
  // Counted, not iota: the index is unused, and iota would bind one the compiler warns is unused.
  for(std::size_t i = 0; i < worker_count; ++i) {
    workers.emplace_back([this] { worker_loop(); });
  }
  stats = std::jthread([this] { stats_loop(); });
}

DeviceManager::Impl::~Impl() {
  {
    std::scoped_lock const lock{mutex};
    shutting_down = true;
  }
  stop_calibrations(); // they restore their devices while the runners still run
  stop_stats();
  stop_workers();
  std::vector<std::shared_ptr<DeviceEntry>> entries;
  {
    std::scoped_lock const lock{mutex};
    for(auto &[id, entry] : devices) {
      entries.push_back(std::move(entry));
    }
    devices.clear();
    by_address.clear();
  }
  for(auto const &entry : entries) {
    if(entry->runner != nullptr) {
      entry->runner->close(); // the destructor took the entry out of the table, so it closes the runner
    }
    entry->jobs.clear();
    drop_recorder(*entry);
  }
  std::scoped_lock const lock{mutex};
  for(auto &[id, client] : clients) {
    client->queue->close();
  }
  clients.clear();
}

std::vector<std::string> DeviceManager::Impl::plugins() const { return plugin_order; }

ClientId DeviceManager::Impl::connect() {
  std::scoped_lock const lock{mutex};
  auto const id = "c" + std::to_string(next_client++);
  clients.emplace(id, std::make_shared<Client>(Client{.id = id, .queue = std::make_shared<SendQueue>(), .greeted = false}));
  return id;
}

std::shared_ptr<SendQueue> DeviceManager::Impl::queue(ClientId const &client) {
  std::scoped_lock const lock{mutex};
  auto const found = clients.find(client);
  return found == clients.end() ? nullptr : found->second->queue;
}

// The worker pool: a task runs to completion; stop() lets the threads end once the queue is empty.
void DeviceManager::Impl::post(std::function<void()> task) {
  {
    std::scoped_lock const lock{pool_mutex};
    if(pool_stopping) {
      return;
    }
    tasks.push_back(std::move(task));
  }
  pool_cv.notify_one();
}

void DeviceManager::Impl::worker_loop() {
  for(;;) {
    std::function<void()> task;
    {
      std::unique_lock lock{pool_mutex};
      pool_cv.wait(lock, [this] { return pool_stopping || !tasks.empty(); });
      if(tasks.empty()) {
        return;
      }
      task = std::move(tasks.front());
      tasks.pop_front();
    }
    task();
  }
}

void DeviceManager::Impl::stop_workers() {
  {
    std::scoped_lock const lock{pool_mutex};
    pool_stopping = true;
  }
  pool_cv.notify_all();
  for(auto &worker : workers) {
    if(worker.joinable()) {
      worker.join();
    }
  }
  workers.clear();
}

void DeviceManager::Impl::request(ClientId const &client, nlohmann::json const &message) {
  std::shared_ptr<Client> self;
  {
    std::scoped_lock const lock{mutex};
    auto const found = clients.find(client);
    if(found == clients.end()) {
      return; // the client is gone
    }
    self = found->second;
  }
  std::weak_ptr<Client> const who{self};
  RequestLog const unknown{.method = std::string{}, .id = std::string{"null"}, .begin = clock.now()};
  if(!message.is_object()) {
    reply_error(who, nlohmann::json{}, "bad_request", "the message is not a JSON object", "", unknown);
    return;
  }
  auto const id_it = message.find("id");
  auto const method_it = message.find("method");
  if(id_it == message.end() || method_it == message.end() || !method_it->is_string()) {
    // A message that cannot be answered gets the error with the id null.
    reply_error(who, nlohmann::json{}, "bad_request", "the message has no id or no method", "", unknown);
    return;
  }
  nlohmann::json const &id = *id_it;
  std::string const method = method_it->get<std::string>();
  RequestLog const log{.method = method, .id = id.is_null() ? std::string{"null"} : id.dump(), .begin = clock.now()};
  logging::server_log(device::Level::debug, client + " " + log.method + " " + log.id);
  nlohmann::json params = nlohmann::json::object();
  if(auto const given = message.find("params"); given != message.end() && given->is_object()) {
    params = *given;
  }
  QueuedAnswer refused;
  bool greet_first = false;
  {
    std::scoped_lock const lock{mutex};
    if(!self->greeted && method != "hello") {
      refused = refuse(who, id, "bad_request", "hello comes first", log);
      greet_first = true;
    }
  }
  if(greet_first) {
    write_answer(refused); // the line goes outside the manager mutex
    return;
  }
  dispatch(client, who, id, method, params, log);
}

std::span<DeviceManager::Impl::Method const> DeviceManager::Impl::methods() {
  static constexpr auto measure =
      +[](Impl &impl, MethodCall const &call) { impl.do_measure(call.client, call.who, call.id, call.method, call.device, call.params, call.log); };
  static constexpr auto calibration = +[](Impl &impl, MethodCall const &call) {
    impl.do_calibration(call.client, call.who, call.id, call.method, call.device, call.params, call.log);
  };
  static constexpr auto level =
      +[](Impl &impl, MethodCall const &call) { impl.do_level(call.client, call.who, call.id, call.method, call.device, call.params, call.log); };
  static constexpr auto kits =
      +[](Impl &impl, MethodCall const &call) { impl.do_kits(call.client, call.who, call.id, call.method, call.params, call.log); };
  static constexpr std::array table{
      Method{.name = "hello",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_hello(call.client, call.who, call.id, call.params, call.log); }},
      Method{.name = "devices.discover",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_discover(call.who, call.id, call.log); }},
      Method{.name = "devices.list",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_list(call.who, call.id, call.log); }},
      Method{.name = "device.open",
             .names_device = false,
             .handle =
                 +[](Impl &impl, MethodCall const &call) {
                   auto const address = call.params.find("address");
                   if(address == call.params.end() || !address->is_string()) {
                     Impl::reply_error(call.who, call.id, "bad_request", "there is no address", "", call.log);
                     return;
                   }
                   impl.do_open(call.who, call.id, address->get<std::string>(), call.log);
                 }},
      Method{.name = "device.close",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_close(call.who, call.id, call.device, call.log); }},
      Method{.name = "device.watch",
             .names_device = true,
             .handle =
                 +[](Impl &impl, MethodCall const &call) { impl.do_watch(call.client, call.who, call.id, call.device, call.params, call.log); }},
      Method{.name = "device.unwatch",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_unwatch(call.client, call.who, call.id, call.device, call.log); }},
      Method{.name = "device.take_control",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_take_control(call.client, call.who, call.id, call.device, call.log); }},
      Method{.name = "device.release_control",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_release_control(call.client, call.who, call.id, call.device, call.log); }},
      Method{.name = "device.read",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_read(call.who, call.id, call.device, call.params, call.log); }},
      Method{.name = "device.write",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_write(call.who, call.id, call.device, call.params, call.log); }},
      Method{.name = "device.run",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_run(call.client, call.who, call.id, call.device, call.params, call.log); }},
      Method{.name = "operation.cancel",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_cancel(call.who, call.id, call.params, call.log); }},
      Method{.name = "record.start",
             .names_device = true,
             .handle = +[](Impl &impl,
                           MethodCall const &call) { impl.do_record_start(call.client, call.who, call.id, call.device, call.params, call.log); }},
      Method{.name = "record.stop",
             .names_device = true,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_record_stop(call.client, call.who, call.id, call.device, call.log); }},
      Method{.name = "recordings.list",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_recordings_list(call.who, call.id, call.log); }},
      Method{.name = "recordings.delete",
             .names_device = false,
             .handle = +[](Impl &impl, MethodCall const &call) { impl.do_recordings_delete(call.who, call.id, call.params, call.log); }},
      Method{.name = "measure.set", .names_device = true, .handle = measure},
      Method{.name = "measure.reset", .names_device = true, .handle = measure},
      Method{.name = "measure.store", .names_device = true, .handle = measure},
      Method{.name = "measure.clear", .names_device = true, .handle = measure},
      Method{.name = "measure.save", .names_device = true, .handle = measure},
      Method{.name = "measure.load", .names_device = true, .handle = measure},
      Method{.name = "measure.limit.import", .names_device = true, .handle = measure},
      Method{.name = "measure.limit.export", .names_device = true, .handle = measure},
      Method{.name = "measure.ripple.import", .names_device = true, .handle = measure},
      Method{.name = "measure.ripple.export", .names_device = true, .handle = measure},
      Method{.name = "measure.transducer.import", .names_device = true, .handle = measure},
      Method{.name = "measure.transducer.export", .names_device = true, .handle = measure},
      Method{.name = "measure.fixture.import", .names_device = true, .handle = measure},
      Method{.name = "measure.extension.auto", .names_device = true, .handle = measure},
      Method{.name = "calibration.detect", .names_device = true, .handle = calibration},
      Method{.name = "calibration.run", .names_device = true, .handle = calibration},
      Method{.name = "calibration.clear", .names_device = true, .handle = calibration},
      Method{.name = "calibration.save", .names_device = true, .handle = calibration},
      Method{.name = "calibration.load", .names_device = true, .handle = calibration},
      Method{.name = "calibration.manual.start", .names_device = true, .handle = calibration},
      Method{.name = "calibration.manual.measure", .names_device = true, .handle = calibration},
      Method{.name = "calibration.manual.solve", .names_device = true, .handle = calibration},
      Method{.name = "calibration.manual.abandon", .names_device = true, .handle = calibration},
      Method{.name = "calibration.level.run", .names_device = true, .handle = level},
      Method{.name = "calibration.level.continue", .names_device = true, .handle = level},
      Method{.name = "calibration.level.list", .names_device = true, .handle = level},
      Method{.name = "calibration.level.load", .names_device = true, .handle = level},
      Method{.name = "calibration.level.clear", .names_device = true, .handle = level},
      Method{.name = "calibration.level.rename", .names_device = true, .handle = level},
      Method{.name = "calibration.level.delete", .names_device = true, .handle = level},
      Method{.name = "calibration.level.export", .names_device = true, .handle = level},
      Method{.name = "calibration.level.import", .names_device = true, .handle = level},
      Method{.name = "calibration.kit.list", .names_device = false, .handle = kits},
      Method{.name = "calibration.kit.save", .names_device = false, .handle = kits},
      Method{.name = "calibration.kit.delete", .names_device = false, .handle = kits},
  };
  return table;
}

// One method of the protocol; anything else is bad_request.
void DeviceManager::Impl::dispatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                                   nlohmann::json const &params, RequestLog const &log) {
  auto const entry = std::ranges::find(methods(), method, &Method::name);
  // An unknown method without a device is told that the device is missing, as any method of a device is.
  bool const names_device = entry == methods().end() || entry->names_device;
  std::string device_id;
  if(names_device) {
    auto const device = params.find("device");
    if(device == params.end() || !device->is_string()) {
      reply_error(who, id, "bad_request", "there is no device", "", log);
      return;
    }
    device_id = device->get<std::string>();
  }
  if(entry == methods().end()) {
    reply_error(who, id, "bad_request", "there is no method " + method, "", log);
    return;
  }
  entry->handle(*this, MethodCall{.client = client, .who = who, .id = id, .method = method, .device = device_id, .params = params, .log = log});
}

std::expected<std::shared_ptr<DeviceManager::Impl::DeviceEntry>, Refusal>
DeviceManager::Impl::find_entry(std::string const &device_id, std::weak_ptr<Client> const &caller, Need need) const {
  auto const found = devices.find(device_id);
  if(found == devices.end() || !found->second->ready()) {
    return refused("no_such_device", "there is no device " + device_id);
  }
  auto const &entry = found->second;
  if(need == Need::device) {
    return entry;
  }
  auto const client = caller.lock();
  auto const &controller = entry->controller;
  bool const controls = client != nullptr && controller.has_value() && *controller == client->id;
  if(!controls && (need != Need::use_no_other || controller.has_value())) {
    return refused("not_controller", "the device is controlled by " + controller.value_or("nobody"));
  }
  if(need != Need::controller && entry->calibrating != nullptr) {
    return refused("busy", device_id + " is in use by a calibration");
  }
  return entry;
}

// hello: the first request of a connection; it answers with the client id, the protocol and the loaded plugins.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and params are different protocol fields; a wrapper type adds noise
void DeviceManager::Impl::do_hello(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params,
                                   RequestLog const &log) {
  if(auto const protocol = params.find("protocol"); protocol != params.end()) {
    if(!protocol->is_number_integer() || protocol->get<int>() != 1) {
      reply_error(who, id, "unsupported", "this server speaks protocol 1", "", log);
      return;
    }
  }
  {
    std::scoped_lock const lock{mutex};
    if(auto const found = clients.find(client); found != clients.end()) {
      found->second->greeted = true;
    }
  }
  nlohmann::json names = nlohmann::json::array();
  for(std::string const &name : plugin_order) {
    names.push_back(name);
  }
  reply(who, id,
        nlohmann::json{{"server", std::string("rfbench ") + RFBENCH_VERSION}, {"protocol", 1}, {"client", client}, {"plugins", std::move(names)}},
        log);
}

// A client that went away: out of every watcher set, its control released, its queue closed.
void DeviceManager::Impl::disconnect(ClientId const &client) {
  std::shared_ptr<Client> self;
  std::vector<std::string> released;
  {
    std::scoped_lock const lock{mutex};
    auto const found = clients.find(client);
    if(found == clients.end()) {
      return;
    }
    self = found->second;
    clients.erase(found);
    for(auto &[device_id, entry] : devices) {
      if(entry->watchers.erase(client) > 0) {
        entry->runner->unwatch();
      }
      drop_measures(*entry, client);
      if(entry->calibrating != nullptr && entry->calibrating->client == client) {
        entry->calibrating->cancel();
      }
      if(entry->controller.has_value() && *entry->controller == client) {
        entry->controller.reset();
        push_to_watchers(*entry, event("device.control", {{"device", device_id}, {"controller", nullptr}}));
        released.push_back("control of " + entry->id + " released by " + client);
      }
    }
  }
  for(std::string const &line : released) {
    logging::server_log(device::Level::info, line); // outside the manager mutex
  }
  self->queue->close(); // the client's sender ends with it
}

DeviceManager::DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
                             PluginHosting const &hosting, std::chrono::milliseconds stats_period)
    : impl(std::make_unique<Impl>(std::move(plugin_dirs), std::move(configured), watchdog, hosting, stats_period)) {}

DeviceManager::~DeviceManager() = default;

std::vector<std::string> DeviceManager::plugins() const { return impl->plugins(); }

std::vector<std::string> DeviceManager::methods() {
  std::vector<std::string> names;
  for(auto const &method : Impl::methods()) {
    names.emplace_back(method.name);
  }
  return names;
}

std::vector<std::string> DeviceManager::events() { return {event_names.begin(), event_names.end()}; }

ClientId DeviceManager::connect() { return impl->connect(); }

std::shared_ptr<SendQueue> DeviceManager::queue(ClientId const &client) { return impl->queue(client); }

void DeviceManager::request(ClientId const &client, nlohmann::json const &message) { impl->request(client, message); }

void DeviceManager::disconnect(ClientId const &client) { impl->disconnect(client); }

} // namespace rfbench::server
