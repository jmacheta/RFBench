// The requests that reach the device: device.read, device.write, device.run and operation.cancel. The controller's
// reads, writes, actions and cancels are enqueued on the runner under the manager mutex; their done callbacks build the
// answer and put it in the client's queue.

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {
namespace {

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
  auto const found = std::ranges::find_if(schema.parameters, [&](device::Parameter const &parameter) {
    return parameter.id == id;
  });
  return found == schema.parameters.end() ? nullptr : &*found;
}

// One argument of one action of a schema, or null.
device::Parameter const *find_argument(device::Schema const &schema, std::string const &action, std::string const &id) {
  auto const held = std::ranges::find_if(schema.actions, [&](device::Action const &one) { return one.id == action; });
  if (held == schema.actions.end()) {
    return nullptr;
  }
  auto const argument =
      std::ranges::find_if(held->arguments, [&](device::Parameter const &one) { return one.id == id; });
  return argument == held->arguments.end() ? nullptr : &*argument;
}

} // namespace

// device.read: the controller's reads and every refresh read the device; the others are answered from the cache.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive device.read handler; extracting it risks changing the answer order
void DeviceManager::Impl::do_read(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                  std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  std::shared_ptr<DeviceEntry> entry;
  std::vector<device::Id> ids;
  QueuedAnswer answered;
  bool reads_device = false;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      entry = found->second;
      bool refused = false;
      if (auto const asked = params.find("ids"); asked != params.end()) {
        if (!asked->is_array()) {
          answered = refuse(who, id, "bad_request", "ids is not an array", log);
          refused = true;
        } else {
          for (auto const &item : *asked) {
            if (!item.is_string()) {
              answered = refuse(who, id, "bad_request", "an entry of ids is not a string", log);
              refused = true;
              break;
            }
            ids.push_back(item.get<std::string>());
          }
        }
      }
      if (!refused) {
        bool const refresh = params.contains("refresh") && params["refresh"].is_boolean() && params["refresh"].get<bool>();
        auto const caller = who.lock();
        bool const from_device =
            refresh || (entry->controller.has_value() && caller != nullptr && *entry->controller == caller->id);
        if (!from_device) {
          device::Values cached;
          for (auto const &[vid, value] : entry->cache.values) {
            if (ids.empty() || std::ranges::find(ids, vid) != ids.end()) {
              cached.emplace_back(vid, value);
            }
          }
          answered = caller != nullptr
                         ? queue_answer(caller->queue, caller->id, id, nlohmann::json{{"values", device::to_json(cached)}}, log)
                         : QueuedAnswer{};
        } else {
          reads_device = true;
          entry->runner->read(std::move(ids), [this, who, id, entry, log](device::Result<device::Values> result) {
            if (!result) {
              reply_error(who, id, std::string{device::enum_name(result.error().code)}, result.error().message, result.error().id, log);
              return;
            }
            nlohmann::json differing = nlohmann::json::object();
            {
              std::scoped_lock const lock{mutex};
              // Compared with the cache as it was, after labelling: the plugin's raw calibration.active is no news.
              device::Values const before = entry->cache.values;
              merge_values(entry->cache, *result, entry->cache.settings_sequence);
              label_calibration(*entry, *result);
              for (auto const &[vid, value] : *result) {
                auto const held = std::find_if(before.begin(), before.end(), [&](auto const &item) { return item.first == vid; });
                if (held == before.end() || device::to_json(held->second) != device::to_json(value)) {
                  differing[vid] = device::to_json(value);
                }
              }
              if (!differing.empty()) {
                push_to_watchers(*entry, event("device.values",
                                               {{"device", entry->id}, {"values", std::move(differing)},
                                                {"settings_sequence", entry->cache.settings_sequence}}));
              }
            }
            reply(who, id, nlohmann::json{{"values", device::to_json(*result)}}, log);
          });
        }
      }
    }
  }
  if (!reads_device) {
    write_answer(answered);
  }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive device.write handler; extracting it risks changing the result order
