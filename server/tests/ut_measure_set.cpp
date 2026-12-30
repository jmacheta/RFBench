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

TEST_F(Server, MeasureSetRefusesSettingsThatBreakARule) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const points = nlohmann::json::array({nlohmann::json{{"x", 0}, {"y", 0}}, nlohmann::json{{"x", 1}, {"y", 0}}});
  nlohmann::json const bands = nlohmann::json::array({nlohmann::json{{"f1", 0}, {"f2", 1}, {"max", 1}}});
  nlohmann::json const bad_limit = nlohmann::json{{"id", "L1"}, {"kind", "upper"}, {"format", "sometimes"}, {"unit", "dB"}, {"points", points}};
  nlohmann::json const bad_ripple = nlohmann::json{{"id", "R1"}, {"format", "sometimes"}, {"bands", bands}};
  std::vector<nlohmann::json> const refused{
      {{"device", device}, {"stream", "nope"}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "sometimes"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 1}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "ndb"}, {"of", "m0"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"track", "no"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"excursion", -1.0}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"math", "M1"}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"offset", 201.0}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"smoothing", 101.0}}})}},
      {{"device", device}, {"stream", "spectrum"}, {"delay_aperture", 0}},
      {{"device", device}, {"stream", "spectrum"}, {"delay_aperture", 4.0}, {"delay_aperture_unit", "points"}},
      {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({bad_limit})}},
      {{"device", device}, {"stream", "spectrum"}, {"ripple", nlohmann::json::array({bad_ripple})}},
  };
  int id = 60;
  for(auto const &params : refused) {
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
  }
  manager->request(client, request(++id, "measure.set", {{"device", "d99"}, {"stream", "spectrum"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "no_such_device");
}

TEST_F(Server, TransducersAreNotOfferedOnAnSParameterStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client, request(300, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"transducers", nlohmann::json::array({loss_params()})}}));
  auto const refused = wait_answer(*manager, client, 300);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["message"], "transducers do not apply to an S-parameter stream");
}

TEST_F(Server, FixturesAreNotOfferedOnASpectrumStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string const why = "port extension and fixtures apply only to an S-parameter stream";
  manager->request(client, request(800, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"port_extension", {{"on", true}}}}));
  auto const set = wait_answer(*manager, client, 800);
  ASSERT_TRUE(set.has_value());
  EXPECT_EQ((*set)["error"]["message"], why);
  manager->request(client, request(801, "measure.fixture.import",
                                   {{"device", device}, {"stream", "spectrum"}, {"port", 1}, {"name", "a"}, {"file", file_json("")}}));
  auto const imported = wait_answer(*manager, client, 801);
  ASSERT_TRUE(imported.has_value());
  EXPECT_EQ((*imported)["error"]["message"], why);
}

TEST_F(Server, ASettingsFieldOfTheWrongTypeIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(90, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"stop_on_fail", "yes"}}));
  auto const answer = wait_answer(*manager, client, 90);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "stop_on_fail is not a boolean");
}

TEST_F(Server, TwoClientsKeepTheirOwnLayer2Settings) {
  ClientId const first = hello();
  ClientId const second = hello();
  ClientId const plain = hello();
  std::string const device = open_device(first, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  for(ClientId const &client : {first, second, plain}) {
    watch(client, device);
  }
  manager->request(first,
                   request(70, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "max_hold"}}})}}));
  ASSERT_TRUE(wait_answer(*manager, first, 70).has_value());
  manager->request(second,
                   request(71, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "min_hold"}}})}}));
  ASSERT_TRUE(wait_answer(*manager, second, 71).has_value());
  auto const held = [](std::string const &mode) {
    return [mode](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"]["traces"][0]["mode"] == mode && head["measure"]["traces"][0]["count"].get<int>() >= 3;
    };
  };
  EXPECT_TRUE(wait_frame_header(*manager, first, held("max_hold")).has_value());
  EXPECT_TRUE(wait_frame_header(*manager, second, held("min_hold")).has_value());
  EXPECT_TRUE(wait_frame_header(*manager, plain, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
  EXPECT_TRUE(counts_anew_after_a_reset(*manager, first, device));
  auto const kept = wait_frame_header(*manager, second, [](nlohmann::json const &head) { return head.contains("measure"); });
  ASSERT_TRUE(kept.has_value());
  EXPECT_GE((*kept)["measure"]["traces"][0]["count"].get<int>(), 3);

  manager->request(second, request(73, "device.unwatch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, second, 73).has_value());
  watch(second, device);
  EXPECT_TRUE(wait_frame_header(*manager, second, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
}

TEST_F(Server, MeasureMathReplacesTheChannelsAndAMarkerCanSitOnAMemory) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(90, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 90).has_value());
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"memory", 1}}});
  manager->request(
      client,
      request(
          91, "measure.set",
          {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"math", "-T1M1"}}})}, {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 91);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["result"]["markers"][0]["memory"], 1) << answer->dump();
  auto const header =
      wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && !head["measure"]["markers"].empty(); });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_FALSE(measure["traces"][0].contains("math_reason"));
  EXPECT_EQ((*header)["channels"][0]["unit"], "dB");
  EXPECT_EQ(measure["markers"][0]["memory"], 1);
  EXPECT_TRUE(measure["markers"][0]["found"].get<bool>());
}

