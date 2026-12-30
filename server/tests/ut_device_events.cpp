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

TEST_F(EvTest, ARecordingWithoutASampleRateIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "evtest:norate");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(100, "record.start", {{"device", device}}));
  auto const answer = wait_answer(*manager, client, 100);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["error"]["code"], "unsupported") << answer->dump();
  EXPECT_EQ((*answer)["error"]["message"], "the device states no sample rate") << answer->dump();
}

} // namespace
