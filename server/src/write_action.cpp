// The requests that reach the device: device.read, device.write, device.run and operation.cancel. The controller's
// reads, writes, actions and cancels are enqueued on the runner under the manager mutex; their done callbacks build the
// answer and put it in the client's queue.

#include <algorithm>
#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

#include "rfbench/device/helpers.hpp"

namespace rfbench::server {
namespace {

// One argument of one action of a schema, or null.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the action comes before its argument, as in the request
device::Parameter const *find_argument(device::Schema const &schema, std::string const &action, std::string const &id) {
  auto const held = std::ranges::find_if(schema.actions, [&](device::Action const &one) { return one.id == action; });
  if(held == schema.actions.end()) {
    return nullptr;
  }
  return device::find_parameter(held->arguments, id);
}

// The ids a device.read names; none when it names no list, which reads every value.
std::expected<std::vector<device::Id>, Refusal> ids_of(nlohmann::json const &params) {
  std::vector<device::Id> ids;
  if(auto const asked = params.find("ids"); asked != params.end()) {
    if(!asked->is_array()) {
      return refused("bad_request", "ids is not an array");
    }
    for(auto const &item : *asked) {
      if(!item.is_string()) {
        return refused("bad_request", "an entry of ids is not a string");
      }
      ids.push_back(item.get<std::string>());
    }
  }
  return ids;
}

// One requested change: either a result the manager answers itself or the place of the device's result.
struct WriteSlot {
  std::string id;
  std::optional<nlohmann::json> rejected;
};

// The changes of a device.write: every entry's place in the results, and what the device is asked.
struct WriteRequest {
  std::vector<WriteSlot> slots;
  device::Values changes;
};

nlohmann::json rejected_result(std::string const &id, std::string message) {
  return nlohmann::json{{"id", id}, {"outcome", "rejected"}, {"value", nullptr}, {"message", std::move(message)}};
}

std::expected<WriteRequest, Refusal> parse_changes(device::Schema const &schema, nlohmann::json const &params) {
  auto const asked = params.find("changes");
  if(asked == params.end() || !asked->is_array()) {
    return refused("bad_request", "changes is not an array");
  }
  WriteRequest request;
  for(auto const &change : *asked) {
    if(!change.is_array() || change.size() != 2 || !change[0].is_string()) {
      return refused("bad_request", "a change is not an [id, value] pair");
    }
    std::string const id = change[0].get<std::string>();
    auto const reject = [&](std::string message) {
      request.slots.push_back(WriteSlot{.id = id, .rejected = rejected_result(id, std::move(message))});
    };
    device::Parameter const *const parameter = device::find_parameter(schema.parameters, id);
    if(parameter == nullptr) {
      reject("not a parameter of this device");
      continue;
    }
    if(parameter->access == device::Access::read) {
      reject("read-only");
      continue;
    }
    auto value = device::value_from_json(change[1], parameter->type);
    if(!value) {
      reject(value.error().message);
      continue;
    }
    request.slots.push_back(WriteSlot{.id = id, .rejected = std::nullopt});
    request.changes.emplace_back(id, std::move(*value));
  }
  return request;
}

// The results of a write in the order of the request; `applied` are the device's, for the slots without one of their own.
nlohmann::json write_results(std::vector<WriteSlot> const &slots, std::vector<device::WriteResult> const &applied) {
  nlohmann::json results = nlohmann::json::array();
  std::size_t next = 0;
  for(auto const &slot : slots) {
    if(slot.rejected.has_value()) {
      results.push_back(*slot.rejected);
    } else if(next >= applied.size()) { // a plugin that reports fewer results than it was asked for
      results.push_back(rejected_result(slot.id, "the device reported no result"));
    } else {
      device::WriteResult const &result = applied[next++];
      results.push_back(nlohmann::json{{"id", result.id},
                                       {"outcome", device::outcome_name(result.outcome)},
                                       {"value", device::to_json(result.value)},
                                       {"message", result.message}});
    }
  }
  return results;
}

// The arguments of a device.run by the action's declared types; one it does not declare converts by its JSON type.
std::expected<device::Values, device::Error> parse_arguments(device::Schema const &schema, std::string const &action, nlohmann::json const &asked) {
  device::Values arguments;
  for(auto const &[argument, value] : asked.items()) {
    device::Parameter const *const parameter = find_argument(schema, action, argument);
    auto converted = parameter != nullptr ? device::value_from_json(value, parameter->type) : device::value_from_json(value);
    if(!converted) {
      return std::unexpected(converted.error());
    }
    arguments.emplace_back(argument, std::move(*converted));
  }
  return arguments;
}

} // namespace

// device.read: the controller's reads and every refresh read the device; the others are answered from the cache.
void DeviceManager::Impl::do_read(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                  nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      auto const &entry = *found;
      auto ids = ids_of(params);
      if(!ids.has_value()) {
        return refuse(who, id, ids.error(), log);
      }
      bool const refresh = params.contains("refresh") && params["refresh"].is_boolean() && params["refresh"].get<bool>();
      auto const caller = who.lock();
      if(!refresh && (caller == nullptr || entry->controller != caller->id)) {
        device::Values cached;
        for(auto const &[vid, value] : entry->cache.values) {
          if(ids->empty() || std::ranges::find(*ids, vid) != ids->end()) {
            cached.emplace_back(vid, value);
          }
        }
        return answer(who, id, nlohmann::json{{"values", device::to_json(cached)}}, log);
      }
      entry->runner->read(std::move(*ids), [this, who, id, entry, log](device::Result<device::Values> result) {
        answer_read(*entry, who, id, std::move(result), log);
      });
      return {};
    }();
  }
  write_answer(answered);
}

