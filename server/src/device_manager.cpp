#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "calibration_internal.hpp"
#include "job_internal.hpp"
#include "level_internal.hpp"
#include "measure_json.hpp"
#include "measure_requests_internal.hpp"
#include "rfbench/host/hosted.hpp"

namespace rfbench::server {

namespace {
#ifdef _WIN32
constexpr std::string_view module_suffix = ".dll";
#else
constexpr std::string_view module_suffix = ".so";
#endif
} // namespace

DeviceManager::Impl::Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
                          PluginHosting const &hosting, std::chrono::milliseconds stats_period_, std::filesystem::path const &profile_dir)
    : steady_base(clock.now()), system_base(std::chrono::system_clock::now()), watchdog(watchdog), configured(std::move(configured)),
      profiles(load_profiles(profile_dir)), stats_period(stats_period_) {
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
  // Not iota: it would bind an index the compiler warns is unused.
  for(std::size_t i = 0; i < worker_count; ++i) {
    workers.emplace_back([this] { worker_loop(); });
  }
  stats = std::jthread([this] { stats_loop(); });
}

DeviceManager::Impl::~Impl() {
  {
    device::Lock const lock{mutex};
    shutting_down = true;
  }
  stop_jobs(); // they restore their devices while the runners still run
  stop_stats();
  stop_workers();
  std::vector<std::shared_ptr<DeviceEntry>> entries;
  {
    device::Lock const lock{mutex};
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
    entry->iq_jobs.clear();
    drop_recorder(*entry);
  }
  device::Lock const lock{mutex};
  for(auto &[id, client] : clients) {
    client->queue->close();
  }
  clients.clear();
}

std::vector<std::string> DeviceManager::Impl::plugins() const { return plugin_order; }

ClientId DeviceManager::Impl::connect() {
  device::Lock const lock{mutex};
  auto const id = "c" + std::to_string(next_client++);
  clients.emplace(id, std::make_shared<Client>(Client{.id = id, .queue = std::make_shared<SendQueue>(), .greeted = false}));
  return id;
}

std::shared_ptr<SendQueue> DeviceManager::Impl::queue(ClientId const &client) {
  device::Lock const lock{mutex};
  auto const found = clients.find(client);
  return found == clients.end() ? nullptr : found->second->queue;
}

// stop() lets the threads end once the queue is empty.
void DeviceManager::Impl::post(std::function<void()> task) {
  {
    device::Lock const lock{pool_mutex};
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
      device::Lock lock{pool_mutex};
      pool_cv.wait(lock, [this]() RFBENCH_REQUIRES(pool_mutex) { return pool_stopping || !tasks.empty(); });
      if(tasks.empty()) {
        return;
      }
      task = std::move(tasks.front());
      tasks.pop_front();
    }
    try {
      task();
    } catch(std::exception const &error) { // out of the thread it would end the server
      logging::server_log(device::Level::error, std::string{"a task failed: "} + error.what());
    }
  }
}

void DeviceManager::Impl::stop_workers() {
  {
    device::Lock const lock{pool_mutex};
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
    device::Lock const lock{mutex};
    auto const found = clients.find(client);
    if(found == clients.end()) {
      return; // the client is gone
    }
    self = found->second;
  }
  Caller caller{.id = nullptr, .who = self, .log = {.method = std::string{}, .id = std::string{"null"}, .begin = clock.now()}};
  if(!message.is_object()) {
    reply(caller, refused("bad_request", "the message is not a JSON object"));
    return;
  }
  auto const id_it = message.find("id");
  auto const method_it = message.find("method");
  if(id_it == message.end() || method_it == message.end() || !method_it->is_string()) {
    // A message that cannot be answered gets the error with the id null.
    reply(caller, refused("bad_request", "the message has no id or no method"));
    return;
  }
  if(!id_it->is_number_integer() && !id_it->is_string()) {
    reply(caller, refused("bad_request", "the id is not an integer or a string"));
    return;
  }
  std::string const method = method_it->get<std::string>();
  caller.id = *id_it;
  caller.log = {.method = method, .id = caller.id.dump(), .begin = clock.now()};
  logging::server_log(device::Level::debug, client + " " + method + " " + caller.log.id);
  nlohmann::json const none = nlohmann::json::object();
  auto const given = message.find("params");
  if(given != message.end() && !given->is_object()) {
    reply(caller, refused("bad_request", "params is not an object"));
    return;
  }
  QueuedAnswer ungreeted;
  {
    device::Lock const lock{mutex};
    if(!self->greeted && method != "hello") {
      ungreeted = queue_reply(caller, refused("bad_request", "hello comes first"));
    }
  }
  if(!ungreeted.line.empty()) {
    write_answer(ungreeted); // outside the manager mutex
    return;
  }
  dispatch(client, caller, method, given != message.end() ? *given : none);
}

