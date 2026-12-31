// The shipped profiles of the standards, run on the sim.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/run.hpp"

#include "manager_test.hpp"
#include "profile_test.hpp"

namespace {

using namespace profile_test;
using namespace server_test;
namespace measure = rfbench::measure;

class Profiles : public SimAnalyzer {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{},
                                              rfbench::device::WatchdogTiming{}, rfbench::server::PluginHosting{}, std::chrono::seconds{10},
                                              RFBENCH_UT_SERVER_PROFILES);
  }

  Json ended() {
    auto const fits = [](Json const &params) {
      auto const &run = params.at("run");
      return !run.is_null() && run["state"] != "running" && run["state"] != "stopping";
    };
    auto const params = until("run.status", fits, client);
    return params.is_null() ? Json() : params.at("run");
  }

  Json start(Json const &profile, Json const &inputs, double from, double upto) {
    return call("run.start", {{"stream", "spectrum"}, {"profile", profile}, {"inputs", inputs}, {"start", from}, {"stop", upto}}, client);
  }
};

/** A width the profile's bounds allow. */
double width_for(Json const &profile) {
  for(Json const &one : profile["inputs"]) {
    if(one["id"] == "width") {
      if(one.contains("default")) {
        return one["default"];
      }
      if(one.contains("max") || one.contains("below")) {
        return one.contains("min") && one["min"] == 20e3 ? 25e3 : 12.5e3;
      }
      if(one.contains("above")) {
        return 50e3;
      }
    }
  }
  return profile["standard"] == s328 ? 1e6 : 50e3;
}

TEST_F(Profiles, TheServerListsTheShippedOnes) {
  ClientId const who = hello();
  EXPECT_EQ(call("run.profiles", Json::object(), who)["result"]["profiles"], shipped());
}

TEST_F(Profiles, EveryShippedTestParsesAndStartsOnTheSim) {
  open();
  for(Json const &profile : shipped()) {
    SCOPED_TRACE(profile["id"].get<std::string>());
    bool const band = std::ranges::any_of(profile["inputs"], [](Json const &one) { return one["id"] == "band_start"; });
    double const width = width_for(profile);
    bool const wlan = profile["standard"] == s328 || profile["standard"] == s247;
    double carrier = wlan ? 2440e6 : 433.92e6;
    if(profile["standard"] == s893) {
      carrier = 5180e6;
    }
    double const band_stop = wlan ? 2483.5e6 : 434.79e6;
    Json const inputs = filled(profile, {{"carrier", carrier}, {"width", width}, {"band_start", band_stop - 1.74e6}, {"band_stop", band_stop}});
    double from = carrier + (0.7 * width);
    double upto = carrier + (2.6 * width);
    if(profile["inputs"].empty()) {
      from = 200e6;
      upto = 200.2e6;
    } else if(band && profile["test"] != "Occupied bandwidth") {
      from = band_stop - 1e5;
      upto = band_stop + 2.1e6;
    }
    auto const answer = start(profile, inputs, from, upto);
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
    call("run.stop", Json::object(), client);
    auto const run = ended();
    ASSERT_FALSE(run.is_null());
    EXPECT_NE(run["state"], "failed") << run.dump();
    call("run.clear", Json::object(), client);
  }
}

TEST_F(Profiles, AWidthOutsideTheTestIsRefused) {
  open();
  auto const refusal = [&](char const *version, char const *test, double width) {
    auto const profile = find(s220, version, test);
    auto const answer = start(profile, filled(profile, {{"carrier", 150e6}, {"width", width}}), 150e6, 151e6);
    return answer.contains("error") ? answer["error"].value("message", std::string{}) : std::string{};
  };
  EXPECT_EQ(refusal(v33, "Out of band", 25e3), "inputs: width is not above 25000");
  EXPECT_EQ(refusal(v33, "Adjacent channel power", 25001), "inputs: width is above 25000");
  EXPECT_EQ(refusal(v32, "Adjacent channel power, OCW below 20 kHz", 20e3), "inputs: width is not below 20000");
  EXPECT_EQ(refusal(v32, "Adjacent channel power, OCW 20 to 25 kHz", 19e3), "inputs: width is below 20000");
}

