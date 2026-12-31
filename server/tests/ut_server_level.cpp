// A simulated generator cabled to a simulated receiver whose response is known.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"

#include "manager_test.hpp"

namespace {

using nlohmann::json;
using rfbench::server::ClientId;
using rfbench::server::DeviceManager;

constexpr auto limit = std::chrono::seconds(60);
constexpr double cable_loss_db = 20; // of the simulated cable

// With the gains at 10 dB each, on antenna a.
double k_of(double freq_hz) { return -10 + (10 * std::log10(freq_hz / 1e8)); }

class LevelTest : public server_test::ManagerTest {
protected:
  void SetUp() override {
    patience = limit;
    start();
  }

  void start() {
    manager.reset();
    manager =
        std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS, RFBENCH_UT_EVTEST}, std::vector<std::string>{});
    client = hello();
  }

  std::string open(std::string const &address) { return ok("device.open", {{"address", address}}).value("device", std::string{}); }

  using ManagerTest::write;
  void write(std::string const &id, json changes) {
    auto const result = ok("device.write", {{"device", id}, {"changes", std::move(changes)}});
    if(id == sdr) {
      written = result.value("settings_sequence", written);
    }
  }

  // The generator is left in its analyzer mode: the calibration switches it.
  void bench(std::string const &sdr_options = "cable=1", std::string const &generator_options = "") {
    sdr = open("sim:analyzer?" + sdr_options);
    generator = open("sim:analyzer?speed=20" + generator_options);
    write(sdr, json::array({json::array({"mode", "iq"})}));
    write(sdr, json::array({json::array({"iq.center", 3e8})}));
  }

  json request(json const &more = json::object()) {
    json params{{"device", sdr},  {"name", "bench"}, {"generator", generator}, {"loss_db", cable_loss_db}, {"start_hz", 1e7},
                {"stop_hz", 1e9}, {"points", 3},     {"max_points", 5},        {"gain_points", 2},         {"settle_ms", 20}};
    params.update(more);
    return params;
  }

  // `prompted` answers each prompt of a generator set by hand.
  json done(std::string const &operation, std::function<void(json const &)> const &prompted = {}) {
    std::size_t seen = 0;
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      while(seen < events.size()) {
        json const event = events[seen++];
        if(event["event"] == "operation.done" && event["params"]["operation"] == operation) {
          return event["params"];
        }
        if(event["event"] == "calibration.level.prompt" && event["params"]["operation"] == operation && prompted) {
          prompted(event["params"]);
        }
      }
      next(client, std::chrono::milliseconds(50));
    }
    ADD_FAILURE() << "no end of " << operation;
    return json::object();
  }

  json run(json params) {
    std::string const operation = ok("calibration.level.run", std::move(params)).value("operation", std::string{});
    return done(operation);
  }

  json exported_curve(std::string const &name) {
    auto const file = ok("calibration.level.export", {{"device", sdr}, {"name", name}})["file"];
    return json::parse(server_test::file_text(file))["curves"][0];
  }

  std::string running(json params) {
    std::string const operation = ok("calibration.level.run", std::move(params)).value("operation", std::string{});
    EXPECT_TRUE(
        wait([](json const &message) { return message.value("event", "") == "operation.progress" && message["params"].contains("point"); }, client)
            .has_value());
    return operation;
  }

  void expect_as_before() {
    EXPECT_EQ(value(generator, "mode"), "analyzer");
    write(generator, json::array({json::array({"mode", "generator"})}));
    EXPECT_EQ(value(generator, "generator.output"), false);
    EXPECT_EQ(value(generator, "generator.level"), -30);
    EXPECT_EQ(value(generator, "generator.frequency"), 1e8);
    EXPECT_EQ(value(sdr, "iq.center"), 3e8);
    EXPECT_EQ(value(sdr, "gain.lna"), 10);
    EXPECT_EQ(value(sdr, "gain.pga"), 10);
  }

  // Of the latest computed spectrum, after `settled` further frames.
  std::pair<double, std::string> peak() {
    constexpr int settled = 4;
    for(int count = 0; count < settled; ++count) {
      frame.reset();
      auto const end = std::chrono::steady_clock::now() + limit;
      // a frame of the settings before the last write may still be on its way
      while((!frame.has_value() || frame->settings_sequence < written) && std::chrono::steady_clock::now() < end) {
        next(client, std::chrono::milliseconds(50));
      }
    }
    if(!frame.has_value()) {
      ADD_FAILURE() << "no frame";
      return {0, ""};
    }
    auto const &levels = std::get<std::vector<float>>(frame->channels.front().data);
    return {std::ranges::max(levels), frame->channels.front().unit};
  }

  // The receiver a quarter of its rate below.
  void tone(double freq_hz, double level) {
    write(generator, json::array({json::array({"mode", "generator"})}));
    write(generator, json::array({json::array({"generator.frequency", freq_hz}), json::array({"generator.level", level}),
                                  json::array({"generator.output", true})}));
    write(sdr, json::array({json::array({"iq.center", freq_hz - 2.5e5})}));
  }

  std::string sdr;
  std::string generator;
};

