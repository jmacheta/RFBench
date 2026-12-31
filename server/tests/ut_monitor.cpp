#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "manager_test.hpp"

namespace {

using namespace server_test;
using Json = nlohmann::json;

constexpr double tone_hz = 100e6; // the sim's, at -40 dBm
constexpr double tone_dbm = -40;
constexpr double threshold_dbm = -60; // 20 dB under the tone, far over the noise

// -10 dBm around the tone
Json flat_line() { return Json::parse(R"({"id":"L1","kind":"upper","unit":"dBm","points":[{"x":99e6,"y":-10},{"x":101e6,"y":-10}]})"); }

class Monitoring : public SimAnalyzer {
protected:
  void write(Json changes) {
    auto const answer = call("device.write", {{"changes", std::move(changes)}}, client);
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
  }

  /** A sweep around the tone alone. */
  void open_at_the_tone(std::string const &options = "speed=100") {
    open(options);
    write(Json::array({Json::array({"sweep.center", tone_hz}), Json::array({"sweep.span", 1e6})}));
  }

  Json start(Json params = {{"threshold", threshold_dbm}}) {
    params["stream"] = "spectrum";
    return call("monitor.start", std::move(params), client);
  }

  /** The first monitor.status that satisfies `wanted`; null when none came. */
  Json status(std::function<bool(Json const &)> const &wanted, ClientId const &who) {
    auto const fits = [&](Json const &params) { return !params.at("monitor").is_null() && wanted(params.at("monitor")); };
    auto const params = until("monitor.status", fits, who);
    return params.is_null() ? Json() : params.at("monitor");
  }

  Json status(std::function<bool(Json const &)> const &wanted) { return status(wanted, client); }

  static bool has_signal(Json const &monitor) { return !monitor["events"].empty() && !monitor["events"][0].contains("note"); }

  [[nodiscard]] std::vector<Json> log_lines(std::string const &name) const {
    std::ifstream file{data.path / "rfbench" / "monitors" / (name + ".jsonl")};
    std::vector<Json> out;
    for(std::string line; std::getline(file, line);) {
      out.push_back(Json::parse(line));
    }
    return out;
  }
};

TEST_F(Monitoring, TheToneOverTheThresholdIsAnEvent) {
  open_at_the_tone();
  auto const answer = start();
  ASSERT_TRUE(answer.contains("result")) << answer.dump();
  auto const monitor = status(has_signal);
  ASSERT_FALSE(monitor.is_null());
  EXPECT_EQ(monitor["state"], "running");
  EXPECT_EQ(monitor["unit"], "dBm");
  EXPECT_EQ(monitor["name"], answer["result"]["name"]);
  auto const &event = monitor["events"][0];
  EXPECT_NEAR(event["x"].get<double>(), tone_hz, 10e3); // the sim's RBW and point spacing
  EXPECT_NEAR(event["level"].get<double>(), tone_dbm, 1.5);
  EXPECT_EQ(event["limit"], threshold_dbm);
  EXPECT_NEAR(event["margin"].get<double>(), threshold_dbm - event["level"].get<double>(), 1e-9);
  EXPECT_TRUE(event["end"].is_null());
  EXPECT_NEAR(monitor["timeline"]["margins"][0].get<double>(), event["margin"].get<double>(), 1.5);
  EXPECT_EQ(monitor["timeline"]["states"][0], "fail");
}

TEST_F(Monitoring, ItWatchesWithoutAClientAndANewWatcherGetsTheState) {
  open_at_the_tone();
  ASSERT_TRUE(start().contains("result"));
  ASSERT_FALSE(status(has_signal).is_null());
  auto const first = status([](Json const &monitor) { return monitor["sweeps"] > 0; })["sweeps"].get<int>();
  ASSERT_TRUE(call("device.unwatch", Json::object(), client).contains("result"));
  // a new watcher gets the state; each looks once until more sweeps were judged
  ClientId who;
  int later = first;
  auto const end = std::chrono::steady_clock::now() + patience;
  while(later <= first && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    who = hello();
    watch(who, device);
    auto const state = status([](Json const &) { return true; }, who);
    ASSERT_FALSE(state.is_null());
    later = state["sweeps"].get<int>();
    if(later <= first) {
      call("device.unwatch", Json::object(), who);
    }
  }
  EXPECT_GT(later, first);
  // a stopped one sends nothing by itself
  ASSERT_TRUE(call("monitor.stop", Json::object(), who).contains("result"));
  ClientId const after = hello();
  watch(after, device);
  EXPECT_EQ(status([](Json const &) { return true; }, after).value("state", ""), "stopped");
}

TEST_F(Monitoring, AChangeOfSettingsEndsTheEventAndIsNoted) {
  open_at_the_tone();
  auto const name = start()["result"]["name"].get<std::string>();
  ASSERT_FALSE(status(has_signal).is_null());
  write(Json::array({Json::array({"sweep.center", 300.5e6})})); // no tone there
  auto const monitor = status([](Json const &one) { return one["events"].size() >= 2; });
  ASSERT_FALSE(monitor.is_null());
  EXPECT_FALSE(monitor["events"][0]["end"].is_null());
  EXPECT_EQ(monitor["events"][1]["note"], "settings changed");
  EXPECT_EQ(log_lines(name).size(), 3U); // stored while it runs
}

TEST_F(Monitoring, AnEventThatCannotBeWrittenStaysReported) {
  open_at_the_tone();
  auto const name = start()["result"]["name"].get<std::string>();
  ASSERT_FALSE(status(has_signal).is_null());
  auto const file = data.path / "rfbench" / "monitors" / (name + ".jsonl");
  std::filesystem::remove(file);
  std::filesystem::create_directory(file); // nothing can be appended to it
  write(Json::array({Json::array({"sweep.center", 300.5e6})}));
  auto const ended = status([](Json const &one) { return one["events"].size() >= 2; });
  ASSERT_FALSE(ended.is_null());
  auto const sweeps = ended["sweeps"].get<int>();
  auto const later = status([sweeps](Json const &one) { return one["sweeps"] > sweeps; });
  ASSERT_FALSE(later.is_null());
  EXPECT_EQ(later["problem"], "the events cannot be written");
}

TEST_F(Monitoring, StopKeepsTheEventsOnDiskAndARestartedServerListsThem) {
  open_at_the_tone();
  auto const name = start()["result"]["name"].get<std::string>();
  ASSERT_FALSE(status(has_signal).is_null());
  EXPECT_EQ(call("monitor.clear", Json::object(), client)["error"]["code"], "busy");
  EXPECT_EQ(start()["error"]["code"], "busy");
  EXPECT_EQ(call("monitor.delete", {{"name", name}}, client)["error"]["code"], "busy");
  ASSERT_TRUE(call("monitor.stop", Json::object(), client).contains("result"));
  auto const held = call("monitor.events", Json::object(), client)["result"]["events"];
  ASSERT_EQ(held.size(), 1U);
  EXPECT_FALSE(held[0]["end"].is_null());

  auto const lines = log_lines(name);
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines[0]["threshold"], threshold_dbm);
  EXPECT_EQ(lines[1]["end"], held[0]["end"]);
  EXPECT_EQ(lines[1]["unit"], "dBm");

  manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{});
  client = hello();
  int const id = ++next_id;
  manager->request(client, request(id, "monitor.logs"));
  auto const logs = wait_answer(*manager, client, id).value()["result"]["logs"];
  ASSERT_EQ(logs.size(), 1U);
  EXPECT_EQ(logs[0]["name"], name);
  EXPECT_EQ(logs[0]["entries"], 1);
  EXPECT_EQ(logs[0]["active"], false);
  int const removal = ++next_id;
  manager->request(client, request(removal, "monitor.delete", {{"name", name}}));
  EXPECT_TRUE(wait_answer(*manager, client, removal).value().contains("result"));
  EXPECT_TRUE(log_lines(name).empty());
}

TEST_F(Monitoring, AClosedDeviceEndsTheMonitorAndItsEvents) {
  open_at_the_tone();
  auto const name = start()["result"]["name"].get<std::string>();
  ASSERT_FALSE(status(has_signal).is_null());
  int const id = ++next_id;
  manager->request(client, request(id, "device.close", {{"device", device}}));
  auto const monitor = status([](Json const &one) { return one["state"] == "stopped"; });
  ASSERT_FALSE(monitor.is_null());
  auto const lines = log_lines(name);
  ASSERT_EQ(lines.size(), 3U);
  EXPECT_FALSE(lines[1]["end"].is_null());
  EXPECT_EQ(lines[2]["note"], "device closed");
}

TEST_F(Monitoring, ALimitLineOfTheCallerAndTheLevelOffsetApply) {
  open_at_the_tone();
  Json const line = flat_line();
  // 40 dB of offset put the tone at 0 dBm, 10 dB over the line
  ASSERT_TRUE(call("measure.set", {{"stream", "spectrum"}, {"limits", Json::array({line})}, {"level_offset", 40}}, client).contains("result"));
  ASSERT_TRUE(start(Json::object()).contains("result"));
  auto const monitor = status(has_signal);
  ASSERT_FALSE(monitor.is_null());
  EXPECT_EQ(monitor["limits"], Json::array({"L1"}));
  EXPECT_NEAR(monitor["events"][0]["level"].get<double>(), tone_dbm + 40, 1.5);
  EXPECT_NEAR(monitor["events"][0]["margin"].get<double>(), -10, 1.5);
}

TEST_F(Monitoring, RequestsThatWatchNothingAreRefused) {
  open_at_the_tone();
  Json const line = flat_line();
  Json marker_line = line;
  marker_line.update({{"unit", "dB"}, {"relative", true}, {"reference", "M1"}});
  auto const why = [&](Json params) { return start(std::move(params))["error"]["message"].get<std::string>(); };
  EXPECT_EQ(why(Json::object()), "give a limit line or a threshold");
  EXPECT_EQ(why({{"limits", Json::array({line})}, {"threshold", -50}}), "a threshold applies only without limit lines");
  EXPECT_EQ(why({{"threshold", "high"}}), "threshold is not a number");
  EXPECT_EQ(why({{"threshold", -50}, {"hysteresis_db", -1}}), "hysteresis_db is not within 0-60");
  EXPECT_EQ(why({{"threshold", -50}, {"hold_s", 1e6}}), "hold_s is not within 0-3600");
  EXPECT_FALSE(why({{"limits", Json::array({marker_line})}}).empty());
  EXPECT_EQ(call("monitor.start", {{"stream", "nothing"}, {"threshold", -50}}, client)["error"]["code"], "bad_request");
  EXPECT_EQ(call("monitor.stop", Json::object(), client)["error"]["code"], "bad_request");
  EXPECT_TRUE(call("monitor.clear", Json::object(), client).contains("result"));
}

} // namespace
