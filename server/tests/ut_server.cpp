#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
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

#include <nlohmann/json.hpp>

#include "iq_job.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
using rfbench::server::SendQueue;
namespace device = rfbench::device;

/** {"id": ..., the other keys as "fields"}. */
nlohmann::json measurement_of(nlohmann::json flat) {
  nlohmann::json out{{"id", flat["id"]}};
  flat.erase("id");
  out["fields"] = std::move(flat);
  return out;
}

/** With the rows by their ids in "row". */
nlohmann::json by_id(nlohmann::json result) {
  if(result.contains("rows")) {
    for(auto const &row : result["rows"]) {
      result["row"][row["id"].get<std::string>()] = row;
    }
  }
  return result;
}

constexpr auto limit = std::chrono::seconds(30);

struct Message {
  nlohmann::json text;
  std::shared_ptr<std::string const> frame;
};

std::optional<Message> next_message(DeviceManager &manager, ClientId const &client, std::chrono::milliseconds timeout = limit) {
  auto const queue = manager.queue(client);
  if(queue == nullptr) {
    return std::nullopt;
  }
  auto const outgoing = queue->pop(timeout);
  if(!outgoing) {
    return std::nullopt;
  }
  Message message;
  if(std::holds_alternative<nlohmann::json>(*outgoing)) {
    message.text = std::get<nlohmann::json>(*outgoing);
  } else {
    message.frame = std::get<rfbench::server::EncodedFrame>(*outgoing);
  }
  return message;
}

std::vector<nlohmann::json> texts_until(DeviceManager &manager, ClientId const &client, int id) {
  std::vector<nlohmann::json> seen;
  for(;;) {
    auto message = next_message(manager, client);
    if(!message) {
      break; // the queue went quiet
    }
    if(message->frame != nullptr) {
      continue; // a frame is not a text message
    }
    seen.push_back(message->text);
    if(message->text.contains("id") && message->text["id"] == id) {
      break;
    }
  }
  return seen;
}

std::optional<nlohmann::json> wait_answer(DeviceManager &manager, ClientId const &client, int id, std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!message || message->frame != nullptr) {
      continue;
    }
    if(message->text.contains("id") && message->text["id"] == id) {
      nlohmann::json answer = message->text;
      return std::optional<nlohmann::json>{std::move(answer)};
    }
  }
}

/** Skips everything else; nullopt when the event did not come. */
std::optional<nlohmann::json> wait_event(DeviceManager &manager, ClientId const &client, std::string_view name,
                                         std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!message || message->frame != nullptr) {
      continue;
    }
    if(message->text.value("event", std::string{}) != name) {
      continue;
    }
    nlohmann::json params = message->text.at("params");
    return std::optional<nlohmann::json>{std::move(params)};
  }
}

// A uint32 little-endian length, the JSON header, the padding and the channels.
nlohmann::json frame_header(std::shared_ptr<std::string const> const &frame) {
  std::uint32_t length = 0;
  std::memcpy(&length, frame->data(), sizeof(length));
  return nlohmann::json::parse(std::string_view{frame->data() + sizeof(length), length});
}

std::optional<nlohmann::json> wait_frame_header(DeviceManager &manager, ClientId const &client,
                                                std::function<bool(nlohmann::json const &)> const &wanted,
                                                std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client, std::chrono::milliseconds(100));
    if(!message || message->frame == nullptr) {
      continue;
    }
    auto header = frame_header(message->frame);
    if(wanted(header)) {
      return std::optional<nlohmann::json>{std::move(header)};
    }
  }
  return std::nullopt;
}

class ManagerTest : public ::testing::Test {
protected:
  void TearDown() override { manager.reset(); }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  ClientId hello() {
    ClientId const client = manager->connect();
    int const id = ++next_id;
    manager->request(client, request(id, "hello", {{"client", "test"}, {"protocol", 2}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    return client;
  }

  // The empty string when the open failed.
  std::string open_device(ClientId const &client, std::string const &address) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.open", {{"address", address}}));
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value());
    if(!answer.has_value() || !answer->contains("result")) {
      return {};
    }
    return (*answer)["result"].value("device", std::string{});
  }

  void watch(ClientId const &client, std::string const &device) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.watch", {{"device", device}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }

  std::unique_ptr<DeviceManager> manager;
  int next_id = 0;
};

std::vector<float> frame_levels(std::string const &frame); // defined with the spectrum tests

class Server : public ManagerTest {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{});
  }
};

TEST_F(Server, HelloMustComeFirst) {
  ClientId const client = manager->connect();
  manager->request(client, request(1, "devices.list"));
  auto const before_hello = wait_answer(*manager, client, 1);
  ASSERT_TRUE(before_hello.has_value());
  EXPECT_EQ((*before_hello)["error"]["code"], "bad_request");

  manager->request(client, nlohmann::json{{"method", "devices.list"}});
  auto const without_id = next_message(*manager, client, std::chrono::milliseconds(500));
  ASSERT_TRUE(without_id.has_value());
  EXPECT_TRUE(without_id->text["id"].is_null());
  EXPECT_EQ(without_id->text["error"]["code"], "bad_request");

  manager->request(client, nlohmann::json{{"id", 13}});
  auto const without_method = next_message(*manager, client, std::chrono::milliseconds(500));
  ASSERT_TRUE(without_method.has_value());
  EXPECT_TRUE(without_method->text["id"].is_null());
  EXPECT_EQ(without_method->text["error"]["code"], "bad_request");

  manager->request(client, request(2, "hello", {{"client", "test"}, {"protocol", 2}}));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["result"]["client"], client);
  EXPECT_NE((*answer)["result"]["run"], "");
  EXPECT_EQ((*answer)["result"]["protocol"], 2);
  EXPECT_EQ((*answer)["result"]["server"].get<std::string>().rfind("rfbench ", 0), 0U);
}

TEST_F(Server, DiscoverListsTheSimAnalyzer) {
  ClientId const client = hello();
  manager->request(client, request(2, "devices.discover"));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  // Other modules in the directory may find real devices.
  bool found = false;
  for(auto const &device : (*answer)["result"]["devices"]) {
    if(device["address"] != "sim:analyzer") {
      continue;
    }
    found = true;
    EXPECT_EQ(device["label"], "Simulated analyzer");
    EXPECT_EQ(device["serial"], "sim-1");
    EXPECT_FALSE(device["in_use"].get<bool>());
  }
  EXPECT_TRUE(found);
}

TEST_F(Server, DiscoverGivesACalibrationModuleItsRole) {
  ClientId const client = hello();
  ASSERT_FALSE(open_device(client, "sim:ecal").empty()); // the sim lists the module while it is open
  manager->request(client, request(2, "devices.discover"));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
  std::map<std::string, std::string> roles;
  for(auto const &device : (*answer)["result"]["devices"]) {
    roles[device["address"].get<std::string>()] = device.value("role", "");
  }
  EXPECT_EQ(roles["sim:ecal"], "calibration_module");
  EXPECT_EQ(roles["sim:analyzer"], "");
}

TEST_F(Server, DiscoverOrderIsSortedAndStable) {
  ClientId const client = hello();
  std::vector<std::vector<std::string>> rounds;
  for(int round = 0; round < 5; ++round) {
    int const id = ++next_id;
    manager->request(client, request(id, "devices.discover"));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("result")) << answer->dump();
    std::vector<std::tuple<std::string, std::string, std::string>> keys;
    std::vector<std::string> addresses;
    for(auto const &device : (*answer)["result"]["devices"]) {
      auto const address = device["address"].get<std::string>();
      keys.emplace_back(address.substr(0, address.find(':')), device["label"].get<std::string>(), address);
      addresses.push_back(address);
    }
    EXPECT_TRUE(std::ranges::is_sorted(keys));
    rounds.push_back(std::move(addresses));
  }
  for(auto const &addresses : rounds) {
    EXPECT_EQ(addresses, rounds.front());
  }
}

TEST_F(Server, DevicesListIsSortedByAddressNotById) {
  ClientId const client = hello();
  // In the reverse order of their addresses: the list follows the addresses, not the ids.
  std::string const second = open_device(client, "sim:analyzer?seed=2");
  std::string const first = open_device(client, "sim:analyzer?seed=1");
  ASSERT_FALSE(first.empty());
  ASSERT_FALSE(second.empty());
  int const id = ++next_id;
  manager->request(client, request(id, "devices.list"));
  auto const listed = wait_answer(*manager, client, id);
  ASSERT_TRUE(listed.has_value());
  auto const &devices = (*listed)["result"]["devices"];
  ASSERT_EQ(devices.size(), 2U);
  EXPECT_EQ(devices[0]["device"], first);
  EXPECT_EQ(devices[1]["device"], second);
}

TEST_F(Server, OpeningAnOpenAddressReturnsItsId) {
  ClientId const client = hello();
  std::string const first = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(first.empty());
  // Without a discovery there is no serial, so the plugin's counter names the device.
  EXPECT_EQ(first, "sim_1");

  manager->request(client, request(3, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const again = wait_answer(*manager, client, 3);
  ASSERT_TRUE(again.has_value());
  ASSERT_TRUE(again->contains("result")) << again->dump();
  EXPECT_EQ((*again)["result"]["device"], first);

  manager->request(client, request(4, "devices.list"));
  auto const listed = wait_answer(*manager, client, 4);
  ASSERT_TRUE(listed.has_value());
  ASSERT_EQ((*listed)["result"]["devices"].size(), 1U);
  EXPECT_EQ((*listed)["result"]["devices"][0]["device"], first);
  EXPECT_FALSE((*listed)["result"]["devices"][0].contains("controller"));
}

TEST_F(Server, DevicesListCarriesTheSerial) {
  ClientId const client = hello();
  // Id 3 keeps clear of the id open_device takes from the fixture counter.
  manager->request(client, request(3, "devices.discover"));
  ASSERT_TRUE(wait_answer(*manager, client, 3).has_value());
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());

  manager->request(client, request(4, "devices.list"));
  auto const listed = wait_answer(*manager, client, 4);
  ASSERT_TRUE(listed.has_value());
  ASSERT_EQ((*listed)["result"]["devices"].size(), 1U);
  EXPECT_EQ((*listed)["result"]["devices"][0]["device"], device);
  EXPECT_EQ((*listed)["result"]["devices"][0]["label"], "Simulated analyzer");
  EXPECT_EQ((*listed)["result"]["devices"][0]["serial"], "sim-1");
}

TEST_F(Server, WatchSendsTheSchemaAndAllValues) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);

  auto const schema = wait_event(*manager, client, "device.schema");
  ASSERT_TRUE(schema.has_value());
  EXPECT_EQ((*schema)["device"], device);
  EXPECT_GT((*schema)["schema"]["parameters"].size(), 10U);

  auto const values = wait_event(*manager, client, "device.values");
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ((*values)["device"], device);
  EXPECT_GT((*values)["values"].size(), 10U); // every readable parameter
  EXPECT_TRUE((*values)["settings_sequence"].is_number_integer());
}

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

// The civil date is Hinnant's algorithm inverted.
std::int64_t epoch_seconds(std::string const &text) {
  auto const part = [&text](std::size_t from, std::size_t width) { return std::stoll(text.substr(from, width)); };
  auto const year = part(0, 4);
  auto const month = part(5, 2);
  auto const day = part(8, 2);
  auto const shifted_year = year - (month <= 2 ? 1 : 0);
  auto const era = (shifted_year >= 0 ? shifted_year : shifted_year - 399) / 400;
  auto const year_of_era = shifted_year - (era * 400);
  auto const day_of_year = ((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5) + day - 1;
  auto const day_of_era = (year_of_era * 365) + (year_of_era / 4) - (year_of_era / 100) + day_of_year;
  auto const days = (era * 146097) + day_of_era - 719468;
  return (days * 86400) + (part(11, 2) * 3600) + (part(14, 2) * 60) + part(17, 2);
}

std::int64_t epoch_now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

std::optional<nlohmann::json> wait_values_of(DeviceManager &manager, ClientId const &client, std::string_view parameter,
                                             std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto params = wait_event(manager, client, "device.values", std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!params) {
      return std::nullopt;
    }
    if(params->contains("values") && (*params)["values"].contains(parameter)) {
      return params;
    }
  }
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

TEST_F(Server, AWatcherGetsTheSpectrumWhenTheDeviceSwitchesToAnalyzerMode) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const set_mode = [&](int id, std::string const &mode) {
    manager->request(client,
                     request(id, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"mode", mode})})}}));
    return wait_answer(*manager, client, id);
  };
  ASSERT_TRUE(set_mode(6, "generator").has_value());
  watch(client, device); // the schema of generator mode has no spectrum stream
  ASSERT_TRUE(set_mode(7, "analyzer").has_value());
  bool frame = false;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!frame && std::chrono::steady_clock::now() < end) {
    auto message = next_message(*manager, client, std::chrono::milliseconds(100));
    frame = message && message->frame != nullptr;
  }
  EXPECT_TRUE(frame);
}

TEST_F(Server, TheCacheDropsTheValuesOfTheModeTheDeviceLeft) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(
      client, request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "generator"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 6).has_value());

  ClientId const reader = hello(); // a read without refresh is answered from the cache
  manager->request(reader, request(7, "device.read", {{"device", device}}));
  auto const cached = wait_answer(*manager, reader, 7);
  ASSERT_TRUE(cached.has_value());
  ASSERT_TRUE(cached->contains("result")) << cached->dump();
  EXPECT_TRUE((*cached)["result"]["values"].contains("generator.frequency")) << cached->dump();
  EXPECT_FALSE((*cached)["result"]["values"].contains("rbw")) << "a value of the analyzer mode stayed: " << cached->dump();
}

TEST_F(Server, AWatcherGetsTheTwoDimensionalFramesOfDpxMode) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client,
                   request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "dpx"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 6).has_value());
  watch(client, device);
  std::shared_ptr<std::string const> persistence;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(persistence == nullptr && std::chrono::steady_clock::now() < end) {
    auto message = next_message(*manager, client, std::chrono::milliseconds(100));
    if(message && message->frame != nullptr && frame_header(message->frame)["stream"] == "persistence") {
      persistence = message->frame;
    }
  }
  ASSERT_NE(persistence, nullptr);
  auto const header = frame_header(persistence);
  EXPECT_EQ(header["y"]["unit"], "dBm") << header.dump();
  EXPECT_EQ(header["y"]["count"], 51);
  EXPECT_EQ(frame_levels(*persistence).size(), 101U * 51U);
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

TEST_F(Server, TheFrameHeaderCarriesTheInputWarning) {
  // The sim's maximum is +20 dBm.
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);

  // The default tone is at −40 dBm.
  auto const clean = wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; });
  ASSERT_TRUE(clean.has_value());
  EXPECT_FALSE(clean->contains("input_warning"));

  auto const write = [&](int id, double tone_dbm) {
    manager->request(client, request(id, "device.write",
                                     {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"tone.level", tone_dbm})})}}));
    ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  };
  auto const with_state = [](std::string const &state) {
    return [state](nlohmann::json const &header) { return header.contains("input_warning") && header["input_warning"]["state"] == state; };
  };

  // 5 dB below the maximum.
  write(6, 15.0);
  auto const near = wait_frame_header(*manager, client, with_state("near"));
  ASSERT_TRUE(near.has_value()) << "no near-warning frame arrived";
  EXPECT_DOUBLE_EQ((*near)["input_warning"]["max"], 20.0);
  auto const level = (*near)["input_warning"]["level"].get<double>();
  EXPECT_GE(level, 10.0);
  EXPECT_LT(level, 20.0);

  write(7, 30.0);
  auto const over = wait_frame_header(*manager, client, with_state("over"));
  ASSERT_TRUE(over.has_value()) << "no over-warning frame arrived";
  EXPECT_GE((*over)["input_warning"]["level"].get<double>(), 20.0);
}

TEST_F(Server, ADeviceClosesOnlyAfterItsLastUser) {
  ClientId const opener = hello();
  ClientId const second = hello();
  ClientId const watcher = hello();
  std::string const device = open_device(opener, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  ASSERT_EQ(open_device(second, "sim:analyzer?speed=1000"), device); // uses it by the open alone
  watch(watcher, device);                                            // and by the watch alone
  watch(opener, device);

  auto const close = [&](ClientId const &client, int id, nlohmann::json params = nlohmann::json::object()) {
    params["device"] = device;
    manager->request(client, request(id, "device.close", params));
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value());
    return answer.value_or(nlohmann::json::object());
  };
  auto const open_count = [&](ClientId const &client, int id) {
    manager->request(client, request(id, "devices.list"));
    return wait_answer(*manager, client, id).value()["result"]["devices"].size();
  };

  EXPECT_EQ(close(opener, 90, {{"force", 1}})["error"]["code"], "bad_request");
  EXPECT_EQ(close(opener, 91)["result"], (nlohmann::json{{"closed", false}, {"users", 2}}));
  EXPECT_FALSE(wait_event(*manager, watcher, "device.closed", std::chrono::milliseconds(300)).has_value());
  EXPECT_EQ(close(second, 92)["result"], (nlohmann::json{{"closed", false}, {"users", 1}}));
  // a client that uses it no more and closes again changes nothing
  EXPECT_EQ(close(second, 93)["result"], (nlohmann::json{{"closed", false}, {"users", 1}}));
  EXPECT_EQ(open_count(second, 94), 1U);
  EXPECT_EQ(close(watcher, 95)["result"], (nlohmann::json{{"closed", true}}));
}

TEST_F(Server, ADisconnectLeavesTheDeviceOpenAndEndsTheUse) {
  ClientId const gone = hello();
  std::string const device = open_device(gone, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(gone, device);
  manager->disconnect(gone);

  ClientId const other = hello();
  manager->request(other, request(90, "devices.list"));
  EXPECT_EQ(wait_answer(*manager, other, 90).value()["result"]["devices"].size(), 1U);
  // nobody uses it, so anyone may close it
  manager->request(other, request(91, "device.close", {{"device", device}}));
  EXPECT_EQ(wait_answer(*manager, other, 91).value()["result"], (nlohmann::json{{"closed", true}}));
}

TEST_F(Server, AClientClosingADeviceAnotherUsesTellsTheOtherWhy) {
  ClientId const closer = hello();
  ClientId const user = hello();
  std::string const device = open_device(closer, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(closer, device);
  watch(user, device);
  ASSERT_TRUE(wait_event(*manager, user, "device.schema").has_value());

  manager->request(closer, request(90, "device.close", {{"device", device}, {"force", true}}));
  auto const own = wait_event(*manager, closer, "device.closed");
  ASSERT_TRUE(own.has_value());
  EXPECT_TRUE((*own)["reason"].is_null()) << own->dump();
  auto const other = wait_event(*manager, user, "device.closed");
  ASSERT_TRUE(other.has_value());
  ASSERT_TRUE((*other)["reason"].is_object()) << other->dump();
  EXPECT_EQ((*other)["reason"]["message"], "closed by another client");
  EXPECT_EQ((*other)["reason"]["code"], "cancelled");

  manager->request(user, request(91, "device.write", {{"device", device}, {"changes", nlohmann::json::array()}}));
  auto const answer = wait_answer(*manager, user, 91);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["error"]["code"], "no_such_device") << answer->dump();
}

TEST(SendQueue, QueuedValuesAreMergedPerId) {
  SendQueue queue;
  auto const values = [](std::string const &device, nlohmann::json params) {
    return nlohmann::json{{"event", "device.values"}, {"params", {{"device", device}, {"values", std::move(params)}, {"settings_sequence", 1}}}};
  };
  queue.push_text(values("d1", {{"rbw", 1.0}}));
  queue.push_text(values("d1", {{"rbw", 2.0}, {"detector", "peak"}}));
  auto const merged = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(merged.has_value());
  auto const &text = std::get<nlohmann::json>(*merged);
  EXPECT_EQ(text["params"]["values"].size(), 2U);
  EXPECT_EQ(text["params"]["values"]["rbw"], 2.0);

  queue.push_text(values("d2", {{"rbw", 3.0}}));
  auto const second = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(std::get<nlohmann::json>(*second)["params"]["device"], "d2");

  queue.set_streams("d1", {{"spectrum", "latest"}, {"rx", "none"}});
  auto const bytes = [](std::string const &what) { return std::make_shared<std::string const>(what); };
  queue.push_frame("d1", "rx", bytes("dropped"));
  queue.push_frame("d1", "spectrum", bytes("older"));
  queue.push_frame("d1", "spectrum", bytes("newer"));
  auto const frame = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(*std::get<rfbench::server::EncodedFrame>(*frame), "newer");
  EXPECT_FALSE(queue.pop(std::chrono::milliseconds(10)).has_value());
}

TEST(SendQueue, ANoneStreamDropsTheFrameItAlreadyHolds) {
  SendQueue queue;
  queue.set_streams("d1", {{"spectrum", "latest"}});
  queue.push_frame("d1", "spectrum", std::make_shared<std::string const>("held"));
  queue.set_streams("d1", {{"spectrum", "none"}});
  EXPECT_FALSE(queue.pop(std::chrono::milliseconds(10)).has_value());
}

// "" when no frame waits.
std::string pop_frame(SendQueue &queue) {
  auto const out = queue.pop(std::chrono::milliseconds(0));
  return out.has_value() ? *std::get<rfbench::server::EncodedFrame>(*out) : std::string{};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper
void push_numbered(SendQueue &queue, std::string const &stream, std::size_t count, std::size_t size = 0) {
  for(std::size_t i = 0; i < count; ++i) {
    std::string bytes = std::to_string(i);
    bytes.resize(std::max(size, bytes.size()), ' ');
    queue.push_frame("d1", stream, std::make_shared<std::string const>(std::move(bytes)));
  }
}

TEST(SendQueue, AnAllStreamKeepsItsFramesInOrderAndDropsTheOldestPast1024) {
  // The client never pops while the frames come in.
  SendQueue queue;
  queue.set_streams("d1", {{"rx", "all"}});
  push_numbered(queue, "rx", SendQueue::all_max_frames + 3);
  for(std::size_t i = 3; i < SendQueue::all_max_frames + 3; ++i) {
    ASSERT_EQ(pop_frame(queue), std::to_string(i));
  }
  EXPECT_EQ(pop_frame(queue), "");
}

TEST(SendQueue, AnAllStreamHoldsNoMoreThanItsByteBound) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", "all"}});
  constexpr std::size_t size = std::size_t{1} << 20U;
  constexpr std::size_t kept = SendQueue::all_max_bytes / size;
  push_numbered(queue, "rx", kept + 5, size);
  std::size_t count = 0;
  std::size_t first = 0;
  for(std::string frame = pop_frame(queue); !frame.empty(); frame = pop_frame(queue)) {
    first = count == 0 ? std::stoul(frame) : first;
    ++count;
  }
  EXPECT_EQ(count, kept);
  EXPECT_EQ(first, 5U);

  // A single frame over the bound is still delivered.
  queue.push_frame("d1", "rx", std::make_shared<std::string const>(SendQueue::all_max_bytes + 1, 'x'));
  EXPECT_EQ(pop_frame(queue).size(), SendQueue::all_max_bytes + 1);
}

TEST(SendQueue, TheStreamsTakeTurns) {
  SendQueue queue;
  queue.set_streams("d1", {{"1", "all"}, {"2", "all"}, {"3", "all"}});
  for(std::string const stream : {"1", "1", "2", "2", "3", "3"}) {
    queue.push_frame("d1", stream, std::make_shared<std::string const>(stream));
  }
  std::string order;
  for(std::string frame = pop_frame(queue); !frame.empty(); frame = pop_frame(queue)) {
    order += frame;
  }
  EXPECT_EQ(order, "123123");
}

TEST(SendQueue, TextGoesBeforeQueuedFramesAndAFullStreamStarvesNoOther) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", "all"}, {"spectrum", "latest"}});
  push_numbered(queue, "rx", 3);
  queue.push_frame("d1", "spectrum", std::make_shared<std::string const>("trace"));
  queue.push_text({{"id", 1}, {"result", nlohmann::json::object()}});
  auto const first = queue.pop(std::chrono::milliseconds(0));
  ASSERT_TRUE(first.has_value());
  EXPECT_TRUE(std::holds_alternative<nlohmann::json>(*first));
  EXPECT_EQ(pop_frame(queue), "0");
  EXPECT_EQ(pop_frame(queue), "trace");
  EXPECT_EQ(pop_frame(queue), "1");
  EXPECT_EQ(pop_frame(queue), "2");
}