void DeviceManager::Impl::do_write(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                   std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  std::shared_ptr<DeviceEntry> entry;
  std::vector<WriteSlot> slots;
  device::Values changes;
  QueuedAnswer answered;
  std::string write_line; // the debug line of a write the manager answers itself
  bool writes_device = false;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      entry = found->second;
      auto const caller = who.lock();
      if (!entry->controller.has_value() || caller == nullptr || *entry->controller != caller->id) {
        answered = refuse(who, id, "not_controller",
                          "the device is controlled by " +
                              (entry->controller.has_value() ? *entry->controller : std::string{"nobody"}),
                          log);
      } else if (entry->calibrating != nullptr) {
        answered = refuse(who, id, "busy", device_id + " is in use by a calibration", log);
      } else {
        auto const asked = params.find("changes");
        if (asked == params.end() || !asked->is_array()) {
          answered = refuse(who, id, "bad_request", "changes is not an array", log);
        } else {
          bool refused = false;
          for (auto const &change : *asked) {
            if (!change.is_array() || change.size() != 2 || !change[0].is_string()) {
              answered = refuse(who, id, "bad_request", "a change is not an [id, value] pair", log);
              refused = true;
              break;
            }
            std::string const vid = change[0].get<std::string>();
            auto const rejected = [](std::string const &parameter_id, std::string message) {
              nlohmann::json body{
                  {"id", parameter_id}, {"outcome", "rejected"}, {"value", nullptr}, {"message", std::move(message)}};
              return std::optional<nlohmann::json>{std::move(body)};
            };
            device::Parameter const *const parameter = find_parameter(entry->cache.schema, vid);
            if (parameter == nullptr) {
              slots.push_back(WriteSlot{.id = vid, .rejected = rejected(vid, "not a parameter of this device")});
              continue;
            }
            if (parameter->access == device::Access::read) {
              slots.push_back(WriteSlot{.id = vid, .rejected = rejected(vid, "read-only")});
              continue;
            }
            auto value = device::value_from_json(change[1], parameter->type);
            if (!value) {
              slots.push_back(WriteSlot{.id = vid, .rejected = rejected(vid, value.error().message)});
              continue;
            }
            slots.push_back(WriteSlot{.id = vid, .rejected = std::nullopt});
            changes.emplace_back(vid, std::move(*value));
          }
          if (!refused) {
            nlohmann::json const asked_changes = device::to_json(changes);
            if (changes.empty()) { // every entry was refused: the device is not called
              nlohmann::json results = nlohmann::json::array();
              for (auto const &slot : slots) {
                if (slot.rejected.has_value()) {
                  results.push_back(*slot.rejected);
                }
              }
              write_line = "write " + entry->id + " " + asked_changes.dump() + " -> " + results.dump();
              answered = caller != nullptr
                             ? queue_answer(caller->queue, caller->id, id,
                                            nlohmann::json{{"results", std::move(results)},
                                                           {"changed", nlohmann::json::object()},
                                                           {"settings_sequence", entry->cache.settings_sequence}},
                                            log)
                             : QueuedAnswer{};
            } else {
              writes_device = true;
              entry->runner->write(
                  std::move(changes),
                  [who, id, entry, slots = std::move(slots), asked_changes, log](
                      device::Result<device::WriteReport> result) {
                    if (!result) {
                      reply_error(who, id, std::string{device::enum_name(result.error().code)}, result.error().message, result.error().id, log);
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
                    logging::server_log(device::Level::debug,
                                        "write " + entry->id + " " + asked_changes.dump() + " -> " + results.dump());
                    reply(who, id, nlohmann::json{{"results", std::move(results)},
                                                  {"changed", device::to_json(result->changed)},
                                                  {"settings_sequence", result->settings_sequence}},
                                    log);
                  });
            }
          }
        }
      }
    }
  }
  if (!write_line.empty()) {
    logging::server_log(device::Level::debug, write_line); // outside the manager mutex
  }
  if (!writes_device) {
    write_answer(answered);
  }
}