// A device's answer to a read: the cache takes the values and the watchers hear the ones that differ.
void DeviceManager::Impl::answer_read(DeviceEntry &entry, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                      device::Result<device::Values> result, RequestLog const &log) {
  if(!result) {
    reply_error(who, id, std::string{device::enum_name(result.error().code)}, result.error().message, result.error().id, log);
    return;
  }
  nlohmann::json differing = nlohmann::json::object();
  {
    std::scoped_lock const lock{mutex};
    // Compared with the cache as it was, after labelling: the plugin's raw calibration.active is no news.
    device::Values const before = entry.cache.values;
    merge_values(entry.cache, *result, entry.cache.settings_sequence);
    label_calibration(entry, *result);
    check_manual(entry);
    for(auto const &[vid, value] : *result) {
      auto const held = std::ranges::find_if(before, [&](auto const &item) { return item.first == vid; });
      if(held == before.end() || device::to_json(held->second) != device::to_json(value)) {
        differing[vid] = device::to_json(value);
      }
    }
    if(!differing.empty()) {
      push_to_watchers(entry, event("device.values",
                                    {{"device", entry.id}, {"values", std::move(differing)}, {"settings_sequence", entry.cache.settings_sequence}}));
    }
  }
  reply(who, id, nlohmann::json{{"values", device::to_json(*result)}}, log);
}

void DeviceManager::Impl::do_write(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                   nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  std::string write_line; // the debug line of a write the manager answers itself
  {
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const found = find_entry(device_id, who, Need::use);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      auto const &entry = *found;
      auto request = parse_changes(entry->cache.schema, params);
      if(!request.has_value()) {
        return refuse(who, id, request.error(), log);
      }
      if(entry->manual != nullptr) { // the sweeps taken so far would not fit the new setting
        auto const held = std::ranges::find_if(request->changes, [&](auto const &change) {
          return std::ranges::contains(entry->manual->held, change.first, &std::pair<device::Id, device::Value>::first);
        });
        if(held != request->changes.end()) {
          return refuse(who, id, "busy", held->first + " is held by the manual calibration; finish or cancel it first", log);
        }
      }
      nlohmann::json const asked = device::to_json(request->changes);
      if(request->changes.empty()) { // every entry was refused: the device is not called
        nlohmann::json results = write_results(request->slots, {});
        write_line = "write " + entry->id + " " + asked.dump() + " -> " + results.dump();
        return answer(who, id,
                      nlohmann::json{{"results", std::move(results)},
                                     {"changed", nlohmann::json::object()},
                                     {"settings_sequence", entry->cache.settings_sequence}},
                      log);
      }
      entry->runner->write(std::move(request->changes), [who, id, entry, slots = std::move(request->slots), asked,
                                                         log](device::Result<device::WriteReport> result) {
        if(!result) {
          reply_error(who, id, std::string{device::enum_name(result.error().code)}, result.error().message, result.error().id, log);
          return;
        }
        nlohmann::json results = write_results(slots, result->results);
        logging::server_log(device::Level::debug, "write " + entry->id + " " + asked.dump() + " -> " + results.dump());
        reply(who, id,
              nlohmann::json{
                  {"results", std::move(results)}, {"changed", device::to_json(result->changed)}, {"settings_sequence", result->settings_sequence}},
              log);
      });
      return {};
    }();
  }
  if(!write_line.empty()) {
    logging::server_log(device::Level::debug, write_line); // outside the manager mutex
  }
  write_answer(answered);
}