TEST_F(Server, TwoClientsGetOneFrameAtTheSameAddress) {
  ClientId const first = hello();
  ClientId const second = hello();
  std::string const device = open_device(first, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(first, device);
  watch(second, device);
  std::map<std::uint64_t, std::shared_ptr<std::string const>> seen;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(std::chrono::steady_clock::now() < end) {
    for(ClientId const &client : {first, second}) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(50));
      if(!message || message->frame == nullptr) {
        continue;
      }
      auto const decoded = device::decode_frame(*message->frame);
      ASSERT_TRUE(decoded.has_value());
      auto const [held, fresh] = seen.try_emplace(decoded->second.sequence, message->frame);
      if(!fresh) {
        EXPECT_EQ(held->second.get(), message->frame.get());
        return;
      }
    }
  }
  FAIL() << "no frame reached both clients";
}

TEST_F(Server, ASlowClientGetsOnlyTheNewestFrameAndEveryTextMessage) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_event(*manager, client, "device.schema").has_value());
  ASSERT_TRUE(wait_event(*manager, client, "device.values").has_value());

  // The client reads nothing for a while: the queue keeps the newest frame of the stream.
  for(int i = 0; i < 3; ++i) {
    manager->request(client,
                     request(10 + i, "device.write",
                             {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"tone.frequency", 101000000.0 + i})})}}));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::shared_ptr<std::string const> frame;
  std::set<int> answered;
  double last_frequency = 0;
  auto const end = std::chrono::steady_clock::now() + limit;
  while((frame == nullptr || answered.size() < 3) && std::chrono::steady_clock::now() < end) {
    auto message = next_message(*manager, client);
    if(!message) {
      continue;
    }
    if(message->frame != nullptr) {
      if(frame == nullptr) {
        frame = message->frame;
      }
      continue;
    }
    auto const &text = message->text;
    if(text.value("event", std::string{}) == "device.values" && text["params"]["values"].contains("tone.frequency")) {
      last_frequency = text["params"]["values"]["tone.frequency"].get<double>();
    }
    if(text.contains("id") && text["id"].is_number_integer()) {
      EXPECT_TRUE(text.contains("result")) << text.dump();
      answered.insert(text["id"].get<int>());
    }
  }
  EXPECT_EQ(answered, (std::set<int>{10, 11, 12}));
  EXPECT_EQ(last_frequency, 101000002.0);
  ASSERT_NE(frame, nullptr);
  auto const decoded = rfbench::device::decode_frame(*frame);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
  EXPECT_GT(decoded->second.sequence, 5U);
}

TEST_F(Server, AWatchDuringALongSweepGetsTheBusyState) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1");
  ASSERT_FALSE(device.empty());
  manager->request(
      client, request(6, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep_time", 600.0})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 6).has_value());
  watch(client, device);

  auto const busy = wait_event(*manager, client, "device.busy");
  ASSERT_TRUE(busy.has_value());
  EXPECT_EQ((*busy)["device"], device);
  EXPECT_TRUE((*busy)["busy"].get<bool>());
  ASSERT_TRUE((*busy)["until"].is_string());
  auto const ahead = epoch_seconds((*busy)["until"].get<std::string>()) - epoch_now();
  EXPECT_GE(ahead, 590);
  EXPECT_LE(ahead, 610);
  // The sweep runs for 600 s.
  EXPECT_FALSE(wait_frame_header(
                   *manager, client, [](nlohmann::json const &header) { return !header.contains("swept"); }, std::chrono::milliseconds(200))
                   .has_value());

  ClientId const later = hello();
  watch(later, device);
  auto const cached = wait_event(*manager, later, "device.busy");
  ASSERT_TRUE(cached.has_value());
  EXPECT_TRUE((*cached)["busy"].get<bool>());
  ASSERT_TRUE((*cached)["until"].is_string());
  auto const later_ahead = epoch_seconds((*cached)["until"].get<std::string>()) - epoch_now();
  EXPECT_GE(later_ahead, 590);
  EXPECT_LE(later_ahead, 610);
}

TEST_F(Server, AResponseForADisconnectedClientIsDropped) {
  ClientId const leaving = hello();
  ClientId const staying = hello();
  std::string const device = open_device(leaving, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(leaving, request(6, "device.read", {{"device", device}, {"refresh", true}}));
  manager->disconnect(leaving);

  // The device reads in order: the answer to this refresh comes after the read of the client that left.
  manager->request(staying, request(2, "device.read", {{"device", device}, {"refresh", true}}));
  auto const answer = wait_answer(*manager, staying, 2);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  manager->request(staying, request(3, "devices.list"));
  auto const listed = wait_answer(*manager, staying, 3);
  ASSERT_TRUE(listed.has_value());
  EXPECT_EQ((*listed)["result"]["devices"].size(), 1U);
}

TEST_F(Server, ADeviceThatDisconnectsIsRemoved) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000&disconnect_after=3");
  ASSERT_FALSE(device.empty());
  watch(client, device);

  // The device delivers its sweeps and then goes away.
  int frames = 0;
  std::optional<nlohmann::json> closed;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!closed.has_value() && std::chrono::steady_clock::now() < end) {
    auto message = next_message(*manager, client, std::chrono::milliseconds(100));
    if(!message) {
      continue;
    }
    if(message->frame != nullptr) {
      ++frames;
      continue;
    }
    if(message->text.value("event", std::string{}) == "device.closed") {
      nlohmann::json params = message->text.at("params");
      closed = std::optional<nlohmann::json>{std::move(params)};
    }
  }
  EXPECT_GT(frames, 0);
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ((*closed)["reason"]["code"], "disconnected");

  manager->request(client, request(9, "devices.list"));
  auto const listed = wait_answer(*manager, client, 9);
  ASSERT_TRUE(listed.has_value());
  EXPECT_EQ((*listed)["result"]["devices"].size(), 0U);
}

TEST_F(Server, ClosingADeviceSendsClosedOnceAndRemovesIt) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_event(*manager, client, "device.schema").has_value());

  manager->request(client, request(9, "device.close", {{"device", device}}));
  auto const answer = wait_answer(*manager, client, 9);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();

  auto const closed = wait_event(*manager, client, "device.closed");
  ASSERT_TRUE(closed.has_value());
  EXPECT_TRUE(closed->contains("reason"));
  EXPECT_TRUE((*closed)["reason"].is_null());
  EXPECT_FALSE(wait_event(*manager, client, "device.closed", std::chrono::milliseconds(300)).has_value());

  manager->request(client, request(10, "devices.list"));
  auto const listed = wait_answer(*manager, client, 10);
  ASSERT_TRUE(listed.has_value());
  EXPECT_EQ((*listed)["result"]["devices"].size(), 0U);
}

TEST_F(Server, AReopenAfterACloseKeepsTheIdAndFramesFlowAfterTheNewWatch) {
  ClientId const owner = hello();
  ClientId const other = hello();
  std::string const device = open_device(owner, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(other, device);
  int const close_id = ++next_id;
  manager->request(owner, request(close_id, "device.close", {{"device", device}, {"force", true}}));
  int const open_id = ++next_id;
  manager->request(other, request(open_id, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const texts = texts_until(*manager, other, open_id);
  ASSERT_FALSE(texts.empty());
  ASSERT_TRUE(texts.back().contains("result")) << texts.back().dump();
  EXPECT_EQ(texts.back()["result"]["device"], device);
  bool closed_first = false;
  for(auto const &text : texts) {
    closed_first = closed_first || text.value("event", std::string{}) == "device.closed";
  }
  EXPECT_TRUE(closed_first) << "the watcher did not hear device.closed before the answer of the new open";
  watch(other, device);
  bool framed = false;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!framed && std::chrono::steady_clock::now() < end) {
    auto const message = next_message(*manager, other, std::chrono::milliseconds(200));
    framed = message.has_value() && message->frame != nullptr;
  }
  EXPECT_TRUE(framed);
}

TEST_F(Server, DestroyingTheManagerWithOpenDevicesReturns) {
  ClientId const client = manager->connect();
  manager->request(client, request(1, "hello", {{"client", "test"}, {"protocol", 2}}));
  ASSERT_TRUE(wait_answer(*manager, client, 1).has_value());
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager.reset(); // the destructor closes the device and returns
}

TEST_F(Server, AnOpenThatFailsAtStartAnswersWithTheError) {
  ClientId const client = hello();
  manager->request(client, request(2, "device.open", {{"address", "sim:analyzer?speed=1000&fail_open=1"}}));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "io_error");

  manager->request(client, request(3, "devices.list"));
  auto const listed = wait_answer(*manager, client, 3);
  ASSERT_TRUE(listed.has_value());
  EXPECT_EQ((*listed)["result"]["devices"].size(), 0U);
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

// The frame statistics are logged every 10 s.
nlohmann::json frame_header(std::string const &bytes) {
  std::uint32_t length = 0;
  for(std::size_t const byte : {0U, 1U, 2U, 3U}) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(byte))) << (8U * byte);
  }
  return nlohmann::json::parse(bytes.substr(4, length));
}

std::optional<nlohmann::json> wait_frame(DeviceManager &manager, ClientId const &client, std::function<bool(nlohmann::json const &)> const &accept) {
  auto const end = std::chrono::steady_clock::now() + limit;
  while(std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client, std::chrono::milliseconds(200));
    if(!message.has_value() || message->frame == nullptr) {
      continue;
    }
    nlohmann::json header = frame_header(*message->frame);
    if(accept(header)) {
      return std::optional<nlohmann::json>{std::move(header)};
    }
  }
  return std::nullopt;
}

/** From 3 counted sweeps or more. The device is stopped, as a running one may replace the first frames before the client takes them. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper
bool counts_anew_after_a_reset(DeviceManager &manager, ClientId const &client, std::string const &device) {
  int id = 9000;
  auto const ask = [&](char const *method, nlohmann::json params) {
    params["device"] = device;
    manager.request(client, {{"id", ++id}, {"method", method}, {"params", std::move(params)}});
  };
  auto const answered = [&] {
    auto const answer = wait_answer(manager, client, id);
    return answer.has_value() && answer->contains("result");
  };
  auto const run = [&](bool running) { ask("device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"continuous", running})})}}); };
  run(false);
  if(!answered()) {
    return false;
  }
  // the frames may come before the answers: the sweep that ran at the stop, and this one
  ask("measure.reset", {{"stream", "spectrum"}});
  ask("device.run", {{"action", "single_sweep"}});
  auto const anew =
      wait_frame(manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() < 3; });
  run(true);
  return answered() && anew.has_value();
}

/** One channel on a 2-point grid; two_dimensional adds a y axis of 2 rows. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): stream and channel are different protocol fields; a wrapper type adds noise
device::Frame load_test_frame(device::Id const &stream, device::Id const &channel, std::string const &unit, bool two_dimensional = false) {
  device::Frame frame;
  frame.stream = stream;
  frame.sequence = 1;
  frame.settings_sequence = 1;
  frame.x = device::Axis{.points = device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
  if(two_dimensional) {
    frame.y = device::Axis{.points = device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "s"};
    frame.channels.push_back(device::Channel{.id = channel, .unit = unit, .data = std::vector<float>{-10.0F, -20.0F, -30.0F, -40.0F}});
  } else {
    frame.channels.push_back(device::Channel{.id = channel, .unit = unit, .data = std::vector<float>{-10.0F, -20.0F}});
  }
  return frame;
}

/** {"base64": ...}; `extra` holds the header fields beyond the frame's own. */
nlohmann::json frame_file(device::Frame const &frame, nlohmann::json const &extra = nullptr) {
  std::string const bytes = device::encode_frame(frame, "d1", extra);
  device::Bytes raw(bytes.size());
  for(std::size_t index = 0; index < bytes.size(); ++index) {
    raw[index] = static_cast<std::byte>(bytes[index]);
  }
  return device::to_json(device::Value{std::move(raw)});
}

TEST_F(Server, MeasureSetSendsTheClientProcessedFramesWithItsMarkerReadouts) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}},
                                                        {{"id", "m2"}, {"kind", "next_peak"}, {"of", "m1"}, {"reference", "m1"}},
                                                        {{"id", "m3"}, {"kind", "ndb"}, {"of", "m1"}, {"db", 3.0}},
                                                        {{"id", "m4"}, {"kind", "peak"}, {"track", false}}});
  manager->request(
      client,
      request(
          50, "measure.set",
          {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 4}, {"excursion", 0.0}, {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 50);
  ASSERT_TRUE(answer.has_value());
  auto const &markers_answer = (*answer)["result"]["markers"];
  ASSERT_EQ(markers_answer.size(), 4U);
  EXPECT_EQ(markers_answer[0]["kind"], "peak");
  EXPECT_EQ(markers_answer[1]["kind"], "next_peak");
  EXPECT_EQ(markers_answer[1]["of"], "m1");
  EXPECT_EQ(markers_answer[3]["track"], false);
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() >= 4; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_EQ(measure["trace_mode"], "average");
  EXPECT_EQ(measure["average_count"], 4);
  auto const &peak = measure["markers"][0];
  EXPECT_TRUE(peak["found"].get<bool>());
  EXPECT_NEAR(peak["x"].get<double>(), 100e6, 20e3); // the sim's tone
  EXPECT_NEAR(peak["y"].get<double>(), -40.0, 1.0);
  EXPECT_EQ(peak["unit"], "dBm");
  auto const &next = measure["markers"][1];
  EXPECT_TRUE(next["found"].get<bool>());
  EXPECT_LT(next["dy"].get<double>(), -40.0); // a noise peak, far below the tone: excursion 0 takes any peak
  auto const &ndb = measure["markers"][2];
  EXPECT_TRUE(ndb["found"].get<bool>());
  EXPECT_NEAR(ndb["bandwidth"].get<double>(), ndb["right"].get<double>() - ndb["left"].get<double>(), 1);
  auto const &fixed = measure["markers"][3];
  EXPECT_TRUE(fixed["found"].get<bool>());
  EXPECT_NEAR(fixed["x"].get<double>(), 100e6, 20e3); // placed once on the tone, then an x marker there

  // Reset restarts the average.
  EXPECT_TRUE(counts_anew_after_a_reset(*manager, client, device));
  manager->request(client, request(52, "measure.set", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  EXPECT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
}

TEST_F(Server, MeasureSetRefusesSettingsThatBreakARule) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const points = nlohmann::json::array({nlohmann::json{{"x", 0}, {"y", 0}}, nlohmann::json{{"x", 1}, {"y", 0}}});
  nlohmann::json const bands = nlohmann::json::array({nlohmann::json{{"f1", 0}, {"f2", 1}, {"max", 1}}});
  nlohmann::json const bad_limit = nlohmann::json{{"id", "L1"}, {"kind", "upper"}, {"format", "sometimes"}, {"unit", "dB"}, {"points", points}};
  nlohmann::json const bad_ripple = nlohmann::json{{"id", "R1"}, {"format", "sometimes"}, {"bands", bands}};
  std::vector<nlohmann::json> const refused{
      {{"device", device}, {"stream", "nope"}},
      {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "sometimes"}},
      {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 1}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "ndb"}, {"of", "m0"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"track", "no"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"excursion", -1.0}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"math", "M1"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"offset", 201.0}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"smoothing", 101.0}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"delay_aperture", 0}},
      {{"device", device}, {"stream", "spectrum"}, {"delay_aperture", 4.0}, {"delay_aperture_unit", "points"}},
      {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({bad_limit})}},
      {{"device", device}, {"stream", "spectrum"}, {"ripple", nlohmann::json::array({bad_ripple})}},
  };
  int id = 60;
  for(auto const &params : refused) {
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
  }
  manager->request(client, request(++id, "measure.set", {{"device", "d99"}, {"stream", "spectrum"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "no_such_device");
}

nlohmann::json limit_file(std::string const &text) {
  device::Bytes raw(text.size());
  for(std::size_t index = 0; index < text.size(); ++index) {
    raw[index] = static_cast<std::byte>(text[index]);
  }
  return device::to_json(device::Value{std::move(raw)});
}

std::string limit_file_text(nlohmann::json const &file) {
  auto const decoded = device::value_from_json(file, device::Type::bytes);
  if(!decoded.has_value()) {
    return {};
  }
  auto const &raw = std::get<device::Bytes>(decoded.value());
  std::string out(raw.size(), '\0');
  for(std::size_t index = 0; index < raw.size(); ++index) {
    out[index] = static_cast<char>(raw[index]);
  }
  return out;
}

// Flat, over the whole frequency range.
nlohmann::json limit_params(double level) {
  nlohmann::json points = nlohmann::json::array();
  points.push_back(nlohmann::json{{"x", 0}, {"y", level}});
  points.push_back(nlohmann::json{{"x", 2e9}, {"y", level}});
  return nlohmann::json{{"id", "L1"}, {"name", "test line"}, {"kind", "upper"}, {"unit", "dBm"}, {"points", points}};
}

TEST_F(Server, LimitLinesReachTheFrameHeaderWithTheirVerdicts) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The sim's tone is at −40 dBm.
  manager->request(
      client, request(50, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("limits"); });
  ASSERT_TRUE(header.has_value());
  auto const &limits = (*header)["measure"]["limits"];
  EXPECT_FALSE(limits["passed"].get<bool>());
  auto const &failing = limits["lines"][0];
  EXPECT_EQ(failing["id"], "L1");
  EXPECT_EQ(failing["name"], "test line");
  EXPECT_FALSE(failing["passed"].get<bool>());
  EXPECT_NEAR(failing["worst_margin"].get<double>(), -10.0, 3.0); // the tone stands 10 dB above the line
  EXPECT_GT(failing["ranges"].size(), 0U);
  EXPECT_EQ(failing["unit"], "dBm");
  EXPECT_TRUE(failing["worst_x"].get<double>() > 0);
  manager->request(
      client, request(51, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-30.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 51).has_value());
  auto const passing = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(passing.has_value());
  EXPECT_NEAR((*passing)["measure"]["limits"]["lines"][0]["worst_margin"].get<double>(), 10.0, 3.0);
  // A line in a unit the trace does not have is skipped.
  auto other = limit_params(-30.0);
  other["unit"] = "dBuV";
  manager->request(client, request(52, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({other})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  auto const skipped = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") &&
           !head["measure"]["limits"]["lines"][0]["reason"].get<std::string>().empty();
  });
  ASSERT_TRUE(skipped.has_value());
  EXPECT_FALSE((*skipped)["measure"]["limits"].contains("passed"));
}

TEST_F(Server, LimitImportParsesCsvAndExportReturnsTheLine) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 60;
  manager->request(
      client,
      request(++id, "measure.limit.import",
              {{"device", device}, {"stream", "spectrum"}, {"file", limit_file("# unit=dBm interp=lin kind=upper\nx,y\n9e6,-10\n1.1e8,-30\n")}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &lines = (*answer)["result"]["limits"];
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(lines[0]["id"], "L1");
  EXPECT_EQ(lines[0]["kind"], "upper");
  EXPECT_EQ(lines[0]["unit"], "dBm");
  EXPECT_EQ(lines[0]["interp"], "lin");
  ASSERT_EQ(lines[0]["points"].size(), 2U);
  EXPECT_DOUBLE_EQ(lines[0]["points"][0]["x"].get<double>(), 9e6);
  EXPECT_DOUBLE_EQ(lines[0]["points"][1]["y"].get<double>(), -30.0);
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("limits"); });
  ASSERT_TRUE(header.has_value());
  ASSERT_EQ((*header)["measure"]["limits"]["lines"].size(), 1U);
  EXPECT_EQ((*header)["measure"]["limits"]["lines"][0]["id"], "L1");
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L1"}}));
  auto const json_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(json_answer.has_value());
  auto const exported = nlohmann::json::parse(limit_file_text((*json_answer)["result"]["file"]));
  EXPECT_EQ(exported["id"], "L1");
  EXPECT_EQ(exported["unit"], "dBm");
  ASSERT_EQ(exported["points"].size(), 2U);
  EXPECT_DOUBLE_EQ(exported["points"][0]["y"].get<double>(), -10.0);
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L1"}, {"format", "csv"}}));
  auto const csv_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(csv_answer.has_value());
  EXPECT_EQ(limit_file_text((*csv_answer)["result"]["file"]), "# unit=dBm interp=lin kind=upper\nx,y\n9e+06,-10\n1.1e+08,-30\n");
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L9"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "bad_request");
  EXPECT_EQ((*missing)["error"]["message"], "the stream has no limit line L9");
}

TEST_F(Server, LimitImportMergesJsonLinesAndRefusesBrokenRules) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 70;
  // The JSON import replaces L1 by its id and appends a second.
  manager->request(
      client, request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const flat = [](std::string const &id, std::string const &kind, double level) {
    nlohmann::json points = nlohmann::json::array();
    points.push_back(nlohmann::json{{"x", 0}, {"y", level}});
    points.push_back(nlohmann::json{{"x", 2e9}, {"y", level}});
    return nlohmann::json{{"id", id}, {"kind", kind}, {"unit", "dBm"}, {"points", points}};
  };
  auto const replaced = nlohmann::json::array({flat("L1", "lower", -60.0), flat("L2", "upper", -20.0)});
  manager->request(client,
                   request(++id, "measure.limit.import", {{"device", device}, {"stream", "spectrum"}, {"file", limit_file(replaced.dump())}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &lines = (*answer)["result"]["limits"];
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines[0]["id"], "L1");
  EXPECT_EQ(lines[0]["kind"], "lower"); // the imported L1 replaced the set one
  EXPECT_EQ(lines[1]["id"], "L2");
  manager->request(
      client,
      request(
          ++id, "measure.limit.import",
          {{"device", device},
           {"stream", "spectrum"},
           {"file",
            limit_file(
                R"({"id": "L3", "kind": "upper", "unit": "dB", "relative": true, "reference": "m9", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})")}}));
  auto const refused = wait_answer(*manager, client, id);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["code"], "bad_request");
  EXPECT_EQ((*refused)["error"]["message"], "limit L3: reference names no marker");
}

// The fuzz target's feed, kept as regression cases.
TEST_F(Server, LimitImportRefusesMalformedFiles) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string many_points = "# unit=dBm interp=lin\nx,y\n";
  for(int index = 0; index < 257; ++index) {
    many_points += std::format("{},0\n", index);
  }
  std::string too_large = "# unit=dBm interp=lin\nx,y\n";
  while(too_large.size() <= 65536) {
    too_large += "1e6,-1\n";
  }
  std::string nine_lines = "[";
  for(int index = 0; index < 9; ++index) {
    nine_lines += std::format(R"({{"id": "L{}", "kind": "upper", "unit": "dBm", "points": [{{"x": 0, "y": 0}}, {{"x": 1, "y": 0}}]}}{})", index,
                              index == 8 ? "" : ",");
  }
  nine_lines += "]";
  std::vector<std::pair<std::string, std::string>> const refused = {
      {"", "the CSV needs a header row"},
      {"not a limit file", "the CSV needs a header row"},
      {"{ broken", "the file is not JSON"},
      {"[1, 2]", "a limit must be an object with the limit fields"},
      {R"({"id": "L1", "kind": "sometimes", "unit": "dBm", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})", "limit L1: kind is not upper or lower"},
      {R"({"id": "L1", "kind": "upper", "interp": "cubic", "unit": "dBm", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})",
       "limit L1: interp is not lin or log"},
      {"# unit=dBm interp=cubic\nx,y\n1,2\n3,4\n", "the CSV header's interp is not lin or log"},
      {"# unit=dBm interp=lin kind=sideways\nx,y\n1,2\n3,4\n", "the CSV header's kind is not upper or lower"},
      {"# interp=lin\nx,y\n1,2\n3,4\n", "the CSV needs a header row"},
      {"# unit=dBm interp=lin\n1,2\n3,4\n", "the CSV row is not x,y"},
      {"# unit=dBm interp=lin\nx,y\n1,2,3\n", "the CSV row is not x,y"},
      {"# unit=dBm interp=lin\nx,y\na,b\n", "the CSV row is not x,y"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 1}, {"y": 2}]})", "limit L1: points are not {x, y} numbers"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 0, "y": 0}]})", "limit L1: a line needs at least 2 points"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 1, "y": 0}, {"x": 0, "y": 0}]})",
       "limit L1: the points are not ascending in x"},
      {many_points, "limit L1: a line holds more than 256 points"},
      {too_large, "the file is too large"},
      {nine_lines, "more than 8 limit lines"},
  };
  int id = 80;
  for(auto const &[file, reason] : refused) {
    manager->request(client, request(++id, "measure.limit.import", {{"device", device}, {"stream", "spectrum"}, {"file", limit_file(file)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << file;
    ASSERT_TRUE(answer->contains("error")) << file << " " << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file;
    EXPECT_EQ((*answer)["error"]["message"], reason) << file;
  }
}

// Over the sim's whole range.
nlohmann::json loss_params(std::string const &kind = "loss") {
  return nlohmann::json{{"name", "cable"}, {"kind", kind}, {"points", {{1, 10}, {1e10, 10}}}};
}

TEST_F(Server, AMarkerShowsAndGoesWithoutWaitingForASweep) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &header) { return !header.contains("swept"); }).has_value());
  manager->request(
      client, request(50, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"continuous", false})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  while(next_message(*manager, client, std::chrono::milliseconds(200)).has_value()) {
  }
  nlohmann::json const peak{{"id", "M1"}, {"kind", "peak"}};
  nlohmann::json const fixed{{"id", "M2"}, {"kind", "x"}, {"x", 1e8}};
  auto const markers_after = [&](int id, nlohmann::json const &markers) {
    manager->request(client, request(id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", markers}}));
    auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; });
    return header.has_value() && header->contains("measure") ? (*header)["measure"]["markers"].size() : 0;
  };
  EXPECT_EQ(markers_after(51, nlohmann::json::array({peak, fixed})), 2U);
  EXPECT_EQ(markers_after(52, nlohmann::json::array({peak})), 1U);
}

