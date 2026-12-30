#include "iq_job.hpp"
#include "manager_test.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"
#include "ut_server.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace {

using namespace server_test;

TEST_F(Server, TheControllerWritesAndGetsValuesBeforeTheResponse) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);

  manager->request(client,
                   request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", 1000.0})})}}));
  auto const answers = texts_until(*manager, client, 6);
  ASSERT_FALSE(answers.empty());
  auto const &answer = answers.back();
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  ASSERT_EQ(answer["result"]["results"].size(), 1U);
  EXPECT_EQ(answer["result"]["results"][0]["outcome"], "applied");
  EXPECT_EQ(answer["result"]["results"][0]["value"], 1000.0);
  EXPECT_GT(answer["result"]["settings_sequence"].get<std::uint64_t>(), 1U);

  // The values with the new RBW come before the answer.
  bool values_first = false;
  for(std::size_t i = 0; i + 1 < answers.size(); ++i) {
    if(answers[i].value("event", std::string{}) == "device.values" && answers[i]["params"]["values"].contains("rbw") &&
       answers[i]["params"]["values"]["rbw"] == 1000.0) {
      values_first = true;
      break;
    }
  }
  EXPECT_TRUE(values_first);
}

TEST_F(Server, AWatchersReadIsAnsweredFromTheCache) {
  ClientId const controller = hello();
  ClientId const watcher = hello();
  std::string const device = open_device(controller, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(watcher, device);
  ASSERT_TRUE(wait_event(*manager, watcher, "device.schema").has_value());

  // The write moves the noise floor with the RBW.
  manager->request(controller,
                   request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", 100000.0})})}}));
  auto const answer = wait_answer(*manager, controller, 6);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  ASSERT_TRUE((*answer)["result"]["changed"].contains("noise_floor")) << answer->dump();
  auto const reported = (*answer)["result"]["changed"]["noise_floor"].get<double>();
  ASSERT_TRUE(wait_values_of(*manager, watcher, "noise_floor").has_value()) << "the watchers did not hear the derived value";

  manager->request(watcher, request(7, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"noise_floor"})}}));
  auto const cached = wait_answer(*manager, watcher, 7);
  ASSERT_TRUE(cached.has_value());
  ASSERT_TRUE(cached->contains("result")) << cached->dump();
  auto const from_cache = (*cached)["result"]["values"]["noise_floor"].get<double>();
  EXPECT_EQ(from_cache, reported);

  manager->request(controller, request(8, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"noise_floor"})}, {"refresh", true}}));
  auto const fresh = wait_answer(*manager, controller, 8);
  ASSERT_TRUE(fresh.has_value());
  ASSERT_TRUE(fresh->contains("result")) << fresh->dump();
  EXPECT_EQ((*fresh)["result"]["values"]["noise_floor"].get<double>(), reported);
}

TEST_F(Server, TwoClientsWriteAtOnceTheLastWriteWinsAndBothSeeIt) {
  ClientId const first = hello();
  ClientId const second = hello();
  std::string const device = open_device(first, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(first, device);
  watch(second, device);
  auto const write = [&](ClientId const &client, int id, double rbw) {
    manager->request(client,
                     request(id, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", rbw})})}}));
  };

  // Neither waits for the other's answer.
  write(first, 90, 1000.0);
  write(second, 91, 3000.0);
  for(auto const &[client, id] : {std::pair{first, 90}, std::pair{second, 91}}) {
    auto const messages = texts_until(*manager, client, id);
    ASSERT_FALSE(messages.empty());
    ASSERT_TRUE(messages.back().contains("result")) << messages.back().dump();
    EXPECT_EQ(messages.back()["result"]["results"][0]["outcome"], "applied");
  }
  std::optional<nlohmann::json> heard = wait_values_of(*manager, first, "rbw");
  while(heard.has_value() && (*heard)["values"]["rbw"] != 3000.0) {
    heard = wait_values_of(*manager, first, "rbw");
  }
  EXPECT_TRUE(heard.has_value());

  manager->request(first, request(92, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"rbw"})}, {"refresh", true}}));
  auto const fresh = wait_answer(*manager, first, 92);
  ASSERT_TRUE(fresh.has_value());
  EXPECT_EQ((*fresh)["result"]["values"]["rbw"], 3000.0) << fresh->dump();
}

