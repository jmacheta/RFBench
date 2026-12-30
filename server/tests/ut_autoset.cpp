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

TEST_F(EvTest, APresetRunsTheDevicesOwnAndThenSetsTheDefaultsItLeaves) {
  ClientId const client = hello();
  auto const ask = [&](std::string const &method, nlohmann::json params) { return this->call(method, std::move(params), client); };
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
    params["device"] = device;
    return call(method, std::move(params));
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

TEST_F(Autoset, TheSettingsComeBackFromADeviceThatDoesNotSayItsEdges) {
  for(char const *address : {"evtest:search-empty-nostop", "evtest:search-empty-reversed"}) {
    EXPECT_EQ(run(address), (nlohmann::json{{"found", false}})) << address;
    auto const now = values();
    for(char const *id : {"window", "continuous", "attenuation.auto"}) {
      EXPECT_EQ(now[id], before[id]) << address << " " << id;
    }
  }
}

TEST_F(Autoset, AReceiverWithoutAnAttenuatorRaisesItsGain) {
  auto const result = run("evtest:search-gain");
  EXPECT_EQ(result["found"], true) << result.dump();
  EXPECT_NEAR(result["frequency"].get<double>(), 1.2345e9, 1e3);
  EXPECT_EQ(values()["gain"], 30.0) << "the middle one, as it does not overload";
  EXPECT_EQ(run("evtest:search-gain-hot")["found"], true);
  EXPECT_EQ(values()["gain"], 20.0);
  EXPECT_EQ(run("evtest:search-gain-empty")["found"], false);
  EXPECT_EQ(values()["gain"], 30.0);
}

TEST_F(Autoset, ARunSweepsWithTheFlatTopWindowAndSetsTheOldOneBack) {
  client = hello();
  device = open_device(client, "evtest:search");
  watch(client, device);
  before = values();
  nlohmann::json const step{{"id", "all"}, {"action", "sweep"}, {"start", 1.1e9}, {"stop", 1.3e9}, {"conditions", {{"sweeps", 2}}}};
  nlohmann::json const limit{{"start", 1e9}, {"stop", 2e9}, {"level", -50}, {"unit", "dBm"}};
  nlohmann::json const profile{{"steps", nlohmann::json::array({step})}, {"limits", nlohmann::json::array({limit})}};
  auto const answer = ask("run.start", {{"stream", "spectrum"}, {"profile", profile}});
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  nlohmann::json run;
  while(run.is_null() || run["state"] == "running") {
    auto const event = wait_event(*manager, client, "run.status");
    ASSERT_TRUE(event.has_value());
    run = event->at("run");
  }
  EXPECT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(run["steps"][0]["used"]["window"], "flat_top") << run.dump();
  EXPECT_EQ(values()["window"], "rectangle");
}

TEST_F(SimAnalyzer, APresetSetsTheStartSettingsOfTheModeAndSwitchesTheOutputOff) {
  open();
  auto const preset_after = [&](std::vector<std::pair<std::string, nlohmann::json>> const &changes) {
    write(changes);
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
  write({{"mode", "generator"}});
  now = preset_after({{"generator.level", -10.0}, {"generator.output", true}});
  EXPECT_EQ(now["mode"], "generator");
  EXPECT_EQ(now["generator.output"], false);
  EXPECT_EQ(now["generator.level"], -30.0);
}

} // namespace