std::optional<Refusal> DeviceManager::Impl::occupied(DeviceEntry const &entry) {
  if(entry.job != nullptr) {
    return Refusal{.code = "busy", .message = entry.id + " is in use by a " + entry.job->kind};
  }
  if(entry.manual != nullptr) {
    return Refusal{.code = "busy", .message = "a manual calibration of " + entry.id + " is under way; finish or cancel it"};
  }
  if(entry.recording) {
    return Refusal{.code = "busy", .message = entry.id + " is recording"};
  }
  return std::nullopt;
}

std::expected<std::shared_ptr<DeviceManager::Impl::DeviceEntry>, Refusal> DeviceManager::Impl::find_entry(std::string const &device_id,
                                                                                                          Need need) const {
  auto const found = devices.find(device_id);
  if(found == devices.end() || !found->second->ready()) {
    return refused("no_such_device", "there is no device " + device_id);
  }
  if(need == Need::use && found->second->job != nullptr) {
    return refused("busy", device_id + " is in use by a " + found->second->job->kind);
  }
  return found->second;
}

template <auto Handler, DeviceManager::Impl::Need need> void DeviceManager::Impl::on_device(Impl &impl, MethodCall const &call) {
  QueuedAnswer answered;
  {
    device::Lock const lock{impl.mutex};
    auto const found = impl.find_entry(call.device, need);
    if(!found.has_value()) {
      answered = queue_reply(call.caller, std::unexpected(found.error()));
    } else if constexpr(requires { (impl.*Handler)(call, *found); }) {
      auto result = (impl.*Handler)(call, *found);
      if constexpr(std::same_as<decltype(result), QueuedAnswer>) {
        answered = std::move(result);
      } else {
        answered = queue_reply(call.caller, std::move(result));
      }
    } else {
      answered = queue_reply(call.caller, (impl.*Handler)(call.client, *found, call.params));
    }
  }
  write_answer(answered);
}

// ponytail: save and load do their file, JSON and solving under the manager mutex, a few ten ms for 4501 points; on the worker pool
// if frames of other devices must not wait for it.
template <auto Handler>
Answer DeviceManager::Impl::of_vna(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  auto const vna = Vna::of(entry->cache.schema);
  if(!vna.has_value()) {
    return refused("unsupported", entry->id + " is not a network analyzer in its current mode");
  }
  return (this->*Handler)(client, entry, *vna, params);
}

// ponytail: the level files are read and written under the manager mutex, small and rare; on the worker pool if not.
template <auto Handler>
Answer DeviceManager::Impl::of_receiver(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(!LevelReceiver::of(entry->cache.schema).has_value()) {
    return refused("unsupported", entry->id + " has no IQ stream with a center it can tune");
  }
  return (this->*Handler)(client, entry, params);
}

// A request of no device that reads or writes a file of the server: one at a time.
template <auto Handler> void DeviceManager::Impl::with_lock(Impl &impl, MethodCall const &call) {
  QueuedAnswer answered;
  {
    device::Lock const lock{impl.mutex};
    answered = queue_reply(call.caller, Handler(call.params));
  }
  write_answer(answered);
}