// device.run: the manager gives the action an oN and records it, so that its progress and its done reach that client.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive device.run handler; extracting it risks changing the answer order
void DeviceManager::Impl::do_run(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                 std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      auto const caller = who.lock();
      if (!entry.controller.has_value() || caller == nullptr || *entry.controller != caller->id) {
        answered = refuse(who, id, "not_controller", "the device is controlled by " +
                                                         (entry.controller.has_value() ? *entry.controller
                                                                                       : std::string{"nobody"}),
                          log);
      } else if (entry.calibrating != nullptr) {
        answered = refuse(who, id, "busy", device_id + " is in use by a calibration", log);
      } else {
        auto const action = params.find("action");
        if (action == params.end() || !action->is_string()) {
          answered = refuse(who, id, "bad_request", "there is no action", log);
        } else {
          std::string const name = action->get<std::string>();
          device::Values arguments;
          bool refused = false;
          if (auto const asked = params.find("arguments"); asked != params.end()) {
            if (!asked->is_object()) {
              answered = refuse(who, id, "bad_request", "arguments is not an object", log);
              refused = true;
            } else {
              for (auto const &[argument, value] : asked->items()) {
                device::Parameter const *const parameter = find_argument(entry.cache.schema, name, argument);
                auto converted = parameter != nullptr ? device::value_from_json(value, parameter->type)
                                                      : device::value_from_json(value);
                if (!converted) {
                  answered = refuse(who, id, std::string{device::enum_name(converted.error().code)}, converted.error().message, log,
                                    converted.error().id);
                  refused = true;
                  break;
                }
                arguments.emplace_back(argument, std::move(*converted));
              }
            }
          }
          if (!refused) {
            auto operation = std::make_shared<Operation>();
            operation->id = "o" + std::to_string(next_operation++);
            operation->client = client;
            operation->device = device_id;
            operation->entry = found->second;
            // Recorded before run() under its protocol id, so that a done callback already running finds and erases it.
            operations.emplace(operation->id, operation);
            operation->runner_op = entry.runner->run(
                name, std::move(arguments), [this, who, operation, log](device::Result<device::Values> result) {
                  {
                    std::scoped_lock const lock{mutex};
                    operations.erase(operation->id);
                  }
                  if (result) {
                    reply_event(who, event("operation.done",
                                           {{"operation", operation->id}, {"result", device::to_json(*result)}}));
                  } else {
                    reply_event(who, event("operation.done",
                                           {{"operation", operation->id}, {"error", device::to_json(result.error())}}));
                  }
                });
            answered = queue_answer(queue_of(who), client, id, nlohmann::json{{"operation", operation->id}}, log);
          }
        }
      }
    }
  }
  write_answer(answered); // the answer is queued before the mutex is released
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and params are different protocol fields; a wrapper type adds noise
void DeviceManager::Impl::do_cancel(std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                    nlohmann::json const &params, RequestLog const &log) {
  std::shared_ptr<Operation> operation;
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    auto const asked = params.find("operation");
    if (asked == params.end() || !asked->is_string()) {
      answered = refuse(who, id, "bad_request", "there is no operation", log);
    } else {
      std::string const wanted = asked->get<std::string>();
      if (auto const found = operations.find(wanted); found != operations.end()) {
        operation = found->second;
      }
      if (operation == nullptr) {
        answered = refuse(who, id, "bad_request", "there is no operation " + wanted, log);
      } else if (operation->calibration != nullptr) { // the server's own: only the client that started it
        auto const caller = who.lock();
        if (caller == nullptr || operation->client != caller->id) {
          answered = refuse(who, id, "not_controller", "the calibration was started by " + operation->client, log);
        } else {
          operation->calibration->cancel();
          answered = queue_answer(queue_of(who), caller->id, id, nlohmann::json::object(), log);
        }
      } else {
        auto const found = devices.find(operation->device);
        if (found == devices.end() || found->second != operation->entry.lock() || !found->second->ready()) {
          answered = refuse(who, id, "no_such_device", "there is no device " + operation->device, log);
        } else {
          DeviceEntry &entry = *found->second;
          auto const caller = who.lock();
          if (!entry.controller.has_value() || caller == nullptr || *entry.controller != caller->id) {
            answered = refuse(who, id, "not_controller", "the device is controlled by " +
                                                             (entry.controller.has_value() ? *entry.controller
                                                                                           : std::string{"nobody"}),
                              log);
          } else {
            entry.runner->cancel(operation->runner_op);
            answered = queue_answer(queue_of(who), caller->id, id, nlohmann::json::object(), log);
          }
        }
      }
    }
  }
  write_answer(answered);
}

} // namespace rfbench::server