// ---- whole runs on the sim

struct SimCase {
  char const *standard;
  char const *version;
  char const *test;
  double tone_hz;
  Json inputs;
  double from;
  double upto;
  std::string step;   // whose margin is checked
  double spur_hz = 0; // 0: the tone alone decides
  double pass_dbm = 0;
  double fail_dbm = 0;
  double limit = 0; // at the spur
  double tone_dbm = -40;
};

std::vector<SimCase> sim_cases() {
  constexpr double centre = 150e6;
  return {
      {s220,
       v33,
       "Spurious, transmit",
       centre,
       {{"carrier", centre}, {"width", 50e3}},
       centre + 150e3,
       centre + 450e3,
       "near10k",
       centre + 300e3,
       -50,
       -30,
       -36},
      {s220, v33, "Spurious, receive", 100e6, Json::object(), 200e6, 200.5e6, "30M", 200.25e6, -70, -50, -57},
      {s220,
       v33,
       "Out of band",
       centre,
       {{"carrier", centre}, {"width", 50e3}},
       centre - 150e3,
       centre + 150e3,
       "oob",
       centre + 60e3,
       -30,
       -5,
       -12.6},
      {s220,
       v33,
       "Band edge",
       100e6,
       {{"band_start", centre}, {"band_stop", centre + 1e6}},
       centre,
       centre + 2e6,
       "edge",
       centre + 1.1e6,
       -30,
       -10,
       -18},
      {s220,
       v33,
       "Adjacent channel power",
       centre,
       {{"carrier", centre}, {"width", 12.5e3}},
       centre - 40e3,
       centre + 40e3,
       "adjacent",
       centre + 12.5e3,
       -30,
       -10,
       -15},
      {s328, v22, "Spurious, transmit", 100e6, {{"width", 20e6}}, 2.595e9, 2.605e9, "1G", 2.6e9, -45, -20, -30},
      {s328, v22, "Spurious, receive", 100e6, Json::object(), 150e6, 150.5e6, "30M", 150.25e6, -70, -50, -57},
      {s328, v22, "Out of band", 100e6, {{"width", 1e6}}, 2483.5e6, 2486e6, "oob", 2484e6, -20, -5, -10},
      {sm329,
       v13,
       "Category A",
       centre,
       {{"carrier", centre}, {"width", 50e3}},
       centre - 100e3,
       centre + 400e3,
       "30M",
       centre + 300e3,
       -20,
       -10,
       -13},
      {sm329, v13, "Category B, short range", 100e6, {{"carrier", centre}, {"width", 50e3}}, 200e6, 200.5e6, "30M", 200.25e6, -60, -50, -54},
      {sm329, v13, "Category B, land mobile", 100e6, {{"carrier", centre}, {"width", 50e3}}, 200e6, 200.5e6, "30M", 200.25e6, -50, -30, -36},
      {s893, v893, "Spurious, transmit", 100e6, Json::object(), 2.595e9, 2.605e9, "1G", 2.6e9, -45, -20, -30},
      {s893, v893, "Spurious, receive", 100e6, Json::object(), 150e6, 150.5e6, "30M", 150.25e6, -70, -50, -57},
      // 15.5 MHz from the carrier: 24 dB under the tone's 0 dBm; 30 MHz from it: the -30 dBm/MHz that holds the -40 dB up
      {s893, v893, "Spectral mask, continuous", 5.2e9, {{"carrier", 5.2e9}}, 5.18e9, 5.24e9, "low", 5.2155e9, -35, -15, -24, 0},
      {s893, v893, "Spectral mask, continuous", 5.2e9, {{"carrier", 5.2e9}}, 5.18e9, 5.24e9, "low", 5.23e9, -40, -20, -30, 0},
      {s440, v440, "Spurious, transmit", 2.44e9, {{"carrier", 2.44e9}, {"width", 1e6}}, 3e9, 3.01e9, "1G", 3.005e9, -45, -20, -30},
      {s440, v440, "Spurious, receive", 100e6, Json::object(), 150e6, 150.5e6, "25M", 150.25e6, -70, -50, -57},
      // -37 dBm, and 60 dB under a carrier of 30 dBm
      {s113,
       v113,
       "Adjacent channel power, 12.5 kHz",
       centre,
       {{"carrier", centre}},
       centre - 40e3,
       centre + 40e3,
       "adjacent",
       centre + 12.5e3,
       -50,
       -25,
       -37},
      {s113,
       v113,
       "Adjacent channel power, 12.5 kHz",
       centre,
       {{"carrier", centre}},
       centre - 40e3,
       centre + 40e3,
       "adjacent",
       centre + 12.5e3,
       -40,
       -20,
       -30,
       30},
      {s113,
       v113,
       "Spurious, transmit",
       centre,
       {{"carrier", centre}, {"width", 12.5e3}},
       centre + 150e3,
       centre + 450e3,
       "near10k",
       centre + 300e3,
       -50,
       -30,
       -36},
      {s113, v113, "Spurious, receive", 100e6, Json::object(), 200e6, 200.5e6, "30M", 200.25e6, -70, -50, -57},
      {s247, v247, "Out of band, peak power", 2.44e9, {{"carrier", 2.44e9}, {"width", 2e6}}, 2.495e9, 2.505e9, "outside", 2.5e9, -40, -20, -30, -10},
      {s247, v247, "Out of band, RMS power", 2.44e9, {{"carrier", 2.44e9}, {"width", 2e6}}, 2.495e9, 2.505e9, "outside", 2.5e9, -50, -30, -40, -10},
  };
}

