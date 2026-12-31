#include "ut_server.hpp"
#include "iq_job.hpp"
#include "manager_test.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"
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

  manager->request(client, request(2, "hello", {{"protocol", 2}}));
  auto const answer = wait_answer(*manager, client, 2);
  ASSERT_TRUE(answer.has_value());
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
  manager->request(client, request(3, "devices.list"));
  auto const listed = wait_answer(*manager, client, 3);
  ASSERT_TRUE(listed.has_value());
  EXPECT_EQ((*listed)["result"]["devices"][0].value("role", ""), "calibration_module");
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

TEST_F(Server, DevicesListSaysWhatADeviceHasForAPage) {
  ClientId const client = hello();
  ASSERT_FALSE(open_device(client, "sim:analyzer").empty());
  ASSERT_FALSE(open_device(client, "sim:ecal").empty());
  int const id = ++next_id;
  manager->request(client, request(id, "devices.list"));
  auto const listed = wait_answer(*manager, client, id);
  ASSERT_TRUE(listed.has_value());
  std::map<std::string, nlohmann::json> items;
  for(auto const &device : (*listed)["result"]["devices"]) {
    items[device["address"].get<std::string>()] = device;
  }
  EXPECT_TRUE(items["sim:analyzer"].value("plots", false));
  EXPECT_TRUE(items["sim:analyzer"].value("generator", false));
  EXPECT_FALSE(items["sim:ecal"].value("plots", true));
  EXPECT_FALSE(items["sim:ecal"].value("generator", false));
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

TEST_F(Server, KeepsItsFilesOutOfTheUsersDataDirectory) {
  char const *const home = std::getenv("XDG_DATA_HOME"); // NOLINT(concurrency-mt-unsafe): nothing sets it now
  ASSERT_NE(home, nullptr);
  EXPECT_TRUE(std::filesystem::equivalent(std::filesystem::path{home}.parent_path(), std::filesystem::temp_directory_path())) << home;
}

TEST_F(SimAnalyzer, NoFrameFollowsTheAnswerToUnwatchOrDeviceClosed) {
  open();
  ClientId const looker = hello();
  watch(looker, device);
  auto const any = [](nlohmann::json const &) { return true; };
  auto const frames_left = [&](ClientId const &who) {
    int count = 0;
    while(auto const message = next_message(*manager, who, std::chrono::milliseconds(200))) {
      count += message->frame != nullptr ? 1 : 0;
    }
    return count;
  };

  ASSERT_TRUE(wait_frame_header(*manager, looker, any).has_value()); // a frame waits for the client too
  ASSERT_TRUE(call("device.unwatch", nlohmann::json::object(), client).contains("result"));
  EXPECT_EQ(frames_left(client), 0);

  watch(client, device);
  while(next_message(*manager, looker, std::chrono::milliseconds(0))) {
  }
  ASSERT_TRUE(wait_frame_header(*manager, looker, any).has_value());
  ASSERT_EQ(call("device.close", {{"force", true}}, looker)["result"]["closed"], true);
  ASSERT_TRUE(wait_event(*manager, client, "device.closed").has_value());
  EXPECT_EQ(frames_left(client), 0);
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
  ClientId const other = hello(); // its frames tell how far the sweeps are
  watch(other, device);
  ASSERT_TRUE(wait_frame_header(*manager, other, [](nlohmann::json const &head) { return head["sequence"] > 5; }).has_value());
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
  manager->request(client, request(1, "hello", {{"protocol", 2}}));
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

TEST(ServerLogging, FrameStatisticsAreLoggedForAWatchedDevice) {
  auto const log_file = std::filesystem::temp_directory_path() / ("rfbench_ut_server_statistics_" + std::to_string(std::random_device{}()) + ".log");
  std::error_code ignored;
  std::filesystem::remove(log_file, ignored);
  rfbench::server::logging::start(rfbench::device::Level::info, log_file);

  DeviceManager manager{
      std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{}, {}, {}, std::chrono::milliseconds(200)};
  ClientId const client = manager.connect();
  manager.request(client, {{"id", 1}, {"method", "hello"}, {"params", {{"protocol", 2}}}});
  ASSERT_TRUE(wait_answer(manager, client, 1).has_value());
  manager.request(client, {{"id", 2}, {"method", "device.open"}, {"params", {{"address", "sim:analyzer?speed=1000"}}}});
  auto const opened = wait_answer(manager, client, 2);
  ASSERT_TRUE(opened.has_value());
  std::string const device = (*opened)["result"].value("device", std::string{});
  ASSERT_FALSE(device.empty()) << opened->dump();
  manager.request(client, {{"id", 3}, {"method", "device.watch"}, {"params", {{"device", device}}}});
  ASSERT_TRUE(wait_answer(manager, client, 3).has_value());

  auto const logged = [&log_file] {
    std::ifstream const input{log_file};
    std::ostringstream held;
    held << input.rdbuf();
    return held.str();
  };
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!logged().contains("acquire mean") && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  manager.request(client, {{"id", 4}, {"method", "device.close"}, {"params", {{"device", device}}}});
  EXPECT_TRUE(wait_answer(manager, client, 4).has_value());
  manager.disconnect(client);

  std::string const held = logged();
  std::filesystem::remove(log_file, ignored);
  EXPECT_NE(held.find(device + " sim:analyzer?speed=1000: "), std::string::npos) << held;
  EXPECT_NE(held.find("frames/s, interval mean"), std::string::npos) << held;
  EXPECT_NE(held.find("acquire mean"), std::string::npos) << held;
}

} // namespace
