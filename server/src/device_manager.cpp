// The server core: the plugin loader, the client table, the request dispatch and the worker pool that runs discovery,
// Driver::open and DeviceRunner::close. The other concerns live in their own files: discovery.cpp, open_close.cpp,
// watch.cpp, write_action.cpp, measure_requests.cpp, request_log.cpp and send_queue.cpp.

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

DeviceManager::Impl::Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured,
                          device::WatchdogTiming watchdog, PluginHosting const &hosting)
  : steady_base(clock.now()), system_base(std::chrono::system_clock::now()), watchdog(watchdog),
    configured(std::move(configured)) {
  std::vector<std::filesystem::path> dirs = std::move(plugin_dirs);
  std::ranges::sort(dirs);
  for (std::filesystem::path const &dir : dirs) {
    std::vector<std::filesystem::path> modules;
    std::error_code ignored;
    for (auto const &entry : std::filesystem::directory_iterator{dir, ignored}) {
      if (entry.is_regular_file() && entry.path().filename().string().starts_with("rfbench_plugin_") &&
          entry.path().extension() == module_suffix) {
        modules.push_back(entry.path());
      }
    }
    std::ranges::sort(modules);
    for (std::filesystem::path const &module : modules) {
      // a hosted module is named by its file and never loaded here
      std::string const hosted_name = module.stem().string().substr(std::string_view{"rfbench_plugin_"}.size());
      auto const override_of = hosting.overrides.find(hosted_name);
      std::error_code missing;
      bool const hosted = override_of != hosting.overrides.end()
                              ? override_of->second
                              : std::filesystem::exists(std::filesystem::path{module}.replace_extension(".host"), missing);
      if (hosted && !hosting.program.empty()) {
        loaded_plugins.emplace(hosted_name, device::PluginLibrary::adopt(
                                                std::make_unique<host::HostedDriver>(hosted_name, module, hosting.program)));
        plugin_order.push_back(hosted_name);
        continue;
      }
      auto library = device::PluginLibrary::load(module);
      if (!library) {
        logging::server_log(device::Level::warning, library.error().message); // a module that fails to load is skipped
        continue;
      }
      std::string const name{(*library)->driver().name()};
      loaded_plugins.emplace(name, std::move(*library));
      plugin_order.push_back(name);
    }
  }
  // Counted, not iota: the index is unused, and iota would bind one the compiler warns is unused.
  for (std::size_t i = 0; i < worker_count; ++i) {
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
    for (auto &[id, entry] : devices) {
      entries.push_back(std::move(entry));
    }
    devices.clear();
    by_address.clear();
  }
  for (auto const &entry : entries) {
    if (entry->runner != nullptr) {
      entry->runner->close(); // the destructor took the entry out of the table, so it closes the runner
    }
    entry->spectra.clear();
  }
  std::scoped_lock const lock{mutex};
  for (auto &[id, client] : clients) {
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
    if (pool_stopping) {
      return;
    }
    tasks.push_back(std::move(task));
  }
  pool_cv.notify_one();
}