TEST_F(Server, MeasureSetRefusesTracesSettings) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto traces = [&device](nlohmann::json entries) {
    return nlohmann::json{{"device", device}, {"stream", "spectrum"}, {"traces", std::move(entries)}};
  };
  auto markers = [&device](nlohmann::json entries) {
    return nlohmann::json{{"device", device}, {"stream", "spectrum"}, {"markers", std::move(entries)}};
  };
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {traces("nope"), "traces is not an array"},
      {traces(nlohmann::json::array({{{"id", 0}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 13}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", "x"}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({nlohmann::json::object()})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 1}}, {{"id", 1}}})), "a trace id is not within 1-12 or used twice"},
      {traces(nlohmann::json::array({{{"id", 1}, {"source", "trace[9]"}}})), "trace 1: source is not a channel of the stream"},
      {traces(nlohmann::json::array({{{"id", 1}, {"mode", "sometimes"}}})),
       "trace 1: mode is not clear_write, average, max_hold, min_hold, view or blank"},
      {traces(nlohmann::json::array({{{"id", 1}, {"count", 1}}})), "trace 1: count is not within 2-10000"},
      {traces(nlohmann::json::array({{{"id", 1}, {"count", 2.5}}})), "trace 1: count is not a number"},
      {markers(nlohmann::json::array({nlohmann::json::array({1, 2})})), "a marker must be an object with the marker fields"},
      {markers(nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"trace_no", 13}}})), "marker m1: trace_no is not within 1-12"},
      {markers(nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"trace_no", "x"}}})), "marker m1: trace_no is not a number"},
  };
  int id = 100;
  for(auto const &[params, message] : refused) {
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, MeasureSetParsesTraceMathAndAnswersTheEffectiveTraces) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array(
      {{{"id", 1}, {"mode", "average"}, {"count", 4}}, {{"id", 2}, {"source", "trace[1]"}, {"mode", "average"}, {"count", 4}, {"math", "-T1"}}});
  manager->request(client, request(140, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  auto const answer = wait_answer(*manager, client, 140);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const header = wait_frame_header(*manager, client,
                                        [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"].size() == 2; });
  ASSERT_TRUE(header.has_value());
  auto const &entries = (*header)["measure"]["traces"];
  EXPECT_EQ(entries[1]["id"], 2);
  EXPECT_EQ(entries[1]["mode"], "average");
}

TEST_F(Server, MeasureSetRefusesTraceMathThatNamesItsOwnTrace) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(
      client,
      request(141, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"math", "-T1"}}})}}));
  auto const answer = wait_answer(*manager, client, 141);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "trace 1: the math names its own trace");
}

TEST_F(Server, MeasureSetParsesAMarkerSwitchedOffAndAnswersItDisabled) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}, {"enabled", false}}, {{"id", "m2"}, {"kind", "peak"}}});
  manager->request(client, request(143, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 143);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &effective = (*answer)["result"]["markers"];
  ASSERT_EQ(effective.size(), 2U);
  EXPECT_EQ(effective[0]["id"], "m1");
  EXPECT_FALSE(effective[0]["enabled"].get<bool>());
  EXPECT_TRUE(effective[1]["enabled"].get<bool>());
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["markers"].size() == 1; });
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ((*header)["measure"]["markers"][0]["id"], "m2");
}

TEST_F(Server, MeasureSetRefusesAnUnknownMarkerKind) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client,
                   request(3, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"markers", nlohmann::json::array({{{"id", "m1"}, {"kind", "bogus"}}})}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "marker m1: kind is not x, peak, min, next_peak, peak_left, peak_right, ndb or noise");
}