TEST_F(Server, ARunningSweepShowsOverTheSweepBeforeIt) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client, request(50, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep_time", 0.5})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const levels = [&](bool complete, bool swept) -> std::vector<float> {
    for(int attempt = 0; attempt < 60; ++attempt) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(!message.has_value() || message->frame == nullptr || frame_header(message->frame)["provenance"]["sweep_time"] != 0.5) {
        continue;
      }
      auto const decoded = rfbench::device::decode_frame(*message->frame);
      if(decoded.has_value() && decoded->second.complete == complete && decoded->second.swept.has_value() == swept) {
        return std::get<std::vector<float>>(decoded->second.channels.front().data);
      }
    }
    return {};
  };
  auto const first = levels(false, true);
  ASSERT_FALSE(first.empty());
  EXPECT_TRUE(std::isnan(first.back()));
  auto const whole = levels(true, false);
  auto const next = levels(false, true);
  ASSERT_FALSE(next.empty());
  EXPECT_EQ(next.back(), whole.back());
  EXPECT_NE(next.front(), whole.front());
}

TEST_F(Server, ALevelOffsetMovesTheTraceAndTheHeaderSaysByHowMuch) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const set = [&](int id, std::string const &stream, nlohmann::json const &offset) {
    manager->request(client, request(id, "measure.set", {{"device", device}, {"stream", stream}, {"level_offset", offset}}));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  ASSERT_TRUE(set(60, "spectrum", 20).contains("result"));
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("level_offset"); });
  ASSERT_TRUE(header.has_value());
  EXPECT_DOUBLE_EQ((*header)["measure"]["level_offset"].get<double>(), 20);
  EXPECT_FALSE((*header)["measure"].contains("transducers"));
  EXPECT_DOUBLE_EQ((*header)["provenance"]["level_offset"].get<double>(), 20);
  EXPECT_EQ(set(61, "spectrum", "20")["error"]["message"], "level_offset is not a number");
  EXPECT_EQ(set(62, "spectrum", 201)["error"]["message"], "level_offset is not within -200-200");
  std::string const vna = open_device(client, "sim:vna?speed=1000");
  manager->request(client, request(63, "measure.set", {{"device", vna}, {"stream", "s_parameters"}, {"level_offset", 3}}));
  auto const refused = wait_answer(*manager, client, 63);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["message"], "level_offset does not apply to an S-parameter stream");
}

TEST_F(Server, ATransducerCorrectsTheTraceAndTheHeaderNamesTheChain) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The −40 dBm tone fails a −35 dBm line only with the 10 dB loss added.
  manager->request(client, request(50, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"limits", nlohmann::json::array({limit_params(-35.0)})},
                                    {"transducers", nlohmann::json::array({loss_params()})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("transducers") && head["measure"].contains("limits");
  });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_EQ(measure["transducers"]["factors"][0]["name"], "cable");
  EXPECT_EQ(measure["transducers"]["factors"][0]["kind"], "loss");
  EXPECT_TRUE(measure["transducers"]["warnings"].empty());
  EXPECT_EQ((*header)["provenance"]["transducers"], "cable (loss)");
  EXPECT_FALSE(measure["limits"]["passed"].get<bool>());
  EXPECT_NEAR(measure["limits"]["lines"][0]["worst_margin"].get<double>(), -5.0, 3.0);
}

TEST_F(Server, TransducerFilesImportAndExportAndAStoredCorrectedTraceLoadsBack) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 200;
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, std::move(params)));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  auto const imported = ask("measure.transducer.import", {{"file", limit_file("# kind=antenna name=Horn 1\nf,db\n1,10\n1e10,10\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["transducers"][0]["name"], "Horn 1");
  EXPECT_EQ(imported["result"]["transducers"][0]["kind"], "antenna");
  auto const csv = ask("measure.transducer.export", {{"name", "Horn 1"}, {"format", "csv"}});
  EXPECT_EQ(limit_file_text(csv["result"]["file"]), "# kind=antenna name=Horn 1\nf,db\n1,10\n1e+10,10\n");
  auto const json = ask("measure.transducer.export", {{"name", "Horn 1"}});
  auto const again = ask("measure.transducer.import", {{"file", limit_file(limit_file_text(json["result"]["file"]))}});
  EXPECT_EQ(again["result"]["transducers"].size(), 1U) << again.dump(); // the same name replaces
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"].contains("transducers");
              }).has_value());
  // The corrected trace is in dBµV/m, the device's in dBm: its file still loads.
  auto const stored = ask("measure.store", nlohmann::json::object());
  ASSERT_TRUE(stored.contains("result")) << stored.dump();
  auto const loaded = ask("measure.load", {{"trace", 2}, {"file", stored["result"]["file"]}});
  EXPECT_TRUE(loaded.contains("result")) << loaded.dump();
  auto const missing = ask("measure.transducer.export", {{"name", "nothing"}});
  EXPECT_EQ(missing["error"]["message"], "the stream has no transducer nothing");
  auto const broken = ask("measure.transducer.import", {{"file", limit_file("# kind=cable name=x\nf,db\n")}});
  EXPECT_EQ(broken["error"]["message"], "the CSV header's kind is not loss, gain or antenna");
}

TEST_F(Server, AChainOfDisabledFactorsIsKeptForExportAndImport) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto off = loss_params();
  off["enabled"] = false;
  int id = 400;
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, std::move(params)));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  ASSERT_TRUE(ask("measure.set", {{"transducers", nlohmann::json::array({off})}}).contains("result"));
  auto const exported = ask("measure.transducer.export", {{"name", "cable"}});
  ASSERT_TRUE(exported.contains("result")) << exported.dump();
  auto const imported = ask("measure.transducer.import", {{"file", limit_file("# kind=loss name=pad\nf,db\n1,1\n2,1\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["transducers"].size(), 2U) << imported.dump();
}

TEST_F(Server, ATransducerFileWithAMissingOrOutOfRangeNumberIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  int id = 500;
  for(std::string const row : {"100,", ",1", "100,1e999", "1e999,1"}) {
    manager->request(client,
                     request(++id, "measure.transducer.import",
                             {{"device", device}, {"stream", "spectrum"}, {"file", limit_file("# kind=loss name=x\nf,db\n1,1\n" + row + "\n")}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["message"], "the CSV row is not f,db") << row;
  }
}

TEST_F(Server, TheTransducerRevisionFollowsTheValuesAndNotTheNames) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 600;
  auto const revision_of = [&](nlohmann::json const &factor) {
    manager->request(client,
                     request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"transducers", nlohmann::json::array({factor})}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    auto const header = wait_frame(*manager, client, [&factor](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"].contains("transducers") &&
             head["measure"]["transducers"]["factors"][0]["name"] == factor["name"];
    });
    return header.has_value() ? (*header)["measure"]["transducers"]["revision"] : nlohmann::json{};
  };
  auto factor = loss_params();
  auto const first = revision_of(factor);
  factor["name"] = "renamed";
  EXPECT_EQ(revision_of(factor), first);
  factor["points"][0][1] = 11;
  factor["name"] = "edited";
  EXPECT_NE(revision_of(factor), first);
}

TEST_F(Server, TransducersAreNotOfferedOnAnSParameterStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client, request(300, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"transducers", nlohmann::json::array({loss_params()})}}));
  auto const refused = wait_answer(*manager, client, 300);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["message"], "transducers do not apply to an S-parameter stream");
}

TEST_F(Server, ThePortExtensionAndFixturesCorrectAnSParameterStreamAndTheHeaderSaysSo) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client,
                   request(698, "device.write",
                           {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"s_parameters.select", "full"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 698).has_value());
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) { return head["channels"].size() == 4; }).has_value());
  int id = 700;
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "s_parameters";
    manager->request(client, request(++id, method, params));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  // The sim's DUT is no open.
  auto const fit = ask("measure.extension.auto", {{"port", 1}});
  ASSERT_TRUE(fit.contains("error")) << fit.dump();
  EXPECT_TRUE(fit["error"]["message"].get<std::string>().starts_with("the reflection is not close to total")) << fit.dump();
  EXPECT_EQ(ask("measure.extension.auto", {{"port", 3}})["error"]["message"], "port is not 1 or 2");

  auto const bad = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", limit_file("# GHz RI\n1 0 0\n")}});
  EXPECT_EQ(bad["error"]["message"], "line 2: a two-port line holds 9 numbers");
  std::string const through = "# GHz S RI R 50\n0.000001 0 0 0.5 0 0.5 0 0 0\n10 0 0 0.5 0 0.5 0 0 0\n";
  auto const imported = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", limit_file(through)}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  nlohmann::json fixtures = imported["result"]["fixtures"];
  ASSERT_EQ(fixtures.size(), 1U);
  // Port 2 and its other side are ports too.
  nlohmann::json other = fixtures[0];
  other["port"] = 2;
  other["vna_side"] = 2;
  other["name"] = "other";
  other["points"] = nlohmann::json::array(
      {nlohmann::json::array({1e6, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8}), nlohmann::json::array({2e9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.1})});
  ASSERT_TRUE(ask("measure.set", {{"fixtures", {fixtures[0], other}}}).contains("result"));
  auto const again = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", limit_file(through)}});
  ASSERT_TRUE(again.contains("result")) << again.dump();
  auto const kept = std::ranges::find_if(again["result"]["fixtures"], [](nlohmann::json const &one) { return one["name"] == "other"; });
  ASSERT_NE(kept, again["result"]["fixtures"].end());
  EXPECT_EQ((*kept)["points"], other["points"]);
  EXPECT_EQ((*kept)["port"], 2);
  EXPECT_EQ((*kept)["vna_side"], 2);
  ASSERT_TRUE(ask("measure.set", {{"fixtures", fixtures}}).contains("result"));
  EXPECT_EQ(fixtures[0]["mode"], "deembed");
  EXPECT_EQ(fixtures[0]["vna_side"], 1);
  EXPECT_EQ(fixtures[0]["points"][1], nlohmann::json::array({10e9, 0.0, 0.0, 0.5, 0.0, 0.5, 0.0, 0.0, 0.0}));
  // Frames of the two fixtures may still be on their way.
  auto const header = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("deembed") && head["provenance"].value("fixtures", "") == "port 1: de-embed pad";
  });
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ((*header)["measure"]["deembed"]["warnings"], nlohmann::json::array());
  EXPECT_EQ((*header)["provenance"]["fixtures"], "port 1: de-embed pad");

  // A file as a VNA exports it: 2001 points with full numbers.
  std::string wide = "# HZ S RI R 50\n";
  for(int index = 0; index < 2001; ++index) {
    wide += std::to_string(1000000 + (index * 3000000LL));
    wide += " 1.2345678901234e-01 -1.2345678901234e-01 9.8765432109876e-01 -1.2345678901234e-02 9.8765432109876e-01 "
            "-1.2345678901234e-02 1.2345678901234e-01 -1.2345678901234e-01\n";
  }
  auto const replaced = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", limit_file(wide)}});
  ASSERT_TRUE(replaced.contains("result")) << replaced.dump();
  EXPECT_EQ(replaced["result"]["fixtures"][0]["points"].size(), 2001U);
  auto const more = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", limit_file(wide + "9e9 0 0 1 0 1 0 0 0\n")}});
  EXPECT_EQ(more["error"]["message"], "fixture pad: a fixture holds 2-2001 points");

  nlohmann::json const extension{{"on", true}, {"ports", {{{"delay", 1e-10}}, {{"loss", 0.5}, {"loss_hz", 1e9}}}}};
  auto const set = ask("measure.set", {{"fixtures", fixtures}, {"port_extension", extension}});
  ASSERT_TRUE(set.contains("result")) << set.dump();
  EXPECT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("provenance") && head["provenance"].contains("port_extension") && head["provenance"].contains("fixtures");
              }).has_value());
  fixtures[0]["mode"] = "add";
  EXPECT_EQ(ask("measure.set", {{"fixtures", fixtures}})["error"]["message"], "a fixture must be an object with the fixture fields");
  EXPECT_EQ(ask("measure.set", {{"port_extension", {{"on", 1}}}})["error"]["message"],
            "port_extension is not {on, ports: [port 1, port 2]} with numbers");
  ASSERT_TRUE(ask("measure.set", nlohmann::json::object()).contains("result"));
  EXPECT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return !head.contains("provenance") || !head["provenance"].contains("port_extension");
              }).has_value());
}

TEST_F(Server, FixturesAreNotOfferedOnASpectrumStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string const why = "port extension and fixtures apply only to an S-parameter stream";
  manager->request(client, request(800, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"port_extension", {{"on", true}}}}));
  auto const set = wait_answer(*manager, client, 800);
  ASSERT_TRUE(set.has_value());
  EXPECT_EQ((*set)["error"]["message"], why);
  manager->request(client, request(801, "measure.fixture.import",
                                   {{"device", device}, {"stream", "spectrum"}, {"port", 1}, {"name", "a"}, {"file", limit_file("")}}));
  auto const imported = wait_answer(*manager, client, 801);
  ASSERT_TRUE(imported.has_value());
  EXPECT_EQ((*imported)["error"]["message"], why);
}

TEST_F(Server, RippleImportParsesCsvAndExportReturnsTheTable) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 100;
  manager->request(
      client, request(++id, "measure.ripple.import",
                      {{"device", device}, {"stream", "spectrum"}, {"file", limit_file("# trace=1 format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &tables = (*answer)["result"]["ripple"];
  ASSERT_EQ(tables.size(), 1U);
  EXPECT_EQ(tables[0]["id"], "R1");
  EXPECT_EQ(tables[0]["trace_no"], 1);
  ASSERT_EQ(tables[0]["bands"].size(), 1U);
  EXPECT_DOUBLE_EQ(tables[0]["bands"][0]["f1"].get<double>(), 9e6);
  EXPECT_DOUBLE_EQ(tables[0]["bands"][0]["max"].get<double>(), 0.5);
  EXPECT_FALSE(tables[0].contains("format")); // the default format is not written
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R1"}}));
  auto const json_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(json_answer.has_value());
  auto const exported = nlohmann::json::parse(limit_file_text((*json_answer)["result"]["file"]));
  EXPECT_EQ(exported["id"], "R1");
  ASSERT_EQ(exported["bands"].size(), 1U);
  EXPECT_DOUBLE_EQ(exported["bands"][0]["f2"].get<double>(), 1.08e8);
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R1"}, {"format", "csv"}}));
  auto const csv_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(csv_answer.has_value());
  EXPECT_EQ(limit_file_text((*csv_answer)["result"]["file"]), "# trace=1\nf1,f2,max\n9e+06,1.08e+08,0.5\n");
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R9"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "bad_request");
  EXPECT_EQ((*missing)["error"]["message"], "the stream has no ripple table R9");
}

TEST_F(Server, RippleImportRefusesMalformedFiles) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::vector<std::pair<std::string, std::string>> const refused = {
      {"", "the CSV needs a header row"},
      {"not a ripple file", "the CSV needs a header row"},
      {"{ broken", "the file is not JSON"},
      {"[1, 2]", "a ripple table must be an object with the ripple table fields"},
      {"# format=logmag\nf1,f2,max\n1,2,3\n", "the CSV needs a header row"},
      {"# trace=1 format=sometimes\nf1,f2,max\n1,2,3\n", "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {"# trace=1\nf1,f2\n1,2\n", "the CSV row is not f1,f2,max"},
      {"# trace=1\nf1,f2,max\n1,2\n", "the CSV row is not f1,f2,max"},
      {"# trace=1\nf1,f2,max\na,b,c\n", "the CSV row is not f1,f2,max"},
      {R"({"id": "R1", "bands": [{"f1": 0, "f2": 1}]})", "ripple R1: bands are not {f1, f2, max} numbers"},
      {R"({"id": "R1", "bands": []})", "ripple R1: a table needs at least one band"},
      {R"({"id": "R1", "format": "sometimes", "bands": [{"f1": 0, "f2": 1, "max": 1}]})",
       "ripple R1: format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {R"({"id": "R1", "trace_no": 13, "bands": [{"f1": 0, "f2": 1, "max": 1}]})", "ripple R1: trace_no is not within 1-12"},
  };
  int id = 110;
  for(auto const &[file, reason] : refused) {
    manager->request(client, request(++id, "measure.ripple.import", {{"device", device}, {"stream", "spectrum"}, {"file", limit_file(file)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << file;
    ASSERT_TRUE(answer->contains("error")) << file << " " << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file;
    EXPECT_EQ((*answer)["error"]["message"], reason) << file;
  }
}

TEST_F(Server, TheVnaFormatsAndDelayReachTheFrameHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const first = wait_frame(*manager, client, [](nlohmann::json const &) { return true; });
  ASSERT_TRUE(first.has_value()); // the span rules read the device's last frame from here on
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}, {"x", 1500000000.0}}});
  manager->request(client, request(50, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("delay") && head["measure"]["markers"].size() == 1;
  });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_EQ(measure["delay"].size(), (*header)["channels"].size());
  EXPECT_EQ(measure["delay"][0].size(), 501U);            // the sim VNA's default points
  EXPECT_TRUE(measure["delay"][0][250].is_number());      // the band centre, a finite delay
  EXPECT_LE(measure["delay"][0][250].dump().size(), 15U); // six significant digits at most
  ASSERT_EQ(measure["unwrap"].size(), (*header)["channels"].size());
  EXPECT_EQ(measure["unwrap"][0].size(), 501U);
  auto const &formats = measure["markers"][0]["formats"];
  for(char const *key : {"logmag", "mag", "phase", "unwrap", "re", "im", "swr", "rl", "z_r", "z_x", "z_mag", "g", "b", "y_mag", "delay"}) {
    EXPECT_TRUE(formats.contains(key)) << key;
  }
  EXPECT_GE(formats["phase"].get<double>(), -180.0);
  EXPECT_LE(formats["phase"].get<double>(), 180.0);
  auto const phase_line = [](double level) {
    nlohmann::json const pts = nlohmann::json::array({nlohmann::json{{"x", 1.5e9}, {"y", level}}, nlohmann::json{{"x", 3.5e9}, {"y", level}}});
    return nlohmann::json{{"id", "L1"}, {"kind", "upper"}, {"format", "phase"}, {"unit", "°"}, {"points", pts}};
  };
  manager->request(
      client,
      request(51, "measure.set",
              {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}, {"limits", nlohmann::json::array({phase_line(180.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 51).has_value());
  auto const passing = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(passing.has_value());
  auto const &pass_line = (*passing)["measure"]["limits"]["lines"][0];
  EXPECT_EQ(pass_line["unit"], "°");
  auto const marker_phase = (*passing)["measure"]["markers"][0]["formats"]["phase"].get<double>();
  manager->request(client, request(52, "measure.set",
                                   {{"device", device},
                                    {"stream", "s_parameters"},
                                    {"markers", markers},
                                    {"limits", nlohmann::json::array({phase_line(marker_phase - 10.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  auto const failing = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && !head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(failing.has_value());
  // The log-mag ripple of the span is far above 0.05 dB and far below 100.
  nlohmann::json const vna_bands = nlohmann::json::array(
      {nlohmann::json{{"f1", 1.5e9}, {"f2", 3.5e9}, {"max", 0.05}}, nlohmann::json{{"f1", 2.44e9}, {"f2", 2.46e9}, {"max", 100.0}}});
  nlohmann::json const vna_table = nlohmann::json{{"id", "R1"}, {"trace_no", 1}, {"bands", vna_bands}};
  manager->request(client,
                   request(53, "measure.set",
                           {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}, {"ripple", nlohmann::json::array({vna_table})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 53).has_value());
  auto const rippled =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("ripple"); });
  ASSERT_TRUE(rippled.has_value());
  auto const &report = (*rippled)["measure"]["ripple"];
  ASSERT_EQ(report["tables"].size(), 1U);
  auto const &table = report["tables"][0];
  ASSERT_EQ(table["bands"].size(), 2U);
  EXPECT_GT(table["bands"][0]["measured"].get<double>(), 0.05);
  EXPECT_FALSE(table["bands"][0]["passed"].get<bool>());
  EXPECT_LT(table["bands"][1]["measured"].get<double>(), 100.0);
  EXPECT_TRUE(table["bands"][1]["passed"].get<bool>());
  EXPECT_FALSE(report["passed"].get<bool>());
  // A 5 GHz aperture in a 2 GHz window, a band beyond it.
  manager->request(
      client, request(54, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"delay_aperture", 5e9}, {"delay_aperture_unit", "hz"}}));
  auto const wide = wait_answer(*manager, client, 54);
  ASSERT_TRUE(wide.has_value());
  EXPECT_EQ((*wide)["error"]["code"], "bad_request");
  EXPECT_EQ((*wide)["error"]["message"], "delay aperture is wider than the span");
  nlohmann::json const far_band = nlohmann::json{{"f1", 9e9}, {"f2", 1e10}, {"max", 1.0}};
  nlohmann::json const far_table = nlohmann::json{{"id", "R1"}, {"bands", nlohmann::json::array({far_band})}};
  manager->request(client,
                   request(55, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"ripple", nlohmann::json::array({far_table})}}));
  auto const outside = wait_answer(*manager, client, 55);
  ASSERT_TRUE(outside.has_value());
  EXPECT_EQ((*outside)["error"]["code"], "bad_request");
  EXPECT_EQ((*outside)["error"]["message"], "ripple R1: band 1 is outside the span");
}

TEST_F(Server, ASettingsFieldOfTheWrongTypeIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(90, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"stop_on_fail", "yes"}}));
  auto const answer = wait_answer(*manager, client, 90);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "stop_on_fail is not a boolean");
}

TEST_F(Server, StopOnFailStopsTheContinuousRun) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The server writes `continuous` false, as the Stop button does.
  manager->request(
      client,
      request(90, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}, {"stop_on_fail", true}}));
  ASSERT_TRUE(wait_answer(*manager, client, 90).has_value());
  auto const header = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && !head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(header.has_value());
  // The value event may queue ahead of the failing frame, which a frame wait skips: read the cache instead.
  auto const end = std::chrono::steady_clock::now() + limit;
  bool stopped = false;
  while(!stopped && std::chrono::steady_clock::now() < end) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.read", {{"device", device}, {"ids", nlohmann::json::array()}}));
    auto const answer = wait_answer(*manager, client, id, std::chrono::milliseconds(500));
    if(answer.has_value() && (*answer)["result"].contains("values")) {
      auto const &values = (*answer)["result"]["values"];
      stopped = values.contains("continuous") && !values["continuous"].get<bool>();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_TRUE(stopped);
}

TEST_F(Server, ADeviceStopsMeasuringWhenItsLastWatcherLeaves) {
  using Leave = std::function<void(ClientId const &, std::string const &)>;
  std::vector<std::pair<char const *, Leave>> const ways{
      {"unwatch",
       [this](ClientId const &client, std::string const &device) {
         manager->request(client, request(170, "device.unwatch", {{"device", device}}));
         ASSERT_TRUE(wait_answer(*manager, client, 170).has_value());
       }},
      {"close",
       [this](ClientId const &client, std::string const &device) {
         manager->request(client, request(170, "device.close", {{"device", device}}));
         ASSERT_TRUE(wait_answer(*manager, client, 170).has_value());
       }},
      {"disconnect", [this](ClientId const &client, std::string const &) { manager->disconnect(client); }},
  };
  ClientId const keeper = hello(); // holds the device open without watching
  std::string const device = open_device(keeper, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const any = [](nlohmann::json const &) { return true; };
  for(auto const &[name, leave] : ways) {
    SCOPED_TRACE(name);
    ClientId const client = hello();
    ASSERT_EQ(open_device(client, "sim:analyzer?speed=1000"), device);
    watch(client, device);
    ASSERT_TRUE(wait_frame(*manager, client, any).has_value());
    leave(client, device);
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the measurement that was running
    auto const next_sequence = [&] {
      ClientId const looker = hello();
      watch(looker, device);
      auto const frame = wait_frame(*manager, looker, any);
      manager->disconnect(looker);
      return frame.has_value() ? (*frame)["sequence"].get<std::int64_t>() : -1;
    };
    auto const before = next_sequence();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto const after = next_sequence();
    EXPECT_GE(before, 0);
    EXPECT_LT(after - before, 10);
  }
}

TEST_F(Server, TwoClientsKeepTheirOwnLayer2Settings) {
  ClientId const first = hello();
  ClientId const second = hello();
  ClientId const plain = hello();
  std::string const device = open_device(first, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  for(ClientId const &client : {first, second, plain}) {
    watch(client, device);
  }
  manager->request(first, request(70, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "max_hold"}}));
  ASSERT_TRUE(wait_answer(*manager, first, 70).has_value());
  manager->request(second, request(71, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "min_hold"}}));
  ASSERT_TRUE(wait_answer(*manager, second, 71).has_value());
  auto const held = [](std::string const &mode) {
    return [mode](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"]["trace_mode"] == mode && head["measure"]["count"].get<int>() >= 3;
    };
  };
  EXPECT_TRUE(wait_frame(*manager, first, held("max_hold")).has_value());
  EXPECT_TRUE(wait_frame(*manager, second, held("min_hold")).has_value());
  EXPECT_TRUE(wait_frame(*manager, plain, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
  EXPECT_TRUE(counts_anew_after_a_reset(*manager, first, device));
  auto const kept = wait_frame(*manager, second, [](nlohmann::json const &head) { return head.contains("measure"); });
  ASSERT_TRUE(kept.has_value());
  EXPECT_GE((*kept)["measure"]["count"].get<int>(), 3);

  manager->request(second, request(73, "device.unwatch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, second, 73).has_value());
  watch(second, device);
  EXPECT_TRUE(wait_frame(*manager, second, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
}

TEST_F(Server, MeasureStoreClearSaveLoadRoundTrip) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(80, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const stored = wait_answer(*manager, client, 80);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const first = (*stored)["result"].value("file", nlohmann::json{});
  ASSERT_TRUE(first.contains("base64")) << first.dump();
  // byte-exact
  manager->request(client, request(81, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const saved = wait_answer(*manager, client, 81);
  ASSERT_TRUE(saved.has_value());
  EXPECT_EQ((*saved)["result"]["file"], first);
  manager->request(client, request(82, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"file", first}}));
  auto const loaded = wait_answer(*manager, client, 82);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], first);
  manager->request(client, request(83, "measure.save", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const again = wait_answer(*manager, client, 83);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ((*again)["result"]["file"], first);
  manager->request(client, request(84, "measure.clear", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 84).has_value());
  manager->request(client, request(85, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const emptied = wait_answer(*manager, client, 85);
  ASSERT_TRUE(emptied.has_value());
  EXPECT_EQ((*emptied)["error"]["code"], "bad_request");
  EXPECT_EQ((*emptied)["error"]["message"], "trace 1 has no memory 1");
}

TEST_F(Server, MeasureLoadRefusesAMalformedOrMismatchedFile) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  std::vector<nlohmann::json> const refused = {
      nlohmann::json{{"base64", "not base64!"}},
      nlohmann::json(nullptr),
      frame_file(load_test_frame("rx", "trace[1]", "dBm")),
      frame_file(load_test_frame("spectrum", "trace[1]", "dBµV")),
      frame_file(load_test_frame("spectrum", "trace[1]", "dBm", true)),
  };
  int id = 86;
  for(auto const &file : refused) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", file}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file.dump();
  }
}

TEST_F(Server, MeasureMathReplacesTheChannelsAndAMarkerCanSitOnAMemory) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(90, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 90).has_value());
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"memory", 1}}});
  manager->request(
      client,
      request(
          91, "measure.set",
          {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"math", "-T1M1"}}})}, {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 91);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["result"]["markers"][0]["memory"], 1) << answer->dump();
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && !head["measure"]["markers"].empty(); });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_FALSE(measure["traces"][0].contains("math_reason"));
  EXPECT_EQ((*header)["channels"][0]["unit"], "dB");
  EXPECT_EQ(measure["markers"][0]["memory"], 1);
  EXPECT_TRUE(measure["markers"][0]["found"].get<bool>());
}