TEST_F(LevelTest, ACalibrationMeasuresKAndTheFramesReadTheGeneratorsLevel) {
  bench();
  // 3 dB under where the simulated generator compresses: the gain steps must not raise it.
  json const end = run(request({{"level_dbm", -15}}));
  ASSERT_TRUE(end.contains("result")) << end.dump();
  EXPECT_EQ(end["result"]["curves"][0]["antenna"], "a");
  EXPECT_FALSE(end.contains("restore_problem")) << end.dump();
  expect_as_before();

  json const curve = exported_curve("bench");
  ASSERT_GE(curve["points"].size(), 3U);
  for(auto const &point : curve["points"]) {
    EXPECT_NEAR(point["k_db"].get<double>(), k_of(point["hz"].get<double>()), 0.2) << point.dump();
    EXPECT_TRUE(point["flags"].empty()) << point.dump();
  }

  // At both ends of the grid and at one midpoint, in order.
  std::vector<double> stepped;
  for(auto const &table : curve["gains"]) {
    if(table["element"] == "gain.lna") {
      stepped.push_back(table["hz"].get<double>());
    }
  }
  ASSERT_EQ(stepped.size(), 3U) << curve["gains"].dump();
  EXPECT_TRUE(std::ranges::is_sorted(stepped));

  // At a frequency and gains no point was measured at.
  ok("device.watch", {{"device", sdr}, {"streams", {{"rx.spectrum", "latest"}}}});
  tone(3.3e8, -33);
  auto shown = peak();
  EXPECT_EQ(shown.second, "dBm");
  EXPECT_NEAR(shown.first, -33 - cable_loss_db, 1);
  write(sdr, json::array({json::array({"gain.lna", 20}), json::array({"gain.pga", 5})}));
  shown = peak();
  EXPECT_EQ(shown.second, "dBm");
  EXPECT_NEAR(shown.first, -33 - cable_loss_db, 1) << "the measured gain steps, not the nominal ones";
  write(sdr, json::array({json::array({"gain.lna", 0}), json::array({"gain.pga", 10})}));
  shown = peak();
  EXPECT_NEAR(shown.first, -33 - cable_loss_db, 1) << "a step below the reference";

  write(sdr, json::array({json::array({"antenna", "b"})}));
  EXPECT_EQ(peak().second, "dBFS");
  EXPECT_TRUE(std::ranges::any_of(events, [](json const &event) {
    return event["event"] == "calibration.level" && event["params"]["streams"].contains("rx.spectrum") &&
           !event["params"]["streams"]["rx.spectrum"][0].value("why", std::string{}).empty();
  }));
  write(sdr, json::array({json::array({"antenna", "a"})}));
  tone(2e9, -20);
  EXPECT_EQ(peak().second, "dBFS") << "outside the calibrated range";

  ok("calibration.level.clear", {{"device", sdr}});
  tone(3.3e8, -33);
  EXPECT_EQ(peak().second, "dBFS");
}