TEST_F(Server, AWriteWhereEveryEntryIsRefusedAnswersWithTheCurrentSettingsSequence) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const write = [&](int id, std::string const &parameter, double value) {
    manager->request(
        client, request(id, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({parameter, value})})}}));
    return wait_answer(*manager, client, id);
  };
  auto const applied = write(6, "rbw", 1000.0);
  ASSERT_TRUE(applied.has_value());
  ASSERT_TRUE(applied->contains("result")) << applied->dump();
  auto const refused = write(7, "no_such_parameter", 1.0);
  ASSERT_TRUE(refused.has_value());
  ASSERT_TRUE(refused->contains("result")) << refused->dump();
  EXPECT_EQ((*refused)["result"]["results"][0]["outcome"], "rejected");
  EXPECT_EQ((*refused)["result"]["settings_sequence"], (*applied)["result"]["settings_sequence"]);
}

TEST_F(Server, ARefreshUpdatesTheCacheAndOtherWatchers) {
  ClientId const controller = hello();
  ClientId const watcher = hello();
  std::string const device = open_device(controller, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(watcher, device);
  ASSERT_TRUE(wait_event(*manager, watcher, "device.schema").has_value());

  manager->request(controller,
                   request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", 100000.0})})}}));
  ASSERT_TRUE(wait_answer(*manager, controller, 6).has_value());

  manager->request(controller, request(7, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"noise_floor"})}, {"refresh", true}}));
  auto const fresh = wait_answer(*manager, controller, 7);
  ASSERT_TRUE(fresh.has_value());
  ASSERT_TRUE(fresh->contains("result")) << fresh->dump();
  auto const from_device = (*fresh)["result"]["values"]["noise_floor"].get<double>();

  auto const updated = wait_values_of(*manager, watcher, "noise_floor");
  ASSERT_TRUE(updated.has_value());
  EXPECT_EQ((*updated)["values"]["noise_floor"].get<double>(), from_device);

  manager->request(watcher, request(8, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"noise_floor"})}}));
  auto const cached = wait_answer(*manager, watcher, 8);
  ASSERT_TRUE(cached.has_value());
  EXPECT_EQ((*cached)["result"]["values"]["noise_floor"].get<double>(), from_device);
}

TEST_F(Server, ARunReportsProgressAndDoneToItsClientOnly) {
  ClientId const starter = hello();
  ClientId const quiet = hello();
  std::string const device = open_device(starter, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(starter, device);
  watch(quiet, device);

  manager->request(starter, request(6, "device.run", {{"device", device}, {"action", "self_test"}}));
  auto const answer = wait_answer(*manager, starter, 6);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  std::string const operation = (*answer)["result"]["operation"];
  EXPECT_EQ(operation, "o1");

  int progress = 0;
  std::optional<nlohmann::json> done;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!done && std::chrono::steady_clock::now() < end) {
    auto message = next_message(*manager, starter);
    if(!message || message->frame != nullptr) {
      continue;
    }
    std::string const name = message->text.value("event", std::string{});
    if(name == "operation.progress") {
      ++progress;
    } else if(name == "operation.done") {
      done = message->text;
    }
  }
  EXPECT_GT(progress, 0);
  ASSERT_TRUE(done.has_value());
  EXPECT_EQ((*done)["params"]["operation"], operation);
  ASSERT_TRUE((*done)["params"].contains("result")) << (*done).dump();
  EXPECT_EQ((*done)["params"]["result"]["result"], "pass");
  // The other watcher hears values and frames, but nothing of the run.
  auto const drained = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while(std::chrono::steady_clock::now() < drained) {
    auto message = next_message(*manager, quiet, std::chrono::milliseconds(50));
    if(message && message->frame == nullptr) {
      std::string const name = message->text.value("event", std::string{});
      EXPECT_NE(name, "operation.progress");
      EXPECT_NE(name, "operation.done");
    }
  }
}