nlohmann::json file_measure(nlohmann::json const &file) {
  auto decoded = device::value_from_json(file, device::Type::bytes);
  EXPECT_TRUE(decoded.has_value());
  if(!decoded.has_value()) {
    return {};
  }
  auto const &bytes = std::get<device::Bytes>(decoded.value());
  std::string text(bytes.size(), '\0');
  for(std::size_t index = 0; index < bytes.size(); ++index) {
    text[index] = static_cast<char>(bytes[index]);
  }
  return frame_header(text).at("measure");
}

TEST_F(Server, MeasureSetCarriesThePerTraceHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // Two traces on one source, the cheap way.
  nlohmann::json const traces =
      nlohmann::json::array({{{"id", 1}, {"mode", "max_hold"}}, {{"id", 2}, {"source", "trace[1]"}, {"mode", "average"}, {"count", 4}}});
  manager->request(client, request(92, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 92).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() >= 4; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_TRUE(measure.contains("traces"));
  ASSERT_EQ(measure["traces"].size(), 2U);
  EXPECT_EQ(measure["traces"][0]["id"], 1);
  EXPECT_EQ(measure["traces"][0]["source"], "trace[1]");
  EXPECT_EQ(measure["traces"][0]["mode"], "max_hold");
  EXPECT_EQ(measure["traces"][0]["average_count"], 10);
  EXPECT_EQ(measure["traces"][1]["id"], 2);
  EXPECT_EQ(measure["traces"][1]["source"], "trace[1]");
  EXPECT_EQ(measure["traces"][1]["mode"], "average");
  EXPECT_EQ(measure["traces"][1]["average_count"], 4);
  // The top-level fields mirror the lowest-numbered entry.
  EXPECT_EQ(measure["trace_mode"], "max_hold");
  EXPECT_EQ(measure["average_count"], 10);
  EXPECT_EQ(measure["count"], measure["traces"][0]["count"]);
  EXPECT_EQ(measure["sweeps"], measure["traces"][0]["sweeps"]);
  ASSERT_EQ((*header)["channels"].size(), 2U);
  EXPECT_EQ((*header)["channels"][0]["id"], "trace[1]");
  EXPECT_EQ((*header)["channels"][1]["id"], "trace[1]");
}

TEST_F(Server, MeasureSetWithoutTracesTakesTraceOneFromTheLegacyFields) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client, request(93, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 3}}));
  ASSERT_TRUE(wait_answer(*manager, client, 93).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() >= 3; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_EQ(measure["traces"].size(), 1U); // the other traces stay blank
  EXPECT_EQ(measure["traces"][0]["id"], 1);
  EXPECT_EQ(measure["traces"][0]["mode"], "average");
  EXPECT_EQ(measure["traces"][0]["average_count"], 3);
  EXPECT_EQ(measure["trace_mode"], "average");
  EXPECT_EQ(measure["average_count"], 3);
}

TEST_F(Server, MeasureSetRefusesTracesSettings) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto traces = [&device](nlohmann::json entries) {
    return nlohmann::json{{"device", device}, {"stream", "spectrum"}, {"traces", std::move(entries)}};
  };
  auto markers = [&device](nlohmann::json entries) {
    return nlohmann::json{{"device", device}, {"stream", "spectrum"}, {"markers", std::move(entries)}};
  };
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {traces("nope"), "traces is not an array"},
      {traces(nlohmann::json::array({{{"id", 0}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 13}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", "x"}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({nlohmann::json::object()})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 1}}, {{"id", 1}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 1}, {"source", "trace[9]"}}})), "trace 1: source is not a channel of the stream"},
      {traces(nlohmann::json::array({{{"id", 1}, {"mode", "sometimes"}}})),
       "trace 1: mode is not clear_write, average, max_hold, min_hold, view or blank"},
      {traces(nlohmann::json::array({{{"id", 1}, {"count", 1}}})), "trace 1: count is not within 2-10000"},
      {traces(nlohmann::json::array({{{"id", 1}, {"count", 2.5}}})), "trace 1: count is not within 2-10000"},
      {markers(nlohmann::json::array({nlohmann::json::array({1, 2})})), "a marker must be an object with the marker fields"},
      {markers(nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"trace_no", 13}}})), "marker m1: trace_no is not within 1-12"},
      {markers(nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"trace_no", "x"}}})), "marker m1: trace_no is not within 1-12"},
  };
  int id = 100;
  for(auto const &[params, message] : refused) {
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, MeasureStoreFromATraceRecordsItsMode) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  // The list names trace 2 only, so every other is blank.
  manager->request(client,
                   request(94, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 2}, {"mode", "max_hold"}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 94).has_value());
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["count"].get<int>() >= 3;
              }).has_value());
  std::vector<std::pair<std::uint32_t, std::string>> const refusals{
      {13, "trace is not within 1-12"}, {1, "trace 1 is blank"}, {3, "trace 3 is blank"}};
  int id = 110;
  for(auto const &[trace, message] : refusals) {
    manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", trace}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    EXPECT_EQ((*answer)["error"]["message"], message);
  }
  manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const stored = wait_answer(*manager, client, id);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const measure = file_measure((*stored)["result"]["file"]);
  EXPECT_EQ(measure["trace_mode"], "max_hold");
  manager->request(client, request(++id, "measure.save", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const saved = wait_answer(*manager, client, id);
  ASSERT_TRUE(saved.has_value());
  EXPECT_EQ((*saved)["result"]["file"], (*stored)["result"]["file"]);
  auto const third = [&](std::string const &method, nlohmann::json const &extra) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"memory", 3}};
    params.update(extra);
    manager->request(client, request(++id, method, params));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  EXPECT_EQ(third("measure.save", nlohmann::json::object())["error"]["message"], "trace 2 has no memory 3");
  EXPECT_EQ(third("measure.load", {{"file", (*stored)["result"]["file"]}})["result"]["file"], (*stored)["result"]["file"]);
  EXPECT_TRUE(third("measure.clear", {{"memory", 1}}).contains("result"));
  EXPECT_EQ(third("measure.save", nlohmann::json::object())["result"]["file"], (*stored)["result"]["file"]);
  EXPECT_EQ(third("measure.save", {{"memory", 1}})["error"]["message"], "trace 2 has no memory 1");
  EXPECT_EQ(third("measure.save", {{"memory", 5}})["error"]["message"], "memory is not within 1-4");
}

std::vector<float> channel_levels(std::string const &bytes, std::size_t channel) {
  auto const decoded = device::decode_frame(bytes);
  EXPECT_TRUE(decoded.has_value());
  if(!decoded.has_value()) {
    return {};
  }
  return std::get<std::vector<float>>(decoded->second.channels.at(channel).data);
}

TEST_F(Server, AStoreKeepsTheChannelOfTheNamedTraceAlone) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array({{{"id", 1}}, {{"id", 2}, {"mode", "min_hold"}}, {{"id", 3}, {"mode", "average"}}});
  manager->request(client, request(150, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 150).has_value());
  std::string last;
  for(auto const end = std::chrono::steady_clock::now() + limit; last.empty() && std::chrono::steady_clock::now() < end;) {
    if(auto const message = next_message(*manager, client, std::chrono::milliseconds(200)); message.has_value() && message->frame != nullptr) {
      auto const head = frame_header(message->frame);
      if(head.contains("measure") && head["measure"]["traces"].size() == 3 &&
         head["measure"]["traces"][1]["count"].get<int>() >= 2) { // a hold of one sweep is the sweep
        last = *message->frame;                                   // the last one already, when the device stops before the next
      }
    }
  }
  ASSERT_FALSE(last.empty());
  // Stopped, so that the last frame message is the frame the store takes: under "latest" an earlier one may be dropped.
  manager->request(
      client, request(151, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"continuous", false})})}}));
  while(auto const message = next_message(*manager, client, std::chrono::milliseconds(500))) {
    if(message->frame != nullptr) {
      last = *message->frame;
    }
  }
  auto const live = device::decode_frame(last);
  ASSERT_TRUE(live.has_value());
  ASSERT_EQ(live->second.channels.size(), 3U);
  EXPECT_NE(channel_levels(last, 0), channel_levels(last, 1));
  int id = 160;
  for(std::uint32_t const trace : {1U, 2U, 3U}) {
    manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", trace}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("result")) << answer->dump();
    auto const bytes = std::get<device::Bytes>(device::value_from_json((*answer)["result"]["file"], device::Type::bytes).value());
    std::string file(bytes.size(), '\0');
    std::ranges::transform(bytes, file.begin(), [](std::byte byte) { return std::to_integer<char>(byte); });
    auto const stored = device::decode_frame(file);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->second.sequence, live->second.sequence);
    ASSERT_EQ(stored->second.channels.size(), 1U) << "trace " << trace;
    EXPECT_EQ(channel_levels(file, 0), channel_levels(last, trace - 1)) << "trace " << trace;
  }
}

TEST_F(Server, AStoredVnaMemoryCarriesTheServersDelay) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  int id = 140;
  manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "s_parameters"}}));
  auto const stored = wait_answer(*manager, client, id);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const measure = file_measure((*stored)["result"]["file"]);
  EXPECT_EQ(measure["trace_mode"], "clear_write");
  ASSERT_TRUE(measure.contains("delay")) << measure.dump();
  ASSERT_EQ(measure["delay"].size(), 1U);
  EXPECT_EQ(measure["delay"][0].size(), 501U);
  EXPECT_TRUE(measure["delay"][0][250].is_number());
  manager->request(
      client, request(++id, "measure.load", {{"device", device}, {"stream", "s_parameters"}, {"trace", 2}, {"file", (*stored)["result"]["file"]}}));
  auto const loaded = wait_answer(*manager, client, id);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], (*stored)["result"]["file"]);
}

TEST_F(Server, ATouchstoneFileIsLoadedAsAMemory) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  auto const file = [](std::string_view text) {
    device::Bytes raw;
    std::ranges::transform(text, std::back_inserter(raw), [](char letter) { return static_cast<std::byte>(letter); });
    return device::to_json(device::Value{std::move(raw)});
  };
  int id = 160;
  auto const load = [&](std::string const &source, std::string_view text) {
    nlohmann::json const traces = nlohmann::json::array({{{"id", 2}, {"mode", "clear_write"}, {"source", source}}});
    manager->request(client, request(++id, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"traces", traces}}));
    auto const set = wait_answer(*manager, client, id).value_or(nlohmann::json::object());
    EXPECT_TRUE(set.contains("result")) << set.dump();
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "s_parameters"}, {"trace", 2}, {"file", file(text)}}));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  std::string_view const two = "! two ports\n# MHz S RI R 50\n1 0.1 0 0.2 0 0.3 0 0.4 0\n2 0.1 0 0.2 -0.5 0.3 0 0.4 0\n";
  auto const loaded = load("s21", two);
  ASSERT_TRUE(loaded.contains("result")) << loaded.dump();
  auto const bytes = std::get<device::Bytes>(device::value_from_json(loaded["result"]["file"], device::Type::bytes).value());
  std::string text(bytes.size(), '\0');
  std::ranges::transform(bytes, text.begin(), [](std::byte byte) { return std::to_integer<char>(byte); });
  auto const frame = device::decode_frame(text);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(std::get<std::vector<double>>(frame->second.x.points), (std::vector<double>{1e6, 2e6}));
  EXPECT_EQ(frame->second.channels.front().id, "s21");
  EXPECT_EQ(std::get<std::vector<std::complex<float>>>(frame->second.channels.front().data),
            (std::vector<std::complex<float>>{{0.2F, 0.0F}, {0.2F, -0.5F}}));
  std::string_view const one = "# Hz S DB R 50\n1000000 -20 0\n2000000 -20 90\n";
  auto const single = load("s11", one);
  EXPECT_TRUE(single.contains("result")) << single.dump();
  EXPECT_EQ(load("s21", one)["error"]["message"], "the file has one port and no s21");
  EXPECT_EQ(load("s11", "# Hz S DB R 50\n1 2\n")["error"]["message"], "line 2: a two-port line holds 9 numbers");
}

TEST_F(Server, MeasureLoadFitsAProcessedFrameByChannelId) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array({{{"id", 1}, {"mode", "max_hold"}}, {{"id", 2}, {"mode", "average"}, {"count", 4}}});
  manager->request(client, request(120, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 120).has_value());
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["count"].get<int>() >= 3;
              }).has_value());
  manager->request(client, request(121, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const stored = wait_answer(*manager, client, 121);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  // The load fits the channel by id, not by position.
  manager->request(client,
                   request(122, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"file", (*stored)["result"]["file"]}}));
  auto const loaded = wait_answer(*manager, client, 122);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], (*stored)["result"]["file"]);
}

TEST_F(Server, MeasureSetAppliesTheLegacyFieldsToTraceOneAfterTheTracesList) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The list names trace 2 only; the legacy fields set trace 1 after it.
  manager->request(client, request(130, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"traces", nlohmann::json::array({{{"id", 2}, {"mode", "max_hold"}}})},
                                    {"trace_mode", "average"},
                                    {"average_count", 3}}));
  ASSERT_TRUE(wait_answer(*manager, client, 130).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() >= 3; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_EQ(measure["traces"].size(), 2U);
  EXPECT_EQ(measure["traces"][0]["id"], 1);
  EXPECT_EQ(measure["traces"][0]["mode"], "average");
  EXPECT_EQ(measure["traces"][0]["average_count"], 3);
  EXPECT_EQ(measure["traces"][1]["id"], 2);
  EXPECT_EQ(measure["traces"][1]["mode"], "max_hold");
}

TEST_F(Server, MeasureSetParsesTraceMathAndAnswersTheEffectiveTraces) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array(
      {{{"id", 1}, {"mode", "average"}, {"count", 4}}, {{"id", 2}, {"source", "trace[1]"}, {"mode", "average"}, {"count", 4}, {"math", "-T1"}}});
  manager->request(client, request(140, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  auto const answer = wait_answer(*manager, client, 140);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"].size() == 2; });
  ASSERT_TRUE(header.has_value());
  auto const &entries = (*header)["measure"]["traces"];
  EXPECT_EQ(entries[1]["id"], 2);
  EXPECT_EQ(entries[1]["mode"], "average");
}

TEST_F(Server, MeasureSetRefusesTraceMathThatNamesItsOwnTrace) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(
      client,
      request(141, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"math", "-T1"}}})}}));
  auto const answer = wait_answer(*manager, client, 141);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "trace 1: the math names its own trace");
}

TEST_F(Server, MeasureSetParsesTheMeasurementAndCarriesItInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client, request(142, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 4}}})},
                                    {"measurement", measurement_of({{"id", "channel_power"}, {"start", 99e6}, {"stop", 101e6}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 142).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("measurement"); });
  ASSERT_TRUE(header.has_value());
  auto const &measurement = (*header)["measure"]["measurement"];
  EXPECT_EQ(measurement["id"], "channel_power");
  EXPECT_EQ(measurement["unit"], "dBm");
  EXPECT_TRUE(measurement.contains("value"));
  // the sim carries the RBW, so the density per Hz is computed
  EXPECT_TRUE(by_id(measurement)["row"]["density"].contains("value"));
}

TEST_F(Server, MeasureSetCarriesTheAclrResultInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const adjacent = nlohmann::json::array({nlohmann::json{{"offset", 1e6}, {"bandwidth", 1e6}}});
  manager->request(client,
                   request(143, "measure.set",
                           {{"device", device},
                            {"stream", "spectrum"},
                            {"measurement", measurement_of({{"id", "aclr"}, {"start", 99.9e6}, {"stop", 100.1e6}, {"adjacent", adjacent}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 143).has_value());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("measurement"); });
  ASSERT_TRUE(header.has_value());
  auto const &measurement = (*header)["measure"]["measurement"];
  EXPECT_EQ(measurement["id"], "aclr");
  EXPECT_TRUE(measurement.contains("value")); // the worse adjacent channel against the main one
  auto const rows = by_id(measurement)["row"];
  EXPECT_TRUE(rows["channel_power"].contains("value"));
  EXPECT_TRUE(rows["a1_lower"].contains("value"));
  EXPECT_TRUE(rows["a1_upper"].contains("value"));
  EXPECT_LT(rows["a1_lower_rel"]["value"].get<double>(), -20); // the adjacent bands hold the noise floor, far below the tone
  EXPECT_LT(rows["a1_upper_rel"]["value"].get<double>(), -20);
}

TEST_F(Server, MeasureSetCarriesTheTransmitterResultsInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // A noise density needs a detector with a known correction.
  manager->request(
      client, request(149, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"detector", "rms"})})}}));
  auto const written = wait_answer(*manager, client, 149);
  ASSERT_TRUE(written.has_value() && !written->contains("error")) << written->dump();
  int id = 150;
  auto const result_of = [&](nlohmann::json const &flat) {
    manager->request(client, request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"measurement", measurement_of(flat)}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    auto const header = wait_frame(*manager, client, [&](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"].contains("measurement") && head["measure"]["measurement"]["id"] == flat["id"];
    });
    return by_id(header.has_value() ? (*header)["measure"]["measurement"] : nlohmann::json::object());
  };
  nlohmann::json const offsets = nlohmann::json::array({{{"offset", 1e3}}, {{"offset", 10e6}, {"limit", -20}}});
  auto const noise = result_of({{"id", "phase_noise"}, {"offsets", offsets}, {"sides", "better"}});
  EXPECT_NEAR(noise["row"]["carrier"].value("x", 0.0), 100e6, 1e5);
  EXPECT_EQ(noise["row"]["offset1"]["reason"], "below 3 RBW");
  auto const &far = noise["row"]["offset2"];
  EXPECT_TRUE(far.contains("value"));
  EXPECT_EQ(far["bound"], "max"); // 10 MHz off the sim's tone there is only the floor
  EXPECT_FALSE(noise["curve"].empty());
  EXPECT_TRUE(noise["row"]["jitter_deg"].contains("value"));
  // The floor bound lies far under the limit.
  EXPECT_FALSE(noise["row"]["offset1"].contains("limit"));
  EXPECT_EQ(far["limit"], -20);
  EXPECT_GT(far["margin"].get<double>(), 0);
  EXPECT_TRUE(far["passed"].get<bool>());
  EXPECT_TRUE(noise["passed"].get<bool>());
  EXPECT_EQ(noise["row"]["worst"]["x"], 10e6);
  EXPECT_EQ(noise["row"]["worst"]["value"], far["margin"]);

  nlohmann::json const segment{{"start", 1e6},      {"stop", 5e6},   {"side", "upper"}, {"level", -20},
                               {"from", "carrier"}, {"unit", "dBc"}, {"bandwidth", 1e6}};
  auto const mask =
      result_of({{"id", "sem"}, {"start", 99e6}, {"stop", 101e6}, {"reference", "peak"}, {"segments", nlohmann::json::array({segment})}});
  EXPECT_TRUE(mask["passed"].get<bool>());
  EXPECT_GT(mask["row"]["segment1"]["margin"].get<double>(), 0);
  EXPECT_TRUE(mask["row"]["segment1"].contains("limit"));

  nlohmann::json const range{{"start", 90e6}, {"stop", 110e6}, {"level", -60}};
  auto const spurious = result_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({range})}, {"margin", 0}});
  EXPECT_NEAR(spurious["row"]["spur1"]["x"].get<double>(), 100e6, 1e5); // nothing excluded: the tone itself
  EXPECT_GE(spurious["row"]["found"]["value"].get<int>(), 1);
}