TEST_F(LevelTest, CompressionAndALeakDoNotSpoilTheOtherPoints) {
  bench();
  // Starts where the generator compresses; at 5 MHz what arrives does not follow it.
  json const done_run = run(request({{"level_dbm", 0}, {"start_hz", 5e6}, {"gain_points", 0}}));
  ASSERT_TRUE(done_run.contains("result")) << done_run.dump();
  json const curve = exported_curve("bench");
  ASSERT_GE(curve.at("points").size(), 3U) << curve.dump();
  for(auto const &point : curve.at("points")) {
    double const freq_hz = point.at("hz");
    if(freq_hz > 5e6) {
      EXPECT_NEAR(point.at("k_db").get<double>(), k_of(freq_hz), 0.5) << freq_hz;
      EXPECT_TRUE(point.at("flags").empty()) << point.dump();
    } else {
      EXPECT_EQ(point.at("flags"), json::array({"nonlinear"}));
    }
  }
}

TEST_F(LevelTest, TheGainStepsStartAtNoMoreFrequenciesThanTheirLimit) {
  bench();
  json const done_run = run(request({{"gain_points", 5}, {"max_gain_points", 2}}));
  ASSERT_TRUE(done_run.contains("result")) << done_run.dump();
  std::set<double> stepped;
  for(auto const &table : exported_curve("bench")["gains"]) {
    stepped.insert(table["hz"].get<double>());
  }
  EXPECT_EQ(stepped.size(), 2U);
}

TEST_F(LevelTest, AGeneratorSetByHandIsAskedForEveryLevel) {
  bench();
  write(generator, json::array({json::array({"mode", "generator"})}));
  std::string const operation = ok("calibration.level.run", request({{"generator", "manual"}, {"points", 2}, {"max_points", 2}, {"gain_points", 0}}))
                                    .value("operation", std::string{});
  int prompts = 0;
  json const end = done(operation, [&](json const &asked) {
    ++prompts;
    write(generator, json::array({json::array({"generator.frequency", asked["frequency_hz"]}), json::array({"generator.level", asked["level_dbm"]}),
                                  json::array({"generator.output", asked["output"]})}));
    ok("calibration.level.continue", {{"device", sdr}, {"operation", operation}});
  });
  ASSERT_TRUE(end.contains("result")) << end.dump();
  EXPECT_GE(prompts, 4) << "off, on and the two points";
  EXPECT_EQ(end["result"]["curves"][0]["points"], 2);
  EXPECT_EQ(code_of(call("calibration.level.continue", {{"device", sdr}, {"operation", operation}})), "bad_request");
}

TEST_F(LevelTest, TheInputNeverGetsMoreThanTheLimit) {
  bench();
  EXPECT_EQ(code_of(call("calibration.level.run", request({{"level_dbm", 1}}))), "bad_request") << "1 dBm less 20 dB is above -20 dBm";
  EXPECT_EQ(code_of(call("calibration.level.run", request({{"loss_db", nullptr}}))), "bad_request") << "no loss given";
  EXPECT_EQ(code_of(call("calibration.level.run", request({{"loss_db", nullptr}, {"loss_s2p", nullptr}}))), "bad_request");

  // Nothing is connected, so the level is raised as far as it goes: 15 dB of loss allow -5 dBm.
  std::string const operation = ok("calibration.level.run", request({{"generator", "manual"}, {"loss_db", 15}})).value("operation", std::string{});
  std::vector<double> levels;
  json const end = done(operation, [&](json const &asked) {
    levels.push_back(asked["level_dbm"].get<double>());
    ok("calibration.level.continue", {{"device", sdr}, {"operation", operation}});
  });
  ASSERT_TRUE(end.contains("error")) << end.dump();
  EXPECT_NE(end["error"]["message"].get<std::string>().find("no tone arrives"), std::string::npos) << end.dump();
  ASSERT_FALSE(levels.empty());
  EXPECT_EQ(std::ranges::max(levels), -5);

  // The operator says the generator is higher than asked.
  std::string const far = ok("calibration.level.run", request({{"generator", "manual"}})).value("operation", std::string{});
  json const refused = done(far, [&](json const &asked) {
    json params{{"device", sdr}, {"operation", far}};
    if(asked["output"] == true) {
      params["level_dbm"] = 10;
    }
    ok("calibration.level.continue", params);
  });
  ASSERT_TRUE(refused.contains("error")) << refused.dump();
  EXPECT_NE(refused["error"]["message"].get<std::string>().find("above the input limit"), std::string::npos);
}

