// The shipped profiles of the standards. The tables here are typed from the standards, not from the JSON.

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

namespace {

using namespace server_test;
using Json = nlohmann::json;
namespace measure = rfbench::measure;

constexpr char const *s220 = "EN 300 220-2";
constexpr char const *s328 = "EN 300 328";
constexpr char const *sm329 = "ITU-R";
constexpr char const *v33 = "V3.3.1 (2025-03)";
constexpr char const *v32 = "V3.2.1 (2018-06)";
constexpr char const *v31 = "V3.1.1 (2017-02)";
constexpr char const *v22 = "V2.2.2 (2019-07)";
constexpr char const *v21 = "V2.1.1 (2016-11)";
constexpr char const *v13 = "SM.329-13 (2024-09)";
constexpr char const *s113 = "EN 300 113";
constexpr char const *s440 = "EN 300 440";
constexpr char const *s893 = "EN 301 893";
constexpr char const *s247 = "FCC 15.247";
constexpr char const *v113 = "V3.1.1 (2020-06)";
constexpr char const *v440 = "V2.2.1 (2018-07)";
constexpr char const *v893 = "V2.2.1 (2024-11)";
constexpr char const *v247 = "85 FR 18149 (2020-04)";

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
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the profile and what it is filled with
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

TEST_F(Profiles, TheyComeByStandardWithTheNewestVersionFirst) {
  std::vector<std::pair<std::string, std::string>> seen;
  for(Json const &one : shipped()) {
    std::pair<std::string, std::string> const here{one["standard"], one["version"]};
    if(seen.empty() || seen.back() != here) {
      seen.push_back(here);
    }
  }
  EXPECT_EQ(
      seen,
      (std::vector<std::pair<std::string, std::string>>{
          {s113, v113}, {s220, v33}, {s220, v32}, {s220, v31}, {s328, v22}, {s328, v21}, {s440, v440}, {s893, v893}, {s247, v247}, {sm329, v13}}));
  EXPECT_EQ(shipped().size(), 48U);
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

/** The strictest limit at hz of the sweep step that holds hz. */
std::optional<Level> level_at(Json const &profile, Json const &inputs, double at_hz, std::optional<double> reference = std::nullopt) {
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
    if(std::ranges::none_of(windows, [at_hz](auto const &one) { return at_hz >= one.from && at_hz <= one.to; })) {
      continue;
    }
    double const rbw = measure::edge_hz(*step.conditions.rbw, *values);
    std::optional<Level> out;
    for(auto const &one : measure::resolve_limits(*parsed, *values)) {
      auto const level = measure::level_of(one, reference, at_hz);
      if(level && (!out || *level < out->level)) {
        out = Level{.level = *level, .per = one.limit.bandwidth.value_or(rbw), .rbw = rbw, .detector = step.conditions.detector};
      }
    }
    return out;
  }
  return std::nullopt;
}

constexpr double centre_hz = 433.92e6;
constexpr double wide_hz = 50e3;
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
      {s220, v33, "Spurious, transmit", centre_hz, none},
      {s220, v33, "Spurious, transmit", centre_hz + 124e3, none},
      {s220, v33, "Spurious, transmit", centre_hz - 126e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", centre_hz + 199e3, -36, 1e3, 1e3},
      {s220, v33, "Spurious, transmit", centre_hz + 201e3, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", centre_hz - 499e3, -36, 10e3, 10e3},
      {s220, v33, "Spurious, transmit", centre_hz - 501e3, -36, 100e3, 100e3},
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
      {s220, v33, "Spurious, receive", centre_hz, -57, 100e3, 100e3},
      {s220, v33, "Spurious, receive", 999e6, -57, 100e3, 100e3},
      {s220, v32, "Spurious, receive", 1.001e9, -47, 1e6, 1e6},
      {s220, v31, "Spurious, receive", 100e6, -57, 100e3, 100e3},
      // Table 7: 0 dBm at 0.5 OCW to -36 dBm at 2.5 OCW
      {s220, v33, "Out of band", centre_hz + 24e3, none},
      {s220, v33, "Out of band", centre_hz + 25e3, 0, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", centre_hz + 75e3, -18, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", centre_hz - 75e3, -18, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", centre_hz + 125e3, -36, 1e3, 1e3, "rms"},
      {s220, v33, "Out of band", centre_hz + 126e3, none},
      {s220, v32, "Out of band", centre_hz - 50e3, -9, 1e3, 1e3, "rms"},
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
  constexpr double low_hz = 2400e6;
  constexpr double high_hz = 2483.5e6;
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
      {s328, v22, "Spurious, transmit", low_hz - 39e6, none},
      {s328, v22, "Spurious, transmit", low_hz - 41e6, -30, 1e6, 1e6},
      {s328, v22, "Spurious, transmit", high_hz + 39e6, none},
      {s328, v21, "Spurious, transmit", high_hz + 41e6, -30, 1e6, 1e6},
      {s328, v22, "Spurious, receive", 31e6, -57, 100e3, 100e3},
      {s328, v21, "Spurious, receive", 2.44e9, -47, 1e6, 1e6},
      // Figure 3: -10 dBm/MHz to 1 BW from the band, -20 to 2 BW
      {s328, v22, "Out of band", high_hz + 1e6, -10, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", high_hz + 19e6, -10, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", high_hz + 21e6, -20, 1e6, 100e3, "rms"},
      {s328, v21, "Out of band", low_hz - 39e6, -20, 1e6, 100e3, "rms"},
      {s328, v22, "Out of band", high_hz + 41e6, none},
      {s328, v22, "Out of band", 2.44e9, none},
      // SM.329 Table 2 and 3, bandwidths of section 4.1, spurious domain from 2.5 times the bandwidth
      {sm329, v13, "Category A", 100e3, -13, 1e3, 1e3, "rms"},
      {sm329, v13, "Category A", 10e6, -13, 10e3, 10e3, "rms"},
      {sm329, v13, "Category A", 500e6, -13, 100e3, 100e3, "rms"},
      {sm329, v13, "Category A", 17e9, -13, 1e6, 1e6, "rms"},
      {sm329, v13, "Category A", centre_hz + 124e3, none},
      {sm329, v13, "Category A", centre_hz + 126e3, -13, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, short range", 30.1e6, -36, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, short range", 50e6, -54, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, short range", 861.9e6, -54, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, short range", 862.1e6, -36, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, short range", 2e9, -30, 1e6, 1e6, "rms"},
      {sm329, v13, "Category B, land mobile", 100e6, -36, 100e3, 100e3, "rms"},
      {sm329, v13, "Category B, land mobile", 7e9, -30, 1e6, 1e6, "rms"},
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
    Json const inputs = filled(*found, {{"carrier", centre_hz},
                                        {"width", wlan ? 20e6 : wide_hz},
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

// The second batch: its own inputs, and for limits against the carrier its level.
struct Sample {
  char const *standard;
  char const *version;
  char const *test;
  Json inputs;
  std::optional<double> reference; // dBm
  double frequency;
  std::optional<double> level; // dBm; nullopt: nothing is swept there
  double per = 0;
  double rbw = 0;
  char const *detector = "peak";
};

std::vector<Sample> samples() {
  Json const none_given = Json::object();
  Json const wifi{{"carrier", 5500e6}, {"width", 20e6}};
  Json const srd{{"carrier", 2440e6}, {"width", 1e6}};
  Json const pmr{{"carrier", 150e6}, {"width", 12.5e3}};
  Json const only{{"carrier", 150e6}};
  Json const ism{{"carrier", 2440e6}, {"width", 2e6}};
  std::vector<Sample> out;
  auto const add = [&out](char const *standard, char const *version, char const *test, Json const &inputs, std::optional<double> reference,
                          std::initializer_list<std::tuple<double, std::optional<double>, double, double, char const *>> rows) {
    for(auto const &[frequency, level, per, rbw, detector] : rows) {
      out.push_back({standard, version, test, inputs, reference, frequency, level, per, rbw, detector});
    }
  };
  // EN 301 893 Table 3 and Table 4
  add(s893, v893, "Spurious, transmit", none_given, {},
      {{31e6, -36, 100e3, 100e3, "peak"},
       {87.6e6, -54, 100e3, 100e3, "peak"},
       {118.1e6, -36, 100e3, 100e3, "peak"},
       {174.1e6, -54, 100e3, 100e3, "peak"},
       {693.9e6, -54, 100e3, 100e3, "peak"},
       {694.1e6, -36, 100e3, 100e3, "peak"},
       {1.001e9, -30, 1e6, 1e6, "peak"},
       {5.149e9, -30, 1e6, 1e6, "peak"},
       {5.2e9, none, 0, 0, ""},
       {5.4e9, -30, 1e6, 1e6, "peak"},
       {5.6e9, none, 0, 0, ""},
       {25.9e9, -30, 1e6, 1e6, "peak"}});
  add(s893, v893, "Spurious, receive", none_given, {},
      {{999e6, -57, 100e3, 100e3, "peak"}, {1.001e9, -47, 1e6, 1e6, "peak"}, {5.2e9, -47, 1e6, 1e6, "peak"}});
  // Figure 1 about 5500 MHz, 20 MHz wide, 10 dBm/MHz: offsets from the carrier 10, 11, 20, 30, 180, 216 MHz; not below -30 dBm/MHz
  add(s893, v893, "Spectral mask, continuous", wifi, 10,
      {{5500e6, none, 0, 0, ""},
       {5510.5e6, 0, 1e6, 1e6, "rms"},
       {5511e6, -10, 1e6, 1e6, "rms"},
       {5515.5e6, -14, 1e6, 1e6, "rms"},
       {5520e6, -18, 1e6, 1e6, "rms"},
       {5480e6, -18, 1e6, 1e6, "rms"},
       {5525e6, -24, 1e6, 1e6, "rms"},
       {5540e6, -30, 1e6, 1e6, "rms"}});
  add(s893, v893, "Spectral mask, burst", wifi, 30,
      {{5530e6, -10, 1e6, 1e6, "rms"},
       {5670e6, -10, 1e6, 1e6, "rms"},
       {5690e6, -12, 1e6, 1e6, "rms"},
       {5715e6, -12, 1e6, 1e6, "rms"},
       {5718e6, -17, 1e6, 1e6, "rms"},
       {5300e6, -12, 1e6, 1e6, "rms"},
       {5360e6, none, 0, 0, ""}});
  // EN 300 440 Table 3: 4 nW = -54 dBm, 250 nW = -36 dBm, 1 uW = -30 dBm; spurious from 2.5 occupied bandwidths
  add(s440, v440, "Spurious, transmit", srd, {},
      {{26e6, -36, 100e3, 100e3, "peak"},
       {50e6, -54, 100e3, 100e3, "peak"},
       {87.6e6, -54, 100e3, 100e3, "peak"},
       {107.9e6, -54, 100e3, 100e3, "peak"},
       {108.1e6, -36, 100e3, 100e3, "peak"},
       {200e6, -54, 100e3, 100e3, "peak"},
       {861.9e6, -54, 100e3, 100e3, "peak"},
       {862.1e6, -36, 100e3, 100e3, "peak"},
       {1.5e9, -30, 1e6, 1e6, "peak"},
       {2437.6e6, none, 0, 0, ""},
       {2442.6e6, -30, 1e6, 1e6, "peak"},
       {39e9, -30, 1e6, 1e6, "peak"}});
  // 4.3.5.4: 2 nW = -57 dBm, 20 nW = -47 dBm
  add(s440, v440, "Spurious, receive", none_given, {}, {{26e6, -57, 100e3, 100e3, "peak"}, {2.44e9, -47, 1e6, 1e6, "peak"}});
  // EN 300 113 7.4.3: 60 dB under the carrier, need not be below -37 dBm; Table 3
  add(s113, v113, "Adjacent channel power, 12.5 kHz", only, 10,
      {{150e6 + 12.5e3, -37, 8500, 500, "rms"}, {150e6 - 25e3, -37, 8500, 500, "rms"}, {150e6 + 17e3, none, 0, 0, ""}});
  add(s113, v113, "Adjacent channel power, 20 kHz", only, 40,
      {{150e6 - 20e3, -20, 14e3, 500, "rms"}, {150e6 + 40e3, -20, 14e3, 500, "rms"}, {150e6 + 28e3, none, 0, 0, ""}});
  add(s113, v113, "Adjacent channel power, 25 kHz", only, 30,
      {{150e6 + 25e3, -30, 16e3, 500, "rms"}, {150e6 + 50e3, -30, 16e3, 500, "rms"}, {150e6 + 16e3, none, 0, 0, ""}});
  // Tables 4, 6a, 6b
  add(s113, v113, "Spurious, transmit", pmr, {},
      {{100e3, -36, 1e3, 1e3, "rms"},
       {10e6, -36, 10e3, 10e3, "rms"},
       {100e6, -36, 100e3, 100e3, "rms"},
       {150e6 + 31e3, none, 0, 0, ""},
       {150e6 + 32e3, -36, 1e3, 1e3, "rms"},
       {150e6 - 99e3, -36, 1e3, 1e3, "rms"},
       {150e6 + 101e3, -36, 10e3, 10e3, "rms"},
       {150e6 - 499e3, -36, 10e3, 10e3, "rms"},
       {150e6 + 501e3, -36, 100e3, 100e3, "rms"},
       {2e9, -30, 1e6, 1e6, "rms"},
       {12e9, -30, 1e6, 1e6, "rms"},
       {13e9, none, 0, 0, ""}});
  // Tables 13, 15
  add(s113, v113, "Spurious, receive", none_given, {},
      {{100e3, -57, 1e3, 1e3, "rms"}, {150e6, -57, 100e3, 100e3, "rms"}, {1.001e9, -47, 1e6, 1e6, "rms"}, {5e9, -47, 1e6, 1e6, "rms"}});
  // 15.247(d): 20 dB, with RMS power 30 dB under the highest 100 kHz in the band
  add(s247, v247, "Out of band, peak power", ism, 10,
      {{2399e6, -10, 100e3, 100e3, "peak"}, {2440e6, none, 0, 0, ""}, {2484e6, -10, 100e3, 100e3, "peak"}, {24e9, -10, 100e3, 100e3, "peak"}});
  add(s247, v247, "Out of band, RMS power", ism, 10, {{100e6, -20, 100e3, 100e3, "rms"}, {2484e6, -20, 100e3, 100e3, "rms"}});
  return out;
}

TEST_F(Profiles, TheLimitsOfTheSecondBatchAreThoseOfTheStandards) {
  for(Sample const &row : samples()) {
    SCOPED_TRACE(std::string{row.standard} + ' ' + row.test + " at " + std::to_string(row.frequency));
    auto const profile = find(row.standard, row.version, row.test);
    auto const got = level_at(profile, filled(profile, row.inputs), row.frequency, row.reference);
    ASSERT_EQ(got.has_value(), row.level.has_value()) << (got ? got->level : 0);
    if(got) {
      EXPECT_NEAR(got->level, *row.level, 1e-6);
      EXPECT_NEAR(got->per, row.per, 1e-6);
      EXPECT_NEAR(got->rbw, row.rbw, 1e-6);
      EXPECT_EQ(got->detector, row.detector);
    }
  }
}

// The settings the second batch's methods name: VBW over RBW, the trace and what the reference is read from.
TEST_F(Profiles, TheSettingsOfTheSecondBatchAreThoseOfTheMethods) {
  struct Method {
    char const *standard{};
    char const *test{};
    char const *step{};
    double rbw{};
    std::optional<double> vbw_ratio;
    char const *detector{};
    char const *trace_mode{};
    std::optional<double> sweep_time = std::nullopt;
  };
  for(Method const &row :
      {Method{.standard = s893,
              .test = "Spectral mask, continuous",
              .step = "reference",
              .rbw = 1e6,
              .vbw_ratio = 0.03,
              .detector = "rms",
              .trace_mode = "average"},
       Method{.standard = s893,
              .test = "Spectral mask, burst",
              .step = "reference",
              .rbw = 1e6,
              .vbw_ratio = 0.03,
              .detector = "rms",
              .trace_mode = "max_hold",
              .sweep_time = 60},
       Method{.standard = s893,
              .test = "Occupied bandwidth, sub-band 1",
              .step = "obw",
              .rbw = 100e3,
              .vbw_ratio = 3,
              .detector = "rms",
              .trace_mode = "max_hold",
              .sweep_time = 1},
       Method{.standard = s440, .test = "Occupied bandwidth", .step = "obw", .rbw = 20e3, .vbw_ratio = 3, .detector = "rms", .trace_mode = "average"},
       Method{.standard = s113,
              .test = "Adjacent channel power, 25 kHz",
              .step = "adjacent",
              .rbw = 500,
              .vbw_ratio = 10,
              .detector = "rms",
              .trace_mode = "average"},
       Method{.standard = s113,
              .test = "Adjacent channel power, 25 kHz",
              .step = "carrier",
              .rbw = 500,
              .vbw_ratio = 10,
              .detector = "rms",
              .trace_mode = "average"},
       Method{.standard = s247,
              .test = "Out of band, peak power",
              .step = "reference",
              .rbw = 100e3,
              .vbw_ratio = std::nullopt,
              .detector = "peak",
              .trace_mode = "max_hold"},
       Method{.standard = s247,
              .test = "Out of band, RMS power",
              .step = "outside",
              .rbw = 100e3,
              .vbw_ratio = std::nullopt,
              .detector = "rms",
              .trace_mode = "average"}}) {
    SCOPED_TRACE(std::string{row.standard} + ' ' + row.test + ' ' + row.step);
    auto const all = shipped();
    auto const found = std::ranges::find_if(all, [&](Json const &one) { return one["standard"] == row.standard && one["test"] == row.test; });
    ASSERT_NE(found, all.end());
    Json const inputs = filled(*found, {{"carrier", 1e9}, {"width", 1e6}, {"band_start", 990e6}, {"band_stop", 1010e6}});
    auto const parsed = measure::parse_profile(*found, inputs);
    auto const step = std::ranges::find(parsed.value().steps, std::string{row.step}, &measure::ProfileStep::id);
    ASSERT_NE(step, parsed->steps.end());
    EXPECT_EQ(measure::edge_hz(step->conditions.rbw.value(), {.width = 1e6}), row.rbw);
    EXPECT_EQ(step->conditions.vbw_ratio, row.vbw_ratio);
    EXPECT_EQ(step->conditions.detector, row.detector);
    EXPECT_EQ(step->conditions.trace_mode, row.trace_mode);
    EXPECT_EQ(step->conditions.sweep_time, row.sweep_time);
    EXPECT_EQ(step->highest, std::string_view{row.step} == "reference");
  }
}

// Carrier and width count the edges: 868.3 MHz and 200 kHz give p = 500 kHz, n = 800 kHz, m = 2 MHz.
TEST_F(Profiles, EdgesInWidthsFollowAnotherCarrierAndWidth) {
  auto const spurious = find(s220, v33, "Spurious, transmit");
  Json const inputs{{"carrier", 868.3e6}, {"width", 200e3}};
  auto const near = [&](double offset) { return level_at(spurious, inputs, 868.3e6 + offset); };
  EXPECT_FALSE(near(499e3).has_value());
  EXPECT_EQ(near(501e3).value_or(Level{}).rbw, 1e3);
  EXPECT_EQ(near(-799e3).value_or(Level{}).rbw, 1e3);
  EXPECT_EQ(near(801e3).value_or(Level{}).rbw, 10e3);
  EXPECT_EQ(near(-1999e3).value_or(Level{}).rbw, 10e3);
  EXPECT_EQ(near(2001e3).value_or(Level{}).rbw, 100e3);
  auto const mask = find(s220, v33, "Out of band");
  auto const oob = level_at(mask, {{"carrier", 868.3e6}, {"width", 200e3}, {"trace", "average"}}, 868.3e6 + 300e3);
  EXPECT_NEAR(oob.value_or(Level{}).level, -18, 1e-6);
}

// Table 8 (V3.3.1) and part 1 Table 26, normal conditions: 0.7 OCW about +-OCW and +-2 OCW, RBW 100 Hz.
TEST_F(Profiles, TheAdjacentChannelLimitsAreThoseOfTheStandards) {
  struct Channels {
    char const *version{};
    char const *test{};
    double width{};
    double adjacent{};
    double alternate{};
    char const *detector = "rms";
  };
  for(Channels const &row :
      {Channels{.version = v33, .test = "Adjacent channel power", .width = 12.5e3, .adjacent = -15, .alternate = -20},
       Channels{.version = v32, .test = "Adjacent channel power, OCW below 20 kHz", .width = 12.5e3, .adjacent = -20, .alternate = -20},
       Channels{.version = v31, .test = "Adjacent channel power, OCW below 20 kHz", .width = 6.25e3, .adjacent = -20, .alternate = -20},
       Channels{.version = v32, .test = "Adjacent channel power, OCW 20 to 25 kHz", .width = 25e3, .adjacent = -37, .alternate = -40},
       Channels{.version = v31, .test = "Adjacent channel power, OCW 20 to 25 kHz", .width = 20e3, .adjacent = -37, .alternate = -40}}) {
    SCOPED_TRACE(std::string{row.version} + ' ' + row.test);
    auto const profile = find(s220, row.version, row.test);
    Json const inputs = filled(profile, {{"carrier", centre_hz}, {"width", row.width}});
    for(auto const &[offset, level] :
        {std::pair{1.0, row.adjacent}, std::pair{-1.0, row.adjacent}, std::pair{2.0, row.alternate}, std::pair{-2.0, row.alternate}}) {
      auto const got = level_at(profile, inputs, centre_hz + (offset * row.width));
      ASSERT_TRUE(got.has_value());
      EXPECT_EQ(got->level, level);
      EXPECT_NEAR(got->per, 0.7 * row.width, 1e-9);
      EXPECT_EQ(got->rbw, 100);
      EXPECT_EQ(got->detector, row.detector);
    }
    EXPECT_FALSE(level_at(profile, inputs, centre_hz + (1.5 * row.width)).has_value());
  }
}

// Table 36 and EN 300 328 5.4.7.2.1: 99 %, RMS, max hold, VBW 3 RBW, a span of 2 widths.
TEST_F(Profiles, TheOccupiedBandwidthIsMeasuredAsTheStandardsAsk) {
  for(Json const &one : shipped()) {
    if(one["test"] != "Occupied bandwidth" || (one["standard"] != s220 && one["standard"] != s328)) {
      continue;
    }
    SCOPED_TRACE(one["id"].get<std::string>());
    bool const wlan = one["standard"] == s328;
    for(auto const &[width, rbw] : {std::pair{4e3, 100.0}, std::pair{200e3, 4e3}}) {
      Json const inputs = filled(one, {{"carrier", centre_hz}, {"width", width}});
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
  Json inputs = nullptr; // nullptr: those of the first batch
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
  for(auto const &[from, upto] : all) {
    if(!out.empty() && from <= out.back().second + 1e-3) {
      out.back().second = std::max(out.back().second, upto);
    } else {
      out.emplace_back(from, upto);
    }
  }
  return out;
}

TEST_F(Profiles, EveryTestSweepsItsRangeWithoutAHoleAndLeavesOutTheExcludedPart) {
  constexpr double narrow = 12.5e3;
  constexpr double low_hz = 2400e6;
  constexpr double high_hz = 2483.5e6;
  auto const spurious = [](double top, double edge) {
    return std::vector<std::pair<double, double>>{{9e3, centre_hz - edge}, {centre_hz + edge, top}};
  };
  auto const both = [](double from, double upto) {
    return std::vector<std::pair<double, double>>{{centre_hz - upto, centre_hz - from}, {centre_hz + from, centre_hz + upto}};
  };
  auto const acp = std::vector<std::pair<double, double>>{{centre_hz - (2.35 * narrow), centre_hz - (1.65 * narrow)},
                                                          {centre_hz - (1.35 * narrow), centre_hz - (0.65 * narrow)},
                                                          {centre_hz + (0.65 * narrow), centre_hz + (1.35 * narrow)},
                                                          {centre_hz + (1.65 * narrow), centre_hz + (2.35 * narrow)}};
  auto const edge = [](double reach) { return std::vector<std::pair<double, double>>{{fbl - reach, fbl}, {fbh, fbh + reach}}; };
  std::vector<Ranges> rows;
  for(auto const *version : {v33, v32, v31}) {
    rows.push_back({s220, version, "Spurious, transmit", spurious(6e9, 2.5 * wide_hz)});
    rows.push_back({s220, version, "Spurious, receive", {{9e3, 6e9}}});
    rows.push_back({s220, version, "Out of band", both(0.5 * wide_hz, 2.5 * wide_hz)});
    rows.push_back({s220, version, "Band edge", edge(version == v33 ? 400e3 : 500e3)});
    rows.push_back({s220, version, "Occupied bandwidth", {{centre_hz - wide_hz, centre_hz + wide_hz}}});
  }
  rows.push_back({s220, v33, "Adjacent channel power", acp});
  for(auto const *version : {v32, v31}) {
    rows.push_back({s220, version, "Adjacent channel power, OCW below 20 kHz", acp});
  }
  for(auto const *version : {v22, v21}) {
    rows.push_back({s328, version, "Spurious, transmit", {{30e6, low_hz - 40e6}, {high_hz + 40e6, 12.75e9}}});
    rows.push_back({s328, version, "Spurious, receive", {{30e6, 12.75e9}}});
    rows.push_back({s328, version, "Out of band", {{low_hz - 40e6, low_hz}, {high_hz, high_hz + 40e6}}});
    rows.push_back({s328, version, "Occupied bandwidth", {{centre_hz - 20e6, centre_hz + 20e6}}});
  }
  rows.push_back({sm329, v13, "Category A", spurious(18e9, 2.5 * wide_hz)});
  rows.push_back({sm329, v13, "Category B, short range", spurious(18e9, 2.5 * wide_hz)});
  rows.push_back({sm329, v13, "Category B, land mobile", spurious(18e9, 2.5 * wide_hz)});
  Json const radio{{"carrier", centre_hz}, {"width", wide_hz}};
  Json const wifi{{"carrier", 5500e6}, {"width", 20e6}};
  auto const spread = [](double width) { return Json{{"carrier", centre_hz}, {"width", width}, {"band_start", 430e6}, {"band_stop", 440e6}}; };
  Json const ism{{"carrier", 2440e6}, {"width", 2e6}, {"band_start", low_hz}, {"band_stop", high_hz}};
  rows.push_back({s893, v893, "Spurious, transmit", {{30e6, 5150e6}, {5350e6, 5470e6}, {5725e6, 26e9}}, Json::object()});
  rows.push_back({s893, v893, "Spurious, receive", {{30e6, 26e9}}, Json::object()});
  for(auto const *test : {"Spectral mask, continuous", "Spectral mask, burst"}) {
    rows.push_back({s893, v893, test, {{5150e6, 5350e6}, {5470e6, 5725e6}}, wifi});
  }
  for(auto const *test : {"Occupied bandwidth, sub-band 1", "Occupied bandwidth, sub-bands 2 and 3"}) {
    rows.push_back({s893, v893, test, {{5480e6, 5520e6}}, wifi});
  }
  rows.push_back({s440, v440, "Spurious, transmit", spurious(40e9, 2.5 * wide_hz), radio});
  rows.back().swept.front().first = 25e6;
  rows.push_back({s440, v440, "Spurious, receive", {{25e6, 40e9}}, Json::object()});
  rows.push_back({s440, v440, "Occupied bandwidth", {{centre_hz - wide_hz, centre_hz + wide_hz}}, spread(wide_hz)});
  for(auto const &[test, near, far, per] :
      {std::tuple{"Adjacent channel power, 12.5 kHz", 8250.0, 20750.0, 8500.0}, std::tuple{"Adjacent channel power, 20 kHz", 13e3, 33e3, 14e3},
       std::tuple{"Adjacent channel power, 25 kHz", 17e3, 42e3, 16e3}}) {
    rows.push_back({s113,
                    v113,
                    test,
                    {{centre_hz - far - per, centre_hz - far},
                     {centre_hz - near - per, centre_hz - near},
                     {centre_hz + near, centre_hz + near + per},
                     {centre_hz + far, centre_hz + far + per}},
                    Json{{"carrier", centre_hz}}});
  }
  rows.push_back({s113, v113, "Spurious, transmit", spurious(12.75e9, 2.5 * narrow), Json{{"carrier", centre_hz}, {"width", narrow}}});
  rows.push_back({s113, v113, "Spurious, receive", {{9e3, 12.75e9}}, Json::object()});
  for(auto const *test : {"Out of band, peak power", "Out of band, RMS power"}) {
    rows.push_back({s247, v247, test, {{0, low_hz}, {high_hz, high_hz + 25e9}}, ism});
  }
  for(Ranges const &row : rows) {
    SCOPED_TRACE(std::string{row.standard} + ' ' + row.version + ' ' + row.test);
    auto const profile = find(row.standard, row.version, row.test);
    bool const wlan = std::string_view{row.standard} == s328;
    bool const adjacent = std::string_view{row.test}.starts_with("Adjacent");
    double const unit_width = adjacent ? narrow : wide_hz;
    double const width = wlan ? 20e6 : unit_width;
    Json const first{
        {"carrier", centre_hz}, {"width", width}, {"band_start", wlan ? low_hz : fbl}, {"band_stop", wlan ? high_hz : fbh}, {"trace", "average"}};
    auto const got = swept(profile, filled(profile, row.inputs.is_null() ? first : row.inputs));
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