std::span<DeviceManager::Impl::Method const> DeviceManager::Impl::methods() {
  static constexpr std::array table{
      Method{.name = "hello", .names_device = false, .handle = call<&Impl::do_hello>},
      Method{.name = "devices.discover", .names_device = false, .handle = call<&Impl::do_discover>},
      Method{.name = "devices.list", .names_device = false, .handle = call<&Impl::do_list>},
      Method{.name = "device.open", .names_device = false, .handle = call<&Impl::open_request>},
      Method{.name = "device.close", .names_device = true, .handle = on_device<&Impl::do_close, Need::use>},
      Method{.name = "device.watch", .names_device = true, .handle = on_device<&Impl::do_watch>},
      Method{.name = "device.unwatch", .names_device = true, .handle = on_device<&Impl::do_unwatch>},
      Method{.name = "device.read", .names_device = true, .handle = on_device<&Impl::do_read>},
      Method{.name = "device.write", .names_device = true, .handle = on_device<&Impl::do_write, Need::use>},
      Method{.name = "device.run", .names_device = true, .handle = on_device<&Impl::do_run, Need::use>},
      Method{.name = "operation.cancel", .names_device = false, .handle = call<&Impl::do_cancel>},
      Method{.name = "record.start", .names_device = true, .handle = on_device<&Impl::do_record_start>},
      Method{.name = "record.stop", .names_device = true, .handle = on_device<&Impl::do_record_stop>},
      Method{.name = "recordings.list", .names_device = false, .handle = call<&Impl::do_recordings_list>},
      Method{.name = "recordings.delete", .names_device = false, .handle = call<&Impl::do_recordings_delete>},
      Method{.name = "monitor.start", .names_device = true, .handle = on_device<&Impl::monitor_start>},
      Method{.name = "monitor.stop", .names_device = true, .handle = on_device<&Impl::monitor_stop>},
      Method{.name = "monitor.clear", .names_device = true, .handle = on_device<&Impl::monitor_clear>},
      Method{.name = "monitor.events", .names_device = true, .handle = on_device<&Impl::monitor_events>},
      Method{.name = "monitor.logs", .names_device = false, .handle = call<&Impl::do_monitor_logs>},
      Method{.name = "monitor.delete", .names_device = false, .handle = call<&Impl::do_monitor_delete>},
      Method{.name = "measure.methods",
             .names_device = false,
             .handle = +[](Impl &, MethodCall const &request) { reply(request.caller, methods_json()); }},
      Method{.name = "measure.set", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::set>>},
      Method{.name = "measure.reset", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::reset>>},
      Method{.name = "measure.store", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::memory_store>>},
      Method{.name = "measure.clear", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::memory_clear>>},
      Method{.name = "measure.save", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::memory_save>>},
      Method{.name = "measure.load", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::memory_load>>},
      Method{.name = "measure.limit.import", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::limit_import>>},
      Method{.name = "measure.limit.export", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::limit_export>>},
      Method{.name = "measure.ripple.import", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::ripple_import>>},
      Method{.name = "measure.ripple.export", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::ripple_export>>},
      Method{.name = "measure.transducer.import", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::transducer_import>>},
      Method{.name = "measure.transducer.export", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::transducer_export>>},
      Method{.name = "measure.fixture.import", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::fixture_import>>},
      Method{.name = "measure.extension.auto", .names_device = true, .handle = on_device<&Impl::measured<&MeasureRequest::extension_auto>>},
      Method{.name = "calibration.detect", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::calibration_detect>>},
      Method{.name = "calibration.run", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::calibration_run>>},
      Method{.name = "calibration.clear", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::calibration_clear>>},
      Method{.name = "calibration.save", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::calibration_save>>},
      Method{.name = "calibration.load", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::calibration_load>>},
      Method{.name = "calibration.manual.start", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::manual_start>>},
      Method{.name = "calibration.manual.measure", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::manual_measure>>},
      Method{.name = "calibration.manual.solve", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::manual_solve>>},
      Method{.name = "calibration.manual.abandon", .names_device = true, .handle = on_device<&Impl::of_vna<&Impl::manual_abandon>>},
      Method{.name = "calibration.level.run", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_run>>},
      Method{.name = "calibration.level.continue", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_continue>>},
      Method{.name = "calibration.level.list", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_list>>},
      Method{.name = "calibration.level.load", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_load>>},
      Method{.name = "calibration.level.clear", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_clear>>},
      Method{.name = "calibration.level.rename", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_rename>>},
      Method{.name = "calibration.level.delete", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_delete>>},
      Method{.name = "calibration.level.export", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_export>>},
      Method{.name = "calibration.level.import", .names_device = true, .handle = on_device<&Impl::of_receiver<&Impl::level_import>>},
      Method{.name = "run.start", .names_device = true, .handle = on_device<&Impl::run_start>},
      Method{.name = "run.continue", .names_device = true, .handle = on_device<&Impl::run_continue>},
      Method{.name = "run.stop", .names_device = true, .handle = on_device<&Impl::run_stop>},
      Method{.name = "run.clear", .names_device = true, .handle = on_device<&Impl::run_clear>},
      Method{.name = "run.estimate", .names_device = true, .handle = on_device<&Impl::run_estimate>},
      Method{.name = "run.profiles",
             .names_device = false,
             .handle =
                 +[](Impl &impl, MethodCall const &request) {
                   reply(request.caller, nlohmann::json{{"profiles", impl.profiles}, {"fields", run_fields_json()}});
                 }},
      Method{.name = "response.run", .names_device = true, .handle = on_device<&Impl::response_start>},
      Method{.name = "device.autoset", .names_device = true, .handle = on_device<&Impl::autoset_start>},
      Method{.name = "device.preset", .names_device = true, .handle = on_device<&Impl::preset_start>},
      Method{.name = "calibration.kit.list", .names_device = false, .handle = with_lock<&kit_list>},
      Method{.name = "calibration.kit.save", .names_device = false, .handle = with_lock<&kit_save>},
      Method{.name = "calibration.kit.delete", .names_device = false, .handle = with_lock<&kit_delete>},
  };
  return table;
}