TEST_F(LevelTest, ALossTableFromZeroHertzKeepsTheInputLimit) {
  bench();
  // 20 dB of loss, the first row at 0 Hz
  auto const rows = server_test::file_json("# Hz S DB R 50\n"
                                           "0 -40 0 -20 0 -20 0 -40 0\n"
                                           "1e8 -40 0 -20 0 -20 0 -40 0\n"
                                           "1e9 -40 0 -20 0 -20 0 -40 0\n");
  json const table{{"loss_db", nullptr}, {"loss_s2p", rows}, {"gain_points", 0}, {"points", 2}, {"max_points", 2}};
  json const below = run(request(table));
  ASSERT_TRUE(below.contains("error")) << below.dump();
  EXPECT_NE(below["error"]["message"].get<std::string>().find("does not cover"), std::string::npos) << below.dump();
  json covered = table;
  covered["start_hz"] = 1e8;
  json const above = run(request(covered));
  ASSERT_TRUE(above.contains("result")) << above.dump();
  for(auto const &point : exported_curve("bench")["points"]) {
    EXPECT_NEAR(point["k_db"].get<double>(), k_of(point["hz"].get<double>()), 0.2) << point.dump();
  }

  auto const refused = [&](json const &loss) { return code_of(call("calibration.level.run", request({{"loss_db", nullptr}, {"loss", loss}}))); };
  EXPECT_EQ(refused({{0, 1}, {1e8, 20}, {1e9, 30}}), "bad_request");
  EXPECT_EQ(refused({{-1e6, 1}, {1e9, 30}}), "bad_request");
  EXPECT_EQ(refused({{1e8, 1}, {1e8, 20}, {1e9, 30}}), "bad_request");
}

TEST_F(LevelTest, AMissingToneEndsTheRunWithTheGeneratorOffAndBothDevicesAsBefore) {
  bench("speed=10"); // no cable
  json const end = run(request());
  ASSERT_TRUE(end.contains("error")) << end.dump();
  EXPECT_NE(end["error"]["message"].get<std::string>().find("check the cable"), std::string::npos) << end.dump();
  EXPECT_EQ(value(generator, "mode"), "analyzer");
  write(generator, json::array({json::array({"mode", "generator"})}));
  EXPECT_EQ(value(generator, "generator.output"), false);
  EXPECT_EQ(value(sdr, "iq.center"), 3e8);
}

TEST_F(LevelTest, ACancelRestoresBothDevicesAndNobodyElseWritesMeanwhile) {
  bench();
  std::string const operation = running(request({{"points", 40}, {"max_points", 40}}));
  EXPECT_EQ(code_of(call("device.write", {{"device", generator}, {"changes", json::array()}})), "busy");
  EXPECT_EQ(code_of(call("device.write", {{"device", sdr}, {"changes", json::array()}})), "busy");
  EXPECT_EQ(code_of(call("device.close", {{"device", generator}})), "busy");
  EXPECT_EQ(code_of(call("device.close", {{"device", sdr}})), "busy");
  EXPECT_EQ(code_of(call("calibration.level.run", request())), "busy");
  ok("operation.cancel", {{"operation", operation}});
  json const end = done(operation);
  EXPECT_EQ(end["error"]["code"], "cancelled") << end.dump();
  expect_as_before();
}