TEST_F(Server, MeasureSetParsesAMarkerSwitchedOffAndAnswersItDisabled) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"enabled", false}}, {{"id", "m2"}, {"kind", "peak"}}});
  manager->request(client, request(143, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 143);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &effective = (*answer)["result"]["markers"];
  ASSERT_EQ(effective.size(), 2U);
  EXPECT_EQ(effective[0]["id"], "m1");
  EXPECT_FALSE(effective[0]["enabled"].get<bool>());
  EXPECT_TRUE(effective[1]["enabled"].get<bool>());
  auto const header =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["markers"].size() == 1; });
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ((*header)["measure"]["markers"][0]["id"], "m2");
}

TEST_F(Server, MeasureLoadRefusesAFileHeaderWhoseTraceModeIsNotValid) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  auto file = [](nlohmann::json const &measure) {
    device::Frame const frame = load_test_frame("spectrum", "trace[1]", "dBm");
    std::string const bytes = device::encode_frame(frame, "d1", nlohmann::json{{"measure", measure}});
    device::Bytes raw(bytes.size());
    for(std::size_t index = 0; index < bytes.size(); ++index) {
      raw[index] = static_cast<std::byte>(bytes[index]);
    }
    return device::to_json(device::Value{std::move(raw)});
  };
  std::vector<std::pair<nlohmann::json, std::string>> const refused = {
      {file({{"trace_mode", "blank"}}), "the file's trace_mode is not a trace mode"},
  };
  int id = 131;
  for(auto const &[bad_file, message] : refused) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", bad_file}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    EXPECT_EQ((*answer)["error"]["message"], message);
  }
}

TEST_F(Server, MeasureStoreRefusesTheTraceBeforeTheNoFrameYet) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // No watch: the memory holds no frame, and the refusals still name the trace first.
  manager->request(client, request(132, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 3}}));
  auto const blank = wait_answer(*manager, client, 132);
  ASSERT_TRUE(blank.has_value());
  EXPECT_EQ((*blank)["error"]["code"], "bad_request");
  EXPECT_EQ((*blank)["error"]["message"], "trace 3 is blank");
  manager->request(client, request(133, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 13}}));
  auto const ranged = wait_answer(*manager, client, 133);
  ASSERT_TRUE(ranged.has_value());
  EXPECT_EQ((*ranged)["error"]["code"], "bad_request");
  EXPECT_EQ((*ranged)["error"]["message"], "trace is not within 1-12");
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

TEST_F(Server, MeasureStoreWithNoFrameYetIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(3, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "no frame yet");
}

TEST_F(Server, MeasureLoadRefusesAFileWhoseHeaderHasNoTraceMode) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(
      client, request(3, "measure.load",
                      {{"device", device},
                       {"stream", "spectrum"},
                       {"file", frame_file(load_test_frame("spectrum", "trace[1]", "dBm"), nlohmann::json{{"measure", nlohmann::json::object()}})}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "the file's trace_mode is not a trace mode");
}

TEST_F(Server, MeasureLoadOfAFileWithoutAMeasureHeaderIsAccepted) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(
      client,
      request(3, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[1]", "dBm"))}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  manager->request(client, request(4, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const saved = wait_answer(*manager, client, 4);
  ASSERT_TRUE(saved.has_value());
  auto const value = device::value_from_json((*saved)["result"]["file"]);
  ASSERT_TRUE(value.has_value());
  auto const &raw = std::get<device::Bytes>(value.value());
  std::string bytes(raw.size(), '\0');
  for(std::size_t index = 0; index < raw.size(); ++index) {
    bytes[index] = static_cast<char>(raw[index]);
  }
  EXPECT_EQ(frame_header(bytes)["measure"]["trace_mode"], "clear_write");
}

TEST_F(Server, MeasureLoadRefusesAFileThatIsNoFrameMessage) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // The bytes "hello".
  manager->request(client,
                   request(3, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", nlohmann::json{{"base64", "aGVsbG8="}}}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "a frame message holds fewer bytes than its header length names");
}

TEST_F(Server, MeasureSetRefusesAnUnknownMarkerKind) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client,
                   request(3, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "bogus"}}})}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "marker m1: kind is not x, peak, min, next_peak, peak_left, peak_right, ndb or noise");
}

TEST_F(Server, MeasureSetRefusesAMarkersListAndAnExcursionOfTheWrongType) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(3, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", "m1"}}));
  auto const markers = wait_answer(*manager, client, 3);
  ASSERT_TRUE(markers.has_value());
  ASSERT_TRUE(markers->contains("error")) << markers->dump();
  EXPECT_EQ((*markers)["error"]["message"], "markers is not an array");
  manager->request(client, request(4, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"excursion", "big"}}));
  auto const excursion = wait_answer(*manager, client, 4);
  ASSERT_TRUE(excursion.has_value());
  ASSERT_TRUE(excursion->contains("error")) << excursion->dump();
  EXPECT_EQ((*excursion)["error"]["message"], "excursion is not a number of at least 0");
}

TEST_F(Server, MeasureHeaderNamesTheDeviceTraceModeOnceItIsNotClearWrite) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client,
                   request(120, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 4}}));
  ASSERT_TRUE(wait_answer(*manager, client, 120).has_value());
  auto const clear =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["count"].get<int>() >= 2; });
  ASSERT_TRUE(clear.has_value());
  EXPECT_FALSE((*clear)["measure"].contains("device_trace_mode"));

  manager->request(client, request(121, "device.write",
                                   {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"trace[1].mode", "average"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 121).has_value());
  auto const averaged = wait_frame(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("device_trace_mode"); });
  ASSERT_TRUE(averaged.has_value());
  EXPECT_EQ((*averaged)["measure"]["device_trace_mode"], "average");
}

TEST_F(Server, ASecondMeasureSetReplacesTheSettingsOfTheSameStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client,
                   request(130, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 4}}));
  ASSERT_TRUE(wait_answer(*manager, client, 130).has_value());
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["average_count"] == 4;
              }).has_value());

  manager->request(client,
                   request(131, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"trace_mode", "average"}, {"average_count", 2}}));
  ASSERT_TRUE(wait_answer(*manager, client, 131).has_value());
  EXPECT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["average_count"] == 2;
              }).has_value());
}

TEST_F(Server, MeasureLoadWithoutAFileIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(140, "measure.load", {{"device", device}, {"stream", "spectrum"}}));
  auto const answer = wait_answer(*manager, client, 140);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "file is missing");
}

TEST_F(Server, MeasureLoadChecksUnitsOnlyAgainstAFrameTheDeviceHas) {
  // None is checked while the device has no frame yet.
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client,
                   request(141, "measure.load",
                           {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[1]", "dBµV"))}}));
  auto const answer = wait_answer(*manager, client, 141);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
}

TEST_F(Server, MeasureLoadFitsAChannelTheDevicesLastFrameLacks) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(150, "device.unwatch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, 150).has_value());
  // Trace 2 comes on after the last frame was taken: the frame has trace[1] only.
  manager->request(client, request(151, "device.write",
                                   {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"trace[2].enabled", true})})}}));
  auto const written = wait_answer(*manager, client, 151);
  ASSERT_TRUE(written.has_value());
  ASSERT_TRUE(written->contains("result")) << written->dump();
  manager->request(client,
                   request(152, "measure.load",
                           {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[2]", "dBµV"))}}));
  auto const answer = wait_answer(*manager, client, 152);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
}

TEST(ServerLogging, FrameStatisticsAreLoggedForAWatchedDevice) {
  auto const log_file = std::filesystem::temp_directory_path() / ("rfbench_ut_server_statistics_" + std::to_string(std::random_device{}()) + ".log");
  std::error_code ignored;
  std::filesystem::remove(log_file, ignored);
  rfbench::server::logging::start(rfbench::device::Level::info, log_file);

  DeviceManager manager{
      std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{}, {}, {}, std::chrono::milliseconds(200)};
  ClientId const client = manager.connect();
  manager.request(client, {{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 2}}}});
  ASSERT_TRUE(wait_answer(manager, client, 1).has_value());
  manager.request(client, {{"id", 2}, {"method", "device.open"}, {"params", {{"address", "sim:analyzer?speed=1000"}}}});
  auto const opened = wait_answer(manager, client, 2);
  ASSERT_TRUE(opened.has_value());
  std::string const device = (*opened)["result"].value("device", std::string{});
  ASSERT_FALSE(device.empty()) << opened->dump();
  manager.request(client, {{"id", 3}, {"method", "device.watch"}, {"params", {{"device", device}}}});
  ASSERT_TRUE(wait_answer(manager, client, 3).has_value());

  std::this_thread::sleep_for(std::chrono::seconds(1));

  manager.request(client, {{"id", 4}, {"method", "device.close"}, {"params", {{"device", device}}}});
  EXPECT_TRUE(wait_answer(manager, client, 4).has_value());
  manager.disconnect(client);

  std::ifstream const input{log_file};
  std::ostringstream held;
  held << input.rdbuf();
  std::filesystem::remove(log_file, ignored);
  EXPECT_NE(held.str().find(device + " sim:analyzer?speed=1000: "), std::string::npos) << held.str();
  EXPECT_NE(held.str().find("frames/s, interval mean"), std::string::npos) << held.str();
  EXPECT_NE(held.str().find("acquire mean"), std::string::npos) << held.str();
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

TEST_F(Server, EveryMeasureMethodWithABadStreamIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // measure.set: see MeasureSetRefusesSettingsThatBreakARule.
  int id = 1;
  for(char const *const method : {"measure.reset", "measure.store", "measure.clear", "measure.save", "measure.load"}) {
    manager->request(client, request(++id, method, {{"device", device}, {"stream", "nope"}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << method;
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << method;
    EXPECT_EQ((*answer)["error"]["message"], "stream names no trace stream of " + device) << method;
  }
}

TEST_F(Server, MeasureSetRefusesMeasurementErrors) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const with = [](nlohmann::json measurement) { return nlohmann::json{{"measurement", std::move(measurement)}}; };
  std::string const no_id = "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, phase_noise, noise_figure, sem, spurious, "
                            "filter, compression, cable_loss, burst, gate or am";
  auto const flat_of = [&with](nlohmann::json flat) { return with(measurement_of(std::move(flat))); };
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {with(5), "measurement is not {id, fields}"},
      {flat_of({{"id", "noise_temperature"}}), no_id},
      {with({{"id", "obw"}, {"percent", 99}}), "measurement: unknown field percent"},
      {with({{"id", "obw"}, {"fields", 5}}), "measurement: fields is not an object"},
      {flat_of({{"id", "obw"}, {"start", 0}}), "measurement: unknown field start"},
      {flat_of({{"id", "channel_power"}, {"start", "x"}, {"stop", 1}}), "measurement: start is not a number"},
      {flat_of({{"id", "channel_power"}, {"start", 2}, {"stop", 1}}), "measurement: the channel's start is above its stop"},
      {flat_of({{"id", "channel_power"}, {"start", std::numeric_limits<double>::infinity()}, {"stop", 0}}), "measurement: start is not a number"},
      {flat_of({{"id", "channel_power"}, {"start", 0}, {"stop", std::numeric_limits<double>::infinity()}}), "measurement: stop is not a number"},
      {flat_of({{"id", "aclr"}, {"adjacent", 5}}), "measurement: adjacent is not an array"},
      {flat_of({{"id", "aclr"}}), "measurement: adjacent needs 1 to 4 rows"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", "x"}, {"bandwidth", 1}}})}}),
       "measurement: adjacent 1: offset is not a number"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}}})}}), "measurement: adjacent 1: bandwidth is missing"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}, {"bandwidth", 0}}})}}),
       "measurement: adjacent 1: bandwidth is not above 0"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}, {"bandwidth", 1}, {"unit", "W"}}})}}),
       "measurement: adjacent 1: unit is not dBc or abs"},
      {flat_of({{"id", "obw"}, {"mode", "x"}}), "measurement: mode is not percent or db_down"},
      {flat_of({{"id", "obw"}, {"percent", 101}}), "measurement: percent is not within 0-100"},
      {flat_of({{"id", "obw"}, {"mode", "db_down"}, {"db_down", 0}}), "measurement: db_down is not above 0"},
      {flat_of({{"id", "compression"}, {"drop", 0}}), "measurement: drop is not above 0"},
      {flat_of({{"id", "noise_figure"}, {"receiver_nf", -1}}), "measurement: receiver_nf is not a number of at least 0"},
      {flat_of({{"id", "cnr"}, {"noise_bandwidth", 0}}), "measurement: noise_bandwidth is not above 0"},
      {flat_of({{"id", "cnr"}, {"stop", 10}, {"noise_offset", 0}, {"noise_bandwidth", 4}}), "measurement: the noise band overlaps the carrier"},
      {flat_of({{"id", "harmonics"}, {"count", 1}}), "measurement: count is not within 2-10"},
      {flat_of({{"id", "harmonics"}, {"count", 1.5}}), "measurement: count is not within 2-10"},
      {flat_of({{"id", "harmonics"}, {"window", -1}}), "measurement: window is not a number of at least 0"},
      {flat_of({{"id", "toi"}, {"tone1", 100}}), "measurement: toi needs both tones or none"},
      {flat_of({{"id", "phase_noise"}, {"offsets", 5}}), "measurement: offsets is not an array"},
      {flat_of({{"id", "phase_noise"}, {"offsets", nlohmann::json::array({{{"offset", 1e3}, {"limit", "-80"}}})}}),
       "measurement: offsets 1: limit is not a number"},
      {flat_of({{"id", "phase_noise"}, {"sides", 5}}), "measurement: sides is not both or better"},
      {flat_of({{"id", "sem"}, {"segments", {5}}}), "measurement: segments 1: is not an object"},
      {flat_of({{"id", "sem"}, {"segments", nlohmann::json::array({{{"start", 1}, {"stop", 2}}})}}), "measurement: segments 1: level is missing"},
      {flat_of({{"id", "sem"}, {"segments", nlohmann::json::array({{{"start", 2}, {"stop", 1}, {"level", 0}}})}}),
       "measurement: segments 1: start is not below stop"},
      {flat_of({{"id", "spurious"}, {"ranges", 5}}), "measurement: ranges is not an array"},
      {flat_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({{{"start", 1}, {"stop", 2}, {"level", 0}, {"side", "upper"}}})}}),
       "measurement: ranges 1: a side needs a distance from the carrier"},
      {flat_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({{{"start", 1}, {"stop", 2}, {"level", 0}, {"from", "width"}}})}}),
       "measurement: ranges 1: channel widths need the channel width"},
      {flat_of({{"id", "peak_table"}, {"peaks", 0}}), "measurement: peaks is not within 1-100"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, MeasureSetRefusesTimeDomainErrors) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const with = [](nlohmann::json time_domain) { return nlohmann::json{{"time_domain", std::move(time_domain)}}; };
  // The non-finite refusals are not reachable: JSON has no NaN or infinity.
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {with(5), "time_domain is not an object"},
      {with(nlohmann::json{{"mode", 5}}), "time_domain mode or window is not a string"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", "x"}}),
       "time_domain kaiser_beta, velocity_factor or dtf_threshold is not a number"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"start", "x"}}), "time_domain start or stop is not a number"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 1.5}}), "time_domain points is not an integer"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 1}}), "time_domain points is not within 2-10001"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 10002}}), "time_domain points is not within 2-10001"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"gate", 5}}), "time_domain gate is not an object"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"gate", nlohmann::json{{"on", true}, {"start", "x"}}}}),
       "a time_domain gate must be an object with the gate fields"},
      {with(nlohmann::json{{"mode", "nope"}}), "time_domain mode is not off, lowpass_impulse, lowpass_step or bandpass"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"window", "nope"}}), "time_domain window is not rect, hamming, hann or kaiser"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"kaiser_beta", -1}}), "time_domain kaiser_beta is not a number of at least 0"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", 0}}), "time_domain velocity_factor is not above 0 and at most 1"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", 1.5}}), "time_domain velocity_factor is not above 0 and at most 1"},
      {with(nlohmann::json{{"mode", "bandpass"},
                           {"gate", nlohmann::json{{"on", true}, {"start", 0}, {"stop", 1}, {"shape", "nope"}, {"type", "bandpass"}}}}),
       "time_domain gate shape is not rect, normal or wide"},
      {with(nlohmann::json{{"mode", "bandpass"},
                           {"gate", nlohmann::json{{"on", true}, {"start", 0}, {"stop", 1}, {"shape", "rect"}, {"type", "nope"}}}}),
       "time_domain gate type is not bandpass or notch"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, TheTimeDomainReachesTheFrameHeaderAndProvenance) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const first = wait_frame(*manager, client, [](nlohmann::json const &) { return true; });
  ASSERT_TRUE(first.has_value());
  // The gate has to sit inside the alias-free range 1/Δf.
  auto const &axis_x = (*first)["x"];
  ASSERT_TRUE(axis_x.contains("start") && axis_x.contains("stop") && axis_x.contains("count")) << axis_x.dump();
  double const delta_f = (axis_x["stop"].get<double>() - axis_x["start"].get<double>()) / (axis_x["count"].get<int>() - 1);
  double const alias_free = 1.0 / delta_f;
  int id = 50;
  manager->request(
      client, request(++id, "measure.set",
                      {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"window", "rect"}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const plain = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("time_domain") && !head["measure"].contains("time_gate");
  });
  ASSERT_TRUE(plain.has_value());
  auto const &readout = (*plain)["measure"]["time_domain"];
  EXPECT_EQ(readout["mode"], "bandpass");
  EXPECT_EQ(readout["reason"], "");
  EXPECT_TRUE(readout["warnings"].is_array());
  EXPECT_EQ(readout["time"].size(), 1001U); // the default point count
  EXPECT_TRUE(readout["distance"]["reflection"].is_array());
  EXPECT_TRUE(readout["distance"]["transmission"].is_array());
  EXPECT_EQ(readout["channels"].size(), (*plain)["channels"].size());
  EXPECT_EQ(readout["faults"].size(), (*plain)["channels"].size());
  EXPECT_FALSE((*plain)["provenance"].contains("time_gate"));
  nlohmann::json const gate{{"on", true}, {"start", 0.1 * alias_free}, {"stop", 0.2 * alias_free}, {"shape", "rect"}, {"type", "bandpass"}};
  manager->request(client,
                   request(++id, "measure.set",
                           {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"gate", gate}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const gated =
      wait_frame(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("time_gate"); });
  ASSERT_TRUE(gated.has_value());
  EXPECT_DOUBLE_EQ((*gated)["measure"]["time_gate"]["start"].get<double>(), 0.1 * alias_free);
  EXPECT_DOUBLE_EQ((*gated)["measure"]["time_gate"]["stop"].get<double>(), 0.2 * alias_free);
  auto const &prov = (*gated)["provenance"]["time_gate"];
  ASSERT_TRUE(prov.is_object()) << prov.dump();
  EXPECT_EQ(prov["columns"], nlohmann::json::array({"start", "stop"}));
  ASSERT_EQ(prov["rows"].size(), 1U);
  EXPECT_DOUBLE_EQ(prov["rows"][0][0].get<double>(), 0.1 * alias_free);
  EXPECT_DOUBLE_EQ(prov["rows"][0][1].get<double>(), 0.2 * alias_free);
  // The stop below the start: refused per frame, with the reason in the header.
  nlohmann::json const bad_gate{{"on", true}, {"start", 0.2 * alias_free}, {"stop", 0.1 * alias_free}, {"shape", "rect"}, {"type", "bandpass"}};
  manager->request(
      client, request(++id, "measure.set",
                      {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"gate", bad_gate}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const refused = wait_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("time_domain") &&
           !head["measure"]["time_domain"]["reason"].get<std::string>().empty();
  });
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["measure"]["time_domain"]["reason"], "the gate's stop is not above its start");
  EXPECT_FALSE((*refused)["measure"].contains("time_gate"));
  EXPECT_FALSE((*refused)["provenance"].contains("time_gate"));
}

TEST_F(Server, AnUnreadableLimitRippleOrTransducerFileIsRefusedWithItsReason) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string points = "# unit=dBm interp=lin\nx,y\n";
  for(int point = 0; point < 257; ++point) {
    points += std::to_string(point) + ",0\n";
  }
  std::string const header = "# unit=dBm interp=lin";
  std::vector<std::array<std::string, 3>> const imports{
      // method, file, the refusal
      {"limit", "x,y\n1,2\n", "the CSV needs a header row"},
      {"limit", "# unit=dBm\nx,y\n1,2\n", "the CSV needs a header row"},
      {"limit", "# unit=dBm interp=sine\nx,y\n1,2\n", "the CSV header's interp is not lin or log"},
      {"limit", header + " kind=middle\nx,y\n1,2\n", "the CSV header's kind is not upper or lower"},
      {"limit", header + " format=loud\nx,y\n1,2\n", "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {"limit", header + "\na,b\n1,2\n", "the CSV row is not x,y"},
      {"limit", header + "\nx,y\n1\n", "the CSV row is not x,y"},
      {"limit", header + "\nx,y\n1,two\n", "the CSV row is not x,y"},
      {"limit", "{", "the file is not JSON"},
      {"limit", "[1]", "a limit must be an object with the limit fields"},
      {"limit", R"({"id":"L1","kind":"upper","points":[{"x":1}]})", "limit L1: points are not {x, y} numbers"},
      {"limit", R"({"id":"L1","kind":"upper","points":[],"trace_no":13})", "limit L1: trace_no is not within 1-12"},
      {"limit", points, "limit L1: a line holds more than 256 points"},
      {"limit", std::string(65537, ' '), "the file is too large"},
      {"ripple", "f1,f2,max\n1,2,3\n", "the CSV needs a header row"},
      {"ripple", "# format=logmag\nf1,f2,max\n1,2,3\n", "the CSV needs a header row"},
      {"ripple", "# trace=13\nf1,f2,max\n1,2,3\n", "the CSV header's trace is not within 1-12"},
      {"ripple", "# trace=1 format=loud\nf1,f2,max\n1,2,3\n", "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {"ripple", "# trace=1\nf1,f2\n1,2,3\n", "the CSV row is not f1,f2,max"},
      {"ripple", "# trace=1\nf1,f2,max\n1,2\n", "the CSV row is not f1,f2,max"},
      {"ripple", "{", "the file is not JSON"},
      {"ripple", R"({"id":"R1","bands":[{"f1":1}]})", "ripple R1: bands are not {f1, f2, max} numbers"},
      {"ripple", std::string(65537, ' '), "the file is too large"},
      {"transducer", "f,db\n1,2\n", "the CSV needs a header row"},
      {"transducer", "# kind=loss name=a\nx,y\n1,2\n", "the CSV row is not f,db"},
      {"transducer", "# kind=loss name=a\nf,db\n1;2\n", "the CSV row is not f,db"},
      {"transducer", "{", "the file is not JSON"},
      {"transducer", "[1]", "a transducer must be an object with the transducer fields"},
      {"transducer", R"({"name":"a","kind":"lens"})", "transducer a: kind is not loss, gain or antenna"},
      {"transducer", R"({"name":"a","kind":"loss","points":[[1]]})", "transducer a: points are not [Hz, dB] pairs"},
      {"transducer", R"({"name":"a","kind":"loss","points":1})", "transducer a: points are not [Hz, dB] pairs"},
      {"transducer", std::string(65537, ' '), "the file is too large"},
  };
  int id = 300;
  auto const refusal = [&](std::string const &method, nlohmann::json params) -> std::string {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, std::move(params)));
    auto const answer = wait_answer(*manager, client, id);
    if(!answer.has_value() || !answer->contains("error")) {
      return "not refused";
    }
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    return (*answer)["error"]["message"].get<std::string>();
  };
  for(auto const &[kind, file, why] : imports) {
    EXPECT_EQ(refusal("measure." + kind + ".import", {{"file", limit_file(file)}}), why) << kind << ": " << file.substr(0, 80);
  }
  for(std::string const kind : {"limit", "ripple", "transducer"}) {
    EXPECT_EQ(refusal("measure." + kind + ".import", nlohmann::json::object()), "file is missing") << kind;
  }
  EXPECT_EQ(refusal("measure.limit.export", {{"id", 1}}), "id is not a string");
  EXPECT_EQ(refusal("measure.ripple.export", nlohmann::json::object()), "id is not a string");
  EXPECT_EQ(refusal("measure.limit.export", {{"id", "L1"}}), "the stream has no limit line L1");
  EXPECT_EQ(refusal("measure.ripple.export", {{"id", "R1"}}), "the stream has no ripple table R1");
  EXPECT_EQ(refusal("measure.transducer.export", {{"name", "a"}}), "the stream has no transducer a");
  // Windows line ends and blank rows.
  EXPECT_EQ(refusal("measure.limit.import", {{"file", limit_file("# unit=dBm interp=lin\r\n\r\nx,y\r\n1,0\r\n2,0\r\n")}}), "not refused");
  EXPECT_EQ(refusal("measure.ripple.import", {{"file", limit_file("# trace=1\nf1,f2,max\n99000000,101000000,3\n")}}), "not refused");
  EXPECT_EQ(refusal("measure.transducer.import", {{"file", limit_file(R"({"name":"a","kind":"loss","points":[[1,0],[2,0]]})")}}), "not refused");
  EXPECT_EQ(refusal("measure.limit.export", {{"id", "L1"}, {"format", "xml"}}), "format is not json or csv");
  EXPECT_EQ(refusal("measure.ripple.export", {{"id", "R1"}, {"format", 1}}), "format is not json or csv");
  EXPECT_EQ(refusal("measure.transducer.export", {{"name", "a"}, {"format", "xml"}}), "format is not json or csv");
}