TEST_F(Server, MeasureSetRefusesAMarkersListAndAnExcursionOfTheWrongType) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(3, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", "m1"}}));
  auto const markers = wait_answer(*manager, client, 3);
  ASSERT_TRUE(markers.has_value());
  ASSERT_TRUE(markers->contains("error")) << markers->dump();
  EXPECT_EQ((*markers)["error"]["message"], "markers is not an array");
  manager->request(client, request(4, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"excursion", "big"}}));
  auto const excursion = wait_answer(*manager, client, 4);
  ASSERT_TRUE(excursion.has_value());
  ASSERT_TRUE(excursion->contains("error")) << excursion->dump();
  EXPECT_EQ((*excursion)["error"]["message"], "excursion is not a number");
}

TEST_F(Server, ASecondMeasureSetReplacesTheSettingsOfTheSameStream) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client,
      request(130, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 4}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 130).has_value());
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["traces"][0]["average_count"] == 4;
              }).has_value());

  manager->request(
      client,
      request(131, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 2}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 131).has_value());
  EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["traces"][0]["average_count"] == 2;
              }).has_value());
}

TEST_F(Server, EveryMeasureMethodWithABadStreamIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // measure.set: see MeasureSetRefusesSettingsThatBreakARule.
  int id = 1;
  for(char const *const method : {"measure.reset", "measure.store", "measure.clear", "measure.save", "measure.load"}) {
    manager->request(client, request(++id, method, {{"device", device}, {"stream", "nope"}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << method;
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << method;
    EXPECT_EQ((*answer)["error"]["message"], "stream names no trace stream of " + device) << method;
  }
}

TEST_F(Server, MeasureSetRefusesMeasurementErrors) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const with = [](nlohmann::json measurement) { return nlohmann::json{{"measurement", std::move(measurement)}}; };
  std::string const no_id = "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, phase_noise, noise_figure, sem, spurious, "
                            "filter, compression, cable_loss, burst, gate or am";
  auto const flat_of = [&with](nlohmann::json flat) { return with(measurement_of(std::move(flat))); };
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {with(5), "measurement is not {id, fields}"},
      {flat_of({{"id", "noise_temperature"}}), no_id},
      {with({{"id", "obw"}, {"percent", 99}}), "measurement: unknown field percent"},
      {with({{"id", "obw"}, {"fields", 5}}), "measurement: fields is not an object"},
      {flat_of({{"id", "obw"}, {"start", 0}}), "measurement: unknown field start"},
      {flat_of({{"id", "channel_power"}, {"start", "x"}, {"stop", 1}}), "measurement: start is not a number"},
      {flat_of({{"id", "channel_power"}, {"start", 2}, {"stop", 1}}), "measurement: the channel's start is above its stop"},
      {flat_of({{"id", "channel_power"}, {"start", std::numeric_limits<double>::infinity()}, {"stop", 0}}), "measurement: start is not a number"},
      {flat_of({{"id", "channel_power"}, {"start", 0}, {"stop", std::numeric_limits<double>::infinity()}}), "measurement: stop is not a number"},
      {flat_of({{"id", "aclr"}, {"adjacent", 5}}), "measurement: adjacent is not an array"},
      {flat_of({{"id", "aclr"}}), "measurement: adjacent needs 1 to 4 rows"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", "x"}, {"bandwidth", 1}}})}}),
       "measurement: adjacent 1: offset is not a number"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}}})}}), "measurement: adjacent 1: bandwidth is missing"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}, {"bandwidth", 0}}})}}),
       "measurement: adjacent 1: bandwidth is not above 0"},
      {flat_of({{"id", "aclr"}, {"adjacent", nlohmann::json::array({{{"offset", 1}, {"bandwidth", 1}, {"unit", "W"}}})}}),
       "measurement: adjacent 1: unit is not dBc or abs"},
      {flat_of({{"id", "obw"}, {"mode", "x"}}), "measurement: mode is not percent or db_down"},
      {flat_of({{"id", "obw"}, {"percent", 101}}), "measurement: percent is not within 0-100"},
      {flat_of({{"id", "obw"}, {"mode", "db_down"}, {"db_down", 0}}), "measurement: db_down is not above 0"},
      {flat_of({{"id", "compression"}, {"drop", 0}}), "measurement: drop is not above 0"},
      {flat_of({{"id", "noise_figure"}, {"receiver_nf", -1}}), "measurement: receiver_nf is not a number of at least 0"},
      {flat_of({{"id", "cnr"}, {"noise_bandwidth", 0}}), "measurement: noise_bandwidth is not above 0"},
      {flat_of({{"id", "cnr"}, {"stop", 10}, {"noise_offset", 0}, {"noise_bandwidth", 4}}), "measurement: the noise band overlaps the carrier"},
      {flat_of({{"id", "harmonics"}, {"count", 1}}), "measurement: count is not within 2-10"},
      {flat_of({{"id", "harmonics"}, {"count", 1.5}}), "measurement: count is not within 2-10"},
      {flat_of({{"id", "harmonics"}, {"window", -1}}), "measurement: window is not a number of at least 0"},
      {flat_of({{"id", "toi"}, {"tone1", 100}}), "measurement: toi needs both tones or none"},
      {flat_of({{"id", "phase_noise"}, {"offsets", 5}}), "measurement: offsets is not an array"},
      {flat_of({{"id", "phase_noise"}, {"offsets", nlohmann::json::array({{{"offset", 1e3}, {"limit", "-80"}}})}}),
       "measurement: offsets 1: limit is not a number"},
      {flat_of({{"id", "phase_noise"}, {"sides", 5}}), "measurement: sides is not both or better"},
      {flat_of({{"id", "sem"}, {"segments", {5}}}), "measurement: segments 1: is not an object"},
      {flat_of({{"id", "sem"}, {"segments", nlohmann::json::array({{{"start", 1}, {"stop", 2}}})}}), "measurement: segments 1: level is missing"},
      {flat_of({{"id", "sem"}, {"segments", nlohmann::json::array({{{"start", 2}, {"stop", 1}, {"level", 0}}})}}),
       "measurement: segments 1: start is not below stop"},
      {flat_of({{"id", "spurious"}, {"ranges", 5}}), "measurement: ranges is not an array"},
      {flat_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({{{"start", 1}, {"stop", 2}, {"level", 0}, {"side", "upper"}}})}}),
       "measurement: ranges 1: a side needs a distance from the carrier"},
      {flat_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({{{"start", 1}, {"stop", 2}, {"level", 0}, {"from", "width"}}})}}),
       "measurement: ranges 1: channel widths need the channel width"},
      {flat_of({{"id", "peak_table"}, {"peaks", 0}}), "measurement: peaks is not within 1-100"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, MeasureSetRefusesTimeDomainErrors) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const with = [](nlohmann::json time_domain) { return nlohmann::json{{"time_domain", std::move(time_domain)}}; };
  // The non-finite refusals are not reachable: JSON has no NaN or infinity.
  std::vector<std::pair<nlohmann::json, std::string>> const refused{
      {with(5), "time_domain is not an object"},
      {with(nlohmann::json{{"mode", 5}}), "time_domain mode or window is not a string"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", "x"}}),
       "time_domain kaiser_beta, velocity_factor or dtf_threshold is not a number"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"start", "x"}}), "time_domain start or stop is not a number"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 1.5}}), "time_domain points is not a number"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 1}}), "time_domain points is not within 2-10001"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"points", 10002}}), "time_domain points is not within 2-10001"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"gate", 5}}), "time_domain gate is not an object"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"gate", nlohmann::json{{"on", true}, {"start", "x"}}}}),
       "a time_domain gate must be an object with the gate fields"},
      {with(nlohmann::json{{"mode", "nope"}}), "time_domain mode is not off, lowpass_impulse, lowpass_step or bandpass"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"window", "nope"}}), "time_domain window is not rect, hamming, hann or kaiser"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"kaiser_beta", -1}}), "time_domain kaiser_beta is not a number of at least 0"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", 0}}), "time_domain velocity_factor is not above 0 and at most 1"},
      {with(nlohmann::json{{"mode", "bandpass"}, {"velocity_factor", 1.5}}), "time_domain velocity_factor is not above 0 and at most 1"},
      {with(nlohmann::json{{"mode", "bandpass"},
                           {"gate", nlohmann::json{{"on", true}, {"start", 0}, {"stop", 1}, {"shape", "nope"}, {"type", "bandpass"}}}}),
       "time_domain gate shape is not rect, normal or wide"},
      {with(nlohmann::json{{"mode", "bandpass"},
                           {"gate", nlohmann::json{{"on", true}, {"start", 0}, {"stop", 1}, {"shape", "rect"}, {"type", "nope"}}}}),
       "time_domain gate type is not bandpass or notch"},
  };
  int id = 1;
  for(auto const &[extra, message] : refused) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}};
    for(auto const &[key, value] : extra.items()) {
      params[key] = value;
    }
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << params.dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << params.dump();
    EXPECT_EQ((*answer)["error"]["message"], message) << params.dump();
  }
}