void DeviceManager::Impl::worker_loop() {
  for (;;) {
    std::function<void()> task;
    {
      std::unique_lock lock{pool_mutex};
      pool_cv.wait(lock, [this] { return pool_stopping || !tasks.empty(); });
      if (tasks.empty()) {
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
  for (auto &worker : workers) {
    if (worker.joinable()) {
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
    if (found == clients.end()) {
      return; // the client is gone
    }
    self = found->second;
  }
  std::weak_ptr<Client> const who{self};
  RequestLog const unknown{.method = std::string{}, .id = std::string{"null"}, .begin = clock.now()};
  if (!message.is_object()) {
    reply_error(who, nlohmann::json{}, "bad_request", "the message is not a JSON object", "", unknown);
    return;
  }
  auto const id_it = message.find("id");
  auto const method_it = message.find("method");
  if (id_it == message.end() || method_it == message.end() || !method_it->is_string()) {
    // A message that cannot be answered gets the error with the id null.
    reply_error(who, nlohmann::json{}, "bad_request", "the message has no id or no method", "", unknown);
    return;
  }
  nlohmann::json const &id = *id_it;
  std::string const method = method_it->get<std::string>();
  RequestLog const log{.method = method, .id = id.is_null() ? std::string{"null"} : id.dump(), .begin = clock.now()};
  logging::server_log(device::Level::debug, client + " " + log.method + " " + log.id);
  nlohmann::json params = nlohmann::json::object();
  if (auto const given = message.find("params"); given != message.end() && given->is_object()) {
    params = *given;
  }
  QueuedAnswer refused;
  bool greet_first = false;
  {
    std::scoped_lock const lock{mutex};
    if (!self->greeted && method != "hello") {
      refused = refuse(who, id, "bad_request", "hello comes first", log);
      greet_first = true;
    }
  }
  if (greet_first) {
    write_answer(refused); // the line goes outside the manager mutex
    return;
  }
  if (method == "hello") {
    do_hello(client, who, id, params, log);
    return;
  }
  dispatch(client, who, id, method, params, log);
}

// One method of the protocol; anything else is bad_request.
void DeviceManager::Impl::dispatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                   std::string const &method, nlohmann::json const &params, RequestLog const &log) {
  if (method == "devices.discover") {
    do_discover(who, id, log);
    return;
  }
  if (method == "devices.list") {
    do_list(who, id, log);
    return;
  }
  if (method == "device.open") {
    auto const address = params.find("address");
    if (address == params.end() || !address->is_string()) {
      reply_error(who, id, "bad_request", "there is no address", "", log);
      return;
    }
    do_open(who, id, address->get<std::string>(), log);
    return;
  }
  if (method == "operation.cancel") {
    do_cancel(who, id, params, log);
    return;
  }
  auto const device = params.find("device");
  if (device == params.end() || !device->is_string()) {
    reply_error(who, id, "bad_request", "there is no device", "", log);
    return;
  }
  std::string const device_id = device->get<std::string>();
  if (method == "device.close") {
    do_close(who, id, device_id, log);
    return;
  }
  if (method == "device.watch") {
    do_watch(client, who, id, device_id, params, log);
    return;
  }
  if (method == "device.unwatch") {
    do_unwatch(client, who, id, device_id, log);
    return;
  }
  if (method == "device.take_control") {
    do_take_control(client, who, id, device_id, log);
    return;
  }
  if (method == "device.release_control") {
    do_release_control(client, who, id, device_id, log);
    return;
  }
  if (method == "device.read") {
    do_read(who, id, device_id, params, log);
    return;
  }
  if (method == "device.write") {
    do_write(who, id, device_id, params, log);
    return;
  }
  if (method == "measure.set" || method == "measure.reset" || method == "measure.store" || method == "measure.clear" ||
      method == "measure.save" || method == "measure.load" || method == "measure.limit.import" ||
      method == "measure.limit.export" || method == "measure.ripple.import" || method == "measure.ripple.export" ||
      method == "measure.transducer.import" || method == "measure.transducer.export" ||
      method == "measure.fixture.import" || method == "measure.extension.auto") {
    do_measure(client, who, id, method, device_id, params, log);
    return;
  }
  if (method == "calibration.detect" || method == "calibration.run" || method == "calibration.clear" ||
      method == "calibration.save" || method == "calibration.load") {
    do_calibration(client, who, id, method, device_id, params, log);
    return;
  }
  if (method == "device.run") {
    do_run(client, who, id, device_id, params, log);
    return;
  }
  reply_error(who, id, "bad_request", "there is no method " + method, "", log);
}

// hello: the first request of a connection; it answers with the client id, the protocol and the loaded plugins.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and params are different protocol fields; a wrapper type adds noise
void DeviceManager::Impl::do_hello(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                   nlohmann::json const &params, RequestLog const &log) {
  if (auto const protocol = params.find("protocol"); protocol != params.end()) {
    if (!protocol->is_number_integer() || protocol->get<int>() != 1) {
      reply_error(who, id, "unsupported", "this server speaks protocol 1", "", log);
      return;
    }
  }
  {
    std::scoped_lock const lock{mutex};
    if (auto const found = clients.find(client); found != clients.end()) {
      found->second->greeted = true;
    }
  }
  nlohmann::json names = nlohmann::json::array();
  for (std::string const &name : plugin_order) {
    names.push_back(name);
  }
  reply(who, id, nlohmann::json{{"server", std::string("rfbench ") + RFBENCH_VERSION},
                                {"protocol", 1},
                                {"client", client},
                                {"plugins", std::move(names)}},
          log);
}

// A client that went away: out of every watcher set, its control released, its queue closed.
void DeviceManager::Impl::disconnect(ClientId const &client) {
  std::shared_ptr<Client> self;
  std::vector<std::string> released;
  {
    std::scoped_lock const lock{mutex};
    auto const found = clients.find(client);
    if (found == clients.end()) {
      return;
    }
    self = found->second;
    clients.erase(found);
    for (auto &[device_id, entry] : devices) {
      if (entry->watchers.erase(client) > 0) {
        entry->runner->unwatch();
      }
      drop_measures(*entry, client);
      if (entry->calibrating != nullptr && entry->calibrating->client == client) {
        entry->calibrating->cancel();
      }
      if (entry->controller.has_value() && *entry->controller == client) {
        entry->controller.reset();
        push_to_watchers(*entry, event("device.control", {{"device", device_id}, {"controller", nullptr}}));
        released.push_back("control of " + entry->id + " released by " + client);
      }
    }
  }
  for (std::string const &line : released) {
    logging::server_log(device::Level::info, line); // outside the manager mutex
  }
  self->queue->close(); // the client's sender ends with it
}

DeviceManager::DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured,
                             device::WatchdogTiming watchdog, PluginHosting const &hosting)
  : impl(std::make_unique<Impl>(std::move(plugin_dirs), std::move(configured), watchdog, hosting)) {}

DeviceManager::~DeviceManager() = default;

std::vector<std::string> DeviceManager::plugins() const { return impl->plugins(); }

ClientId DeviceManager::connect() { return impl->connect(); }

std::shared_ptr<SendQueue> DeviceManager::queue(ClientId const &client) { return impl->queue(client); }

void DeviceManager::request(ClientId const &client, nlohmann::json const &message) { impl->request(client, message); }

void DeviceManager::disconnect(ClientId const &client) { impl->disconnect(client); }

} // namespace rfbench::server