// The runner numbers its operations from 1 per device.
TEST_F(Server, OperationsOfTwoDevicesAreToldApart) {
  ClientId const first = hello();
  ClientId const second = hello();
  std::string const device_a = open_device(first, "sim:analyzer?speed=1");
  std::string const device_b = open_device(second, "sim:analyzer?speed=1&seed=2");
  ASSERT_FALSE(device_a.empty());
  ASSERT_FALSE(device_b.empty());

  manager->request(first, request(6, "device.run", {{"device", device_a}, {"action", "self_test"}}));
  auto const answer_a = wait_answer(*manager, first, 6);
  ASSERT_TRUE(answer_a.has_value());
  ASSERT_TRUE(answer_a->contains("result")) << answer_a->dump();
  std::string const operation_a = (*answer_a)["result"]["operation"];

  manager->request(second, request(6, "device.run", {{"device", device_b}, {"action", "self_test"}}));
  auto const answer_b = wait_answer(*manager, second, 6);
  ASSERT_TRUE(answer_b.has_value());
  ASSERT_TRUE(answer_b->contains("result")) << answer_b->dump();
  std::string const operation_b = (*answer_b)["result"]["operation"];
  EXPECT_NE(operation_a, operation_b);

  manager->request(second, request(7, "operation.cancel", {{"operation", operation_b}}));
  auto const cancelled_b = wait_answer(*manager, second, 7);
  ASSERT_TRUE(cancelled_b.has_value());
  ASSERT_TRUE(cancelled_b->contains("result")) << cancelled_b->dump();
  auto const done_b = wait_event(*manager, second, "operation.done");
  ASSERT_TRUE(done_b.has_value());
  EXPECT_EQ((*done_b)["operation"], operation_b);

  manager->request(first, request(7, "operation.cancel", {{"operation", operation_a}}));
  auto const cancelled_a = wait_answer(*manager, first, 7);
  ASSERT_TRUE(cancelled_a.has_value());
  ASSERT_TRUE(cancelled_a->contains("result")) << cancelled_a->dump();
  auto const done_a = wait_event(*manager, first, "operation.done");
  ASSERT_TRUE(done_a.has_value());
  EXPECT_EQ((*done_a)["operation"], operation_a);
}

TEST_F(Server, CancelEndsARunningOperationAsCancelled) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1"); // the self test takes 5 s
  ASSERT_FALSE(device.empty());

  manager->request(client, request(6, "device.run", {{"device", device}, {"action", "self_test"}}));
  auto const answer = wait_answer(*manager, client, 6);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  std::string const operation = (*answer)["result"]["operation"];

  manager->request(client, request(7, "operation.cancel", {{"operation", operation}}));
  auto const cancelled = wait_answer(*manager, client, 7);
  ASSERT_TRUE(cancelled.has_value());
  ASSERT_TRUE(cancelled->contains("result")) << cancelled->dump();

  auto const done = wait_event(*manager, client, "operation.done");
  ASSERT_TRUE(done.has_value());
  EXPECT_EQ((*done)["operation"], operation);
  ASSERT_TRUE(done->contains("error")) << done->dump();
  EXPECT_EQ((*done)["error"]["code"], "cancelled");
}

TEST_F(Server, AnyClientCancelsAnOperation) {
  ClientId const starter = hello();
  ClientId const other = hello();
  std::string const device = open_device(starter, "sim:analyzer?speed=1"); // the self test takes 5 s
  ASSERT_FALSE(device.empty());
  manager->request(starter, request(6, "device.run", {{"device", device}, {"action", "self_test"}}));
  auto const started = wait_answer(*manager, starter, 6);
  ASSERT_TRUE(started.has_value());
  ASSERT_TRUE(started->contains("result")) << started->dump();
  std::string const operation = (*started)["result"]["operation"];

  manager->request(other, request(7, "operation.cancel", {{"operation", operation}}));
  auto const cancelled = wait_answer(*manager, other, 7);
  ASSERT_TRUE(cancelled.has_value());
  ASSERT_TRUE(cancelled->contains("result")) << cancelled->dump();
  auto const done = wait_event(*manager, starter, "operation.done");
  ASSERT_TRUE(done.has_value());
  EXPECT_EQ((*done)["error"]["code"], "cancelled");
}