TEST_F(Server, MeasureSetNamesTheRuleASettingBreaks) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string bands = R"({"f1":0,"f2":1,"max":1})";
  for(int band = 1; band < 65; ++band) {
    bands += R"(,{"f1":0,"f2":1,"max":1})";
  }
  std::vector<std::pair<std::string, std::string>> const refused{
      {R"({"markers":[{"id":"m1","kind":"x"}]})", "marker m1: an x or noise marker needs x"},
      {R"({"markers":[{"id":"m1","kind":"peak","memory":"yes"}]})", "marker m1: memory is not a number"},
      {R"({"markers":[{"id":"m1","kind":"next_peak","of":"m0"}]})", "marker m1: of names no earlier marker"},
      {R"({"markers":[{"id":"m1","kind":"peak"},{"id":"m2","kind":"ndb","of":"m1","db":0}]})", "marker m2: db is not a number above 0"},
      {R"({"delay_aperture":2,"delay_aperture_unit":"MHz"})", "delay_aperture_unit is not pts or hz"},
      {R"({"ripple":[{"id":"R1","bands":[)" + bands + "]}]}", "ripple R1: a table holds more than 64 bands"},
      {R"({"transducers":{}})", "transducers is not an array"},
  };
  int id = 600;
  for(auto const &[settings, why] : refused) {
    nlohmann::json params = nlohmann::json::parse(settings);
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, "measure.set", params));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("error")) << settings.substr(0, 200);
    EXPECT_EQ((*answer)["error"]["message"], why) << settings.substr(0, 200);
  }
}

