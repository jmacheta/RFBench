// The shipped profiles of the standards. The tables here are typed from the standards, not from the JSON.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/run.hpp"

#include "manager_test.hpp"

namespace {

using namespace server_test;
using Json = nlohmann::json;
namespace measure = rfbench::measure;

constexpr char const *s220 = "EN 300 220-2";
constexpr char const *s328 = "EN 300 328";
constexpr char const *sm = "ITU-R";
constexpr char const *v33 = "V3.3.1 (2025-03)";
constexpr char const *v32 = "V3.2.1 (2018-06)";
constexpr char const *v31 = "V3.1.1 (2017-02)";
constexpr char const *v22 = "V2.2.2 (2019-07)";
constexpr char const *v21 = "V2.1.1 (2016-11)";
constexpr char const *v13 = "SM.329-13 (2024-09)";

class Profiles : public SimAnalyzer {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{},
                                              rfbench::device::WatchdogTiming{}, rfbench::server::PluginHosting{}, std::chrono::seconds{10},
                                              RFBENCH_UT_SERVER_PROFILES);
  }

  Json shipped() {
    ClientId const who = hello();
    int const id = ++next_id;
    manager->request(who, request(id, "run.profiles"));
    return wait_answer(*manager, who, id).value_or(Json::object())["result"]["profiles"];
  }

  Json find(std::string const &standard, std::string const &version, std::string const &test) {
    for(Json const &one : shipped()) {
      if(one["standard"] == standard && one["version"] == version && one["test"] == test) {
        return one;
      }
    }
    ADD_FAILURE() << "no profile " << standard << ' ' << version << ' ' << test;
    return Json::object();
  }

  Json ended() {
    auto const end = std::chrono::steady_clock::now() + run_limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const event = wait_event(*manager, client, "run.status", run_limit);
      if(!event) {
        break;
      }
      if(auto const &run = event->at("run"); !run.is_null() && run["state"] != "running" && run["state"] != "stopping") {
        return run;
      }
    }
    return {};
  }

  // The inputs the profile describes: their defaults, then `given`.
  static Json filled(Json const &profile, Json const &given) {
    Json out = Json::object();
    for(Json const &one : profile["inputs"]) {
      if(one.contains("default")) {
        out[one["id"].get<std::string>()] = one["default"];
      }
    }
    out.update(given);
    return out;
  }

  Json start(Json const &profile, Json const &inputs, double from, double to) {
    return call("run.start", {{"stream", "spectrum"}, {"profile", profile}, {"inputs", inputs}, {"start", from}, {"stop", to}}, client);
  }
};