TEST_F(Server, AnExportedLimitLineAndRippleTableImportAsTheyWere) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 400;
  auto const call = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, std::move(params)));
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value() && answer->contains("result")) << method << (answer ? answer->dump() : "");
    return answer.has_value() && answer->contains("result") ? (*answer)["result"] : nlohmann::json{};
  };
  auto const line = nlohmann::json::parse(
      R"({"id":"mask","name":"the mask","kind":"lower","interp":"log","unit":"dB","channel":"trace[1]","trace_no":2,
          "relative":true,"reference":"ref_level","points":[{"x":9000000,"y":-10},{"x":110000000,"y":-30.5}]})");
  auto const table =
      nlohmann::json::parse(R"({"id":"flat","name":"the band","format":"mag","trace_no":3,"bands":[{"f1":9000000,"f2":110000000,"max":1.5}]})");
  auto const imported_line = call("measure.limit.import", {{"file", limit_file(line.dump())}})["limits"];
  auto const imported_table = call("measure.ripple.import", {{"file", limit_file(table.dump())}})["ripple"];
  ASSERT_EQ(imported_line.size(), 1U);
  ASSERT_EQ(imported_table.size(), 1U);
  EXPECT_EQ(imported_line[0], line);
  EXPECT_EQ(imported_table[0], table);
  EXPECT_EQ(nlohmann::json::parse(limit_file_text(call("measure.limit.export", {{"id", "mask"}})["file"])), line);
  EXPECT_EQ(nlohmann::json::parse(limit_file_text(call("measure.ripple.export", {{"id", "flat"}})["file"])), table);
  EXPECT_EQ(limit_file_text(call("measure.ripple.export", {{"id", "flat"}, {"format", "csv"}})["file"]),
            "# trace=3 format=mag\nf1,f2,max\n9e+06,1.1e+08,1.5\n");
}

TEST_F(Server, AMemoryFilesDelayKeepsNonFiniteValuesAndAMalformedOneIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  device::Frame const frame = load_test_frame("spectrum", "trace[1]", "dBm");
  auto const file = [&frame](nlohmann::json const &delay) {
    return frame_file(frame, nlohmann::json{{"measure", {{"trace_mode", "clear_write"}, {"delay", delay}}}});
  };
  int id = 500;
  auto const load = [&](nlohmann::json const &bytes) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", bytes}}));
    auto const answer = wait_answer(*manager, client, id);
    return answer.has_value() ? *answer : nlohmann::json{};
  };
  nlohmann::json const not_arrays = 1;
  for(auto const &delay : {not_arrays, nlohmann::json::array({1}), nlohmann::json::array({{1, "soon"}}), nlohmann::json::array({{1, true}})}) {
    auto const answer = load(file(delay));
    ASSERT_TRUE(answer.contains("error")) << delay.dump();
    EXPECT_EQ(answer["error"]["message"], "the file's delay is not an array of arrays") << delay.dump();
  }
  for(auto const &values : {nlohmann::json{"nan", "inf"}, nlohmann::json{"-inf", 2.5}}) {
    auto const answer = load(file(nlohmann::json::array({values})));
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
    auto const saved = limit_file_text(answer["result"]["file"]);
    EXPECT_EQ(frame_header(saved)["measure"]["delay"][0], values) << saved.substr(4);
  }
}

TEST_F(Server, MeasureSetNamesTheRuleASettingBreaks) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string bands = R"({"f1":0,"f2":1,"max":1})";
  for(int band = 1; band < 65; ++band) {
    bands += R"(,{"f1":0,"f2":1,"max":1})";
  }
  std::vector<std::pair<std::string, std::string>> const refused{
      {R"({"markers":[{"id":"m1","kind":"x"}]})", "marker m1: an x or noise marker needs x"},
      {R"({"markers":[{"id":"m1","kind":"peak","memory":"yes"}]})", "marker m1: memory is not within 0-4"},
      {R"({"markers":[{"id":"m1","kind":"next_peak","of":"m0"}]})", "marker m1: of names no earlier marker"},
      {R"({"markers":[{"id":"m1","kind":"peak"},{"id":"m2","kind":"ndb","of":"m1","db":0}]})", "marker m2: db is not a number above 0"},
      {R"({"delay_aperture":2,"delay_aperture_unit":"MHz"})", "delay_aperture_unit is not pts or hz"},
      {R"({"ripple":[{"id":"R1","bands":[)" + bands + "]}]}", "ripple R1: a table holds more than 64 bands"},
      {R"({"transducers":{}})", "transducers is not an array"},
  };
  int id = 600;
  for(auto const &[settings, why] : refused) {
    nlohmann::json params = nlohmann::json::parse(settings);
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << settings.substr(0, 200);
    EXPECT_EQ((*answer)["error"]["message"], why) << settings.substr(0, 200);
  }
}

// The evtest module alone, with the watchdog's spans lowered: a call past its expected end reports after about 400 ms.
class EvTest : public ManagerTest {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(
        std::vector<std::filesystem::path>{RFBENCH_UT_EVTEST}, std::vector<std::string>{},
        device::WatchdogTiming{.heartbeat_span = std::chrono::milliseconds(200), .unresponsive_after = std::chrono::milliseconds(200)});
  }

  void discover(ClientId const &client) {
    int const id = ++next_id;
    manager->request(client, request(id, "devices.discover"));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }

  void close_device(ClientId const &client, std::string const &device) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.close", {{"device", device}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }
};

TEST_F(EvTest, APresetRunsTheDevicesOwnAndThenSetsTheDefaultsItLeaves) {
  ClientId const client = hello();
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    int const id = ++next_id;
    manager->request(client, request(id, method, std::move(params)));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  std::string const device = open_device(client, "evtest:signals");
  watch(client, device);
  ASSERT_TRUE(ask("device.preset", {{"device", device}}).contains("result"));
  auto const done = wait_event(*manager, client, "operation.done").value_or(nlohmann::json::object());
  ASSERT_TRUE(done.contains("result")) << done.dump();
  // The schema names the default only after the device's own preset.
  EXPECT_EQ(ask("device.read", {{"device", device}, {"ids", nlohmann::json::array({"rbw"})}})["result"]["values"]["rbw"], 5.0);
  std::string const plain = open_device(client, "evtest:plain");
  EXPECT_EQ(ask("device.preset", {{"device", plain}})["error"].value("code", ""), "unsupported");
}

class Autoset : public EvTest {
protected:
  nlohmann::json ask(std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    int const id = ++next_id;
    params["device"] = device;
    manager->request(client, request(id, method, std::move(params)));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  }

  nlohmann::json values() { return ask("device.read", {{"ids", nlohmann::json::array()}, {"refresh", true}})["result"]["values"]; }

  nlohmann::json run(std::string const &address) {
    client = hello();
    device = open_device(client, address);
    watch(client, device);
    before = values();
    auto const answer = ask("device.autoset");
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    return wait_event(*manager, client, "operation.done").value_or(nlohmann::json::object())["result"];
  }

  ClientId client;
  std::string device;
  nlohmann::json before;
};

TEST_F(Autoset, TheAttenuationGoesDownUntilTheSignalShowsAndTheReceiversOwnToneIsLeftOut) {
  auto const result = run("evtest:search");
  EXPECT_EQ(result["found"], true) << result.dump();
  EXPECT_NEAR(result["frequency"].get<double>(), 1.2345e9, 1e3);
  EXPECT_NEAR(result["level"].get<double>(), -60, 0.1);
  auto const now = values();
  EXPECT_EQ(now["attenuation"], 11.0);
  EXPECT_EQ(now["attenuation.auto"], false);
  EXPECT_EQ(now["ref_level"], -50.0);
  EXPECT_NEAR((now["sweep.start"].get<double>() + now["sweep.stop"].get<double>()) / 2, 1.2345e9, 1e3);
  EXPECT_LE(now["sweep.stop"].get<double>() - now["sweep.start"].get<double>(), 1e6 + 1);
}

TEST_F(Autoset, AnImageAndTheLineAtZeroAreNoSignals) {
  auto const result = run("evtest:search-images");
  EXPECT_EQ(result["found"], true) << result.dump();
  EXPECT_NEAR(result["frequency"].get<double>(), 1.2345e9, 1e3);
  EXPECT_EQ(values()["signal_id"], true);
  EXPECT_EQ(run("evtest:search-images-empty")["found"], false);
  EXPECT_EQ(values()["signal_id"], false);
  EXPECT_EQ(values()["attenuation.auto"], true); // the device did not say what it was
}

TEST_F(Autoset, WithoutASignalTheSettingsComeBackAndTheAttenuatorWasNeverOff) {
  EXPECT_EQ(run("evtest:search-empty"), (nlohmann::json{{"found", false}}));
  auto now = values();
  EXPECT_EQ(now["least_attenuation"], 1.0);
  for(char const *id : {"least_attenuation", "attenuation"}) { // the switch is on again, and the value is the device's then
    now.erase(id);
    before.erase(id);
  }
  EXPECT_EQ(now, before);
}

TEST_F(Autoset, AReceiverWithoutAnAttenuatorRaisesItsGain) {
  auto const result = run("evtest:search-gain");
  EXPECT_EQ(result["found"], true) << result.dump();
  EXPECT_NEAR(result["frequency"].get<double>(), 1.2345e9, 1e3);
  EXPECT_EQ(values()["gain"], 20.0);
  EXPECT_EQ(run("evtest:search-gain-empty")["found"], false);
  EXPECT_EQ(values()["gain"], 30.0);
}

TEST_F(EvTest, EveryMeasurementKindReachesTheHeaderUnderItsKeys) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:signals");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  struct Case {
    std::string stream;
    std::string spec;
    std::vector<std::pair<std::string, double>> expected; // JSON pointer into the result, value
  };
  std::vector<Case> const cases{
      {"tones",
       R"({"id":"obw","mode":"db_down","db_down":15})",
       {{"/value", 3.3333}, {"/row/lower/value", 298.33}, {"/row/upper/value", 301.67}, {"/row/centre/value", 300}, {"/row/offset/value", -200}}},
      {"tones",
       R"({"id":"cnr","start":290,"stop":310,"noise_offset":400,"noise_bandwidth":20})",
       {{"/row/carrier/value", -10}, {"/row/noise/value", -95.23}}},
      {"tones",
       R"({"id":"harmonics","fundamental":200,"count":3})",
       {{"/row/f0/x", 200},
        {"/row/h2/x", 400},
        {"/row/h2/value", 30},
        {"/row/h3/x", 600},
        {"/row/thd_db/value", 30},
        {"/row/thd_percent/value", 3162.28}}},
      {"tones",
       R"({"id":"toi"})",
       {{"/row/tone1/x", 300},
        {"/row/tone1/value", -10},
        {"/row/tone2/x", 400},
        {"/row/tone2/value", -20},
        {"/row/im3_lower/x", 200},
        {"/row/im3_lower/value", -50},
        {"/row/im3_upper/x", 500},
        {"/row/im3_upper/value", -60},
        {"/row/toi_lower/value", 10},
        {"/row/toi_upper/value", 0}}},
      {"tones", R"({"id":"peak_table","peaks":2})", {{"/row/p1/x", 300}, {"/row/p1/value", -10}, {"/row/p2/x", 400}, {"/row/p2/value", -20}}},
      {"burst",
       R"({"id":"burst","db":20})",
       {{"/value", -10},
        {"/row/threshold/value", -30},
        {"/row/off_level/value", -80},
        {"/row/width/value", 0.1098},
        {"/row/period/value", 0.4},
        {"/row/frequency/value", 2.5},
        {"/row/duty_cycle/value", 27.45},
        {"/art/bands/1/from", 0.5},
        {"/art/bands/1/to", 0.59},
        {"/row/rise/value", 0.008},
        {"/row/fall/value", 0.008},
        {"/art/marks/0/x", 0.091},
        {"/art/marks/3/x", 0.199}}},
      {"burst", R"({"id":"gate","gate_start":0.05,"gate_stop":0.15})", {{"/row/peak/value", -10}, {"/row/min/value", -80}}},
      {"am", R"({"id":"am"})", {{"/value", 50}, {"/row/frequency/value", 5}, {"/row/vmax/value", 3.52}, {"/row/vmin/value", -6.02}}},
      {"reflection",
       R"({"id":"cable_loss","start":100,"stop":900,"length":10})",
       {{"/row/start_loss/value", 3.01}, {"/row/stop_loss/value", 3.01}, {"/row/per_metre/value", 0.301}}},
      {"reflection", R"({"id":"filter"})", {}},
  };
  int id = 200;
  for(auto const &one : cases) {
    auto const spec = nlohmann::json::parse(one.spec);
    manager->request(client, request(++id, "measure.set", {{"device", device}, {"stream", one.stream}, {"measurement", measurement_of(spec)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("result")) << answer->dump();
    auto const header = wait_frame(*manager, client, [&](nlohmann::json const &head) {
      return head["stream"] == one.stream && head.contains("measure") && head["measure"].contains("measurement") &&
             head["measure"]["measurement"]["id"] == spec["id"];
    });
    ASSERT_TRUE(header.has_value()) << one.spec;
    auto const result = by_id((*header)["measure"]["measurement"]);
    for(auto const &[key, value] : one.expected) {
      auto const pointer = nlohmann::json::json_pointer{key};
      ASSERT_TRUE(result.contains(pointer)) << key << " in " << result.dump();
      EXPECT_NEAR(result[pointer].get<double>(), value, std::max(0.01, std::abs(value) * 1e-3)) << key << " in " << result.dump();
    }
  }
}

TEST_F(EvTest, AnOpenThatThrowsAnswersWithAnError) {
  ClientId const client = hello();
  for(auto const &[address, message] :
      {std::pair{"evtest:plain?throw=1", "the plugin lost its library"}, std::pair{"evtest:plain?throw=2", "the plugin threw while opening"}}) {
    manager->request(client, request(++next_id, "device.open", {{"address", address}}));
    auto const answer = wait_answer(*manager, client, next_id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "device_error");
    EXPECT_EQ((*answer)["error"]["message"], message);
  }
}

TEST_F(EvTest, AnOpenTakesThePluginAndSerialAsItsId) {
  ClientId const client = hello();
  discover(client);
  EXPECT_EQ(open_device(client, "evtest:plain"), "evtest_55030");
}

TEST_F(EvTest, AWatcherSeesTheOutputOnWhenItsSwitchOnLostItsReply) {
  ClientId const controller = hello();
  ClientId const watcher = hello();
  std::string const device = open_device(controller, "evtest:lost");
  ASSERT_FALSE(device.empty());
  watch(watcher, device);
  auto const before = wait_values_of(*manager, watcher, "generator.output");
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ((*before)["values"]["generator.output"], false);

  manager->request(controller,
                   request(++next_id, "device.write",
                           {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"generator.output", true})})}}));
  auto const answer = wait_answer(*manager, controller, next_id);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["error"]["code"], "timeout") << answer->dump();
  // The open's own values may still come after the watch's.
  auto after = wait_values_of(*manager, watcher, "generator.output");
  while(after.has_value() && (*after)["values"]["generator.output"] == false) {
    after = wait_values_of(*manager, watcher, "generator.output");
  }
  ASSERT_TRUE(after.has_value()) << "the watcher never saw the output on";
}

TEST_F(EvTest, AnOpenSanitisesTheSerialOfItsId) {
  ClientId const client = hello();
  discover(client);
  // Only [A-Za-z0-9_-] stays, so that the id is safe in links.
  EXPECT_EQ(open_device(client, "evtest:dirty"), "evtest_a-b-c-d");
}

TEST_F(EvTest, AnOpenWithoutASerialTakesThePluginCounter) {
  ClientId const client = hello();
  discover(client);
  EXPECT_EQ(open_device(client, "evtest:blank"), "evtest_1");
  // An address discovery never listed has no serial either.
  EXPECT_EQ(open_device(client, "evtest:other"), "evtest_2");
}

TEST_F(EvTest, TwoDevicesWhoseSerialsCleanAlikeGetASuffix) {
  ClientId const client = hello();
  discover(client);
  EXPECT_EQ(open_device(client, "evtest:dup1"), "evtest_x-y");
  EXPECT_EQ(open_device(client, "evtest:dup2"), "evtest_x-y_2");
}

TEST_F(EvTest, ACloseAndReopenGivesTheIdBack) {
  ClientId const client = hello();
  discover(client);
  std::string const device = open_device(client, "evtest:plain");
  ASSERT_EQ(device, "evtest_55030");
  close_device(client, device);
  EXPECT_EQ(open_device(client, "evtest:plain"), "evtest_55030");
}

TEST_F(EvTest, AnOpenWithoutADiscoveryRoundTakesTheSerialToo) {
  ClientId const client = hello();
  // No devices.discover ran: the manager asks the plugin about the address before it names the device.
  EXPECT_EQ(open_device(client, "evtest:plain"), "evtest_55030");
  EXPECT_EQ(open_device(client, "evtest:dirty"), "evtest_a-b-c-d");
}

TEST_F(EvTest, ADeviceWithoutASerialGetsItsIdBackOnReopen) {
  ClientId const client = hello();
  std::string const first = open_device(client, "evtest:other");
  ASSERT_EQ(first, "evtest_1");
  close_device(client, first);
  EXPECT_EQ(open_device(client, "evtest:other"), "evtest_1");
  EXPECT_EQ(open_device(client, "evtest:another"), "evtest_2");
}

TEST_F(EvTest, ACloseThenAReopenFromAnotherClientSendsDeviceClosedFirst) {
  ClientId const owner = hello();
  ClientId const other = hello();
  std::string const device = open_device(owner, "evtest:plain?progress=1");
  ASSERT_FALSE(device.empty());
  watch(other, device);
  int const close_id = ++next_id;
  manager->request(owner, request(close_id, "device.close", {{"device", device}, {"force", true}}));
  int const open_id = ++next_id;
  manager->request(other, request(open_id, "device.open", {{"address", "evtest:plain?progress=1"}}));
  auto const texts = texts_until(*manager, other, open_id);
  std::size_t closed_at = texts.size();
  for(std::size_t index = 0; index < texts.size(); ++index) {
    if(texts[index].value("event", std::string{}) == "device.closed") {
      closed_at = index;
    }
  }
  ASSERT_LT(closed_at, texts.size()) << "the watcher got no device.closed";
  ASSERT_TRUE(texts.back().contains("result")) << texts.back().dump();
  EXPECT_LT(closed_at, texts.size() - 1); // device.closed of the old runner precedes the answer of the new open
  EXPECT_EQ(texts.back()["result"]["device"], device);
  // The old runner's progress stopped with its device.closed, and the reopened device has no watcher yet.
  for(std::size_t index = closed_at + 1; index < texts.size(); ++index) {
    EXPECT_NE(texts[index].value("event", std::string{}), "device.progress");
  }
  EXPECT_FALSE(wait_event(*manager, other, "device.progress", std::chrono::milliseconds(300)).has_value());
  watch(other, device);
  EXPECT_TRUE(wait_event(*manager, other, "device.progress").has_value());
}

TEST_F(EvTest, AReopenRightAfterTheDeviceWentAwayKeepsTheId) {
  ClientId const client = hello();
  discover(client);
  std::string const device = open_device(client, "evtest:drop");
  ASSERT_EQ(device, "evtest_7");
  watch(client, device); // the first acquire reports the device gone
  auto const closed = wait_event(*manager, client, "device.closed");
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ((*closed)["reason"]["code"], "disconnected");
  EXPECT_EQ(open_device(client, "evtest:drop"), "evtest_7");
}

TEST_F(EvTest, AnOpenReportsItsProgressToTheClientThatAsked) {
  ClientId const client = hello();
  int const id = ++next_id;
  manager->request(client, request(id, "device.open", {{"address", "evtest:plain?opening=1"}}));
  auto const texts = texts_until(*manager, client, id);
  ASSERT_FALSE(texts.empty());
  auto const &answer = texts.back();
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  std::vector<nlohmann::json> openings;
  for(auto const &text : texts) {
    if(text.value("event", std::string{}) == "device.opening") {
      openings.push_back(text["params"]);
    }
  }
  ASSERT_EQ(openings.size(), 2U) << answer.dump();
  EXPECT_EQ(openings[0]["address"], "evtest:plain?opening=1");
  EXPECT_TRUE(openings[0]["until"].is_null());
  EXPECT_DOUBLE_EQ(openings[0]["fraction"].get<double>(), 0.25);
  EXPECT_EQ(openings[0]["note"], "opening");
  EXPECT_DOUBLE_EQ(openings[1]["fraction"].get<double>(), 0.75);
  EXPECT_EQ(openings[1]["note"], "almost open");
}

TEST_F(EvTest, AnOpenLogsToTheClientThatAsked) {
  ClientId const client = hello();
  int const id = ++next_id;
  manager->request(client, request(id, "device.open", {{"address", "evtest:plain?log=1"}}));
  auto const texts = texts_until(*manager, client, id);
  ASSERT_FALSE(texts.empty());
  auto const &answer = texts.back();
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  std::string const device = answer["result"].value("device", std::string{});
  std::vector<nlohmann::json> logs;
  for(auto const &text : texts) {
    if(text.value("event", std::string{}) == "device.log") {
      logs.push_back(text["params"]);
    }
  }
  // The trace line stays in the server log.
  ASSERT_EQ(logs.size(), 1U) << answer.dump();
  EXPECT_EQ(logs[0]["device"], device);
  EXPECT_EQ(logs[0]["level"], "warning");
  EXPECT_EQ(logs[0]["message"], "the device warns while it opens");
}

TEST_F(EvTest, AWatchedCallPastItsExpectedEndIsReportedUnresponsive) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:plain");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int const id = ++next_id;
  manager->request(client, request(id, "device.run", {{"device", device}, {"action", "slow"}}));
  auto const started = wait_answer(*manager, client, id);
  ASSERT_TRUE(started.has_value());
  ASSERT_TRUE(started->contains("result")) << started->dump();
  // The running action passes its lowered expected end.
  auto const since = wait_event(*manager, client, "device.unresponsive");
  ASSERT_TRUE(since.has_value());
  EXPECT_EQ((*since)["device"], device);
  EXPECT_TRUE((*since)["since"].is_string()) << since->dump();
  // A null since: responsive again.
  auto const again = wait_event(*manager, client, "device.unresponsive");
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ((*again)["device"], device);
  EXPECT_TRUE((*again)["since"].is_null());
}

TEST_F(EvTest, AnAcquireReportsSweepProgressToWatchers) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:plain?progress=1");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const progress = wait_event(*manager, client, "device.progress");
  ASSERT_TRUE(progress.has_value());
  EXPECT_EQ((*progress)["device"], device);
  EXPECT_DOUBLE_EQ((*progress)["fraction"].get<double>(), 0.5);
  EXPECT_EQ((*progress)["note"], "sweeping");
}

TEST_F(EvTest, AReadThatReachesTheDeviceAnswersWithItsError) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:plain");
  ASSERT_FALSE(device.empty());
  int const id = ++next_id;
  manager->request(client, request(id, "device.read", {{"device", device}, {"ids", nlohmann::json::array({"broken"})}, {"refresh", true}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "device_error");
  EXPECT_EQ((*answer)["error"]["message"], "the device refused the read");
  EXPECT_EQ((*answer)["error"]["target"], "broken");
}

TEST_F(EvTest, AWriteThatReachesTheDeviceAnswersWithItsError) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:plain");
  ASSERT_FALSE(device.empty());
  int const id = ++next_id;
  manager->request(client,
                   request(id, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"broken", 1.0})})}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "device_error");
  EXPECT_EQ((*answer)["error"]["message"], "the device refused the write");
  EXPECT_EQ((*answer)["error"]["target"], "broken");
}