void DeviceManager::Impl::dispatch(ClientId const &client, Caller const &caller, std::string const &method, nlohmann::json const &params) {
  auto const entry = std::ranges::find(methods(), method, &Method::name);
  // An unknown method without a device is told that the device is missing, as any method of a device is.
  bool const names_device = entry == methods().end() || entry->names_device;
  std::string device_id;
  if(names_device) {
    auto const device = params.find("device");
    if(device == params.end() || !device->is_string()) {
      reply(caller, refused("bad_request", "there is no device"));
      return;
    }
    device_id = device->get<std::string>();
  }
  if(entry == methods().end()) {
    reply(caller, refused("bad_request", "there is no method " + method));
    return;
  }
  entry->handle(*this, MethodCall{.client = client, .caller = caller, .device = device_id, .params = params});
}
// hello: the first request of a connection; it answers with the protocol and the server's run.
void DeviceManager::Impl::do_hello(MethodCall const &call) {
  if(auto const protocol = call.params.find("protocol"); protocol != call.params.end()) {
    if(!protocol->is_number_integer() || *protocol != 2) {
      reply(call.caller, refused("unsupported", "this server speaks protocol 2"));
      return;
    }
  }
  {
    device::Lock const lock{mutex};
    if(auto const found = clients.find(call.client); found != clients.end()) {
      found->second->greeted = true;
    }
  }
  reply(call.caller, nlohmann::json{{"server", std::string("rfbench ") + RFBENCH_VERSION}, {"protocol", 2}, {"run", run}});
}

void DeviceManager::Impl::disconnect(ClientId const &client) {
  std::shared_ptr<Client> self;
  {
    device::Lock const lock{mutex};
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
      entry->users.erase(client);
      if(entry->job != nullptr && entry->job->client == client) {
        entry->job->cancel();
      }
    }
  }
  self->queue->close(); // the client's sender ends with it
}

DeviceManager::DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
                             PluginHosting const &hosting, std::chrono::milliseconds stats_period, std::filesystem::path const &profiles)
    : impl(std::make_unique<Impl>(std::move(plugin_dirs), std::move(configured), watchdog, hosting, stats_period, profiles)) {}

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