TEST_F(LevelTest, AClientThatLeavesEndsItsRunWithTheOutputOff) {
  bench();
  running(request({{"points", 40}, {"max_points", 40}}));
  manager->disconnect(client);
  client = hello();
  auto const end = std::chrono::steady_clock::now() + limit;
  while(code_of(call("device.write", {{"device", generator}, {"changes", json::array()}})) == "busy" && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_LT(std::chrono::steady_clock::now(), end) << "the run did not end";
  // a run that went on to its end would have kept its calibration
  EXPECT_NE(code_of(call("calibration.level.export", {{"device", sdr}, {"name", "bench"}})), "") << "the run went on without its client";
  expect_as_before();
}

TEST_F(LevelTest, AResponseStepsTheGeneratorAndReadsTheReceiver) {
  bench();
  auto const respond = [&](json const &more) {
    json params{{"device", sdr}, {"generator", generator}, {"settle_ms", 20}};
    params.update(more);
    return done(ok("response.run", std::move(params)).value("operation", std::string{}));
  };
  json const end = respond({{"start", 1e8}, {"stop", 1e9}, {"points", 3}, {"log", true}, {"level_dbm", -40}});
  ASSERT_TRUE(end.contains("result")) << end.dump();
  json const &result = end["result"];
  EXPECT_EQ(result["unit"], "dBFS");
  EXPECT_LT(result["floor"], -60);
  ASSERT_EQ(result["points"].size(), 3U);
  for(json const &point : result["points"]) {
    double const at_input = point["in"].get<double>() - cable_loss_db;
    EXPECT_NEAR(point["out"].get<double>(), at_input - k_of(point["x"].get<double>()), 0.5) << point.dump();
    EXPECT_TRUE(point["flags"].empty()) << point.dump();
  }
  EXPECT_NEAR(result["points"][1]["x"].get<double>(), std::sqrt(1e17), 1);
  EXPECT_TRUE(result["compression"].is_null());
  expect_as_before();
}

TEST_F(LevelTest, AResponseCarriesTheGainAndTheGainAgainstAReference) {
  bench();
  // 10 dB of gain at every frequency up to 500 MHz, nothing known above
  json const reference = json::array({json{{"x", 1e8}, {"in", -40}, {"out", -30}}, json{{"x", 5e8}, {"in", -40}, {"out", -30}}});
  json const params{{"device", sdr}, {"generator", generator}, {"settle_ms", 20},       {"start", 1e8}, {"stop", 9e8},
                    {"points", 3},   {"level_dbm", -40},       {"reference", reference}};
  json const end = done(ok("response.run", params).value("operation", std::string{}));
  ASSERT_TRUE(end.contains("result")) << end.dump();
  json const &points = end["result"]["points"];
  ASSERT_EQ(points.size(), 3U);
  for(json const &point : points) {
    double const gain = point["out"].get<double>() - point["in"].get<double>();
    EXPECT_NEAR(point["gain"].get<double>(), gain, 1e-9) << point.dump();
    EXPECT_EQ(point.contains("against"), point["x"].get<double>() <= 5e8) << point.dump();
    if(point.contains("against")) {
      EXPECT_NEAR(point["against"].get<double>(), gain - 10, 1e-9) << point.dump();
    }
  }
  json unsorted = params;
  unsorted["reference"] = json::array({reference[1], reference[0]});
  EXPECT_EQ(code_of(call("response.run", unsorted)), "bad_request");
  unsorted["reference"] = json::array({json{{"x", 1e8}}});
  EXPECT_EQ(code_of(call("response.run", unsorted)), "bad_request");
}

TEST_F(LevelTest, AResponseOverTheLevelFindsWhereTheReceiverCompresses) {
  bench();
  write(sdr, json::array({json::array({"gain.lna", 40})})); // full scale at the input is below what the generator gives
  json const end = done(ok("response.run", {{"device", sdr},
                                            {"generator", generator},
                                            {"settle_ms", 20},
                                            {"sweep", "level"},
                                            {"frequency_hz", 1e8},
                                            {"start", -60},
                                            {"stop", -12},
                                            {"points", 25}})
                            .value("operation", std::string{}));
  ASSERT_TRUE(end.contains("result")) << end.dump();
  json const &result = end["result"];
  ASSERT_TRUE(result["compression"].is_object()) << result.dump();
  EXPECT_NEAR(result["compression"]["out"].get<double>(), 0, 1.5); // it clips at full scale
  EXPECT_TRUE(std::ranges::contains(result["points"].back()["flags"], json("overload")));
}

TEST_F(LevelTest, AResponseOverTheLevelNeedsAFrequencyAboveZero) {
  bench();
  json const answer = call("response.run", {{"device", sdr},
                                            {"generator", generator},
                                            {"settle_ms", 0},
                                            {"sweep", "level"},
                                            {"frequency_hz", 0},
                                            {"start", -40},
                                            {"stop", -10},
                                            {"points", 2}});
  EXPECT_EQ(code_of(answer), "bad_request") << answer.dump();
  if(answer.contains("result")) {
    done(answer["result"].value("operation", std::string{}));
  }
}

TEST_F(LevelTest, AResponseOverTheLevelRefusesAGeneratorThatSetsAnotherFrequency) {
  bench();
  std::string const coarse = open("evtest:generator");
  json const end = done(ok("response.run", {{"device", sdr},
                                            {"generator", coarse},
                                            {"settle_ms", 0},
                                            {"sweep", "level"},
                                            {"frequency_hz", 100.3e6},
                                            {"start", -40},
                                            {"stop", -10},
                                            {"points", 2}})
                            .value("operation", std::string{}));
  ASSERT_TRUE(end.contains("error")) << end.dump();
  EXPECT_EQ(end["error"]["code"], "device_error") << end.dump();
}

TEST_F(LevelTest, AResponseReadsASweptReceiverAndRefusesWhatIsNone) {
  bench();
  std::string const analyzer = open("sim:analyzer?speed=20&seed=2");
  json const params{{"device", analyzer}, {"generator", generator}, {"settle_ms", 0}, {"start", 2e8}, {"stop", 3e8},
                    {"points", 3},        {"level_dbm", -30}};
  json const before = value(analyzer, "sweep.start");
  json const end = done(ok("response.run", params).value("operation", std::string{}));
  ASSERT_TRUE(end.contains("result")) << end.dump();
  EXPECT_EQ(end["result"]["unit"], "dBm");
  ASSERT_EQ(end["result"]["points"].size(), 3U);
  EXPECT_EQ(end["result"]["points"][1]["x"], 2.5e8);
  EXPECT_EQ(value(analyzer, "sweep.start"), before);
  auto const refused = [&](json const &more) {
    json changed = params;
    changed.update(more);
    return code_of(call("response.run", std::move(changed)));
  };
  EXPECT_EQ(refused({{"generator", analyzer}}), "unsupported");
  EXPECT_EQ(refused({{"generator", "none"}}), "no_such_device");
  EXPECT_EQ(refused({{"start", 3e8}}), "bad_request");
  EXPECT_EQ(refused({{"points", 1}}), "bad_request");
  EXPECT_EQ(refused({{"level_dbm", nullptr}}), "bad_request");
  EXPECT_EQ(refused({{"sweep", "time"}}), "bad_request");
  json const far = done(ok("response.run",
                           [&] {
                             json changed = params;
                             changed["stop"] = 1e12;
                             return changed;
                           }())
                            .value("operation", std::string{}));
  ASSERT_TRUE(far.contains("error")) << far.dump();
  EXPECT_EQ(far["error"]["code"], "invalid_argument") << far.dump();
  EXPECT_EQ(far["error"]["message"], "the devices share 0 to 6000 MHz") << far.dump();
}

TEST_F(LevelTest, AResponseOfASweptReceiverReadsTheToneNotAStrongerLineBeside) {
  bench();
  std::string const analyzer = open("sim:analyzer?speed=20&seed=2"); // its own -40 dBm line at 100 MHz, inside the sweep
  json const end = done(
      ok("response.run",
         {{"device", analyzer}, {"generator", generator}, {"settle_ms", 0}, {"start", 100.3e6}, {"stop", 100.4e6}, {"points", 2}, {"level_dbm", -30}})
          .value("operation", std::string{}));
  ASSERT_TRUE(end.contains("result")) << end.dump();
  for(json const &point : end["result"]["points"]) {
    EXPECT_LT(point["out"].get<double>(), -60) << point.dump();
  }
}

TEST_F(LevelTest, ARecordingAndACalibrationRefuseEachOther) {
  bench();
  ok("device.watch", {{"device", sdr}});
  ok("record.start", {{"device", sdr}, {"seconds", 60}});
  json const refused = call("calibration.level.run", request());
  EXPECT_EQ(code_of(refused), "busy") << refused.dump();
  EXPECT_EQ(refused["error"]["message"], sdr + " is recording") << refused.dump();
  ok("record.stop", {{"device", sdr}});
  ASSERT_TRUE(
      wait([](json const &message) { return message.value("event", "") == "device.recording" && message["params"]["active"] == false; }, client)
          .has_value());

  running(request({{"points", 40}, {"max_points", 40}}));
  json const recording = call("record.start", {{"device", sdr}, {"seconds", 60}});
  EXPECT_EQ(code_of(recording), "busy") << recording.dump();
  EXPECT_EQ(recording["error"]["message"], sdr + " is in use by a calibration") << recording.dump();
}

TEST_F(LevelTest, ALostReceiverEndsTheRunWithTheOutputOff) {
  bench("cable=1&disconnect_after=60");
  json const end = run(request({{"points", 40}, {"max_points", 40}}));
  EXPECT_EQ(end["error"]["code"], "disconnected") << end.dump();
  write(generator, json::array({json::array({"mode", "generator"})}));
  EXPECT_EQ(value(generator, "generator.output"), false);
}

TEST_F(LevelTest, ShuttingDownRestoresTheGenerator) {
  bench("cable=1", "&keep_output=1"); // without the run's restore the tone stays on
  // every tone lies in the band the new receiver listens to
  running(request({{"points", 40}, {"max_points", 40}, {"start_hz", 3.002e8}, {"stop_hz", 3.004e8}}));
  manager.reset(); // joins the run, which restores through the still running devices
  start();
  sdr = open("sim:analyzer?cable=1");
  write(sdr, json::array({json::array({"mode", "iq"})}));
  write(sdr, json::array({json::array({"iq.center", 3e8})}));
  ok("device.watch", {{"device", sdr}, {"streams", {{"rx.spectrum", "latest"}}}});
  EXPECT_LT(peak().first, -60);
}

TEST_F(LevelTest, AnImportedCalibrationNeedsAscendingGainFrequenciesAboveZero) {
  bench();
  auto const imported = [&](std::vector<double> const &frequencies) {
    json gains = json::array();
    for(double const frequency : frequencies) {
      gains.push_back({{"element", "gain.lna"}, {"hz", frequency}, {"steps", json::array({json::array({10, 0}), json::array({20, 10})})}});
    }
    json const points = json::array({{{"hz", 1e7}, {"k_db", 0}, {"flags", json::array()}}, {{"hz", 1e9}, {"k_db", 0}, {"flags", json::array()}}});
    json const curve{{"receiver", ""}, {"antenna", ""}, {"reference", json::object()}, {"points", points}, {"gains", gains}};
    json const file{{"format", "rfbench-level-calibration"}, {"version", 1}, {"name", "x"}, {"time", ""}, {"source", ""},
                    {"curves", json::array({curve})}};
    return code_of(call("calibration.level.import", {{"device", sdr}, {"name", "x"}, {"file", server_test::file_json(file.dump())}}));
  };
  EXPECT_EQ(imported({1e7, 1e9}), "");
  EXPECT_EQ(imported({0, 1e9}), "bad_request");
  EXPECT_EQ(imported({1e9, 1e7}), "bad_request");
  EXPECT_EQ(imported({1e9, 1e9}), "bad_request");
}

TEST_F(LevelTest, FilesAreKeptListedRenamedImportedAndLoadedAgain) {
  bench("cable=1&rx_channels=2");
  auto const named = [&](json more) {
    more["device"] = sdr;
    return more;
  };
  json const imported = ok("calibration.level.import", named({{"name", "table"}, {"file", server_test::file_json("Hz,dB\n1e7,-20\n1e9,0\n")}}));
  EXPECT_EQ(imported["curves"][0]["points"], 2);
  EXPECT_EQ(code_of(call("calibration.level.import", named({{"name", "../x"}, {"file", server_test::file_json("1e7,0\n1e9,0\n")}}))), "bad_request");
  EXPECT_EQ(code_of(call("calibration.level.import", named({{"name", "bad"}, {"file", server_test::file_json("1e9,0\n1e7,zero\n")}}))),
            "bad_request");
  EXPECT_EQ(code_of(call("calibration.level.import", named({{"name", "bad"}, {"file", server_test::file_json("{\"format\":\"else\"}")}}))),
            "bad_request");
  EXPECT_EQ(code_of(call("calibration.level.import", named({{"name", "bad"}, {"file", nullptr}}))), "bad_request");
  EXPECT_EQ(code_of(call("calibration.level.import", named({{"name", "bad"}}))), "bad_request");

  ok("calibration.level.load", named({{"name", "table"}}));
  // K of each channel at its center: the table's -20 to 0 dB at 3e8 Hz.
  ok("device.watch", {{"device", sdr}, {"streams", {{"rx", "all"}}}});
  ok("record.start", {{"device", sdr}, {"seconds", 0.1}});
  ASSERT_TRUE(
      wait([](json const &message) { return message.value("event", "") == "device.recording" && message["params"]["active"] == false; }, client)
          .has_value());
  json meta;
  for(auto const &entry : std::filesystem::recursive_directory_iterator{data.path}) {
    if(entry.path().extension() == ".sigmf-meta") {
      std::ifstream file{entry.path()};
      meta = json::parse(file);
    }
  }
  EXPECT_EQ(meta["global"]["rfbench:level"]["calibration"], "table") << meta.dump();
  json const offsets = meta["global"]["rfbench:level"]["offsets_db"];
  ASSERT_EQ(offsets.size(), 2U) << meta.dump(); // one for each receiver
  EXPECT_NEAR(offsets[0].get<double>(), -20 + (20 * std::log10(30.0) / 2), 0.05) << meta.dump();
  EXPECT_EQ(offsets[1], offsets[0]);
  ok("calibration.level.rename", named({{"name", "table"}, {"to", "cable"}}));
  json list = ok("calibration.level.list", named(json::object()));
  EXPECT_EQ(list["active"], "cable");
  ASSERT_EQ(list["calibrations"].size(), 1U);
  EXPECT_EQ(list["calibrations"][0]["name"], "cable");

  // The one used last is loaded when the device opens again.
  start();
  bench("cable=1&rx_channels=2");
  EXPECT_EQ(ok("calibration.level.list", named(json::object()))["active"], "cable");

  std::filesystem::path file;
  for(auto const &entry : std::filesystem::recursive_directory_iterator{data.path}) {
    if(entry.path().filename() == "cable.json") {
      file = entry.path();
    }
  }
  ASSERT_FALSE(file.empty());
  std::ofstream{file, std::ios::trunc} << R"({"format":"rfbench-level-calibration","version":1,"name":"cable"})";
  json const damaged = call("calibration.level.load", named({{"name", "cable"}}));
  EXPECT_EQ(code_of(damaged), "bad_request");
  EXPECT_NE(damaged["error"]["message"].get<std::string>().find("damaged"), std::string::npos) << damaged.dump();

  ok("calibration.level.delete", named({{"name", "cable"}}));
  list = ok("calibration.level.list", named(json::object()));
  EXPECT_TRUE(list["calibrations"].empty());
  EXPECT_TRUE(list["active"].is_null());
}

} // namespace
