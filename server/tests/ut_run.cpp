#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "manager_test.hpp"

namespace {

using namespace server_test;
using Json = nlohmann::json;

constexpr double tone_hz = 100e6; // the sim's, at -40 dBm
constexpr double tone_dbm = -40;
constexpr double am_db = 0.5115; // 10 log10(1 + 0.5^2 / 2): the sim's envelope of a zero span

Json conditions(Json const &more = Json::object()) {
  Json out{{"rbw", 100e3}, {"detector", "peak"}, {"trace_mode", "max_hold"}, {"sweeps", 1}};
  out.update(more);
  return out;
}

Json sweep(std::string const &id, double start, double stop, Json const &more = Json::object()) {
  return {{"id", id}, {"action", "sweep"}, {"start", start}, {"stop", stop}, {"conditions", conditions(more)}};
}

Json remeasure(Json const &more = Json::object()) {
  Json set{{"detector", "rms"}, {"zero_span", true}, {"sweep_time", 0.03}};
  set.update(more);
  return {{"id", "final"}, {"action", "remeasure"}, {"within", 6}, {"conditions", set}};
}

Json power_step() {
  return {{"id", "power"},
          {"action", "power"},
          {"from", "carrier"},
          {"start", 0},
          {"stop", {{"widths", 0.5}}},
          {"conditions", conditions({{"rbw", 3e3}, {"detector", "rms"}, {"trace_mode", "average"}, {"sweeps", 2}})}};
}

Json flat_limit(double start, double stop, double level, char const *unit = "dBm") {
  return {{"start", start}, {"stop", stop}, {"level", level}, {"unit", unit}};
}

Json profile(Json steps, Json limits) { return {{"test", "Custom"}, {"steps", std::move(steps)}, {"limits", std::move(limits)}}; }

// 200 to 350 MHz holds the second and third harmonic.
Json harmonic_profile(double level, bool again = true) {
  Json steps = Json::array({sweep("high", 150e6, 350e6)});
  if(again) {
    steps.push_back(remeasure());
  }
  return profile(std::move(steps), Json::array({flat_limit(30e6, 1e9, level)}));
}

struct Result {
  Json header;
  std::vector<double> x;
  std::vector<float> y;
};

class MeasurementRun : public SimAnalyzer {
protected:
  void write(Json changes) {
    auto const answer = call("device.write", {{"changes", std::move(changes)}}, client);
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
  }

  // Every value the device has, read from it.
  Json settings(ClientId const &who) { return call("device.read", {{"ids", Json::array()}, {"refresh", true}}, who)["result"]["values"]; }
  Json settings() { return settings(client); }

  Json start(Json const &a_profile, Json params = Json::object()) {
    params["stream"] = "spectrum";
    params["profile"] = a_profile;
    if(!params.contains("inputs")) {
      params["inputs"] = {{"carrier", tone_hz}, {"width", 200e3}};
    }
    return call("run.start", std::move(params), client);
  }

  /** The first run.status whose run satisfies `wanted`; null when none came. */
  Json status(std::function<bool(Json const &)> const &wanted, ClientId const &who) {
    auto const fits = [&](Json const &params) { return !params.at("run").is_null() && wanted(params.at("run")); };
    auto const params = until("run.status", fits, who);
    return params.is_null() ? Json() : params.at("run");
  }

  Json ended(ClientId const &who) {
    return status([](Json const &run) { return run["state"] != "running" && run["state"] != "stopping"; }, who);
  }
  Json ended() { return ended(client); }

  Json run(Json const &a_profile, Json params = Json::object()) {
    auto const answer = start(a_profile, std::move(params));
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    return ended();
  }

  static Json step_of(Json const &run, std::string const &id) {
    for(auto const &step : run.value("steps", Json::array())) {
      if(step["id"] == id) {
        return step;
      }
    }
    return {};
  }

  /** The result stream's frame that a new watcher gets. */
  Result result_frame() {
    ClientId const who = hello();
    int const id = ++next_id;
    Json const streams{{"spectrum", "none"}, {"spectrum.run", "latest"}};
    manager->request(who, request(id, "device.watch", {{"device", device}, {"streams", streams}}));
    auto const end = std::chrono::steady_clock::now() + run_limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const message = next_message(*manager, who, std::chrono::milliseconds(100));
      if(!message || message->frame == nullptr || frame_header(message->frame)["stream"] != "spectrum.run") {
        continue;
      }
      std::string const &bytes = *message->frame;
      std::uint32_t length = 0;
      std::memcpy(&length, bytes.data(), sizeof(length));
      Result out{.header = frame_header(message->frame), .x = {}, .y = {}};
      out.x = out.header["x"]["points"].get<std::vector<double>>();
      std::size_t const offset = (sizeof(length) + length + 3) / 4 * 4;
      out.y.resize((bytes.size() - offset) / sizeof(float));
      std::memcpy(out.y.data(), bytes.data() + offset, out.y.size() * sizeof(float));
      manager->disconnect(who);
      return out;
    }
    ADD_FAILURE() << "no result frame";
    return {};
  }
};