TEST_F(EvTest, AnActionThatFailsAnswersDoneWithTheError) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:plain");
  ASSERT_FALSE(device.empty());
  int const id = ++next_id;
  manager->request(client, request(id, "device.run", {{"device", device}, {"action", "fail"}}));
  auto const started = wait_answer(*manager, client, id);
  ASSERT_TRUE(started.has_value());
  ASSERT_TRUE(started->contains("result")) << started->dump();
  std::string const operation = (*started)["result"].value("operation", std::string{});
  ASSERT_FALSE(operation.empty());
  auto const done = wait_event(*manager, client, "operation.done");
  ASSERT_TRUE(done.has_value());
  EXPECT_EQ((*done)["operation"], operation);
  ASSERT_TRUE(done->contains("error")) << done->dump();
  EXPECT_EQ((*done)["error"]["code"], "device_error");
  EXPECT_EQ((*done)["error"]["message"], "the action failed");
  EXPECT_EQ((*done)["error"]["target"], "fail");
}

/** Empty when it cannot be opened. */
std::string read_whole_file(std::filesystem::path const &path) {
  std::ifstream const input{path};
  std::ostringstream held;
  held << input.rdbuf();
  return held.str();
}

/** The first backticked token of every `| ` row under `### <heading>` in doc/protocol.md. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): text is the whole document, heading names the table to read
std::set<std::string> doc_table_names(std::string const &text, std::string const &heading) {
  std::set<std::string> names;
  bool in_table = false;
  std::istringstream stream{text};
  std::string line;
  while(std::getline(stream, line)) {
    if(line.starts_with('#')) {
      in_table = line.starts_with("### " + heading);
      continue;
    }
    if(!in_table || !line.starts_with("| `")) {
      continue;
    }
    auto const open = line.find('`');
    auto const close = line.find('`', open + 1);
    if(open != std::string::npos && close != std::string::npos) {
      names.insert(line.substr(open + 1, close - open - 1));
    }
  }
  return names;
}

TEST(ProtocolDoc, EveryDispatchedMethodAndEventIsDocumented) {
  auto const methods_list = DeviceManager::methods();
  auto const events_list = DeviceManager::events();
  std::set<std::string> const methods(methods_list.begin(), methods_list.end());
  std::set<std::string> const events(events_list.begin(), events_list.end());
  auto const doc = read_whole_file(std::filesystem::path{RFBENCH_PROJECT_DOC} / "protocol.md");
  ASSERT_FALSE(doc.empty()) << "doc/protocol.md is empty or missing";
  EXPECT_EQ(methods, doc_table_names(doc, "Methods"));
  EXPECT_EQ(events, doc_table_names(doc, "Events"));
}

// Dotted; the entries of an array share their array's path.
void key_paths(nlohmann::json const &json, std::string const &prefix, std::set<std::string> &out) { // NOLINT(misc-no-recursion): as deep as the value
  if(json.is_object()) {
    for(auto const &[key, value] : json.items()) {
      out.insert(prefix + key);
      key_paths(value, prefix + key + ".", out);
    }
  } else if(json.is_array()) {
    for(auto const &value : json) {
      key_paths(value, prefix, out);
    }
  }
}

// Every key the server reads; a new key goes here.
nlohmann::json full_settings() {
  return nlohmann::json::parse(R"json({
    "traces": [{"id": 1, "source": "s11", "mode": "average", "count": 4, "math": "/T1M1", "offset": 0.5, "smoothing": 1}],
    "trace_mode": "average",
    "average_count": 4,
    "excursion": 6,
    "delay_aperture": 2,
    "delay_aperture_unit": "pts",
    "stop_on_fail": true,
    "measurement": {"id": "channel_power", "fields": {"start": 1, "stop": 2}},
    "markers": [{"id": "M1", "kind": "x", "channel": "s11", "memory": 2, "of": "M1", "reference": "M1", "x": 1, "db": 3,
                 "track": true, "enabled": true, "trace_no": 1}],
    "limits": [{"id": "L1", "kind": "upper", "interp": "lin", "format": "logmag", "name": "l", "unit": "dB", "channel": "s11",
                "reference": "M1", "relative": true, "points": [{"x": 1, "y": 1}], "trace_no": 1}],
    "ripple": [{"id": "R1", "name": "r", "format": "logmag", "trace_no": 1, "bands": [{"f1": 1, "f2": 2, "max": 1}]}],
    "time_domain": {"mode": "bandpass", "window": "hann", "kaiser_beta": 6, "velocity_factor": 1, "dtf_threshold": -30, "start": 0,
                    "stop": 1, "points": 101, "gate": {"on": true, "start": 0, "stop": 1, "shape": "rect", "type": "bandpass"}},
    "transducers": [{"name": "t", "kind": "loss", "enabled": true, "points": [[1, 1], [2, 1]]}],
    "level_offset": 1,
    "reference_ohm": 75,
    "port_extension": {"on": true, "ports": [{"delay": 0, "loss": 0, "loss_hz": 1, "dc_loss": 0},
                                            {"delay": 0, "loss": 0, "loss_hz": 1, "dc_loss": 0}]},
    "fixtures": [{"name": "f", "mode": "deembed", "port": 1, "vna_side": 1, "enabled": true,
                  "points": [[1, 0, 0, 1, 0, 1, 0, 0, 0], [2, 0, 0, 1, 0, 1, 0, 0, 0]]}],
    "spectrum": {"rbw": 0, "window": "hann", "detector": "peak"},
    "iq_view": {"span": 0.001, "offset": 0, "bandwidth": 0, "demod": "fm", "low_pass": 0, "high_pass": 0, "deemphasis": 0, "source": "rx[1]"}
  })json");
}

// Every optional field set, one result per measurement.
std::set<std::string> result_keys() {
  namespace measure = rfbench::measure;
  std::set<std::string> keys;
  {
    measure::MeasurementResult one{.id = "toi", .label = "TOI"};
    one.value = 1.0;
    one.bound = measure::Bound::min;
    one.passed = true;
    measure::Row row{.id = "row", .label = "Row"};
    row.x = row.value = row.limit = row.margin = 1.0;
    row.bound = measure::Bound::max;
    row.passed = true;
    one.rows = {row};
    one.art = {.bands = {{.from = 0, .to = 1}},
               .lines = {1},
               .levels = {1},
               .limits = {{.from = 0, .to = 1, .y = 1, .y2 = 1}},
               .marks = {{.x = 1, .y = 1, .label = "f1"}}};
    one.curve = {{.x = 1, .y = 1}};
    // A result without a value carries its reason instead.
    measure::Result refused{};
    refused.measurement = measure::MeasurementResult{.id = "toi", .reason = "why"};
    key_paths(rfbench::server::measure_result_json(refused).at("measure"), "", keys);

    measure::Result result{};
    result.measurement = one;
    result.traces = {{.id = 1, .source = "s11", .math_reason = "why"}};
    result.device_trace_mode = "max_hold";
    // NOLINTBEGIN(clang-diagnostic-missing-designated-field-initializers): the rest keep their defaults
    measure::Readout marker{.id = "M1", .channel = "s11", .memory = 2, .unit = "dB", .found = true, .y = {}};
    marker.y = 1.0;
    marker.formats = measure::PointFormats{};
    marker.dx = marker.dy = marker.left = marker.right = marker.noise = 1.0;
    result.markers = {marker};
    marker.y.reset();
    marker.value = std::complex<double>{1, 1};
    result.markers.push_back(marker);
    result.limits = measure::LimitsReport{
        .passed = true, .lines = {{.id = "L1", .name = {}, .evaluated = true, .worst_margin = 1, .ranges = {{.start = 0, .end = 1}}}}};
    result.ripple = measure::RippleReport{.passed = true, .tables = {{.id = "R1", .name = {}, .evaluated = true, .bands = {{.measured = 1}}}}};
    // NOLINTEND(clang-diagnostic-missing-designated-field-initializers)
    result.delay = {{1}};
    result.unwrap = {{1}};
    measure::TimeDomainResult time_domain{.mode = "bandpass"};
    time_domain.time = {0};
    time_domain.distance = {{"*", {1}}};
    time_domain.values = {{1}};
    time_domain.faults = {{{.distance = 1, .level_db = 1}}};
    time_domain.gate = measure::TimeGateSpec{.on = true};
    result.time_domain = time_domain;
    result.corrected = true;
    result.correction_warnings = {"why"};
    key_paths(rfbench::server::measure_result_json(result).at("measure"), "", keys);
  }
  return keys;
}

// The x axis as a grid and as points.
std::set<std::string> frame_header_keys() {
  std::set<std::string> keys;
  rfbench::device::Frame frame;
  frame.stream = "s";
  frame.x = {.points = rfbench::device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
  frame.y = rfbench::device::Axis{.points = std::vector<double>{0, 1}, .unit = "s"};
  frame.device_sweep_count = 1;
  frame.swept = 1;
  frame.channels = {{.id = "c", .unit = "dB", .data = std::vector<float>{0, 1}}};
  auto const extra = rfbench::server::input_warning_json({.state = rfbench::measure::InputState::over, .level = 1, .max = 0});
  auto const message = rfbench::device::encode_frame(frame, "d", extra);
  std::swap(frame.x.points, frame.y->points);
  auto const swapped = rfbench::device::encode_frame(frame, "d", extra);
  for(auto const &one : {message, swapped}) {
    std::uint32_t length = 0;
    std::memcpy(&length, one.data(), sizeof(length));
    key_paths(nlohmann::json::parse(one.substr(sizeof(length), length)), "", keys);
  }
  return keys;
}

// The sim analyzer: a tone at 100 MHz, -40 dBm, over a noise floor.
class SpurRun : public Server {
protected:
  static constexpr auto run_limit = std::chrono::seconds(30);

  void open(std::string const &options = "speed=1000") {
    client = hello();
    device = open_device(client, "sim:analyzer?" + options);
    ASSERT_FALSE(device.empty());
    watch(client, device);
  }

  nlohmann::json call(std::string const &method, nlohmann::json params, ClientId const &who) {
    int const id = ++next_id;
    params["device"] = device;
    manager->request(who, request(id, method, std::move(params)));
    return wait_answer(*manager, who, id).value_or(nlohmann::json::object());
  }

  nlohmann::json settings() {
    return call("device.read",
                {{"ids", {"sweep.start", "sweep.stop", "sweep.points", "rbw", "rbw.auto", "ref_level", "continuous"}}, {"refresh", true}},
                client)["result"]["values"];
  }

  static nlohmann::json range(double start, double stop, double level) { return {{"start", start}, {"stop", stop}, {"level", level}}; }

  nlohmann::json start(nlohmann::json ranges, nlohmann::json params = nlohmann::json::object()) {
    params["stream"] = "spectrum";
    params["ranges"] = std::move(ranges);
    return call("spurious.run", std::move(params), client);
  }

  nlohmann::json run(nlohmann::json ranges, nlohmann::json params = nlohmann::json::object()) {
    auto const answer = start(std::move(ranges), std::move(params));
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    return wait_event(*manager, client, "operation.done", run_limit).value_or(nlohmann::json::object());
  }

  ClientId client;
  std::string device;
};

TEST_F(SpurRun, EachRangeIsSweptWithItsSettingsAndTheDeviceIsRestored) {
  open();
  auto const before = settings();
  auto narrow = range(90e6, 110e6, -20);
  narrow["rbw"] = 30e3;
  narrow["ref_level"] = -10.0;
  auto const done = run(nlohmann::json::array({narrow, range(150e6, 250e6, -20)}));
  ASSERT_TRUE(done.contains("result")) << done.dump();
  auto const &result = done["result"];
  ASSERT_EQ(result["ranges"].size(), 2U);
  EXPECT_EQ(result["ranges"][0]["rbw"], 30e3);
  EXPECT_EQ(result["ranges"][0]["ref_level"], -10.0);
  // The second names neither: the RBW is automatic again (span / 500 on the ladder), the reference as before.
  EXPECT_EQ(result["ranges"][1]["rbw"], 300e3);
  EXPECT_EQ(result["ranges"][1]["ref_level"], before["ref_level"]);
  EXPECT_EQ(result["passed"], true);
  EXPECT_EQ(result["ranges"][0]["passed"], true);
  EXPECT_EQ(result["ranges"][1]["passed"], true);
  EXPECT_NEAR(result["carrier"].get<double>(), 100e6, 1e5);
  EXPECT_EQ(result["unit"], "dBm");
  EXPECT_FALSE(done.contains("restore_problem"));
  EXPECT_EQ(settings(), before);
}

TEST_F(SpurRun, ALimitTheToneExceedsFailsItsRangeAndTheSpursComeWorstFirst) {
  open();
  // Limit -60 with margin 25 lists what is above -85 dBm.
  auto const done = run(nlohmann::json::array({range(150e6, 250e6, -20), range(90e6, 110e6, -60)}), {{"margin", 25}});
  ASSERT_TRUE(done.contains("result")) << done.dump();
  auto const &result = done["result"];
  EXPECT_EQ(result["passed"], false);
  EXPECT_EQ(result["ranges"][0]["passed"], true);
  EXPECT_EQ(result["ranges"][1]["passed"], false);
  ASSERT_FALSE(result["spurs"].empty());
  EXPECT_EQ(result["spurs"][0]["range"], 2);
  EXPECT_NEAR(result["spurs"][0]["x"].get<double>(), 100e6, 1e5);
  EXPECT_NEAR(result["spurs"][0]["margin"].get<double>(), -20, 1);
  EXPECT_EQ(result["found"], result["ranges"][0]["found"].get<int>() + result["ranges"][1]["found"].get<int>());
}

TEST_F(SpurRun, TheCarrierIsTheHighestPointOfAllRanges) {
  open();
  // All the noise lies within `exclude` of the 100 MHz carrier, which only the other range holds.
  auto const done = run(nlohmann::json::array({range(150e6, 250e6, -200), range(90e6, 110e6, -20)}), {{"exclude", 200e6}});
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_NEAR(done["result"]["carrier"].get<double>(), 100e6, 1e5);
  EXPECT_EQ(done["result"]["ranges"][0]["found"], 0);
}

TEST_F(SpurRun, ARangeWiderThanThePointsReachIsSplitAndItsSpurFoundOnce) {
  open();
  // 20 MHz at 1 kHz needs 20001 points, the sim has 10001: three parts.
  auto wide = range(90e6, 110e6, -60);
  wide["rbw"] = 1e3;
  auto const before = settings();
  auto const done = run(nlohmann::json::array({wide}), {{"margin", 0}});
  ASSERT_TRUE(done.contains("result")) << done.dump();
  auto const &result = done["result"];
  EXPECT_EQ(result["ranges"][0]["sweeps"], 3);
  EXPECT_EQ(result["ranges"][0]["rbw"], 1e3);
  EXPECT_TRUE(result["warnings"].empty()) << result["warnings"].dump();
  ASSERT_EQ(result["spurs"].size(), 1U) << result["spurs"].dump();
  EXPECT_NEAR(result["spurs"][0]["x"].get<double>(), 100e6, 2e3);
  EXPECT_EQ(result["ranges"][0]["passed"], false);
  EXPECT_EQ(settings(), before);
}

TEST_F(SpurRun, MorePointsWhereTheyAreEnough) {
  open();
  auto fine = range(90e6, 110e6, -20);
  fine["rbw"] = 10e3; // 2001 points
  auto const done = run(nlohmann::json::array({fine}));
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["ranges"][0]["sweeps"], 1);
  EXPECT_TRUE(done["result"]["warnings"].empty()) << done["result"]["warnings"].dump();
}

TEST_F(SpurRun, ARejectedSettingEndsTheRunWithTheReasonAndTheDeviceIsRestored) {
  // The continuous run, then one write per range: the third is range 2's.
  open("speed=1000&reject_write=3");
  auto const before = settings();
  auto narrow = range(90e6, 110e6, -20);
  narrow["rbw"] = 10e3;
  auto const done = run(nlohmann::json::array({narrow, range(150e6, 250e6, -20)}));
  ASSERT_TRUE(done.contains("error")) << done.dump();
  EXPECT_NE(done["error"].value("message", std::string{}).find("rejected on request"), std::string::npos) << done.dump();
  EXPECT_EQ(settings(), before);
}

TEST_F(SpurRun, AFailureAfterTheSweepsRestoresTheDevice) {
  open();
  ASSERT_TRUE(call("device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"unit.power", "V"})})}}, client).contains("result"));
  auto const before = settings();
  auto narrow = range(90e6, 110e6, -20);
  narrow["rbw"] = 30e3;
  auto const done = run(nlohmann::json::array({narrow}));
  ASSERT_TRUE(done.contains("error")) << done.dump();
  EXPECT_EQ(done["error"].value("message", std::string{}), "the limits need a trace in a dB unit");
  EXPECT_EQ(settings(), before);
}

TEST_F(SpurRun, APresetSetsTheStartSettingsOfTheModeAndSwitchesTheOutputOff) {
  open();
  auto const preset_after = [&](nlohmann::json changes) {
    call("device.write", {{"changes", std::move(changes)}}, client);
    auto const answer = call("device.preset", nlohmann::json::object(), client);
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    auto const done = wait_event(*manager, client, "operation.done", run_limit).value_or(nlohmann::json::object());
    EXPECT_EQ(done["result"]["refused"], nlohmann::json::array()) << done.dump();
    return call("device.read", {{"ids", nlohmann::json::array()}, {"refresh", true}}, client)["result"]["values"];
  };
  auto now = preset_after({{"sweep.start", 100e6}, {"sweep.stop", 101e6}, {"rbw", 1e3}, {"ref_level", 0.0}});
  EXPECT_EQ(now["sweep.start"], 88e6);
  EXPECT_EQ(now["sweep.stop"], 108e6);
  EXPECT_EQ(now["rbw.auto"], true);
  EXPECT_EQ(now["ref_level"], -20.0);
  call("device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"mode", "generator"})})}}, client);
  now = preset_after({{"generator.level", -10.0}, {"generator.output", true}});
  EXPECT_EQ(now["mode"], "generator");
  EXPECT_EQ(now["generator.output"], false);
  EXPECT_EQ(now["generator.level"], -30.0);
}

TEST_F(SpurRun, ACancelRestoresTheDeviceAndNobodyElseWritesMeanwhile) {
  open("speed=4");
  auto const before = settings();
  ClientId const other = hello();
  auto slow = range(99e6, 101e6, -20);
  slow["rbw"] = 1e3; // 1 s per sweep
  auto const answer = start(nlohmann::json::array({slow}));
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  auto const refused = call("device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"ref_level", -5.0})})}}, other);
  EXPECT_EQ(refused["error"].value("code", std::string{}), "busy") << refused.dump();
  EXPECT_EQ(refused["error"].value("message", std::string{}), device + " is in use by a spurious search");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  call("operation.cancel", {{"operation", answer["result"]["operation"]}}, other);
  auto const done = wait_event(*manager, client, "operation.done", run_limit).value_or(nlohmann::json::object());
  EXPECT_EQ(done["error"].value("code", std::string{}), "cancelled") << done.dump();
  EXPECT_EQ(settings(), before);
}

TEST_F(SpurRun, AClientThatLeavesEndsItsRunAndTheDeviceIsRestored) {
  open("speed=4");
  auto const before = settings();
  ClientId const other = hello();
  watch(other, device);
  auto slow = range(99e6, 101e6, -20);
  slow["rbw"] = 1e3;
  ASSERT_TRUE(start(nlohmann::json::array({slow})).contains("result"));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  manager->disconnect(client);
  client = other;
  nlohmann::json now;
  auto const end = std::chrono::steady_clock::now() + run_limit;
  while(std::chrono::steady_clock::now() < end && now != before) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    now = settings();
  }
  EXPECT_EQ(now, before);
}

TEST_F(SpurRun, WhatTheDeviceDoesNotOfferAndAMalformedRequestAreRefused) {
  open();
  auto attenuated = range(90e6, 110e6, -20);
  attenuated["attenuation"] = 10;
  auto const refused = start(nlohmann::json::array({range(1e6, 2e6, -20), attenuated}));
  ASSERT_TRUE(refused.contains("error")) << refused.dump();
  EXPECT_EQ(refused["error"].value("message", std::string{}), device + " has no attenuation to set: leave it out of range 2");
  for(auto const &ranges : {nlohmann::json::array(), nlohmann::json::array({range(2e6, 1e6, -20)})}) {
    EXPECT_EQ(start(ranges)["error"].value("code", std::string{}), "bad_request") << ranges.dump();
  }
  EXPECT_EQ(call("spurious.run", {{"stream", "nothing"}, {"ranges", nlohmann::json::array({attenuated})}}, client)["error"].value("code", ""),
            "bad_request");
  auto relative = range(90e6, 110e6, -20);
  relative["unit"] = "dBc";
  EXPECT_EQ(start(nlohmann::json::array({relative}))["error"].value("message", ""), "range 1: a run takes no limit in dBc");
  nlohmann::json const beside = {{"from", "carrier"}, {"start", 1e6}, {"stop", 2e6}, {"level", -20}};
  EXPECT_EQ(start(nlohmann::json::array({beside}))["error"].value("message", ""), "range 1: a run needs the carrier and one side");
}

// The web UI's coverage test reads this file.
TEST(ProtocolGolden, TheNamesTheServerSpeaksAreTheOnesTheWebUiKnows) {
  auto const request = full_settings();
  std::string why;
  auto const settings = rfbench::server::settings_keys_read(request, why);
  EXPECT_EQ(why, "");
  std::set<std::string> given;
  key_paths(request, "", given);
  for(auto const &key : settings) {
    EXPECT_TRUE(given.contains(key)) << "full_settings() lacks the key the server reads: " << key;
  }
  auto golden = rfbench::server::protocol_names();
  auto methods = DeviceManager::methods();
  std::ranges::sort(methods);
  golden["methods"] = methods;
  golden["events"] = DeviceManager::events();
  golden["measure_set"] = settings;
  golden["measure_result"] = result_keys();
  golden["frame_header"] = frame_header_keys();
  rfbench::conformance::expect_golden("protocol.json", golden);
}

// The floats after the header.
std::vector<float> frame_levels(std::string const &frame) {
  std::uint32_t length = 0;
  std::memcpy(&length, frame.data(), sizeof(length));
  std::size_t const data = (sizeof(length) + length + 3) / 4 * 4;
  std::vector<float> levels((frame.size() - data) / sizeof(float));
  std::memcpy(levels.data(), frame.data() + data, levels.size() * sizeof(float));
  return levels;
}

// The tone at 100.1 MHz, 0 dBFS, over a center of 100 MHz.
class IqServer : public Server {
protected:
  ClientId client;
  std::string device;

  void SetUp() override {
    Server::SetUp();
    client = hello();
    device = open_device(client, "sim:analyzer?speed=1000");
    ASSERT_TRUE(ask(client, "device.write",
                    {{"changes", nlohmann::json::array({nlohmann::json::array({"mode", "iq"}), nlohmann::json::array({"tone.frequency", 100.1e6})})}})
                    .contains("result"));
  }

  nlohmann::json ask(ClientId const &who, std::string const &method, nlohmann::json params) {
    params["device"] = device;
    int const id = ++next_id;
    manager->request(who, request(id, method, std::move(params)));
    auto const answer = wait_answer(*manager, who, id);
    return answer.value_or(nlohmann::json{});
  }

  void watch_spectrum(ClientId const &who) { ASSERT_TRUE(ask(who, "device.watch", {{"streams", {{"rx.spectrum", "latest"}}}}).contains("result")); }

  std::shared_ptr<std::string const> spectrum(ClientId const &who, std::function<bool(nlohmann::json const &)> const &wanted) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, who, std::chrono::milliseconds(200));
      if(message && message->frame != nullptr) {
        auto const header = frame_header(message->frame);
        EXPECT_EQ(header["stream"], "rx.spectrum") << "a client that wants the spectrum gets no IQ";
        if(wanted(header)) {
          return message->frame;
        }
      }
    }
    return nullptr;
  }
};

TEST_F(IqServer, AViewsZeroSpanBandwidthAndFiltersAreTaken) {
  nlohmann::json const view{{"span", 0}, {"bandwidth", 0}, {"low_pass", 0}, {"high_pass", 0}, {"deemphasis", 0}, {"demod", "fm"}};
  EXPECT_TRUE(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", view}}).contains("result"));
}

TEST_F(IqServer, TheViewsOfTheSimsIqStreamReachTheClientWithItsSettingsAndItsMarker) {
  nlohmann::json const view{{"span", 1e-3}, {"offset", 100e3}};
  ASSERT_TRUE(ask(client, "measure.set",
                  {{"stream", "rx.time"}, {"iq_view", view}, {"markers", {{{"id", "M1"}, {"kind", "peak"}, {"channel", "amplitude"}}}}})
                  .contains("result"));
  ASSERT_TRUE(ask(client, "measure.set", {{"stream", "rx.constellation"}, {"iq_view", view}}).contains("result"));
  ASSERT_TRUE(ask(client, "device.watch", {{"streams", {{"rx.time", "latest"}, {"rx.constellation", "latest"}}}}).contains("result"));
  std::map<std::string, nlohmann::json> headers;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(headers.size() < 2 && std::chrono::steady_clock::now() < end) {
    auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
    if(message && message->frame != nullptr) {
      auto header = frame_header(message->frame);
      headers[header["stream"].get<std::string>()] = header;
    }
  }
  ASSERT_EQ(headers.size(), 2U);
  auto const &time = headers["rx.time"];
  EXPECT_EQ(time["x"]["unit"], "s");
  EXPECT_EQ(time["x"]["count"], 1000); // 1 ms at 1 MS/s
  EXPECT_EQ(time["channels"].size(), 6U);
  EXPECT_DOUBLE_EQ(time["provenance"]["iqv.offset"].get<double>(), 100e3);
  EXPECT_DOUBLE_EQ(time["info"]["iqv.bandwidth_max"].get<double>(), 800e3);
  EXPECT_NEAR(time["measure"]["markers"][0]["y"].get<double>(), 1.0, 0.01);
  EXPECT_EQ(headers["rx.constellation"]["channels"][0]["complex"], true);
}

TEST_F(IqServer, TheDemodulationOfTheSimsModulatedToneReadsItsSettings) {
  struct Case {
    char const *demod;
    char const *setting;
    double value;
    char const *unit;
    double tolerance;
  };
  // the sim's rate of every modulation is 1 kHz; the AM depth is read against the mean envelope
  for(auto const &one : {Case{.demod = "am", .setting = "tone.am.depth", .value = 30, .unit = "%", .tolerance = 0.2},
                         Case{.demod = "fm", .setting = "tone.fm.deviation", .value = 5000, .unit = "Hz", .tolerance = 20},
                         Case{.demod = "pm", .setting = "tone.pm.deviation", .value = 1, .unit = "rad", .tolerance = 0.01}}) {
    auto const write = [&](char const *id, nlohmann::json value) {
      ASSERT_TRUE(
          ask(client, "device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({id, std::move(value)})})}}).contains("result"));
    };
    write("tone.modulation", one.demod);
    write(one.setting, one.value);
    nlohmann::json const view{{"span", 10e-3}, {"offset", 100e3}, {"bandwidth", 40e3}, {"demod", one.demod}};
    ASSERT_TRUE(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", view}}).contains("result"));
    ASSERT_TRUE(ask(client, "device.watch", {{"streams", {{"rx.demod", "latest"}}}}).contains("result"));
    nlohmann::json info;
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(message && message->frame != nullptr) {
        auto const header = frame_header(message->frame);
        // frames of the settings before may still arrive
        if(header["provenance"]["iqv.demod"] == one.demod && header["channels"][0]["unit"] == one.unit && header["info"].contains("demod.rate") &&
           std::abs(header["info"]["demod.half_peak"].get<double>() - one.value) < one.tolerance) {
          info = header["info"];
          break;
        }
      }
    }
    ASSERT_FALSE(info.is_null()) << one.demod;
    EXPECT_NEAR(info["demod.rate"].get<double>(), 1000, 1) << one.demod;
    EXPECT_NEAR(info["demod.carrier_error"].get<double>(), 0, 2) << one.demod;
  }
}

TEST_F(IqServer, ADemodulationThatIsNoneIsRefused) {
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"demod", "usb"}}}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"deemphasis", 1e-6}}}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"low_pass", -1}}}})["error"]["code"], "bad_request");
}

TEST_F(IqServer, TheSettingsOfOneComputedStreamAreRefusedOnTheOther) {
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.time"}, {"spectrum", nlohmann::json::object()}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"iq_view", nlohmann::json::object()}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.time"}, {"iq_view", {{"span", -1}}}})["error"]["code"], "bad_request");
}

TEST_F(IqServer, TheSpectrumOfTheSimsIqStreamReachesTheClientWithoutTheSamples) {
  ASSERT_TRUE(
      ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"window", "flat_top"}}}, {"markers", {{{"id", "M1"}, {"kind", "peak"}}}}})
          .contains("result"));
  watch_spectrum(client);
  auto const frame = spectrum(client, [](auto const &header) { return header["channels"][0]["unit"] == "dBFS"; });
  ASSERT_NE(frame, nullptr);
  auto const header = frame_header(frame);
  EXPECT_EQ(header["x"]["unit"], "Hz");
  EXPECT_DOUBLE_EQ(header["x"]["start"].get<double>(), 99.5e6);
  EXPECT_EQ(header["x"]["count"], 4096);
  EXPECT_EQ(header["provenance"]["fft.window"], "flat_top");
  auto const marker = header["measure"]["markers"][0];
  EXPECT_NEAR(marker["x"].get<double>(), 100.1e6, 250);
  auto const levels = frame_levels(*frame);
  ASSERT_EQ(levels.size(), 4096U);
  EXPECT_NEAR(*std::ranges::max_element(levels), 0.0F, 0.02F); // flat top: the reading between two bins
  EXPECT_LT(levels[2048 - 410], -50.0F);                       // the image of the tone stays empty
}

TEST_F(IqServer, AWatchWithoutStreamChoicesComputesNoSpectrum) {
  watch(client, device);
  EXPECT_EQ(wait_frame_header(*manager, client, [](auto const &) { return true; }, std::chrono::seconds(2)), std::nullopt);
}

TEST_F(IqServer, ANoiseMarkerReadsTheSpectrumsRbwFromItsProvenance) {
  ASSERT_TRUE(
      ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"markers", {{{"id", "M1"}, {"kind", "noise"}, {"x", 100.3e6}}}}}).contains("result"));
  watch_spectrum(client);
  auto const frame = spectrum(client, [](auto const &header) { return header.contains("measure"); });
  ASSERT_NE(frame, nullptr);
  auto const header = frame_header(frame);
  auto const marker = header["measure"]["markers"][0];
  // A power mean of FFTs and a noise bandwidth of fft.rbw: the level less 10 log10(RBW), without a detector correction.
  ASSERT_TRUE(marker.contains("noise")) << marker.dump();
  double const rbw = header["provenance"]["fft.rbw"];
  EXPECT_NEAR(marker["noise"].get<double>(), marker["y"].get<double>() - (10 * std::log10(rbw)), 0.001);
  EXPECT_TRUE(marker["warnings"].empty()) << marker.dump();
}

TEST_F(IqServer, TwoClientsKeepTheirOwnSpectrumSettings) {
  ClientId const second = hello();
  ASSERT_TRUE(ask(second, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"rbw", 1000}, {"window", "hann"}}}}).contains("result"));
  watch_spectrum(client);
  watch_spectrum(second);
  auto const first_frame = spectrum(client, [](auto const &) { return true; });
  auto const second_frame = spectrum(second, [](auto const &) { return true; });
  ASSERT_NE(first_frame, nullptr);
  ASSERT_NE(second_frame, nullptr);
  EXPECT_EQ(frame_header(first_frame)["provenance"]["fft.size"], 4096);
  EXPECT_NEAR(frame_header(second_frame)["provenance"]["fft.rbw"].get<double>(), 1000.0, 30.0);
  EXPECT_EQ(frame_header(second_frame)["provenance"]["fft.window"], "hann");
  ASSERT_TRUE(ask(second, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"detector", "peak"}}}}).contains("result"));
  EXPECT_NE(spectrum(second, [](auto const &header) { return header["provenance"]["fft.detector"] == "peak"; }), nullptr);
}

TEST_F(IqServer, SpectrumSettingsThatBreakARuleAreRefusedWithAMessage) {
  auto const refused = [&](nlohmann::json const &spectrum_settings, std::string const &stream) {
    auto const answer = ask(client, "measure.set", {{"stream", stream}, {"spectrum", spectrum_settings}});
    return answer.contains("error") ? answer["error"]["message"].get<std::string>() : answer.dump();
  };
  EXPECT_EQ(refused(3, "rx.spectrum"), "spectrum is not an object");
  EXPECT_EQ(refused({{"rbw", -1}}, "rx.spectrum"), "spectrum.rbw is not a number of at least 0");
  EXPECT_EQ(refused({{"rbw", "1k"}}, "rx.spectrum"), "spectrum.rbw is not a number of at least 0");
  EXPECT_EQ(refused({{"window", "kaiser"}}, "rx.spectrum"), "spectrum.window is not rectangle, hann, blackman_harris or flat_top");
  EXPECT_EQ(refused({{"detector", "rms"}}, "rx.spectrum"), "spectrum.detector is not average or peak");
  ASSERT_TRUE(ask(client, "device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"mode", "analyzer"})})}}).contains("result"));
  EXPECT_EQ(refused(nlohmann::json::object(), "spectrum"), "spectrum applies only to a computed spectrum stream");
}

TEST_F(Server, MeasureSetTakesTheValuesAtItsLimitsAndKeepsWhatAMarkerAndAFixtureSay) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 900;
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, params));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  std::vector<nlohmann::json> const accepted{
      {{"measurement", {{"id", "harmonics"}, {"fields", {{"count", 2}}}}}},
      {{"measurement", {{"id", "harmonics"}, {"fields", {{"count", 10}}}}}},
      {{"measurement", {{"id", "peak_table"}, {"fields", {{"peaks", 1}}}}}},
      {{"measurement", {{"id", "peak_table"}, {"fields", {{"peaks", 100}}}}}},
      {{"trace_mode", "average"}, {"average_count", 2}},
      {{"trace_mode", "average"}, {"average_count", 10000}},
      {{"traces", nlohmann::json::array({{{"id", 12}, {"mode", "max_hold"}}})}},
  };
  for(auto const &params : accepted) {
    EXPECT_TRUE(ask("measure.set", params).contains("result")) << params.dump();
  }

  nlohmann::json const sent = nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}, {"x", 100e6}, {"trace_no", 2}},
                                                     {{"id", "m2"}, {"kind", "noise"}, {"x", 101e6}},
                                                     {{"id", "m3"}, {"kind", "peak"}},
                                                     {{"id", "m4"}, {"kind", "ndb"}, {"of", "m3"}, {"db", 6.0}}});
  auto const set = ask("measure.set", {{"markers", sent}, {"traces", nlohmann::json::array({{{"id", 1}}, {{"id", 2}}})}});
  ASSERT_TRUE(set.contains("result")) << set.dump();
  auto const &markers = set["result"]["markers"];
  EXPECT_EQ(markers[0]["x"], 100e6);
  EXPECT_EQ(markers[0]["trace_no"], 2);
  EXPECT_EQ(markers[1]["x"], 101e6);
  EXPECT_FALSE(markers[1].contains("trace_no"));
  EXPECT_FALSE(markers[2].contains("x"));
  EXPECT_FALSE(markers[2].contains("db"));
  EXPECT_EQ(markers[3]["db"], 6.0);
  EXPECT_FALSE(markers[3].contains("x"));

  auto const imported = ask("measure.ripple.import", {{"file", limit_file("# trace=12 format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["ripple"][0]["trace_no"], 12);
  for(char const *trace : {"0", "13"}) {
    auto const refused =
        ask("measure.ripple.import", {{"file", limit_file(std::string{"# trace="} + trace + " format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}});
    EXPECT_EQ(refused["error"]["message"], "the CSV header's trace is not within 1-12") << trace;
  }
}

TEST(BlockQueue, PastItsBoundTheWaitingBlocksAreDroppedAndTheNextPopSaysSo) {
  auto const block = [](std::uint64_t sequence) {
    auto frame = std::make_shared<device::Frame>();
    frame->sequence = sequence;
    frame->channels.push_back(device::Channel{.id = "rx[1]", .unit = "", .data = std::vector<std::complex<float>>(100)});
    return rfbench::server::IqBlock{.frame = std::move(frame), .schema = std::make_shared<device::Schema>(), .views = {}};
  };
  rfbench::server::BlockQueue queue{250};
  std::stop_token const never;
  queue.push(block(1));
  queue.push(block(2));
  auto first = queue.pop(never);
  EXPECT_EQ(first->block.frame->sequence, 1U);
  EXPECT_FALSE(first->lost);
  queue.push(block(3));
  queue.push(block(4)); // 2, 3 and 4 would be 300 samples
  auto const next = queue.pop(never);
  EXPECT_EQ(next->block.frame->sequence, 4U);
  EXPECT_TRUE(next->lost);
  queue.push(block(5));
  EXPECT_FALSE(queue.pop(never)->lost);
}

// One row per measurement, from measure.set to the frame header; the values are what the sim generates.
class SimMeasurements : public Server {
protected:
  void open(std::string const &address) {
    client = hello();
    device = open_device(client, address);
    ASSERT_FALSE(device.empty());
    watch(client, device);
  }

  nlohmann::json call(std::string const &method, nlohmann::json params) {
    int const id = ++next_id;
    params["device"] = device;
    manager->request(client, request(id, method, std::move(params)));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  }

  void write(std::vector<std::pair<std::string, nlohmann::json>> const &values) {
    nlohmann::json changes = nlohmann::json::array();
    for(auto const &[id, value] : values) {
      changes.push_back(nlohmann::json::array({id, value}));
    }
    auto const answer = call("device.write", {{"changes", std::move(changes)}});
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
  }

  double number(std::string const &id) {
    return call("device.read", {{"ids", {id}}, {"refresh", true}})["result"]["values"].value(id, std::numeric_limits<double>::quiet_NaN());
  }

  /** The `measure.measurement` of an average of ten sweeps. */
  nlohmann::json measured(std::string const &stream, nlohmann::json spec) {
    std::string const id = spec["id"];
    auto const answer =
        call("measure.set", {{"stream", stream}, {"traces", {{{"id", 1}, {"mode", "average"}}}}, {"measurement", measurement_of(std::move(spec))}});
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    auto const header = wait_frame_header(*manager, client, [&id](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"].contains("measurement") && head["measure"]["measurement"]["id"] == id &&
             head["measure"].value("count", 0) >= 10;
    });
    EXPECT_TRUE(header.has_value()) << id;
    seen.insert(id);
    return by_id(header.has_value() ? (*header)["measure"]["measurement"] : nlohmann::json::object());
  }

  static double row(nlohmann::json const &result, std::string const &id, std::string const &key = "value") {
    return result.contains("row") && result["row"].contains(id) ? at(result["row"][id], key) : std::numeric_limits<double>::quiet_NaN();
  }

  static double at(nlohmann::json const &object, std::string const &key) { return object.value(key, std::numeric_limits<double>::quiet_NaN()); }

  ClientId client;
  std::string device;
  std::set<std::string> seen;
};