TEST_F(Profiles, ARunOfEachKindPassesAndFailsWithTheMarginOfWhatTheSimSends) {
  open();
  for(SimCase const &one : sim_cases()) {
    auto const profile = find(one.standard, one.version, one.test);
    for(auto const &[level, passes] : {std::pair{one.pass_dbm, true}, std::pair{one.fail_dbm, false}}) {
      SCOPED_TRACE(std::string{one.standard} + ' ' + one.test + " spur at " + std::to_string(level));
      call("device.write",
           {{"changes", Json::array({Json::array({"tone.frequency", one.tone_hz}), Json::array({"tone.level", one.tone_dbm}),
                                     Json::array({"spur.frequency", one.spur_hz}), Json::array({"spur.level", level})})}},
           client);
      auto const answer = start(profile, filled(profile, one.inputs), one.from, one.upto);
      ASSERT_TRUE(answer.contains("result")) << answer.dump();
      auto const run = ended();
      ASSERT_EQ(run["state"], "done") << run.dump();
      auto const step = std::ranges::find(run["steps"], one.step, [](Json const &row) { return row["id"].get<std::string>(); });
      ASSERT_NE(step, run["steps"].end());
      EXPECT_EQ((*step)["passed"], passes) << run.dump();
      EXPECT_EQ(run["passed"] == false, !passes);
      // The sim's spur; a filter off a point loses under 0.8 dB, the envelope of a zero span adds 0.5.
      EXPECT_NEAR((*step)["margin"].get<double>(), one.limit - level, 1) << run.dump();
      call("run.clear", Json::object(), client);
    }
  }
}

// Two tones of -10 dBm in the signal: the highest point is -10 dBm, their power would be -7 dBm.
TEST_F(Profiles, AReferenceReadFromTheHighestPointIsNotTheChannelPower) {
  open();
  call("device.write",
       {{"changes", Json::array({Json::array({"tone.frequency", 2.44e9}), Json::array({"tone.level", -10.0}),
                                 Json::array({"spur.frequency", 2.4405e9}), Json::array({"spur.level", -10.0})})}},
       client);
  auto const profile = find(s247, v247, "Out of band, peak power");
  ASSERT_TRUE(start(profile, filled(profile, {{"carrier", 2.44e9}, {"width", 2e6}}), 2.495e9, 2.505e9).contains("result"));
  auto const run = ended();
  ASSERT_EQ(run["state"], "done") << run.dump();
  ASSERT_FALSE(run["limits"].empty()) << run.dump();
  EXPECT_NEAR(run["limits"][0]["y"].get<double>(), -30, 1) << run.dump();
}

