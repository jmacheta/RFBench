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
       {{"/row/carrier/value", -10}, {"/row/noise/value", -96.99}}},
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
    auto const header = wait_frame_header(*manager, client, [&](nlohmann::json const &head) {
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

// One row per measurement, from measure.set to the frame header; the values are what the sim generates.
class SimMeasurements : public SimAnalyzer {
protected:
  void open(std::string const &address) {
    client = hello();
    device = open_device(client, address);
    ASSERT_FALSE(device.empty());
    written = 0;
    watch(client, device);
  }

  double number(std::string const &id) {
    return call("device.read", {{"ids", {id}}, {"refresh", true}}, client)["result"]["values"].value(id, std::numeric_limits<double>::quiet_NaN());
  }

  /** The `measure.measurement` of an average of ten sweeps. */
  nlohmann::json measured(std::string const &stream, nlohmann::json spec) {
    std::string const id = spec["id"];
    auto const answer =
        call("measure.set", {{"stream", stream}, {"traces", {{{"id", 1}, {"mode", "average"}}}}, {"measurement", measurement_of(std::move(spec))}});
    EXPECT_TRUE(answer.contains("result")) << answer.dump();
    // one frame of before the answer may still wait, and it could carry the same measurement
    EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
    auto const header = wait_frame_header(*manager, client, [&](nlohmann::json const &head) {
      return head["settings_sequence"] >= written && head.contains("measure") && head["measure"].contains("measurement") &&
             head["measure"]["measurement"]["id"] == id && head["measure"]["traces"][0].value("count", 0) >= 10;
    });
    EXPECT_TRUE(header.has_value()) << id;
    seen.insert(id);
    return by_id(header.has_value() ? (*header)["measure"]["measurement"] : nlohmann::json::object());
  }

  static double row(nlohmann::json const &result, std::string const &id, std::string const &key = "value") {
    return result.contains("row") && result["row"].contains(id) ? at(result["row"][id], key) : std::numeric_limits<double>::quiet_NaN();
  }

  static double at(nlohmann::json const &object, std::string const &key) { return object.value(key, std::numeric_limits<double>::quiet_NaN()); }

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
