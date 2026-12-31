// The done callbacks of the runner build the answer and put it in the client's queue.

#include <algorithm>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "job_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::server {
namespace {

// None when it names no list, which reads every value.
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

// Either a result the manager answers itself or the place of the device's result.
struct WriteSlot {
  std::string id;
  std::optional<nlohmann::json> rejected;
};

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
      request.slots.push_back(WriteSlot{.id = id, .rejected = std::make_optional(rejected_result(id, std::move(message)))});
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

// In the order of the request; `applied` are the device's, for the slots without one of their own.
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

// By the action's declared types; an argument it does not declare converts by its JSON type.
std::expected<device::Values, device::Error> parse_arguments(device::Schema const &schema, std::string const &action, nlohmann::json const &asked) {
  auto const held = std::ranges::find(schema.actions, action, &device::Action::id);
  device::Values arguments;
  for(auto const &[argument, value] : asked.items()) {
    device::Parameter const *const parameter = held == schema.actions.end() ? nullptr : device::find_parameter(held->arguments, argument);
    auto converted = parameter != nullptr ? device::value_from_json(value, parameter->type) : device::value_from_json(value);
    if(!converted) {
      return std::unexpected(converted.error());
    }
    arguments.emplace_back(argument, std::move(*converted));
  }
  return arguments;
}

} // namespace

// Answered from the cache unless it asks for a refresh.
QueuedAnswer DeviceManager::Impl::do_read(MethodCall const &call, std::shared_ptr<DeviceEntry> const &entry) {
  auto ids = ids_of(call.params);
  if(!ids.has_value()) {
    return queue_reply(call.caller, std::unexpected(ids.error()));
  }
  nlohmann::json const refresh = call.params.value("refresh", nlohmann::json(false));
  if(!refresh.is_boolean()) {
    return queue_reply(call.caller, refused("bad_request", "refresh is not a boolean"));
  }
  if(!refresh.get<bool>()) {
    device::Values cached;
    for(auto const &[vid, value] : entry->cache.values) {
      if(ids->empty() || std::ranges::find(*ids, vid) != ids->end()) {
        cached.emplace_back(vid, value);
      }
    }
    return queue_reply(call.caller, nlohmann::json{{"values", device::to_json(cached)}});
  }
  entry->runner->read(std::move(*ids),
                      [this, caller = call.caller, entry](device::Result<device::Values> result) { answer_read(*entry, caller, std::move(result)); });
  return {};
}

// The watchers hear the values that differ.
void DeviceManager::Impl::answer_read(DeviceEntry &entry, Caller const &caller, device::Result<device::Values> result) {
  if(!result) {
    reply(caller, std::unexpected(Refusal::of(result.error())));
    return;
  }
  {
    device::Lock const lock{mutex};
    // After labelling: the plugin's raw calibration.active is no news.
    device::Values const before = entry.cache.values;
    merge_values(entry.cache, *result);
    label_calibration(entry, *result);
    check_manual(entry);
    device::Values differing;
    for(auto const &[vid, value] : *result) {
      auto const held = std::ranges::find_if(before, [&](auto const &item) { return item.first == vid; });
      if(held == before.end() || !device::same_value(held->second, value)) {
        differing.emplace_back(vid, value);
      }
    }
    if(!differing.empty()) {
      push_to_watchers(entry, values_event(entry, differing, entry.cache.settings_sequence));
    }
  }
  reply(caller, nlohmann::json{{"values", device::to_json(*result)}});
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): a handler like the others
QueuedAnswer DeviceManager::Impl::do_write(MethodCall const &call, std::shared_ptr<DeviceEntry> const &entry) {
  auto request = parse_changes(entry->cache.schema, call.params);
  if(!request.has_value()) {
    return queue_reply(call.caller, std::unexpected(request.error()));
  }
  if(entry->manual != nullptr) { // the sweeps taken so far would not fit the new setting
    auto const held = std::ranges::find_if(request->changes, [&](auto const &change) {
      return std::ranges::contains(entry->manual->held, change.first, &std::pair<device::Id, device::Value>::first);
    });
    if(held != request->changes.end()) {
      return queue_reply(call.caller, refused("busy", held->first + " is held by the manual calibration; finish or cancel it first"));
    }
  }
  nlohmann::json const asked = device::to_json(request->changes);
  if(request->changes.empty()) { // every entry was refused: the device is not called
    nlohmann::json results = write_results(request->slots, {});
    std::string note = "write " + entry->id + " " + device::json_text(asked) + " -> " + device::json_text(results);
    QueuedAnswer answered = queue_reply(call.caller, nlohmann::json{{"results", std::move(results)},
                                                                    {"changed", nlohmann::json::object()},
                                                                    {"settings_sequence", entry->cache.settings_sequence}});
    answered.note = std::move(note);
    answered.note_level = device::Level::debug;
    return answered;
  }
  entry->runner->write(std::move(request->changes), [caller = call.caller, entry, slots = std::move(request->slots),
                                                     asked](device::Result<device::WriteReport> result) {
    if(!result) {
      reply(caller, std::unexpected(Refusal::of(result.error())));
      return;
    }
    nlohmann::json results = write_results(slots, result->results);
    logging::server_log(device::Level::debug, "write " + entry->id + " " + device::json_text(asked) + " -> " + device::json_text(results));
    reply(caller, nlohmann::json{{"results", std::move(results)},
                                 {"changed", device::to_json(result->changed)},
                                 {"settings_sequence", result->settings_sequence}});
  });
  return {};
}