TEST_F(SimMeasurements, TheServerDescribesEveryMeasurement) {
  client = hello();
  manager->request(client, request(1, "measure.methods"));
  auto const answer = wait_answer(*manager, client, 1).value_or(nlohmann::json::object());
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  EXPECT_EQ(answer["result"], rfbench::server::methods_json());
}

TEST_F(SimMeasurements, EveryMeasurementReadsWhatTheSimGenerates) {
  // The tone: -40 dBm at 100 MHz, a Gaussian of the RBW's width, whose noise bandwidth is 1.065 RBW.
  constexpr double tone_dbm = -40;
  constexpr double enbw = 1.065;
  open("sim:analyzer?speed=1000");

  write({{"sweep.center", 100e6}, {"sweep.span", 200e3}, {"rbw", 10e3}, {"sweep.points", 1001}, {"detector", "rms"}});
  double const floor = number("noise_floor"); // dBm in the RBW
  double const density = floor - (10 * std::log10(10e3 * enbw));

  // The window holds the whole tone.
  auto power = measured("spectrum", {{"id", "channel_power"}, {"start", 99.95e6}, {"stop", 100.05e6}});
  EXPECT_NEAR(at(power, "value"), tone_dbm, 0.3);
  EXPECT_NEAR(row(power, "density"), tone_dbm - 50, 0.3); // over 100 kHz

  // Beside the tone there is noise only: 20 kHz of it.
  auto const aclr =
      measured("spectrum", {{"id", "aclr"}, {"start", 99.97e6}, {"stop", 100.03e6}, {"adjacent", {{{"offset", 70e3}, {"bandwidth", 20e3}}}}});
  EXPECT_NEAR(row(aclr, "a1_upper_rel"), density + (10 * std::log10(20e3)) - tone_dbm, 1);
  EXPECT_NEAR(row(aclr, "a1_lower_rel"), density + (10 * std::log10(20e3)) - tone_dbm, 1);

  // 99 % of a Gaussian whose -3 dB width is the RBW is 2.19 RBW wide.
  auto const obw = measured("spectrum", {{"id", "obw"}});
  EXPECT_NEAR(at(obw, "value"), 21.9e3, 1.5e3);
  EXPECT_NEAR(row(obw, "centre"), 100e6, 500);

  auto const cnr = measured("spectrum", {{"id", "cnr"}, {"start", 99.97e6}, {"stop", 100.03e6}, {"noise_offset", 70e3}, {"noise_bandwidth", 30e3}});
  EXPECT_NEAR(row(cnr, "cn0"), tone_dbm - density, 1);
  EXPECT_NEAR(at(cnr, "value"), tone_dbm - density - (10 * std::log10(60e3)), 1);

  auto const figure = measured("spectrum", {{"id", "noise_figure"}, {"start", 100.04e6}, {"stop", 100.09e6}});
  EXPECT_NEAR(at(figure, "value"), density + 173.975, 1);

  auto const table = measured("spectrum", {{"id", "peak_table"}});
  EXPECT_NEAR(row(table, "p1", "x"), 100e6, 200);
  EXPECT_NEAR(row(table, "p1"), tone_dbm, 0.3);
  EXPECT_FALSE(table["row"]["p2"].contains("value")) << table.dump(); // nothing but the tone stands out of the noise
  EXPECT_GT(row(table, "threshold"), floor);
  EXPECT_LT(row(table, "threshold"), tone_dbm);

  auto const toi = measured("spectrum", {{"id", "toi"}});
  EXPECT_FALSE(toi.contains("value"));
  EXPECT_EQ(toi["warnings"].back(), "no two tones above the noise") << toi.dump();
  for(auto const &one : toi["rows"]) {
    EXPECT_EQ(one["reason"], toi["reason"]) << one.dump();
  }

  nlohmann::json const segment{{"start", 60e3}, {"stop", 90e3}, {"level", -30}, {"from", "carrier"}, {"unit", "dBc"}};
  auto const sem = measured("spectrum", {{"id", "sem"}, {"start", 99.97e6}, {"stop", 100.03e6}, {"segments", nlohmann::json::array({segment})}});
  EXPECT_NEAR(row(sem, "segment1", "limit"), tone_dbm - 30, 0.3);
  EXPECT_NEAR(row(sem, "segment1"), floor, 2); // the highest of the noise points
  EXPECT_TRUE(sem.value("passed", false));

  nlohmann::json const range{{"start", 99.9e6}, {"stop", 100.1e6}, {"level", -50}};
  auto const spurious = measured("spectrum", {{"id", "spurious"}, {"ranges", nlohmann::json::array({range})}});
  EXPECT_EQ(row(spurious, "found"), 1) << spurious.dump();
  EXPECT_NEAR(row(spurious, "spur1", "margin"), -50 - tone_dbm, 0.3);
  EXPECT_FALSE(spurious.value("passed", true));

  // No phase noise in the sim: what is read beside the carrier is the noise density.
  write({{"sweep.span", 1e6}, {"rbw", 1e3}, {"sweep.points", 10001}});
  auto const phase = measured("spectrum", {{"id", "phase_noise"}, {"offsets", nlohmann::json::array({{{"offset", 100e3}}})}});
  EXPECT_NEAR(row(phase, "carrier"), tone_dbm, 0.3);
  EXPECT_NEAR(row(phase, "offset1"), number("noise_floor") - (10 * std::log10(1e3 * enbw)) - tone_dbm, 1);
  EXPECT_EQ(phase["row"]["offset1"].value("bound", ""), "max");

  write({{"sweep.start", 50e6}, {"sweep.stop", 450e6}, {"rbw", 100e3}});
  auto const harmonics = measured("spectrum", {{"id", "harmonics"}, {"count", 4}});
  EXPECT_NEAR(at(harmonics, "value"), tone_dbm, 0.3);
  EXPECT_NEAR(row(harmonics, "f0", "x"), 100e6, 40e3);
  for(auto const *id : {"h2", "h3", "h4"}) {
    EXPECT_EQ(harmonics["row"][id].value("bound", ""), "max") << harmonics.dump(); // the tone has none
  }
  EXPECT_FALSE(harmonics["row"]["thd_percent"].contains("value"));

  // Zero span: the tone's voltage is modulated by 1 + 0.5 cos at 100 Hz.
  write({{"sweep.center", 100e6}, {"sweep.span", 0}, {"rbw", 100e3}, {"sweep.points", 1001}, {"sweep_time", 0.05}});
  double const mean = tone_dbm + (10 * std::log10(1.125));
  auto const gate = measured("spectrum", {{"id", "gate"}});
  EXPECT_NEAR(at(gate, "value"), mean, 0.3);
  EXPECT_NEAR(row(gate, "peak"), tone_dbm + (20 * std::log10(1.5)), 0.3);
  EXPECT_NEAR(row(gate, "min"), tone_dbm + (20 * std::log10(0.5)), 0.3);
  auto const envelope = measured("spectrum", {{"id", "am"}});
  EXPECT_NEAR(at(envelope, "value"), 50, 1);
  EXPECT_NEAR(row(envelope, "frequency"), 100, 1);
  // Within 3 dB of the peak: 1 + 0.5 cos >= 1.5 / sqrt(2), 46 % of each period.
  auto const burst = measured("spectrum", {{"id", "burst"}});
  EXPECT_NEAR(row(burst, "period"), 0.01, 1e-4);
  EXPECT_NEAR(row(burst, "duty_cycle"), 100 * std::acos((1.5 / std::sqrt(2.0) - 1) / 0.5) / std::numbers::pi, 1);

  // The network analyzer's filter: 12 % wide around 2.45 GHz, nearly total reflection far below it.
  open("sim:vna?speed=1000");
  auto const filter = measured("s_parameters", {{"id", "filter"}});
  EXPECT_EQ(filter.value("label", ""), "Bandpass bandwidth") << filter.dump();
  EXPECT_NEAR(row(filter, "centre"), 2.45e9, 30e6);
  EXPECT_NEAR(at(filter, "value"), 0.135 * 2.45e9, 0.015 * 2.45e9); // 3 dB down is a little wider than the ripple's 12 %
  EXPECT_LT(row(filter, "loss"), 3);
  auto const cable = measured("s_parameters", {{"id", "cable_loss"}, {"start", 0.5e9}, {"stop", 1.5e9}});
  EXPECT_NEAR(at(cable, "value"), 0, 0.1);
  auto const unswept = measured("s_parameters", {{"id", "compression"}});
  EXPECT_FALSE(unswept.contains("value"));
  EXPECT_EQ(unswept.value("reason", ""), "not a power sweep") << unswept.dump();
  // The sim's amplifier loses 0.2 dB per dB above -20 dBm.
  write({{"sweep.type", "power"}, {"sweep.points", 201}});
  auto const compression = measured("s_parameters", {{"id", "compression"}, {"drop", 1}});
  EXPECT_NEAR(at(compression, "value"), -15, 0.2) << compression.dump();
  EXPECT_EQ(compression.value("unit", ""), "dBm");
  EXPECT_NEAR(row(compression, "gain"), -row(filter, "loss"), 0.5);
  EXPECT_NEAR(row(compression, "level_out"), -15 + row(compression, "gain") - 1, 0.2);

  std::set<std::string> all;
  for(auto const &method : rfbench::measure::measurement_methods()) {
    all.emplace(method.id);
  }
  EXPECT_EQ(seen, all);
}

} // namespace