// device.run: the manager gives the action an oN and records it, so that its progress and its done reach that client.
void DeviceManager::Impl::do_run(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                 nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const found = find_entry(device_id, who, Need::use);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry const &entry = **found;
      auto const action = params.find("action");
      if(action == params.end() || !action->is_string()) {
        return refuse(who, id, "bad_request", "there is no action", log);
      }
      std::string const name = action->get<std::string>();
      device::Values arguments;
      if(auto const asked = params.find("arguments"); asked != params.end()) {
        if(!asked->is_object()) {
          return refuse(who, id, "bad_request", "arguments is not an object", log);
        }
        auto parsed = parse_arguments(entry.cache.schema, name, *asked);
        if(!parsed.has_value()) {
          return refuse(who, id, std::string{device::enum_name(parsed.error().code)}, parsed.error().message, log, parsed.error().id);
        }
        arguments = std::move(*parsed);
      }
      auto operation = std::make_shared<Operation>();
      operation->id = "o" + std::to_string(next_operation++);
      operation->client = client;
      operation->device = device_id;
      operation->entry = *found;
      // Recorded before run() under its protocol id, so that a done callback already running finds and erases it.
      operations.emplace(operation->id, operation);
      operation->runner_op = entry.runner->run(name, std::move(arguments), [this, who, operation, log](device::Result<device::Values> result) {
        {
          std::scoped_lock const guard{mutex};
          operations.erase(operation->id);
        }
        if(result) {
          reply_event(who, event("operation.done", {{"operation", operation->id}, {"result", device::to_json(*result)}}));
        } else {
          reply_event(who, event("operation.done", {{"operation", operation->id}, {"error", device::to_json(result.error())}}));
        }
      });
      return answer(who, id, nlohmann::json{{"operation", operation->id}}, log);
    }();
  }
  write_answer(answered); // the answer is queued before the mutex is released
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and params are different protocol fields; a wrapper type adds noise
void DeviceManager::Impl::do_cancel(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const asked = params.find("operation");
      if(asked == params.end() || !asked->is_string()) {
        return refuse(who, id, "bad_request", "there is no operation", log);
      }
      std::string const wanted = asked->get<std::string>();
      auto const listed = operations.find(wanted);
      if(listed == operations.end()) {
        return refuse(who, id, "bad_request", "there is no operation " + wanted, log);
      }
      auto const operation = listed->second;
      if(operation->calibration != nullptr) { // the server's own: only the client that started it
        auto const caller = who.lock();
        if(caller == nullptr || operation->client != caller->id) {
          return refuse(who, id, "not_controller", "the calibration was started by " + operation->client, log);
        }
        operation->calibration->cancel();
        return answer(who, id, nlohmann::json::object(), log);
      }
      // Another entry of the same id is a reopened device, which does not run the operation.
      if(auto const open = find_entry(operation->device); !open.has_value() || *open != operation->entry.lock()) {
        return refuse(who, id, "no_such_device", "there is no device " + operation->device, log);
      }
      auto const found = find_entry(operation->device, who, Need::controller);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      (*found)->runner->cancel(operation->runner_op);
      return answer(who, id, nlohmann::json::object(), log);
    }();
  }
  write_answer(answered);
}

} // namespace rfbench::server