// The oN lets the action's progress and its done reach that client.
Answer DeviceManager::Impl::do_run(MethodCall const &call, std::shared_ptr<DeviceEntry> const &entry) {
  auto const action = call.params.find("action");
  if(action == call.params.end() || !action->is_string()) {
    return refused("bad_request", "there is no action");
  }
  std::string const name = action->get<std::string>();
  device::Values arguments;
  if(auto const asked = call.params.find("arguments"); asked != call.params.end()) {
    if(!asked->is_object()) {
      return refused("bad_request", "arguments is not an object");
    }
    auto parsed = parse_arguments(entry->cache.schema, name, *asked);
    if(!parsed.has_value()) {
      return std::unexpected(Refusal::of(parsed.error()));
    }
    arguments = std::move(*parsed);
  }
  auto operation = std::make_shared<Operation>();
  operation->id = "o" + std::to_string(next_operation++);
  operation->client = call.client;
  operation->device = entry->id;
  operation->entry = entry;
  // Before run(), so that a done callback already running finds and erases it.
  operations.emplace(operation->id, operation);
  operation->runner_op =
      entry->runner->run(name, std::move(arguments), [this, who = call.caller.who, operation](device::Result<device::Values> result) {
        {
          device::Lock const guard{mutex};
          operations.erase(operation->id);
        }
        if(result) {
          reply_event(who, event("operation.done", {{"operation", operation->id}, {"result", device::to_json(*result)}}));
        } else {
          reply_event(who, event("operation.done", {{"operation", operation->id}, {"error", device::to_json(result.error())}}));
        }
      });
  return nlohmann::json{{"operation", operation->id}}; // queued before the mutex is released
}

void DeviceManager::Impl::do_cancel(MethodCall const &call) {
  QueuedAnswer answered;
  {
    device::Lock const lock{mutex};
    answered = queue_reply(call.caller, [&]() RFBENCH_REQUIRES(mutex) -> Answer {
      auto const asked = call.params.find("operation");
      if(asked == call.params.end() || !asked->is_string()) {
        return refused("bad_request", "there is no operation");
      }
      std::string const wanted = asked->get<std::string>();
      auto const listed = operations.find(wanted);
      if(listed == operations.end()) {
        return refused("bad_request", "there is no operation " + wanted);
      }
      auto const operation = listed->second;
      if(operation->job != nullptr) { // the server's own
        operation->job->cancel();
        return nlohmann::json::object();
      }
      // Another entry of the same id is a reopened device, which does not run the operation.
      auto const open = find_entry(operation->device);
      if(!open.has_value() || *open != operation->entry.lock()) {
        return refused("no_such_device", "there is no device " + operation->device);
      }
      (*open)->runner->cancel(operation->runner_op);
      return nlohmann::json::object();
    }());
  }
  write_answer(answered);
}

} // namespace rfbench::server
