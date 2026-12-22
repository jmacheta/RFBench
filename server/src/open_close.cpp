// Open, close and control: device.open creates the entry and runs Driver::open on the worker pool under one mutex per
// driver, device.close takes the entry out and closes the runner on the pool, control is taken and released, and a
// device that closed itself is removed and answered.

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {

// A device.log: to the watchers of the entry that logs and, while its open runs, to the client that asked to open.
void DeviceManager::Impl::send_log(std::shared_ptr<DeviceEntry> const &entry, std::string level, std::string message,
                                   std::optional<std::weak_ptr<Client>> const &opening) {
  if (entry == nullptr) {
    return;
  }
  std::scoped_lock const lock{mutex};
  nlohmann::json const text = event("device.log", {{"device", entry->id}, {"level", std::move(level)}, {"message", std::move(message)}});
  push_to_watchers(*entry, text);
  if (opening) {
    if (auto const client = opening->lock()) {
      client->queue->push_text(text);
    }
  }
}

// A device.opening to every client that asked for this device.
void DeviceManager::Impl::send_opening(std::shared_ptr<DeviceEntry> const &entry, nlohmann::json params,
                                       std::string note) {
  std::scoped_lock const lock{mutex};
  auto const found = devices.find(entry->id);
  if (found == devices.end() || found->second != entry) {
    return;
  }
  params["address"] = entry->address;
  params["note"] = std::move(note);
  nlohmann::json const text = event("device.opening", std::move(params));
  for (auto const &waiter : entry->opening) {
    if (auto const client = waiter.client.lock()) {
      client->queue->push_text(text);
    }
  }
}

// One mutex per plugin, so that the opens of one driver run one at a time.
std::shared_ptr<std::mutex> DeviceManager::Impl::open_mutex(std::string const &plugin) {
  std::scoped_lock const lock{mutex};
  auto const found = open_mutexes.find(plugin);
  if (found != open_mutexes.end()) {
    return found->second;
  }
  auto const created = std::make_shared<std::mutex>();
  open_mutexes.emplace(plugin, created);
  return created;
}

// A second device.open of an address that is open: its id at once, or the waiter of the open still running.
QueuedAnswer DeviceManager::Impl::answer_open(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                              DeviceEntry &entry, RequestLog const &log) {
  auto const client = who.lock();
  if (client == nullptr) {
    return {};
  }
  if (entry.ready()) {
    return queue_answer(client->queue, client->id, id, nlohmann::json{{"device", entry.id}}, log);
  }
  entry.opening.push_back(OpenWaiter{.id = id, .client = who, .log = log}); // answered with that open's result
  return {};
}

/**
 * The id a device that opens gets: the plugin and the discovery entry's serial, every character outside [A-Za-z0-9_-]
 * of the serial as '-', or, when the serial is empty, the id the address got before or a per-plugin counter from 1; an
 * id another device of the table holds gets _2, _3. The manager mutex must be held.
 *
 * @param plugin the driver's name
 * @param serial the device's serial, empty when discovery gave none
 * @param address the address that opens, whose id a device without serial gets again
 *
 * @return the id, free in the table (a device that closed itself does not hold its id)
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): plugin, serial and address are the parts of the id; wrapper types add noise
std::string DeviceManager::Impl::next_device_id(std::string const &plugin, std::string const &serial,
                                                std::string const &address) {
  auto const taken = [this](std::string const &id) {
    auto const found = devices.find(id);
    return found != devices.end() && !found->second->dead;
  };
  if (serial.empty()) {
    if (auto const known = address_ids.find(address); known != address_ids.end() && !taken(known->second)) {
      return known->second;
    }
    std::uint64_t &counter = device_counters[plugin];
    std::string id = plugin + "_" + std::to_string(++counter);
    while (taken(id)) {
      id = plugin + "_" + std::to_string(++counter);
    }
    address_ids[address] = id;
    return id;
  }
  std::string cleaned;
  cleaned.reserve(serial.size());
  for (char const character : serial) {
    cleaned += ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                    (character >= '0' && character <= '9') || character == '_' || character == '-')
                   ? character
                   : '-';
  }
  std::string base = plugin;
  base += '_';
  base += cleaned;
  std::string id = base;
  for (std::uint64_t suffix = 2; taken(id); ++suffix) {
    id = base;
    id += '_';
    id += std::to_string(suffix);
  }
  return id;
}

// The entry of an open that begins: the table takes it, and the request waits for its result.
std::shared_ptr<DeviceManager::Impl::DeviceEntry> DeviceManager::Impl::start_open(
    std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address,
    std::shared_ptr<device::PluginLibrary> const &library, std::string const &plugin, RequestLog const &log) {
  auto entry = std::make_shared<DeviceEntry>();
  entry->address = address;
  entry->plugin = plugin;
  entry->library = library;
  if (device::Found const *const found = discovered_of(address)) {
    entry->label = found->label;
    entry->serial = found->serial;
  }
  entry->id = next_device_id(plugin, entry->serial, address);
  entry->events = std::make_shared<DeviceEvents>(*this, *entry);
  devices.insert_or_assign(entry->id, entry);
  by_address.emplace(address, entry);
  entry->opening.push_back(OpenWaiter{.id = id, .client = who, .log = log});
  return entry;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive device.open handler; extracting it risks changing the message order
void DeviceManager::Impl::do_open(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                  std::string const &address, RequestLog const &log) {
  auto const parsed = device::parse_address(address);
  if (!parsed) {
    reply_error(who, id, std::string{device::enum_name(parsed.error().code)}, parsed.error().message, parsed.error().id, log);
    return;
  }
  std::shared_ptr<DeviceEntry> entry;
  QueuedAnswer answered;
  std::shared_ptr<device::PluginLibrary> probe; // set when the serial of the address must be asked of the plugin first
  bool handled = false; // the request is answered, or recorded as the waiter of an open still running
  auto const retry = [this, who, id, address, log] { do_open(who, id, address, log); };
  {
    std::scoped_lock const lock{mutex};
    auto const found_library = loaded_plugins.find(parsed->plugin);
    if (found_library == loaded_plugins.end()) {
      answered = refuse(who, id, "invalid_argument", "there is no plugin named " + parsed->plugin, log);
    } else {
      auto const held = by_address.find(address);
      if (held != by_address.end()) {
        auto const open = held->second.lock();
        if (open != nullptr && open->closing) {
          open->after_close.emplace_back(retry); // the open runs once the old runner has closed and device.closed is out
          handled = true;
        } else if (open != nullptr && !open->dead) {
          answered = answer_open(who, id, *open, log);
          handled = true;
        } else {
          by_address.erase(held); // the device that held the address is gone
        }
      }
      if (!handled && who.lock() != nullptr && discovered_of(address) == nullptr && !probed.contains(address)) {
        probe = found_library->second;
        handled = true;
      }
      if (!handled && who.lock() != nullptr) {
        // One device reachable at two addresses answers with the open one's id.
        std::string const serial = discovered_of(address) != nullptr ? discovered_of(address)->serial : std::string{};
        if (!serial.empty()) {
          for (auto const &[device_id, open] : devices) {
            if (open->dead) {
              continue;
            }
            std::string const open_serial =
                open->serial.empty() && discovered_of(open->address) != nullptr ? discovered_of(open->address)->serial
                                                                                 : open->serial;
            if (open->plugin == parsed->plugin && open_serial == serial) {
              if (open->closing) {
                open->after_close.emplace_back(retry);
              } else {
                answered = answer_open(who, id, *open, log);
              }
              handled = true;
              break;
            }
          }
        }
        if (!handled) {
          entry = start_open(who, id, address, found_library->second, parsed->plugin, log);
        }
      }
    }
  }
  write_answer(answered);
  if (probe != nullptr) {
    post([this, address, probe, retry] {
      probe_serial(address, probe);
      retry();
    });
  }
  if (entry != nullptr) {
    post([this, entry] { run_open(entry); });
  }
}

// The worker task of one open: Driver::open under the plugin's mutex, then the runner.
void DeviceManager::Impl::run_open(std::shared_ptr<DeviceEntry> const &entry) {
  std::shared_ptr<std::mutex> const guard = open_mutex(entry->plugin);
  std::scoped_lock const opened{*guard};
  std::weak_ptr<Client> opening_client;
  {
    std::scoped_lock const lock{mutex};
    if (!entry->opening.empty()) {
      opening_client = entry->opening.front().client;
    }
  }
  auto host = std::make_unique<PluginHost>(*this, entry, entry->plugin, std::move(opening_client));
  OpenProgress progress{*this, entry};
  device::Result<std::unique_ptr<device::Device>> device;
  try {
    device = entry->library->driver().open(entry->address, *host, progress);
  } catch (std::exception const &e) {
    device = std::unexpected(device::Error{.code = device::Code::device_error, .message = e.what(), .id = std::string{}});
  } catch (...) {
    device =
        std::unexpected(device::Error{.code = device::Code::device_error, .message = "the plugin threw while opening", .id = std::string{}});
  }
  host->open_finished();
  if (!device) {
    fail_open(entry, device.error());
    return;
  }
  {
    std::scoped_lock const lock{mutex};
    entry->runner = std::make_shared<device::DeviceRunner>(entry->library, std::move(*device), std::move(host),
                                                           *entry->events, clock, watchdog);
  }
}

// Takes an entry that never came up out of the table and answers everyone who asked with the error.
void DeviceManager::Impl::fail_open(std::shared_ptr<DeviceEntry> const &entry, device::Error const &error) {
  std::vector<OpenWaiter> waiters;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(entry->id);
    if (found != devices.end() && found->second == entry) {
      devices.erase(found);
      by_address.erase(entry->address);
      waiters.swap(entry->opening);
    }
  }
  for (auto const &waiter : waiters) {
    reply_error(waiter.client, waiter.id, std::string{device::enum_name(error.code)}, error.message, error.id, waiter.log);
  }
}

// device.close: the closer is answered at once; the entry keeps its id and address until the runner has closed on the
// worker pool, and an open of that device waits for it (finish_close).
void DeviceManager::Impl::do_close(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                   std::string const &device_id, RequestLog const &log) {
  std::shared_ptr<DeviceEntry> entry;
  std::string closed;
  bool closes = false;
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    entry = found == devices.end() || !found->second->ready() ? nullptr : found->second;
    auto const caller = who.lock();
    if (entry == nullptr) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else if (entry->controller.has_value() && (caller == nullptr || *entry->controller != caller->id)) {
      answered = refuse(who, id, "not_controller", "the device is controlled by " + *entry->controller, log);
    } else if (entry->calibrating != nullptr) {
      answered = refuse(who, id, "busy", device_id + " is in use by a calibration", log);
    } else {
      closed = "closed " + entry->id + " " + entry->address + " " + entry->label;
      answered = caller != nullptr ? queue_answer(caller->queue, caller->id, id, nlohmann::json::object(), log)
                                   : QueuedAnswer{};
      entry->closing = true;
      closes = true;
    }
  }
  if (!closed.empty()) {
    logging::server_log(device::Level::info, closed);
  }
  write_answer(answered);
  if (closes) {
    // The task holds the entry until close() has returned, so the runner cannot outlive it. The pool is still running
    // here: shutdown stops accepting and civetweb before ~DeviceManager stops the pool.
    post([this, entry] {
      if (entry->runner != nullptr) {
        entry->runner->close(); // sends device.closed to the watchers
        entry->spectra.clear(); // no frame comes any more; joined without the mutex
      }
      finish_close(entry);
    });
  }
}

// The runner of a closed entry is done: the entry leaves the table, and the opens that waited for it run.
void DeviceManager::Impl::finish_close(std::shared_ptr<DeviceEntry> const &entry) {
  std::vector<std::function<void()>> waiting;
  {
    std::scoped_lock const lock{mutex};
    if (auto const found = devices.find(entry->id); found != devices.end() && found->second == entry) {
      devices.erase(found);
    }
    if (auto const address = by_address.find(entry->address);
        address != by_address.end() && address->second.lock() == entry) {
      by_address.erase(address);
    }
    waiting.swap(entry->after_close);
  }
  for (auto const &open : waiting) {
    open();
  }
}

void DeviceManager::Impl::do_take_control(ClientId const &client, std::weak_ptr<Client> const &who,
                                          nlohmann::json const &id, std::string const &device_id,
                                          RequestLog const &log) {
  QueuedAnswer answered;
  std::string note;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      if (clients.contains(client)) {
        if (entry.controller.has_value() && *entry.controller != client) {
          answered = refuse(who, id, "busy", "the device is controlled by " + *entry.controller, log);
        } else {
          entry.controller = client;
          answered = queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
          push_to_watchers(entry, event("device.control", {{"device", device_id}, {"controller", client}}));
          note = "control of " + entry.id + " taken by " + client;
        }
      }
    }
  }
  if (!note.empty()) {
    logging::server_log(device::Level::info, note);
  }
  write_answer(answered);
}

void DeviceManager::Impl::do_release_control(ClientId const &client, std::weak_ptr<Client> const &who,
                                             nlohmann::json const &id, std::string const &device_id,
                                             RequestLog const &log) {
  QueuedAnswer answered;
  std::string note;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      if (entry.controller.has_value() && *entry.controller != client) {
        answered = refuse(who, id, "not_controller", "the device is controlled by " + *entry.controller, log);
      } else if (entry.calibrating != nullptr) {
        answered = refuse(who, id, "busy", device_id + " is in use by a calibration", log);
      } else {
        entry.controller.reset();
        answered = queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
        push_to_watchers(entry, event("device.control", {{"device", device_id}, {"controller", nullptr}}));
        note = "control of " + entry.id + " released";
      }
    }
  }
  if (!note.empty()) {
    logging::server_log(device::Level::info, note);
  }
  write_answer(answered);
}

// The device closed itself: the watchers hear it, everyone who asked to open is answered with the error, and a worker
// takes the entry out and closes the runner.
void DeviceManager::Impl::on_closed(DeviceEntry &entry, std::optional<device::Error> reason) {
  std::vector<OpenWaiter> waiters;
  std::shared_ptr<DeviceEntry> held;
  std::string closed;
  bool closing = false; // device.close is closing it, and finish_close takes it out
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(entry.id);
    if (found != devices.end() && found->second.get() == &entry) {
      held = found->second;
    }
    entry.dead = true;
    if (entry.calibrating != nullptr) {
      entry.calibrating->lose(entry.id);
    }
    closing = entry.closing;
    // A close on request carries no error: the protocol sends `"reason": null` there, so the null is spelled out.
    push_to_watchers(entry, event("device.closed",
                                  {{"device", entry.id},
                                   {"reason", reason.has_value() ? device::to_json(*reason) : nlohmann::json(nullptr)}}));
    if (reason.has_value()) {
      closed = "closed " + entry.id + " " + entry.address + " " + entry.label + ": " + std::string{device::enum_name(reason->code)} + ": " +
               reason->message;
      waiters.swap(entry.opening);
    }
  }
  if (!closed.empty()) {
    logging::server_log(device::Level::warning, closed);
  }
  if (reason.has_value()) {
    for (auto const &waiter : waiters) {
      reply_error(waiter.client, waiter.id, std::string{device::enum_name(reason->code)}, reason->message, reason->id,
                  waiter.log);
    }
  }
  if (reason.has_value() && held != nullptr && !closing) {
    post([this, held] {
      {
        std::scoped_lock const lock{mutex};
        // A reopen may have taken the id and the address over already; only this entry's own rows go.
        if (auto const found = devices.find(held->id); found != devices.end() && found->second == held) {
          devices.erase(found);
        }
        if (auto const address = by_address.find(held->address);
            address != by_address.end() && address->second.lock() == held) {
          by_address.erase(address);
        }
      }
      // The task holds the entry until close() has returned.
      if (held->runner != nullptr) {
        held->runner->close();
        held->spectra.clear();
      }
    });
  }
}

} // namespace rfbench::server