TEST_F(MeasurementRun, AHarmonicOverItsLimitFailsWithItsLevelMarginAndNumber) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  auto const run = this->run(harmonic_profile(-60, false));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(run["passed"], false);
  EXPECT_EQ(run["judged"], 1);
  EXPECT_EQ(run["total"], 1);
  EXPECT_EQ(run["unit"], "dBm");
  ASSERT_EQ(run["emissions"].size(), 2U) << run.dump();
  for(auto const &[index, harmonic] : {std::pair{0, 2}, std::pair{1, 3}}) {
    auto const &one = run["emissions"][static_cast<std::size_t>(index)];
    EXPECT_NEAR(one["x"].get<double>(), harmonic * tone_hz, 1); // a point of the sweep
    EXPECT_NEAR(one["level"].get<double>(), tone_dbm - 10, 0.05) << one.dump();
    EXPECT_EQ(one["limit"], -60.0);
    EXPECT_NEAR(one["margin"].get<double>(), -10, 0.05);
    EXPECT_EQ(one["harmonic"], harmonic);
    EXPECT_EQ(one["stage"], "prescan");
    EXPECT_EQ(one["passed"], false);
    EXPECT_EQ(one["step"], "high");
  }
  auto const step = step_of(run, "high");
  EXPECT_EQ(step["passed"], false);
  EXPECT_NEAR(step["margin"].get<double>(), -10, 0.05);
  EXPECT_EQ(step["used"]["rbw"], 100e3);
  EXPECT_EQ(step["used"]["points"], 4001); // the points are half an RBW apart
  EXPECT_EQ(step["name"], "150–350 MHz");
  ASSERT_EQ(run["limits"].size(), 1U);
  auto const &piece = run["limits"][0];
  EXPECT_EQ(piece["from"], 150e6);
  EXPECT_EQ(piece["to"], 350e6);
  EXPECT_EQ(piece["y"], -60.0);
  EXPECT_EQ(piece["y2"], -60.0);
  EXPECT_EQ(piece["step"], "high");
  EXPECT_EQ(piece["state"], "fail");
  EXPECT_NEAR(piece["margin"].get<double>(), -10, 0.05);
}

TEST_F(MeasurementRun, APulsedEmissionFailsThePrescanAndPassesMeasuredAgain) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0}), Json::array({"tone.pulse.duty", 10.0})}));
  auto const run = this->run(harmonic_profile(-55));
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(run["emissions"].size(), 2U) << run.dump();
  for(auto const &one : run["emissions"]) {
    EXPECT_EQ(one["stage"], "final");
    // A tenth of the time on: the mean is 10 dB under the pulse's top.
    EXPECT_NEAR(one["level"].get<double>(), tone_dbm - 10 - 10, 0.3) << one.dump();
  }
  EXPECT_EQ(run["emissions"][0]["id"], 1);
  EXPECT_EQ(run["emissions"][1]["id"], 2);
  EXPECT_EQ(run["passed"], true);
  EXPECT_EQ(step_of(run, "high")["passed"], true);
  EXPECT_NEAR(step_of(run, "high")["margin"].get<double>(), 5, 0.3);
  EXPECT_EQ(step_of(run, "final")["passed"], true);
  EXPECT_EQ(step_of(run, "final")["used"]["detector"], "rms");
  EXPECT_EQ(step_of(run, "final")["sweeps"], 2);
}

TEST_F(MeasurementRun, TheFinalLevelColoursThePieceAndEachPieceHasItsOwnState) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0}), Json::array({"tone.pulse.duty", 10.0})}));
  // The second harmonic pulses 5 dB over the limit and is 5 dB under it measured again; 250 to 260 MHz holds noise alone.
  auto const run = this->run(
      profile(Json::array({sweep("high", 150e6, 260e6), remeasure()}), Json::array({flat_limit(150e6, 250e6, -55), flat_limit(250e6, 260e6, -40)})),
      {{"inputs", Json::object()}});
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(run["limits"].size(), 2U) << run.dump();
  EXPECT_EQ(run["limits"][0]["state"], "close") << run.dump();
  EXPECT_NEAR(run["limits"][0]["margin"].get<double>(), 5, 0.3);
  EXPECT_EQ(run["limits"][1]["state"], "pass");
  EXPECT_GT(run["limits"][1]["margin"].get<double>(), 30);
}

TEST_F(MeasurementRun, ASteadyEmissionIsMeasuredAgainInZeroSpan) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  auto const run = this->run(harmonic_profile(-60));
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(run["emissions"].size(), 2U);
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), tone_dbm - 10 + am_db, 0.1) << run.dump();
  EXPECT_EQ(run["passed"], false);
}

TEST_F(MeasurementRun, APowerStepGivesTheReferenceOfLimitsInDbc) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  auto const run = this->run(profile(Json::array({power_step(), sweep("high", 150e6, 250e6)}), Json::array({flat_limit(30e6, 1e9, -20, "dBc")})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  auto const power = step_of(run, "power");
  // The whole Gaussian filter shape of the tone: 1.0645 RBW wide over the 1.065 RBW of the noise bandwidth.
  EXPECT_NEAR(power["value"].get<double>(), tone_dbm, 0.05) << power.dump();
  EXPECT_EQ(power["name"], "Carrier");
  EXPECT_EQ(power["used"]["trace_mode"], "average");
  // The harmonic is 10 dB under the carrier, 20 dB are asked.
  EXPECT_EQ(run["passed"], false);
  EXPECT_NEAR(step_of(run, "high")["margin"].get<double>(), -10, 0.05) << run.dump();
}

TEST_F(MeasurementRun, ALimitInDbcBelowTheCarrierIsJudged) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  auto const run = this->run(profile(Json::array({power_step(), sweep("high", 150e6, 250e6)}), Json::array({flat_limit(30e6, 1e9, -5, "dBc")})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_NEAR(run["limits"][0]["y"].get<double>(), tone_dbm - 5, 0.05);
  EXPECT_NEAR(step_of(run, "high")["margin"].get<double>(), 5, 0.1) << run.dump();
  EXPECT_EQ(run["passed"], true);
}

TEST_F(MeasurementRun, LimitsInDbmHoldOnAStreamInDbuv) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0}), Json::array({"unit.power", "dBµV"})}));
  auto const run = this->run(harmonic_profile(-60, false));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(run["unit"], "dBµV");
  EXPECT_NEAR(run["limits"][0]["y"].get<double>(), -60 + 106.99, 1e-6);
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), tone_dbm - 10 + 106.99, 0.05);
  EXPECT_NEAR(run["emissions"][0]["margin"].get<double>(), -10, 0.05);
}