/** A width the profile's bounds allow. */
double width_for(Json const &profile) {
  for(Json const &one : profile["inputs"]) {
    if(one["id"] == "width") {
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

TEST_F(Profiles, TheyComeByStandardWithTheNewestVersionFirst) {
  std::vector<std::pair<std::string, std::string>> seen;
  for(Json const &one : shipped()) {
    std::pair<std::string, std::string> const at{one["standard"], one["version"]};
    if(seen.empty() || seen.back() != at) {
      seen.push_back(at);
    }
  }
  EXPECT_EQ(seen, (std::vector<std::pair<std::string, std::string>>{{s220, v33}, {s220, v32}, {s220, v31}, {s328, v22}, {s328, v21}, {sm, v13}}));
  EXPECT_EQ(shipped().size(), 31U);
}

TEST_F(Profiles, EveryShippedTestParsesAndStartsOnTheSim) {
  open();
  for(Json const &profile : shipped()) {
    SCOPED_TRACE(profile["id"].get<std::string>());
    bool const band = std::ranges::any_of(profile["inputs"], [](Json const &one) { return one["id"] == "band_start"; });
    double const width = width_for(profile);
    double const carrier = profile["standard"] == s328 ? 2440e6 : 433.92e6;
    double const band_stop = profile["standard"] == s328 ? 2483.5e6 : 434.79e6;
    Json const inputs = filled(profile, {{"carrier", carrier}, {"width", width}, {"band_start", band_stop - 1.74e6}, {"band_stop", band_stop}});
    double from = carrier + (0.7 * width);
    double to = carrier + (2.6 * width);
    if(profile["inputs"].empty()) {
      from = 200e6;
      to = 200.2e6;
    } else if(band && profile["test"] != "Occupied bandwidth") {
      from = band_stop - 1e5;
      to = band_stop + 2.1e6;
    }
    auto const answer = start(profile, inputs, from, to);
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
    call("run.stop", Json::object(), client);
    ASSERT_FALSE(ended().is_null());
    call("run.clear", Json::object(), client);
  }
}

// ---- levels at sample frequencies

struct Row {
  char const *standard;
  char const *version;
  char const *test;
  double frequency;
  std::optional<double> level = std::nullopt; // dBm; nullopt: nothing is swept there
  double per = 0;                             // reference bandwidth, Hz
  double rbw = 0;                             // asked of the sweep
  char const *detector = "peak";
};

constexpr std::optional<double> none = std::nullopt;

// Carrier 433.92 MHz, width 50 kHz, band 433.05 to 434.79 MHz (220); 2400 to 2483.5 MHz and width 20 MHz (328).
struct Given {
  double carrier;
  double width;
};

struct Level {
  double level;
  double per;
  double rbw;
  std::string detector;
};

/** The strictest limit at f of the sweep step that holds f. */
std::optional<Level> level_at(Json const &profile, Json const &inputs, double f) {
  auto const parsed = measure::parse_profile(profile, inputs);
  EXPECT_TRUE(parsed.has_value()) << (parsed.has_value() ? "" : parsed.error());
  if(!parsed.has_value()) {
    return std::nullopt;
  }
  auto const values = measure::parse_inputs(*parsed, inputs);
  EXPECT_TRUE(values.has_value()) << (values.has_value() ? "" : values.error());
  if(!values.has_value()) {
    return std::nullopt;
  }
  for(auto const &step : parsed->steps) {
    if(step.action != measure::StepAction::sweep) {
      continue;
    }
    auto const windows = measure::windows_of_step(step, *values);
    if(std::ranges::none_of(windows, [f](auto const &one) { return f >= one.from && f <= one.to; })) {
      continue;
    }
    double const rbw = measure::edge_hz(*step.conditions.rbw, *values);
    std::optional<Level> out;
    for(auto const &[limit, or_dbc] : measure::resolve_limits(*parsed, *values)) {
      if(f < limit.start || f > limit.stop) {
        continue;
      }
      double const level = limit.level_at(f);
      if(!out || level < out->level) {
        out = Level{.level = level, .per = limit.bandwidth.value_or(rbw), .rbw = rbw, .detector = step.conditions.detector};
      }
    }
    return out;
  }
  return std::nullopt;
}

constexpr double c = 433.92e6;
constexpr double w = 50e3;
constexpr double fbl = 433.05e6;
constexpr double fbh = 434.79e6;

std::vector<Row> rows_220() {
  return {
      // Table 5 (V3.3.1), Table 19 of part 1 (V3.x); reference bandwidths of Table 22 / part 1 Table 20
      {s220, v33, "Spurious, transmit", 100e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", 149e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", 151e3, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", 29.9e6, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", 30.1e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 50e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 87.4e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 87.6e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 117.9e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 118.1e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 174.1e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 229.9e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 230.1e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 470.1e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 693.9e6, -54, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 694.1e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 999e6, -36, 100e3, 100e3},
      {s220, v33, "Spurious, transmit", 1.001e9, -30, 1e6, 1e6},
      {s220, v33, "Spurious, transmit", 5.999e9, -30, 1e6, 1e6},
      // p = 2.5 w = 125 kHz, n = max(4 w, 100 kHz) = 200 kHz, m = max(10 w, 500 kHz) = 500 kHz
      {s220, v33, "Spurious, transmit", c, none},
      {s220, v33, "Spurious, transmit", c + 124e3, none},
      {s220, v33, "Spurious, transmit", c - 126e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", c + 199e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", c + 201e3, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", c - 499e3, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", c - 501e3, -36, 100e3, 100e3},
      {s220, v32, "Spurious, transmit", 46.9e6, -36, 100e3, 100e3},
      {s220, v32, "Spurious, transmit", 47.1e6, -54, 100e3, 100e3},
      {s220, v32, "Spurious, transmit", 74.1e6, -36, 100e3, 100e3},
      {s220, v32, "Spurious, transmit", 789.9e6, -54, 100e3, 100e3},
      {s220, v32, "Spurious, transmit", 790.1e6, -36, 100e3, 100e3},
      {s220, v31, "Spurious, transmit", 47.1e6, -54, 100e3, 100e3},
      {s220, v31, "Spurious, transmit", 1.5e9, -30, 1e6, 1e6},
      // receive: -57 below 1 GHz, -47 above
      {s220, v33, "Spurious, receive", 100e3, -57, 1e3, 1e3},
      {s220, v33, "Spurious, receive", 10e6, -57, 10e3, 10e3},
      {s220, v33, "Spurious, receive", c, -57, 100e3, 100e3},
      {s220, v33, "Spurious, receive", 999e6, -57, 100e3, 100e3},
      {s220, v32, "Spurious, receive", 1.001e9, -47, 1e6, 1e6},
      {s220, v31, "Spurious, receive", 100e6, -57, 100e3, 100e3},
      // Table 7: 0 dBm at 0.5 OCW to -36 dBm at 2.5 OCW
      {s220, v33, "Out of band", c + 24e3, none},
      {s220, v33, "Out of band", c + 25e3, 0, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", c + 75e3, -18, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", c - 75e3, -18, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", c + 125e3, -36, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", c + 126e3, none},
      {s220, v32, "Out of band", c - 50e3, -9, 1e3, 1e3, "rms"},
      // Table 9: 0 at the edge, -36 at 200 kHz and to 400 kHz
      {s220, v33, "Band edge", fbl - 1e3, -0.18, 1e3, 1e3, "rms"},
      {s220, v33, "Band edge", fbh + 100e3, -18, 1e3, 1e3, "rms"},
      {s220, v33, "Band edge", fbh + 300e3, -36, 1e3, 1e3, "rms"},
      {s220, v33, "Band edge", fbl - 399e3, -36, 1e3, 1e3, "rms"},
      {s220, v33, "Band edge", fbh + 401e3, none},
      {s220, v33, "Band edge", fbh - 1e3, none},
      {s220, v32, "Band edge", fbh + 450e3, -36, 10e3, 10e3, "rms"},
      {s220, v31, "Band edge", fbl - 450e3, -36, 10e3, 10e3, "rms"},
      {s220, v32, "Band edge", fbl - 300e3, -36, 1e3, 1e3, "rms"},
      {s220, v32, "Band edge", fbl - 501e3, none},
  };
}

std::vector<Row> rows_others() {
  constexpr double lo = 2400e6;
  constexpr double hi = 2483.5e6;
  return {
      // Table 4/12, V2.2.2: -54 up to 694 MHz; V2.1.1: up to 862 MHz
      {s328, v22, "Spurious, transmit", 31e6, -36, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 47.1e6, -54, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 74.1e6, -36, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 87.6e6, -54, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 174.1e6, -54, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 693.9e6, -54, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 694.1e6, -36, 100e3, 100e3},
      {s328, v21, "Spurious, transmit", 861.9e6, -54, 100e3, 100e3},
      {s328, v21, "Spurious, transmit", 862.1e6, -36, 100e3, 100e3},
      {s328, v22, "Spurious, transmit", 1.1e9, -30, 1e6, 1e6},
      {s328, v22, "Spurious, transmit", 12.7e9, -30, 1e6, 1e6},
      // the spurious domain starts 2 BW from the band, BW = 20 MHz
      {s328, v22, "Spurious, transmit", lo - 39e6, none},
      {s328, v22, "Spurious, transmit", lo - 41e6, -30, 1e6, 1e6},
      {s328, v22, "Spurious, transmit", hi + 39e6, none},
      {s328, v21, "Spurious, transmit", hi + 41e6, -30, 1e6, 1e6},
      {s328, v22, "Spurious, receive", 31e6, -57, 100e3, 100e3},
      {s328, v21, "Spurious, receive", 2.44e9, -47, 1e6, 1e6},
      // Figure 3: -10 dBm/MHz to 1 BW from the band, -20 to 2 BW
      {s328, v22, "Out of band", hi + 1e6, -10, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", hi + 19e6, -10, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", hi + 21e6, -20, 1e6, 100e3, "rms"},
      {s328, v21, "Out of band", lo - 39e6, -20, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", hi + 41e6, none},
      {s328, v22, "Out of band", 2.44e9, none},
      // SM.329 Table 2 and 3, bandwidths of section 4.1, spurious domain from 2.5 times the bandwidth
      {sm, v13, "Category A", 100e3, -13, 1e3, 1e3, "rms"},
      {sm, v13, "Category A", 10e6, -13, 10e3, 10e3, "rms"},
      {sm, v13, "Category A", 500e6, -13, 100e3, 100e3, "rms"},
      {sm, v13, "Category A", 17e9, -13, 1e6, 1e6, "rms"},
      {sm, v13, "Category A", c + 124e3, none},
      {sm, v13, "Category A", c + 126e3, -13, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, short range", 30.1e6, -36, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, short range", 50e6, -54, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, short range", 861.9e6, -54, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, short range", 862.1e6, -36, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, short range", 2e9, -30, 1e6, 1e6, "rms"},
      {sm, v13, "Category B, land mobile", 100e6, -36, 100e3, 100e3, "rms"},
      {sm, v13, "Category B, land mobile", 7e9, -30, 1e6, 1e6, "rms"},
  };
}

TEST_F(Profiles, TheLimitsAtSampleFrequenciesAreThoseOfTheStandards) {
  auto const all = shipped();
  auto rows = rows_220();
  auto const more = rows_others();
  rows.insert(rows.end(), more.begin(), more.end());
  for(Row const &row : rows) {
    SCOPED_TRACE(std::string{row.standard} + ' ' + row.version + ' ' + row.test + " at " + std::to_string(row.frequency));
    auto const found = std::ranges::find_if(
        all, [&](Json const &one) { return one["standard"] == row.standard && one["version"] == row.version && one["test"] == row.test; });
    ASSERT_NE(found, all.end());
    bool const wlan = std::string_view{row.standard} == s328;
    Json const inputs = filled(*found, {{"carrier", c},
                                        {"width", wlan ? 20e6 : w},
                                        {"band_start", wlan ? 2400e6 : fbl},
                                        {"band_stop", wlan ? 2483.5e6 : fbh},
                                        {"trace", "average"}});
    auto const got = level_at(*found, inputs, row.frequency);
    ASSERT_EQ(got.has_value(), row.level.has_value()) << (got ? got->level : 0);
    if(got) {
      EXPECT_NEAR(got->level, *row.level, 1e-6);
      EXPECT_NEAR(got->per, row.per, 1e-6);
      EXPECT_NEAR(got->rbw, row.rbw, 1e-6);
      EXPECT_EQ(got->detector, row.detector);
    }
  }
}

// Carrier and width count the edges: 868.3 MHz and 200 kHz give p = 500 kHz, n = 800 kHz, m = 2 MHz.
TEST_F(Profiles, EdgesInWidthsFollowAnotherCarrierAndWidth) {
  auto const spurious = find(s220, v33, "Spurious, transmit");
  Json const inputs{{"carrier", 868.3e6}, {"width", 200e3}};
  auto const at = [&](double offset) { return level_at(spurious, inputs, 868.3e6 + offset); };
  EXPECT_FALSE(at(499e3).has_value());
  EXPECT_EQ(at(501e3).value_or(Level{}).rbw, 1e3);
  EXPECT_EQ(at(-799e3).value_or(Level{}).rbw, 1e3);
  EXPECT_EQ(at(801e3).value_or(Level{}).rbw, 10e3);
  EXPECT_EQ(at(-1999e3).value_or(Level{}).rbw, 10e3);
  EXPECT_EQ(at(2001e3).value_or(Level{}).rbw, 100e3);
  auto const mask = find(s220, v33, "Out of band");
  auto const oob = level_at(mask, {{"carrier", 868.3e6}, {"width", 200e3}, {"trace", "average"}}, 868.3e6 + 300e3);
  EXPECT_NEAR(oob.value_or(Level{}).level, -18, 1e-6);
}

// Table 8 (V3.3.1) and part 1 Table 26, normal conditions: 0.7 OCW about +-OCW and +-2 OCW, RBW 100 Hz.
TEST_F(Profiles, TheAdjacentChannelLimitsAreThoseOfTheStandards) {
  struct Channels {
    char const *version;
    char const *test;
    double width;
    double adjacent;
    double alternate;
    char const *detector = "rms";
  };
  for(Channels const &row :
      {Channels{v33, "Adjacent channel power", 12.5e3, -15, -20}, Channels{v32, "Adjacent channel power, OCW below 20 kHz", 12.5e3, -20, -20},
       Channels{v31, "Adjacent channel power, OCW below 20 kHz", 6.25e3, -20, -20},
       Channels{v32, "Adjacent channel power, OCW 20 to 25 kHz", 25e3, -37, -40},
       Channels{v31, "Adjacent channel power, OCW 20 to 25 kHz", 20e3, -37, -40}}) {
    SCOPED_TRACE(std::string{row.version} + ' ' + row.test);
    auto const profile = find(s220, row.version, row.test);
    Json const inputs = filled(profile, {{"carrier", c}, {"width", row.width}});
    for(auto const &[offset, level] :
        {std::pair{1.0, row.adjacent}, std::pair{-1.0, row.adjacent}, std::pair{2.0, row.alternate}, std::pair{-2.0, row.alternate}}) {
      auto const got = level_at(profile, inputs, c + (offset * row.width));
      ASSERT_TRUE(got.has_value());
      EXPECT_EQ(got->level, level);
      EXPECT_NEAR(got->per, 0.7 * row.width, 1e-9);
      EXPECT_EQ(got->rbw, 100);
      EXPECT_EQ(got->detector, row.detector);
    }
    EXPECT_FALSE(level_at(profile, inputs, c + (1.5 * row.width)).has_value());
  }
}

// Table 36 and EN 300 328 5.4.7.2.1: 99 %, RMS, max hold, VBW 3 RBW, a span of 2 widths.
TEST_F(Profiles, TheOccupiedBandwidthIsMeasuredAsTheStandardsAsk) {
  for(Json const &one : shipped()) {
    if(one["test"] != "Occupied bandwidth") {
      continue;
    }
    SCOPED_TRACE(one["id"].get<std::string>());
    bool const wlan = one["standard"] == s328;
    for(auto const &[width, rbw] : {std::pair{4e3, 100.0}, std::pair{200e3, 4e3}}) {
      Json const inputs = filled(one, {{"carrier", c}, {"width", width}});
      auto const parsed = measure::parse_profile(one, inputs);
      auto const values = measure::parse_inputs(parsed.value(), inputs);
      ASSERT_EQ(parsed->steps.size(), 1U);
      auto const &step = parsed->steps.front();
      EXPECT_EQ(step.action, measure::StepAction::obw);
      EXPECT_NEAR(measure::edge_hz(step.conditions.rbw.value(), values.value()), rbw, 1e-9);
      EXPECT_EQ(step.conditions.vbw_ratio, 3);
      EXPECT_EQ(step.conditions.detector, "rms");
      EXPECT_EQ(step.conditions.trace_mode, "max_hold");
      EXPECT_EQ(step.conditions.sweep_time, wlan ? std::optional{1.0} : std::nullopt);
      EXPECT_EQ(step.percent, 99);
      EXPECT_EQ(step.inside, wlan ? "band" : "channel");
    }
  }
}

// ---- the swept ranges

struct Ranges {
  char const *standard;
  char const *version;
  char const *test;
  std::vector<std::pair<double, double>> swept;
};

/** The union of the windows of the sweeps and the obw, joined where they touch. */
std::vector<std::pair<double, double>> swept(Json const &profile, Json const &inputs) {
  auto const parsed = measure::parse_profile(profile, inputs);
  auto const values = measure::parse_inputs(parsed.value(), inputs);
  std::vector<std::pair<double, double>> all;
  for(auto const &step : parsed->steps) {
    if(step.action == measure::StepAction::sweep || step.action == measure::StepAction::obw) {
      for(auto const &one : measure::windows_of_step(step, values.value())) {
        all.emplace_back(one.from, one.to);
      }
    }
  }
  std::ranges::sort(all);
  std::vector<std::pair<double, double>> out;
  for(auto const &[from, to] : all) {
    if(!out.empty() && from <= out.back().second + 1e-3) {
      out.back().second = std::max(out.back().second, to);
    } else {
      out.emplace_back(from, to);
    }
  }
  return out;
}

TEST_F(Profiles, EveryTestSweepsItsRangeWithoutAHoleAndLeavesOutTheExcludedPart) {
  constexpr double narrow = 12.5e3;
  constexpr double lo = 2400e6;
  constexpr double hi = 2483.5e6;
  auto const spurious = [](double top, double p) { return std::vector<std::pair<double, double>>{{9e3, c - p}, {c + p, top}}; };
  auto const both = [](double from, double to) { return std::vector<std::pair<double, double>>{{c - to, c - from}, {c + from, c + to}}; };
  auto const acp = std::vector<std::pair<double, double>>{{c - (2.35 * narrow), c - (1.65 * narrow)},
                                                          {c - (1.35 * narrow), c - (0.65 * narrow)},
                                                          {c + (0.65 * narrow), c + (1.35 * narrow)},
                                                          {c + (1.65 * narrow), c + (2.35 * narrow)}};
  auto const edge = [](double reach) { return std::vector<std::pair<double, double>>{{fbl - reach, fbl}, {fbh, fbh + reach}}; };
  std::vector<Ranges> rows;
  for(auto const *version : {v33, v32, v31}) {
    rows.push_back({s220, version, "Spurious, transmit", spurious(6e9, 2.5 * w)});
    rows.push_back({s220, version, "Spurious, receive", {{9e3, 6e9}}});
    rows.push_back({s220, version, "Out of band", both(0.5 * w, 2.5 * w)});
    rows.push_back({s220, version, "Band edge", edge(version == v33 ? 400e3 : 500e3)});
    rows.push_back({s220, version, "Occupied bandwidth", {{c - w, c + w}}});
  }
  rows.push_back({s220, v33, "Adjacent channel power", acp});
  for(auto const *version : {v32, v31}) {
    rows.push_back({s220, version, "Adjacent channel power, OCW below 20 kHz", acp});
  }
  for(auto const *version : {v22, v21}) {
    rows.push_back({s328, version, "Spurious, transmit", {{30e6, lo - 40e6}, {hi + 40e6, 12.75e9}}});
    rows.push_back({s328, version, "Spurious, receive", {{30e6, 12.75e9}}});
    rows.push_back({s328, version, "Out of band", {{lo - 40e6, lo}, {hi, hi + 40e6}}});
    rows.push_back({s328, version, "Occupied bandwidth", {{c - 20e6, c + 20e6}}});
  }
  rows.push_back({sm, v13, "Category A", spurious(18e9, 2.5 * w)});
  rows.push_back({sm, v13, "Category B, short range", spurious(18e9, 2.5 * w)});
  rows.push_back({sm, v13, "Category B, land mobile", spurious(18e9, 2.5 * w)});
  for(Ranges const &row : rows) {
    SCOPED_TRACE(std::string{row.standard} + ' ' + row.version + ' ' + row.test);
    auto const profile = find(row.standard, row.version, row.test);
    bool const wlan = std::string_view{row.standard} == s328;
    bool const adjacent = std::string_view{row.test}.starts_with("Adjacent");
    double const width = wlan ? 20e6 : (adjacent ? narrow : w);
    auto const got = swept(
        profile,
        filled(profile, {{"carrier", c}, {"width", width}, {"band_start", wlan ? lo : fbl}, {"band_stop", wlan ? hi : fbh}, {"trace", "average"}}));
    ASSERT_EQ(got.size(), row.swept.size());
    for(std::size_t index = 0; index < got.size(); ++index) {
      EXPECT_NEAR(got[index].first, row.swept[index].first, 1e-3);
      EXPECT_NEAR(got[index].second, row.swept[index].second, 1e-3);
    }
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
  double to;
  std::string step;   // whose margin is checked
  double spur_hz = 0; // 0: the tone alone decides
  double pass_dbm = 0;
  double fail_dbm = 0;
  double limit = 0; // at the spur
};

std::vector<SimCase> sim_cases() {
  constexpr double cf = 150e6;
  return {
      {s220, v33, "Spurious, transmit", cf, {{"carrier", cf}, {"width", 50e3}}, cf + 150e3, cf + 450e3, "near10k", cf + 300e3, -50, -30, -36},
      {s220, v33, "Spurious, receive", 100e6, Json::object(), 200e6, 200.5e6, "30M", 200.25e6, -70, -50, -57},
      {s220, v33, "Out of band", cf, {{"carrier", cf}, {"width", 50e3}}, cf - 150e3, cf + 150e3, "oob", cf + 60e3, -30, -5, -12.6},
      {s220, v33, "Band edge", 100e6, {{"band_start", cf}, {"band_stop", cf + 1e6}}, cf, cf + 2e6, "edge", cf + 1.1e6, -30, -10, -18},
      {s220, v33, "Adjacent channel power", cf, {{"carrier", cf}, {"width", 12.5e3}}, cf - 40e3, cf + 40e3, "adjacent", cf + 12.5e3, -30, -10, -15},
      {s328, v22, "Spurious, transmit", 100e6, {{"width", 20e6}}, 2.595e9, 2.605e9, "1G", 2.6e9, -45, -20, -30},
      {s328, v22, "Spurious, receive", 100e6, Json::object(), 150e6, 150.5e6, "30M", 150.25e6, -70, -50, -57},
      {s328, v22, "Out of band", 100e6, {{"width", 1e6}}, 2483.5e6, 2486e6, "oob", 2484e6, -20, -5, -10},
      {sm, v13, "Category A", cf, {{"carrier", cf}, {"width", 50e3}}, cf - 100e3, cf + 400e3, "30M", cf + 300e3, -20, -10, -13},
      {sm, v13, "Category B, short range", 100e6, {{"carrier", cf}, {"width", 50e3}}, 200e6, 200.5e6, "30M", 200.25e6, -60, -50, -54},
      {sm, v13, "Category B, land mobile", 100e6, {{"carrier", cf}, {"width", 50e3}}, 200e6, 200.5e6, "30M", 200.25e6, -50, -30, -36},
  };
}

TEST_F(Profiles, ARunOfEachKindPassesAndFailsWithTheMarginOfWhatTheSimSends) {
  open();
  for(SimCase const &one : sim_cases()) {
    auto const profile = find(one.standard, one.version, one.test);
    for(auto const &[level, passes] : {std::pair{one.pass_dbm, true}, std::pair{one.fail_dbm, false}}) {
      SCOPED_TRACE(std::string{one.standard} + ' ' + one.test + " spur at " + std::to_string(level));
      call("device.write",
           {{"changes", Json::array({Json::array({"tone.frequency", one.tone_hz}), Json::array({"tone.level", -40.0}),
                                     Json::array({"spur.frequency", one.spur_hz}), Json::array({"spur.level", level})})}},
           client);
      auto const answer = start(profile, filled(profile, one.inputs), one.from, one.to);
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
  Json const edge{{"carrier", 2482.5e6}, {"width", 2e6}};
  EXPECT_EQ(passed(s328, v22, 2483.49e6, edge), false); // the tone's filter shape ends above 2483.5 MHz
}

} // namespace
