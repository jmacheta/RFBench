// Discovery and the device list (doc/server.md#discovery): devices.discover runs one task per driver on the worker pool
// with one shared deadline, and the list a client sees is sorted by plugin, then label, then address; devices.list lists
// the open devices the same way.

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {

// devices.discover runs on the worker pool: one task per driver, one shared deadline, and the answer when the last one
// is back.
void DeviceManager::Impl::do_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log) {
  post([this, who, id, log] { discover_round(who, id, log); });
}

void DeviceManager::Impl::discover_round(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                         RequestLog const &log) {
  std::vector<std::string> open_addresses;
  {
    std::scoped_lock const lock{mutex};
    for (auto const &[address, held] : by_address) {
      if (!held.expired()) {
        open_addresses.push_back(address);
      }
    }
  }
  device::DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports();
  context.usb = transport::list_usb_devices();
  context.configured = configured;
  context.open = std::move(open_addresses);
  context.deadline = clock.now() + discover_deadline;

  auto const found = std::make_shared<std::vector<device::Found>>();
  auto const found_mutex = std::make_shared<std::mutex>();
  auto const remaining = std::make_shared<std::atomic<std::size_t>>(loaded_plugins.size());
  if (loaded_plugins.empty()) {
    finish_discover(who, id, found, log);
    return;
  }
  for (auto const &[name, library] : loaded_plugins) {
    post([this, who, id, context, library, found, found_mutex, remaining, log] {
      try {
        auto const result = library->driver().discover(context);
        std::scoped_lock const lock{*found_mutex};
        found->insert(found->end(), result.begin(), result.end());
      } catch (...) { // NOLINT(bugprone-empty-catch): a driver that throws leaves its devices unlisted; the round still answers
      }
      if (--*remaining == 0) {
        finish_discover(who, id, found, log);
      }
    });
  }
}

// The sort key of a listed device: the plugin (the address up to its first ':'), then the label, then the address.
auto DeviceManager::Impl::listing_key(std::string const &address, std::string const &label) {
  return std::make_tuple(address.substr(0, address.find(':')), label, address);
}

void DeviceManager::Impl::finish_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                          std::shared_ptr<std::vector<device::Found>> const &found,
                                          RequestLog const &log) {
  nlohmann::json devices = nlohmann::json::array();
  // The drivers answer in the order their tasks finish; the list a client sees is sorted (doc/protocol.md).
  std::ranges::sort(*found, [](device::Found const &left, device::Found const &right) {
    return listing_key(left.address, left.label) < listing_key(right.address, right.label);
  });
  {
    std::scoped_lock const lock{mutex};
    std::map<std::string, device::Found> round;
    for (auto const &item : *found) {
      round[item.address] = item;
      nlohmann::json listed{{"address", item.address}, {"label", item.label}, {"serial", item.serial}, {"in_use", item.in_use}};
      auto const held = by_address.find(item.address);
      listed["open"] = held != by_address.end() && !held->second.expired();
      devices.push_back(std::move(listed));
    }
    discovered = std::move(round); // what the last round found is what the manager remembers
  }
  reply(who, id, nlohmann::json{{"devices", std::move(devices)}}, log);
}

// What the last discovery said about an address; the mutex must be held.
device::Found const *DeviceManager::Impl::discovered_of(std::string const &address) {
  auto const found = discovered.find(address);
  return found == discovered.end() ? nullptr : &found->second;
}

// devices.list: the open devices, without an open that has not answered yet.
void DeviceManager::Impl::do_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log) {
  nlohmann::json listed = nlohmann::json::array();
  {
    std::scoped_lock const lock{mutex};
    for (auto const &[device_id, entry] : devices) {
      if (!entry->ready()) {
        continue;
      }
      listed.push_back(nlohmann::json{{"device", device_id},
                                      {"address", entry->address},
                                      {"label", entry->label},
                                      {"serial", entry->serial},
                                      {"controller", entry->controller.has_value() ? nlohmann::json(*entry->controller)
                                                                                  : nlohmann::json{}}});
    }
  }
  // Sorted like the discovery list (doc/protocol.md), so the order does not follow the ids' text order (d10 before d2).
  // NOLINTNEXTLINE(modernize-use-ranges,boost-use-ranges): nlohmann::json is not a std::ranges random-access range
  std::sort(listed.begin(), listed.end(), [](nlohmann::json const &left, nlohmann::json const &right) {
    return listing_key(left["address"].get<std::string>(), left["label"].get<std::string>()) <
           listing_key(right["address"].get<std::string>(), right["label"].get<std::string>());
  });
  reply(who, id, nlohmann::json{{"devices", std::move(listed)}}, log);
}

} // namespace rfbench::server