TEST_F(Server, MeasureSetTakesTheValuesAtItsLimitsAndKeepsWhatAMarkerAndAFixtureSay) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    return this->call(method, std::move(params), client);
  };
  std::vector<nlohmann::json> const accepted{
      {{"measurement", {{"id", "harmonics"}, {"fields", {{"count", 2}}}}}},
      {{"measurement", {{"id", "harmonics"}, {"fields", {{"count", 10}}}}}},
      {{"measurement", {{"id", "peak_table"}, {"fields", {{"peaks", 1}}}}}},
      {{"measurement", {{"id", "peak_table"}, {"fields", {{"peaks", 100}}}}}},
      {{"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 2}}})}},
      {{"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 10000}}})}},
      {{"traces", nlohmann::json::array({{{"id", 12}, {"mode", "max_hold"}}})}},
  };
  for(auto const &params : accepted) {
    EXPECT_TRUE(ask("measure.set", params).contains("result")) << params.dump();
  }

  nlohmann::json const sent = nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}, {"x", 100e6}, {"trace_no", 2}},
                                                     {{"id", "m2"}, {"kind", "noise"}, {"x", 101e6}},
                                                     {{"id", "m3"}, {"kind", "peak"}},
                                                     {{"id", "m4"}, {"kind", "ndb"}, {"of", "m3"}, {"db", 6.0}}});
  auto const set = ask("measure.set", {{"markers", sent}, {"traces", nlohmann::json::array({{{"id", 1}}, {{"id", 2}}})}});
  ASSERT_TRUE(set.contains("result")) << set.dump();
  auto const &markers = set["result"]["markers"];
  EXPECT_EQ(markers[0]["x"], 100e6);
  EXPECT_EQ(markers[0]["trace_no"], 2);
  EXPECT_EQ(markers[1]["x"], 101e6);
  EXPECT_FALSE(markers[1].contains("trace_no"));
  EXPECT_FALSE(markers[2].contains("x"));
  EXPECT_FALSE(markers[2].contains("db"));
  EXPECT_EQ(markers[3]["db"], 6.0);
  EXPECT_FALSE(markers[3].contains("x"));

  auto const imported = ask("measure.ripple.import", {{"file", file_json("# trace=12 format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["ripple"][0]["trace_no"], 12);
  for(char const *trace : {"0", "13"}) {
    auto const refused =
        ask("measure.ripple.import", {{"file", file_json(std::string{"# trace="} + trace + " format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}});
    EXPECT_EQ(refused["error"]["message"], "ripple R2: trace_no is not within 1-12") << trace;
  }
}

} // namespace