TEST_F(Profiles, TheOccupiedBandwidthPassesInTheChannelAndTheBandAndFailsOutside) {
  open();
  auto const passed = [&](char const *standard, char const *version, double tone, Json const &inputs) {
    call("device.write", {{"changes", Json::array({Json::array({"tone.frequency", tone})})}}, client);
    auto const profile = find(standard, version, "Occupied bandwidth");
    double const centre = inputs["carrier"];
    auto const answer = start(profile, filled(profile, inputs), centre - 5e6, centre + 5e6);
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    auto const run = ended();
    Json out = run["passed"];
    call("run.clear", Json::object(), client);
    return out;
  };
  Json const inside{{"carrier", 150e6}, {"width", 50e3}};
  EXPECT_EQ(passed(s220, v33, 150e6, inside), true);
  EXPECT_EQ(passed(s220, v33, 150e6 - 30e3, inside), false); // within 2 w of the carrier, outside the channel
  Json const wlan{{"carrier", 2440e6}, {"width", 2e6}};
  EXPECT_EQ(passed(s328, v22, 2440e6, wlan), true);
  // EN 301 893: a tone fits a channel of sub-band 1, in sub-bands 2 and 3 it is narrower than 80 % of it
  auto const narrow_tone = [&](char const *test) {
    call("device.write", {{"changes", Json::array({Json::array({"tone.frequency", 5.2e9})})}}, client);
    auto const profile = find(s893, v893, test);
    auto const answer = start(profile, filled(profile, {{"carrier", 5.2e9}}), 5.1e9, 5.3e9);
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    Json out = ended()["passed"];
    call("run.clear", Json::object(), client);
    return out;
  };
  EXPECT_EQ(narrow_tone("Occupied bandwidth, sub-band 1"), true);
  EXPECT_EQ(narrow_tone("Occupied bandwidth, sub-bands 2 and 3"), false);
  Json const edge{{"carrier", 2482.5e6}, {"width", 2e6}};
  EXPECT_EQ(passed(s328, v22, 2483.49e6, edge), false); // the tone's filter shape ends above 2483.5 MHz
}

// 15.247(a)(2): 6 dB bandwidth of at least 500 kHz, RBW 100 kHz, peak, max hold.
TEST_F(Profiles, TheSixDbBandwidthIsAtLeast500kHz) {
  open();
  auto const profile = find(s247, v247, "6 dB bandwidth");
  Json const inputs = filled(profile, {{"carrier", 2.44e9}, {"width", 2e6}});
  auto const parsed = measure::parse_profile(profile, inputs);
  auto const &step = parsed.value().steps.front();
  EXPECT_EQ(step.down_db, 6);
  EXPECT_EQ(measure::edge_hz(step.min_width.value(), {}), 500e3);
  EXPECT_EQ(measure::edge_hz(step.conditions.rbw.value(), {}), 100e3);
  EXPECT_EQ(step.conditions.detector, "peak");
  EXPECT_EQ(step.conditions.trace_mode, "max_hold");
  // Two tones 1 MHz apart, the dip between them far under 6 dB: 1 MHz and the 6 dB width of the RBW filter, sqrt(2) RBW.
  // One tone alone is that filter only.
  for(auto const &[spur, expected, passes] :
      {std::tuple{-10.0, 1e6 + (std::numbers::sqrt2 * 100e3), true}, std::tuple{-90.0, std::numbers::sqrt2 * 100e3, false}}) {
    SCOPED_TRACE(spur);
    call("device.write",
         {{"changes", Json::array({Json::array({"tone.frequency", 2.4395e9}), Json::array({"tone.level", -10.0}),
                                   Json::array({"spur.frequency", 2.4405e9}), Json::array({"spur.level", spur})})}},
         client);
    ASSERT_TRUE(start(profile, inputs, 2.43e9, 2.45e9).contains("result"));
    auto const run = ended();
    ASSERT_EQ(run["state"], "done") << run.dump();
    EXPECT_EQ(run["passed"], passes) << run.dump();
    EXPECT_NEAR(run["steps"][0]["value"].get<double>(), expected, 30e3) << run.dump(); // points every 50 kHz or finer
    call("run.clear", Json::object(), client);
  }
}

} // namespace