TEST_F(Server, ATextMessageThatIsNoObjectIsRefusedWithANullId) {
  ClientId const client = hello();
  manager->request(client, nlohmann::json::array({request(3, "devices.list")}));
  auto const answer = next_message(*manager, client);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->text.contains("error")) << answer->text.dump();
  EXPECT_EQ(answer->text["error"]["code"], "bad_request");
  EXPECT_EQ(answer->text["error"]["message"], "the message is not a JSON object");
  EXPECT_TRUE(answer->text["id"].is_null());
}

TEST_F(Server, ARunOnAnUnknownDeviceIsRefused) {
  ClientId const client = hello();
  manager->request(client, request(4, "device.run", {{"device", "d99"}, {"action", "any"}}));
  auto const missing = wait_answer(*manager, client, 4);
  ASSERT_TRUE(missing.has_value());
  ASSERT_TRUE(missing->contains("error")) << missing->dump();
  EXPECT_EQ((*missing)["error"]["code"], "no_such_device");
}

TEST_F(Server, AWriteToAnUnknownDeviceIsRefusedWithNoSuchDevice) {
  ClientId const client = hello();
  manager->request(client, request(3, "device.write", {{"device", "d99"}, {"changes", nlohmann::json::array()}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "no_such_device");
}

TEST_F(Server, HelloWithAnUnsupportedProtocolIsRefused) {
  ClientId const client = manager->connect();
  std::vector<nlohmann::json> const params{nlohmann::json{{"protocol", 1}}, nlohmann::json{{"protocol", "2"}},
                                           nlohmann::json{{"protocol", 4294967298}}};
  int id = 0;
  for(auto const &one : params) {
    manager->request(client, request(++id, "hello", one));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "unsupported") << one.dump();
    EXPECT_EQ((*answer)["error"]["message"], "this server speaks protocol 2");
  }
}

TEST_F(Server, AnUnknownMethodIsRefused) {
  ClientId const client = hello();
  // The device is checked before the method name.
  manager->request(client, request(2, "device.nope", {{"device", "d1"}}));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "there is no method device.nope");

  manager->request(client, request(3, "device.nope"));
  auto const without_device = wait_answer(*manager, client, 3);
  ASSERT_TRUE(without_device.has_value());
  ASSERT_TRUE(without_device->contains("error")) << without_device->dump();
  EXPECT_EQ((*without_device)["error"]["code"], "bad_request");
  EXPECT_EQ((*without_device)["error"]["message"], "there is no device");
}

