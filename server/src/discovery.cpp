#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "calibration_internal.hpp"
#include "jobs_internal.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {

// The plugin (the address up to its first ':'), then the label, then the address.
auto listing_key(std::string const &address, std::string const &label) {
  return std::make_tuple(address.substr(0, address.find(':')), label, address);
}

void log_failed(std::string_view plugin, std::string_view what) {
  logging::server_log(device::Level::warning, std::string{plugin} + ": discovery failed: " + std::string{what});
}

} // namespace

// One task per driver on the worker pool, one shared deadline. `local`: without the plugin that lists other servers' devices,
// so that servers which find each other do not ask each other round and round.
void DeviceManager::Impl::do_discover(MethodCall const &call) {
  auto const local = call.params.find("local");
  pool.post([this, caller = call.caller, local_only = local != call.params.end() && *local == true] { discover_round(caller, local_only); });
}

device::DiscoveryContext DeviceManager::Impl::discovery_context(std::vector<std::string> configured_addresses) {
  std::vector<std::string> open_addresses;
  {
    device::Lock const lock{mutex};
    for(auto const &[address, held] : by_address) {
      if(auto const entry = held.lock(); entry != nullptr && !entry->closing) {
        open_addresses.push_back(address);
      }
    }
  }
  device::DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports();
  context.usb = transport::list_usb_devices();
  context.configured = std::move(configured_addresses);
  context.open = std::move(open_addresses);
  context.deadline = clock.now() + discover_deadline;
  return context;
}

// Asks the plugin's own discovery over that address. An address it does not list stays without serial.
void DeviceManager::Impl::probe_serial(std::string const &address, std::shared_ptr<device::PluginLibrary> const &library) {
  std::vector<std::string> addresses = configured;
  addresses.push_back(address);
  device::DiscoveryContext const context = discovery_context(std::move(addresses));
  std::vector<device::Found> result;
  try {
    result = library->driver().discover(context);
  } catch(std::exception const &error) { // the address stays without serial
    log_failed(library->driver().name(), error.what());
  } catch(...) {
    log_failed(library->driver().name(), "an exception without a text");
  }
  device::Lock const lock{mutex};
  for(auto &item : result) {
    discovered[item.address] = std::move(item);
  }
  probed.insert(address);
}

void DeviceManager::Impl::discover_round(Caller const &caller, bool local) {
  device::DiscoveryContext const context = discovery_context(configured);

  auto const found = std::make_shared<std::vector<device::Found>>();
  auto const found_mutex = std::make_shared<device::Mutex>();
  auto libraries = loaded_plugins;
  if(local) {
    libraries.erase("remote");
  }
  auto const remaining = std::make_shared<std::atomic<std::size_t>>(libraries.size());
  if(libraries.empty()) {
    finish_discover(caller, found);
    return;
  }
  for(auto const &[name, library] : libraries) {
    pool.post([this, caller, context, library, found, found_mutex, remaining] {
      try {
        auto const result = library->driver().discover(context);
        device::Lock const lock{*found_mutex};
        found->insert(found->end(), result.begin(), result.end());
      } catch(std::exception const &error) { // its devices are unlisted; the round still answers
        log_failed(library->driver().name(), error.what());
      } catch(...) {
        log_failed(library->driver().name(), "an exception without a text");
      }
      if(--*remaining == 0) {
        finish_discover(caller, found);
      }
    });
  }
}

void DeviceManager::Impl::finish_discover(Caller const &caller, std::shared_ptr<std::vector<device::Found>> const &found) {
  nlohmann::json devices = nlohmann::json::array();
  std::ranges::sort(*found, [](device::Found const &left, device::Found const &right) {
    return listing_key(left.address, left.label) < listing_key(right.address, right.label);
  });
  {
    device::Lock const lock{mutex};
    for(auto const &item : *found) {
      discovered[item.address] = item; // a later round overwrites an address; the others stay
      nlohmann::json listed{{"address", item.address}, {"label", item.label}, {"serial", item.serial}, {"in_use", item.in_use}};
      auto const held = by_address.find(item.address);
      auto const entry = held != by_address.end() ? held->second.lock() : nullptr;
      listed["open"] = entry != nullptr && !entry->closing;
      if(!item.role.empty()) {
        listed["role"] = item.role;
      }
      devices.push_back(std::move(listed));
    }
  }
  reply(caller, nlohmann::json{{"devices", std::move(devices)}});
}

device::Found const *DeviceManager::Impl::discovered_of(std::string const &address) {
  auto const found = discovered.find(address);
  return found == discovered.end() ? nullptr : &found->second;
}

// Without an open that has not answered yet.
void DeviceManager::Impl::do_list(MethodCall const &call) {
  nlohmann::json listed = nlohmann::json::array();
  {
    device::Lock const lock{mutex};
    for(auto const &[device_id, entry] : devices) {
      if(!entry->ready()) {
        continue;
      }
      nlohmann::json item{{"device", device_id}, {"address", entry->address}, {"label", entry->label}, {"serial", entry->serial}};
      if(Ecal::of(entry->cache.schema).has_value()) {
        item["role"] = "calibration_module";
      }
      // For a page that lists devices without becoming a user of them.
      item["plots"] = std::ranges::any_of(entry->cache.schema.streams, [](device::Stream const &stream) {
        return stream.kind == device::StreamKind::trace || (stream.kind == device::StreamKind::reading && !stream.channels.empty());
      });
      if(generates(entry->cache.schema)) {
        item["generator"] = true;
      }
      listed.push_back(std::move(item));
    }
  }
  // Sorted like the discovery list, so the order does not follow the ids' text order.
  // NOLINTNEXTLINE(modernize-use-ranges,boost-use-ranges): nlohmann::json is not a std::ranges random-access range
  std::sort(listed.begin(), listed.end(), [](nlohmann::json const &left, nlohmann::json const &right) {
    return listing_key(left["address"].get<std::string>(), left["label"].get<std::string>()) <
           listing_key(right["address"].get<std::string>(), right["label"].get<std::string>());
  });
  reply(call.caller, nlohmann::json{{"devices", std::move(listed)}});
}

} // namespace rfbench::server