TEST_F(MeasurementRun, LimitsInDbuvHoldOnAStreamInDbmAndInWatt) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0}), Json::array({"unit.power", "W"})}));
  auto const run = this->run(profile(Json::array({sweep("high", 150e6, 250e6)}), Json::array({flat_limit(30e6, 1e9, -60 + 106.99, "dBµV")})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_NEAR(run["limits"][0]["y"].get<double>(), 1e-9, 1e-12); // -60 dBm
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), 1e-8, 2e-10);
  EXPECT_NEAR(run["emissions"][0]["margin"].get<double>(), -10, 0.05);
}

TEST_F(MeasurementRun, ARangeWiderThanThePointsReachIsSweptInPartsAndTheToneOnTheSeamCountsOnce) {
  open();
  auto const run = this->run(profile(Json::array({sweep("wide", 90e6, 110e6, {{"rbw", 1e3}})}), Json::array({flat_limit(30e6, 1e9, -60)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  auto const step = step_of(run, "wide");
  EXPECT_EQ(step["sweeps"], 4);
  EXPECT_EQ(step["sweep"], 4);
  ASSERT_EQ(run["emissions"].size(), 1U) << run.dump();
  EXPECT_NEAR(run["emissions"][0]["x"].get<double>(), tone_hz, 1000);
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), tone_dbm, 0.05);
}

TEST_F(MeasurementRun, ANarrowSweepTakesNoMorePointsThanItNeedsAndAPowerKeepsThem) {
  open();
  auto const before = settings();
  auto const run = this->run(profile(Json::array({power_step(), sweep("narrow", 210e6, 212e6)}), Json::array({flat_limit(30e6, 1e9, -30)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(step_of(run, "narrow")["used"]["points"], 101) << run.dump();
  EXPECT_EQ(step_of(run, "power")["used"]["points"], before["sweep.points"]) << run.dump();
  EXPECT_EQ(settings(), before);
}

TEST_F(MeasurementRun, TheResultHasAtMost32768PointsAscendingWithGapsBetweenWindows) {
  open();
  auto const run = this->run(profile(Json::array({sweep("wide", 30e6, 230e6, {{"rbw", 3e3}}), sweep("apart", 400e6, 410e6)}), Json::array()));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(run["passed"], nullptr); // no limit
  auto const result = result_frame();
  EXPECT_LE(result.x.size(), 32768U);
  EXPECT_GT(result.x.size(), 16000U);
  ASSERT_EQ(result.x.size(), result.y.size());
  EXPECT_TRUE(std::ranges::is_sorted(result.x));
  EXPECT_EQ(std::ranges::count_if(result.y, [](float level) { return std::isnan(level); }), 1);
  // The strongest point of the merged ones stands for them.
  EXPECT_NEAR(*std::ranges::max_element(result.y, [](float one, float other) { return std::isnan(one) || one < other; }), tone_dbm, 0.2);
  EXPECT_EQ(result.header["provenance"]["run.state"], "done");
  EXPECT_EQ(result.header["provenance"]["run.title"], "Custom");
}

TEST_F(MeasurementRun, SweepsAreCombinedByTheServerWhileTheDeviceClearsAndWrites) {
  open();
  write(Json::array({Json::array({"trace[1].mode", "max_hold"}), Json::array({"detector", "sample"})}));
  auto const noise = [](std::string const &mode, int sweeps) {
    return sweep(mode, 300e6, 350e6, {{"detector", "sample"}, {"trace_mode", mode}, {"sweeps", sweeps}});
  };
  auto const run = this->run(
      profile(Json::array({noise("clear_write", 1), noise("average", 40), noise("max_hold", 20)}), Json::array({flat_limit(30e6, 1e9, -60)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  // The floor at 100 kHz: -174 + 10 log10(100e3 * 1.065) + 10; the margin under the limit is what the highest point leaves.
  double const floor = -174 + (10 * std::log10(100e3 * 1.065)) + 10;
  double const single = step_of(run, "clear_write")["margin"].get<double>();
  double const average = step_of(run, "average")["margin"].get<double>();
  double const held = step_of(run, "max_hold")["margin"].get<double>();
  EXPECT_NEAR(average, -60 - floor - 1.5, 1.2) << run.dump(); // the highest of 501 means of 40: about 1.5 dB over the floor
  EXPECT_LT(single, average - 4);                             // one sweep reaches ln(501) times the mean: 8 dB
  EXPECT_LT(held, single - 0.5);                              // 20 sweeps: ln(10020), 9.6 dB
  EXPECT_EQ(step_of(run, "max_hold")["used"]["trace_mode"], "max_hold");
  EXPECT_EQ(step_of(run, "average")["sweeps"], 40);
}

TEST_F(MeasurementRun, TheSettingsAreAsBeforeAfterAWholeRun) {
  open();
  write(Json::array({Json::array({"ref_level", -10.0}), Json::array({"trace[1].mode", "average"}), Json::array({"detector", "sample"}),
                     Json::array({"tone.harmonics", -10.0})}));
  auto const before = settings();
  auto const run = this->run(harmonic_profile(-60));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(settings(), before);
}

// Each sweep lasts 0.2 s.
Json slow_profile() {
  return profile(Json::array({sweep("first", 150e6, 250e6), sweep("second", 250e6, 350e6, {{"sweeps", 10}, {"sweep_time", 0.2}})}),
                 Json::array({flat_limit(30e6, 1e9, -60)}));
}

TEST_F(MeasurementRun, EverySweepOfTheDeviceCounts) {
  open("speed=2"); // 0.1 s a sweep
  ClientId const who = hello();
  manager->request(who, request(++next_id, "device.watch", {{"device", device}, {"streams", {{"spectrum", "all"}, {"spectrum.run", "none"}}}}));
  auto const run = this->run(slow_profile());
  ASSERT_EQ(run["state"], "done") << run.dump();
  int swept = 0;
  for(bool restored = false; !restored;) {
    auto const message = next_message(*manager, who, std::chrono::seconds(5));
    ASSERT_TRUE(message.has_value());
    if(message->frame == nullptr) {
      continue;
    }
    auto const header = frame_header(message->frame);
    bool const second = header["x"]["start"] == 250e6 && header["x"]["stop"] == 350e6;
    swept += static_cast<int>(second);
    restored = swept > 0 && !second;
  }
  EXPECT_GE(swept, 10);
  EXPECT_LE(swept, 11); // a read between the sweeps costs one each
}

TEST_F(MeasurementRun, StopKeepsWhatWasMeasuredAndContinueMeasuresTheRest) {
  open("speed=1");
  write(Json::array({Json::array({"ref_level", -10.0}), Json::array({"sweep_time.auto", false}), Json::array({"sweep_time", 0.05})}));
  auto const before = settings();
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  ASSERT_FALSE(status([](Json const &run) { return run["steps"][1]["sweep"] >= 2; }, client).is_null());
  ASSERT_TRUE(call("run.stop", Json::object(), client).contains("result"));
  auto const stopped = ended();
  ASSERT_EQ(stopped["state"], "stopped") << stopped.dump();
  EXPECT_EQ(step_of(stopped, "first")["state"], "measured");
  EXPECT_EQ(step_of(stopped, "second")["state"], "waiting");
  EXPECT_EQ(step_of(stopped, "first")["passed"], true);
  EXPECT_EQ(stopped["passed"], nullptr);
  EXPECT_EQ(stopped["judged"], 1);
  EXPECT_EQ(stopped["problem"], "");
  EXPECT_EQ(settings(), before);
  EXPECT_EQ(call("run.stop", Json::object(), client)["error"].value("message", ""), "no run is under way");

  ASSERT_TRUE(call("run.continue", Json::object(), client).contains("result"));
  auto const done = ended();
  ASSERT_EQ(done["state"], "done") << done.dump();
  EXPECT_EQ(step_of(done, "second")["state"], "measured");
  EXPECT_EQ(step_of(done, "second")["sweep"], 10);
  EXPECT_EQ(done["passed"], true);
  EXPECT_EQ(done["judged"], 2);
  EXPECT_EQ(settings(), before);
  EXPECT_EQ(call("run.continue", Json::object(), client)["error"].value("message", ""), "every chosen step is measured");
}

TEST_F(MeasurementRun, AStepMeasuredAgainChangesItsResultAlone) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  auto const run = this->run(
      profile(Json::array({sweep("low", 150e6, 250e6), sweep("high", 250e6, 350e6), remeasure()}), Json::array({flat_limit(30e6, 1e9, -60)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(run["emissions"].size(), 2U);
  auto const kept = run["emissions"][1];
  write(Json::array({Json::array({"tone.harmonics", -30.0})}));
  ASSERT_TRUE(call("run.continue", {{"steps", {"low"}}}, client).contains("result"));
  auto const again = ended();
  ASSERT_EQ(again["state"], "done") << again.dump();
  ASSERT_EQ(again["emissions"].size(), 1U) << again.dump(); // the second harmonic is 10 dB under its limit now
  EXPECT_EQ(again["emissions"][0], kept);
  EXPECT_EQ(step_of(again, "low")["passed"], true);
  EXPECT_EQ(step_of(again, "high")["passed"], false);
}

TEST_F(MeasurementRun, AStepSwitchedOffIsLeftOutAndTheOverallWindowClips) {
  open();
  auto const run =
      this->run(profile(Json::array({sweep("first", 150e6, 250e6), sweep("second", 250e6, 350e6)}), Json::array({flat_limit(30e6, 1e9, -60)})),
                {{"steps", {"first"}}, {"start", 180e6}, {"stop", 220e6}});
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(step_of(run, "second")["state"], "off");
  EXPECT_EQ(step_of(run, "first")["windows"], Json::array({{{"start", 180e6}, {"stop", 220e6}}}));
  EXPECT_EQ(run["passed"], true);
  EXPECT_EQ(run["judged"], 1);
  EXPECT_EQ(run["total"], 2);
}

TEST_F(MeasurementRun, ARunGoesOnWhenItsClientLeavesAndAnotherSeesAndStopsIt) {
  open("speed=1");
  auto const before = settings();
  ClientId const other = hello();
  watch(other, device);
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  auto const refused = call("run.start", {{"stream", "spectrum"}, {"profile", slow_profile()}}, other);
  EXPECT_EQ(refused["error"].value("message", ""), device + " is in use by a measurement run") << refused.dump();
  EXPECT_EQ(call("device.write", {{"changes", Json::array({Json::array({"ref_level", -5.0})})}}, other)["error"].value("code", ""), "busy");
  EXPECT_EQ(call("run.clear", Json::object(), other)["error"].value("code", ""), "busy");
  manager->disconnect(client);
  client = other;
  auto const done = ended(other);
  ASSERT_EQ(done["state"], "done") << done.dump();
  EXPECT_EQ(settings(), before);

  int const id = ++next_id;
  manager->request(other, request(id, "run.clear", {{"device", device}}));
  auto const seen = texts_until(*manager, other, id);
  EXPECT_TRUE(std::ranges::any_of(seen, [](Json const &message) {
    return message.value("event", "") == "run.status" && message["params"]["run"].is_null();
  })) << Json(seen).dump();
  EXPECT_EQ(call("run.continue", Json::object(), other)["error"].value("message", ""), "there is no run");
}

TEST_F(MeasurementRun, ANewWatcherGetsTheStateOfARunUnderWay) {
  open("speed=1");
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  ASSERT_FALSE(status([](Json const &run) { return run["steps"][1]["sweep"] >= 1; }, client).is_null());
  ClientId const later = hello();
  int const id = ++next_id;
  manager->request(later, request(id, "device.watch", {{"device", device}}));
  auto const state = status([](Json const &) { return true; }, later);
  EXPECT_EQ(state["state"], "running") << state.dump();
  EXPECT_TRUE(state["seconds_left"].is_number()) << state.dump();
  EXPECT_FALSE(result_frame().x.empty());
  EXPECT_TRUE(call("run.stop", Json::object(), later).contains("result"));
  EXPECT_EQ(ended(later)["state"], "stopped");
}

TEST_F(MeasurementRun, ARejectedSettingFailsTheRunAndTheDeviceIsRestored) {
  // Sweeping off, two writes per window planned, then per window two and sweeping on, off before the next.
  open("speed=1000&reject_write=10");
  auto const before = settings();
  auto const run = this->run(slow_profile());
  ASSERT_EQ(run["state"], "failed") << run.dump();
  EXPECT_NE(run["problem"].get<std::string>().find("rejected on request"), std::string::npos) << run.dump();
  EXPECT_EQ(step_of(run, "second")["state"], "failed");
  EXPECT_EQ(step_of(run, "first")["state"], "measured");
  EXPECT_EQ(settings(), before);
}

// A write during a sweep waits for its end, on a slow device longer than the run lasts.
TEST_F(MeasurementRun, TheDeviceRestsWhileAStepIsSetUp) {
  open("speed=1000");
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  bool sweeps = settings(client)["continuous"].get<bool>();
  int moves = 0;
  while(auto const message = next_message(*manager, client)) {
    if(message->frame != nullptr || !message->text.contains("event")) {
      continue;
    }
    auto const &params = message->text["params"];
    if(message->text["event"] == "device.values") {
      sweeps = params["values"].value("continuous", sweeps);
      if(params["values"].value("sweep.start", 0.0) >= 150e6) { // the steps', not what is set back
        EXPECT_FALSE(sweeps) << params.dump();
        ++moves;
      }
    } else if(message->text["event"] == "run.status" && params["run"]["state"] != "running") {
      EXPECT_EQ(params["run"]["state"], "done");
      break;
    }
  }
  EXPECT_GE(moves, 3) << "two windows planned, the first set again";
}

TEST_F(MeasurementRun, ALostDeviceEndsTheRun) {
  open("speed=1000&disconnect_after=5");
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  auto const run = status([](Json const &one) { return one["state"] == "failed"; }, client);
  ASSERT_FALSE(run.is_null());
  EXPECT_NE(run["problem"], "");
}

TEST_F(MeasurementRun, AShutdownEndsARunUnderWay) {
  open("speed=1");
  ASSERT_TRUE(start(slow_profile()).contains("result"));
  ASSERT_FALSE(status([](Json const &run) { return run["steps"][1]["sweep"] >= 1; }, client).is_null());
  auto const begun = std::chrono::steady_clock::now();
  manager.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - begun, run_limit); // it hangs otherwise
}

TEST_F(MeasurementRun, TheStartersLevelOffsetIsInTheLevelsAndTheResultOnce) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  ASSERT_TRUE(call("measure.set", {{"stream", "spectrum"}, {"level_offset", -20.0}}, client).contains("result"));
  auto const run = this->run(harmonic_profile(-66, false));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), tone_dbm - 10 - 20, 0.05) << run.dump();
  EXPECT_EQ(run["passed"], true);
  auto const result = result_frame();
  EXPECT_NEAR(*std::ranges::max_element(result.y), tone_dbm - 10 - 20, 0.05);
  EXPECT_FALSE(result.header.contains("input_warning"));
}

Json obw(Json const &more) {
  Json out{{"id", "obw"}, {"action", "obw"},         {"from", "carrier"},
           {"start", 0},  {"stop", {{"widths", 1}}}, {"conditions", conditions({{"rbw", 3e3}, {"detector", "rms"}})}};
  out.update(more);
  return out;
}

TEST_F(MeasurementRun, TheOccupiedBandwidthFitsTheChannelAndNotTheBand) {
  open();
  auto in_band = obw({{"inside", "band"}});
  in_band["id"] = "band";
  Json const inputs{{"carrier", tone_hz}, {"width", 200e3}, {"band_start", 99.999e6}, {"band_stop", 101e6}};
  auto const run = this->run(profile(Json::array({obw({{"inside", "width"}}), in_band}), Json::array()), {{"inputs", inputs}});
  ASSERT_EQ(run["state"], "done") << run.dump();
  // A tone reads as the RBW filter: 99 % of a Gaussian 3 kHz wide at -3 dB are 2.19 times that.
  EXPECT_NEAR(step_of(run, "obw")["value"].get<double>(), 6.56e3, 800) << run.dump();
  EXPECT_EQ(step_of(run, "obw")["passed"], true);
  EXPECT_EQ(step_of(run, "band")["passed"], false);
  EXPECT_EQ(run["passed"], false);
  EXPECT_EQ(run["total"], 2);
}

TEST_F(MeasurementRun, OnAboveTakesTheMeanOverTheBurstAlone) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0}), Json::array({"tone.pulse.duty", 10.0})}));
  auto again = remeasure();
  again["on_above"] = -26;
  auto const run = this->run(profile(Json::array({sweep("high", 150e6, 250e6), again}), Json::array({flat_limit(30e6, 1e9, -55)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(run["emissions"].size(), 1U);
  EXPECT_NEAR(run["emissions"][0]["level"].get<double>(), tone_dbm - 10, 0.3) << run.dump();
  EXPECT_EQ(run["passed"], false);
}

TEST_F(MeasurementRun, ExcludedRangesAreNotSweptAndAnInputSetsACondition) {
  open();
  auto step = sweep("near", 90e6, 110e6, {{"trace_mode", {{"input", "trace"}}}, {"sweeps", 2}});
  step["exclude"] = {{"from", "carrier"}, {"widths", 1}};
  auto const run = this->run(profile(Json::array({step}), Json::array({flat_limit(30e6, 1e9, -60)})),
                             {{"inputs", {{"carrier", tone_hz}, {"width", 200e3}, {"trace", "average"}}}});
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_EQ(step_of(run, "near")["windows"].size(), 2U);
  EXPECT_EQ(step_of(run, "near")["windows"][0]["stop"], 99.8e6);
  EXPECT_EQ(step_of(run, "near")["windows"][1]["start"], 100.2e6);
  EXPECT_EQ(step_of(run, "near")["used"]["trace_mode"], "average");
  EXPECT_EQ(run["emissions"].size(), 0U) << run.dump(); // the tone is left out
  EXPECT_EQ(run["passed"], true);
}

TEST_F(MeasurementRun, AStepWarnsOfAWideRbwAndOfNoiseNearTheLimit) {
  open();
  auto narrow = flat_limit(150e6, 160e6, -60);
  narrow["bandwidth"] = 1e3;
  auto const run = this->run(profile(Json::array({sweep("wide", 150e6, 160e6), sweep("near", 200e6, 210e6), sweep("far", 300e6, 310e6)}),
                                     Json::array({narrow, flat_limit(200e6, 210e6, -105), flat_limit(300e6, 310e6, -60)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(step_of(run, "wide")["warnings"], Json::array({"the RBW is wider than the reference bandwidth, noise is corrected, tones are not"}));
  EXPECT_EQ(step_of(run, "near")["warnings"], Json::array({"noise less than 12 dB below the limit"}));
  EXPECT_EQ(step_of(run, "far")["warnings"], Json::array());
}

TEST_F(MeasurementRun, AStepMeasuredAgainDropsItsWarnings) {
  open();
  write(Json::array({Json::array({"tone.level", -5.0})}));
  auto const run = this->run(profile(Json::array({sweep("tone", 90e6, 110e6)}), Json::array({flat_limit(30e6, 7e9, 0)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_FALSE(step_of(run, "tone")["warnings"].empty()) << run.dump();
  write(Json::array({Json::array({"tone.level", -40.0})}));
  ASSERT_TRUE(call("run.continue", {{"steps", {"tone"}}}, client).contains("result"));
  auto const again = ended();
  EXPECT_EQ(step_of(again, "tone")["warnings"], Json::array()) << again.dump();
  EXPECT_EQ(step_of(again, "tone")["passed"], true);
}

TEST_F(MeasurementRun, TheOverallWindowLeavesTheReferenceIn) {
  open();
  auto const run = this->run(profile(Json::array({power_step(), sweep("high", 150e6, 350e6)}), Json::array({flat_limit(30e6, 1e9, -30, "dBc")})),
                             {{"inputs", {{"carrier", tone_hz}, {"width", 200e3}}}, {"start", 180e6}, {"stop", 220e6}});
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_NEAR(step_of(run, "power")["value"].get<double>(), tone_dbm, 0.5);
  EXPECT_EQ(run["passed"], true);
}

TEST_F(MeasurementRun, ARefusedContinueLeavesTheResultsAsTheyWere) {
  open();
  auto const steps = Json::array({sweep("first", 150e6, 250e6), power_step(), sweep("second", 250e6, 350e6)});
  auto const chosen = [](char const *id) { return Json{{"steps", Json::array({id})}}; };
  ASSERT_EQ(run(profile(steps, Json::array({flat_limit(30e6, 1e9, -5, "dBc")})), {{"steps", {"power", "second"}}})["state"], "done");
  ASSERT_TRUE(call("run.continue", chosen("first"), client).contains("result"));
  auto const before = ended();
  ASSERT_EQ(before["state"], "done") << before.dump();
  // measured again, the power step comes after a chosen sweep and nothing is left for it to refer to
  EXPECT_EQ(call("run.continue", chosen("power"), client)["error"]["code"], "bad_request");
  ClientId const who = hello();
  watch(who, device);
  EXPECT_EQ(status([](Json const &) { return true; }, who), before);
}

TEST_F(MeasurementRun, WhatTheDeviceReachesIsMeasuredAndJudged) {
  open(); // to 6 GHz
  auto const steps = Json::array({sweep("inside", 90e6, 110e6), sweep("top", 5.98e9, 18e9), sweep("beyond", 7e9, 18e9)});
  auto const run = this->run(profile(steps, Json::array({flat_limit(30e6, 18e9, 0)})));
  ASSERT_EQ(run["state"], "done") << run.dump();
  EXPECT_EQ(step_of(run, "top")["windows"], Json::array({{{"start", 5.98e9}, {"stop", 6e9}}}));
  EXPECT_EQ(step_of(run, "top")["passed"], true);
  EXPECT_EQ(step_of(run, "beyond")["state"], "off");
  EXPECT_EQ(run["passed"], true);
  EXPECT_EQ(run["judged"], 2);
  EXPECT_EQ(run["total"], 3);
  EXPECT_EQ(call("run.continue", {{"steps", {"beyond"}}}, client)["error"]["message"], "every chosen step is measured");
}

TEST_F(MeasurementRun, MalformedRequestsAreRefusedWithTheStepAndField) {
  open();
  auto const refusal = [&](Json const &a_profile, Json params = Json::object()) {
    auto const answer = start(a_profile, std::move(params));
    return answer.contains("error") ? answer["error"].value("message", std::string{}) : answer.dump();
  };
  auto const limits = Json::array({flat_limit(30e6, 1e9, -60)});
  auto const with_step = [&](Json step) { return profile(Json::array({std::move(step)}), limits); };
  auto bad = sweep("near", 1e6, 2e6);
  bad["start"] = "low";
  EXPECT_EQ(refusal(with_step(bad)), "step near: start is not a number or widths");
  EXPECT_EQ(refusal(with_step(sweep("near", 2e6, 1e6))), "step near: start is not below stop");
  EXPECT_EQ(refusal(with_step(sweep("near", 1e6, 2e6, {{"sweeps", 0}}))), "step near: conditions.sweeps is not within 1-1000");
  EXPECT_EQ(refusal(with_step(sweep("near", 1e6, 2e6, {{"rbw", -1}}))), "step near: conditions.rbw is not 1 Hz or more");
  bad = remeasure();
  bad["within"] = -1;
  EXPECT_EQ(refusal(with_step(bad)), "step final: within is not a number of 0 or more");
  EXPECT_EQ(refusal(profile(Json::array({sweep("a", 1e6, 2e6)}), Json::array({flat_limit(1, 2, 0), flat_limit(1, 2, 0, "W")}))),
            "limit 2: unit is not dBm, dBµV, dBmV or dBc");
  EXPECT_EQ(refusal(profile(Json::array({sweep("a", 1e6, 2e6)}), Json::array({flat_limit(1, 2, 0, "dBc")}))),
            "limit 1: a limit in dBc needs a power step before the sweeps");
  EXPECT_EQ(refusal(profile(Json::array(), limits)), "profile: there are no steps");
  EXPECT_EQ(refusal(with_step(power_step()), {{"inputs", {{"width", 1e3}}}}), "inputs: carrier is required");
  EXPECT_EQ(refusal(with_step(power_step()), {{"inputs", {{"carrier", 1e6}}}}), "inputs: width is required");
  bad = sweep("near", 1e6, 2e6);
  bad["from"] = "band";
  EXPECT_EQ(refusal(with_step(bad)), "inputs: band_start and band_stop are required");
  auto const good = with_step(sweep("near", 1e6, 2e6));
  EXPECT_EQ(refusal(good, {{"steps", {"nothing"}}}), "there is no step nothing");
  EXPECT_EQ(refusal(good, {{"start", 1e9}}), "the overall window leaves nothing to measure");
  EXPECT_EQ(call("run.start", {{"stream", "nothing"}, {"profile", good}}, client)["error"].value("message", ""),
            "stream names no trace stream of " + device);
  write(Json::array({Json::array({"mode", "iq"})}));
  EXPECT_EQ(call("run.start", {{"stream", "rx"}, {"profile", good}}, client)["error"].value("code", ""), "unsupported");
}

// Two RMS steps over the second and third harmonic.
Json spurious(double level) {
  Json const rms{{"detector", "rms"}, {"sweeps", 3}};
  Json wide = rms;
  wide["rbw"] = 1e6;
  return profile(Json::array({sweep("low", 150e6, 250e6, rms), sweep("high", 250e6, 350e6, wide)}), Json::array({flat_limit(30e6, 1e9, level)}));
}

constexpr char const *summed = "summed from 10 kHz, a pulsed signal may read high";

TEST_F(MeasurementRun, SweptWith10KHzThroughoutTonesReadAndJudgeAsWithTheProfilesRbw) {
  open();
  write(Json::array({Json::array({"tone.harmonics", -10.0})}));
  for(double const level : {-40.0, -49.0, -51.0}) {
    auto const usual = run(spurious(level));
    auto const one_rbw = run(spurious(level), {{"rbw", "single"}});
    ASSERT_EQ(one_rbw["state"], "done") << one_rbw.dump();
    EXPECT_EQ(usual["rbw"], "profile");
    EXPECT_EQ(one_rbw["rbw"], "single");
    EXPECT_EQ(one_rbw["passed"], usual["passed"]) << level;
    EXPECT_EQ(one_rbw["passed"], level > tone_dbm - 10);
    for(auto const *const id : {"low", "high"}) {
      auto const before = step_of(usual, id);
      auto const after = step_of(one_rbw, id);
      EXPECT_EQ(after["used"]["rbw"], 10e3);
      EXPECT_EQ(after["passed"], before["passed"]) << id << " " << level;
      EXPECT_NEAR(after["margin"].get<double>(), before["margin"].get<double>(), 0.5) << id;
      EXPECT_NEAR(after["margin"].get<double>(), level - (tone_dbm - 10), 0.5) << id;
      EXPECT_TRUE(after["warnings"].dump().contains(summed)) << after.dump();
      EXPECT_FALSE(before["warnings"].dump().contains(summed));
    }
    ASSERT_EQ(one_rbw["emissions"].size(), usual["emissions"].size()) << one_rbw.dump();
    for(auto const &one : one_rbw["emissions"]) {
      EXPECT_NEAR(one["level"].get<double>(), tone_dbm - 10, 0.5) << one.dump();
      EXPECT_NEAR(one["x"].get<double>(), one["harmonic"].get<int>() * tone_hz, 5e3) << one.dump();
    }
  }
}

TEST_F(MeasurementRun, OneRbwIsRefusedWhereNoStepAllowsItAndContinueKeepsTheChoice) {
  open();
  auto const refusal = [&](Json const &a_profile, char const *rbw) { return start(a_profile, {{"rbw", rbw}})["error"].value("message", ""); };
  EXPECT_EQ(refusal(harmonic_profile(-60, false), "single"), "no chosen step can be swept with a single RBW");
  EXPECT_EQ(refusal(spurious(-40), "narrow"), "rbw is \"profile\" or \"single\"");
  ASSERT_EQ(run(spurious(-40), {{"rbw", "single"}})["state"], "done");
  ASSERT_TRUE(call("run.continue", {{"steps", {"low"}}}, client).contains("result"));
  EXPECT_EQ(step_of(ended(), "low")["used"]["rbw"], 10e3);
  ASSERT_TRUE(call("run.continue", {{"steps", {"low"}}, {"rbw", "profile"}}, client).contains("result"));
  EXPECT_EQ(step_of(ended(), "low")["used"]["rbw"], 100e3);
}

// 40 kHz is coerced to 30 kHz, so the device takes more parts than what was asked says.
Json three_rbws() {
  auto const one = [](char const *id, double start, double stop, double rbw) {
    return sweep(id, start, stop, {{"rbw", rbw}, {"detector", "rms"}, {"sweeps", 3}});
  };
  return profile(Json::array({one("a", 0.5e9, 2e9, 100e3), one("b", 2e9, 2.2e9, 40e3), one("c", 2.2e9, 2.5e9, 100e3)}),
                 Json::array({flat_limit(30e6, 3e9, 0)}));
}

TEST_F(MeasurementRun, TheNumberOfSweepsHoldsAndTheTimeLeftDoesNotJump) {
  open("speed=1");
  std::map<std::string, std::set<std::size_t>> sweeps;
  std::optional<double> left;
  std::size_t done = 0;
  std::size_t seen = 0;
  ASSERT_TRUE(start(three_rbws()).contains("result"));
  auto const end = status(
      [&](Json const &run) {
        std::size_t now = 0;
        for(auto const &step : run["steps"]) {
          now += step["sweep"].get<std::size_t>();
          if(auto const count = step["sweeps"].get<std::size_t>(); count > 0) {
            sweeps[step["id"]].insert(count);
          }
        }
        if(!run["seconds_left"].is_null() && run["state"] == "running") {
          double const next = run["seconds_left"].get<double>();
          if(left) {
            EXPECT_LE(next, (*left * std::pow(1.2, static_cast<double>(now - done))) + 1e-9) << run.dump();
          }
          left = next;
          done = now;
          ++seen;
        }
        return run["state"] == "done" || run["state"] == "failed";
      },
      client);
  ASSERT_EQ(end["state"], "done") << end.dump();
  EXPECT_GT(seen, 5U);
  ASSERT_EQ(sweeps.size(), 3U);
  for(auto const &[id, counts] : sweeps) {
    EXPECT_EQ(counts.size(), 1U) << id << " " << Json(counts).dump();
  }
}

TEST_F(MeasurementRun, TheEstimateIsNearTheTimeARunTakesAfterOneSweep) {
  open("speed=1");
  // The sim sweeps 2 * span / RBW^2 seconds: 0.44 s for 200 MHz at 30 kHz, in two parts.
  auto const timed = [](int sweeps) {
    return profile(Json::array({sweep("a", 150e6, 350e6, {{"rbw", 30e3}, {"detector", "rms"}, {"sweeps", sweeps}})}),
                   Json::array({flat_limit(30e6, 1e9, 0)}));
  };
  ASSERT_EQ(run(timed(1))["state"], "done");
  auto const estimate = call("run.estimate", {{"stream", "spectrum"}, {"profile", timed(4)}}, client)["result"];
  ASSERT_EQ(estimate["steps"].size(), 1U) << estimate.dump();
  EXPECT_EQ(estimate["steps"][0]["sweeps"], 8);
  EXPECT_LT(estimate["steps"][0]["seconds"], estimate["seconds"]); // and the settings before the first sweep
  // 10 kHz was never timed: no time and no suggestion.
  EXPECT_TRUE(estimate["single"]["seconds"].is_null());
  EXPECT_EQ(estimate["single"]["rbw_hz"], 10e3);
  // The limit line of the plan, before any sweep: nothing judged yet.
  ASSERT_FALSE(estimate["limits"].empty()) << estimate.dump();
  EXPECT_TRUE(estimate["limits"][0]["state"].is_null());
  EXPECT_EQ(estimate["suggested"], "profile");
  auto const begun = std::chrono::steady_clock::now();
  ASSERT_EQ(run(timed(4))["state"], "done");
  double const took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
  EXPECT_GT(estimate["seconds"].get<double>(), took / 2) << estimate.dump(); // a busy machine slows the timed sweep or the run
  EXPECT_LT(estimate["seconds"].get<double>(), took * 2) << estimate.dump();
}

TEST_F(MeasurementRun, TheEstimateChangesNothingAndKnowsATimeFromTheWatchedSweeps) {
  open("speed=1");
  auto const ask = [&] { return call("run.estimate", {{"stream", "spectrum"}, {"profile", spurious(-40)}}, client)["result"]; };
  auto const before = settings();
  Json estimate = ask();
  for(int turn = 0; turn < 200 && estimate["seconds"].is_null(); ++turn) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    estimate = ask();
  }
  EXPECT_GT(estimate.value("seconds", 0.0), 0) << estimate.dump();
  EXPECT_EQ(settings(), before);
}

} // namespace