TEST_F(Server, DeviceOpenRefusesAMissingBadOrUnknownAddress) {
  ClientId const client = hello();
  struct Case {
    nlohmann::json params;
    std::string code;
    std::string message;
  };
  std::vector<Case> const refused{
      {nlohmann::json::object(), "bad_request", "there is no address"},
      {nlohmann::json{{"address", 5}}, "bad_request", "there is no address"},
      {nlohmann::json{{"address", "nocolon"}}, "invalid_argument", "an address is <plugin>:<locator>[?<key>=<value>[&...]]: nocolon"},
      {nlohmann::json{{"address", "bogus:device"}}, "invalid_argument", "there is no plugin named bogus"},
  };
  int id = 1;
  for(auto const &one : refused) {
    manager->request(client, request(++id, "device.open", one.params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << one.params.dump();
    EXPECT_EQ((*answer)["error"]["code"], one.code) << one.params.dump();
    EXPECT_EQ((*answer)["error"]["message"], one.message) << one.params.dump();
  }
}

TEST_F(Server, EveryDeviceMethodOnAnUnknownDeviceIsRefusedWithNoSuchDevice) {
  ClientId const client = hello();
  // write, run and measure.set have their own tests.
  int id = 1;
  for(char const *const method : {"device.close", "device.watch", "device.unwatch", "device.read"}) {
    manager->request(client, request(++id, method, {{"device", "d99"}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << method;
    EXPECT_EQ((*answer)["error"]["code"], "no_such_device") << method;
    EXPECT_EQ((*answer)["error"]["message"], "there is no device d99") << method;
  }
}

TEST_F(Server, DeviceWatchRefusesBadStreams) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {nlohmann::json{{"streams", 5}}, "streams is not an object"},
      {nlohmann::json{{"streams", {{"spectrum", 5}}}}, "the mode of spectrum is not a string"},
      {nlohmann::json{{"streams", {{"spectrum", "sometimes"}}}}, "the mode of spectrum is not latest, all or none"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "device.watch", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, DeviceReadRefusesBadIds) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {nlohmann::json{{"ids", 5}}, "ids is not an array"},
      {nlohmann::json{{"ids", nlohmann::json::array({5})}}, "an entry of ids is not a string"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "device.read", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, DeviceWriteRefusesBadChanges) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {nlohmann::json{{"changes", 5}}, "changes is not an array"},
      {nlohmann::json{{"changes", nlohmann::json::array({nlohmann::json::array({"rbw"})})}}, "a change is not an [id, value] pair"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "device.write", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, AWriteEntryTheDeviceCannotTakeIsRejectedWithItsReason) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  nlohmann::json const changes = nlohmann::json::array(
      {nlohmann::json::array({"noise_floor", -100}), nlohmann::json::array({"tone.level", "loud"}), nlohmann::json::array({"volume", 1})});
  manager->request(client, request(70, "device.write", {{"device", device}, {"changes", changes}}));
  auto const answer = wait_answer(*manager, client, 70);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &results = (*answer)["result"]["results"];
  ASSERT_EQ(results.size(), 3U);
  for(auto const &result : results) {
    EXPECT_EQ(result["outcome"], "rejected") << result.dump();
    EXPECT_FALSE(result["message"].get<std::string>().empty()) << result.dump();
  }
  EXPECT_EQ(results[0]["message"], "read-only");
  EXPECT_EQ(results[2]["message"], "not a parameter of this device");
  EXPECT_TRUE((*answer)["result"]["changed"].empty());
}

TEST_F(Server, DeviceRunRefusesABadActionOrArguments) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {nlohmann::json{{"device", device}}, "there is no action"},
      {nlohmann::json{{"device", device}, {"action", 5}}, "there is no action"},
      {nlohmann::json{{"device", device}, {"action", "self_test"}, {"arguments", 5}}, "arguments is not an object"},
  };
  int id = 1;
  for(auto const &[params, message] : refused) {
    manager->request(client, request(++id, "device.run", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, DeviceRunRefusesAnArgumentThatDoesNotConvert) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // `self_test` takes no arguments.
  nlohmann::json const params{{"device", device}, {"action", "self_test"}, {"arguments", {{"x", {{"foo", 1}}}}}};
  manager->request(client, request(3, "device.run", params));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "invalid_argument");
  EXPECT_EQ((*answer)["error"]["message"], "an object value is {\"base64\": ...} or a table");
  EXPECT_FALSE((*answer)["error"].contains("target"));
}

TEST_F(Server, OperationCancelRefusesAMissingOrUnknownOperation) {
  ClientId const client = hello();
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {nlohmann::json::object(), "there is no operation"},
      {nlohmann::json{{"operation", 5}}, "there is no operation"},
      {nlohmann::json{{"operation", "o9"}}, "there is no operation o9"},
  };
  int id = 1;
  for(auto const &[params, message] : refused) {
    manager->request(client, request(++id, "operation.cancel", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, EveryMeasureMethodOnAnUnknownDeviceIsRefusedWithNoSuchDevice) {
  ClientId const client = hello();
  // measure.set: see MeasureSetRefusesSettingsThatBreakARule.
  int id = 1;
  for(char const *const method : {"measure.reset", "measure.store", "measure.clear", "measure.save", "measure.load"}) {
    manager->request(client, request(++id, method, {{"device", "d99"}, {"stream", "spectrum"}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << method;
    EXPECT_EQ((*answer)["error"]["code"], "no_such_device") << method;
    EXPECT_EQ((*answer)["error"]["message"], "there is no device d99") << method;
  }
}

TEST_F(Server, ParamsThatAreNoObjectAreRefused) {
  ClientId const client = hello();
  for(auto const &params : {nlohmann::json::array({1}), nlohmann::json("x"), nlohmann::json()}) {
    manager->request(client, request(100, "devices.list", params));
    auto const answer = wait_answer(*manager, client, 100);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["message"], "params is not an object") << answer->dump();
  }
}

} // namespace
