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

TEST_F(Server, MeasureSetSendsTheClientProcessedFramesWithItsMarkerReadouts) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "peak"}},
                                                        {{"id", "m2"}, {"kind", "next_peak"}, {"of", "m1"}, {"reference", "m1"}},
                                                        {{"id", "m3"}, {"kind", "ndb"}, {"of", "m1"}, {"db", 3.0}},
                                                        {{"id", "m4"}, {"kind", "peak"}, {"track", false}}});
  manager->request(client, request(50, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 4}}})},
                                    {"excursion", 0.0},
                                    {"markers", markers}}));
  auto const answer = wait_answer(*manager, client, 50);
  ASSERT_TRUE(answer.has_value());
  auto const &markers_answer = (*answer)["result"]["markers"];
  ASSERT_EQ(markers_answer.size(), 4U);
  EXPECT_EQ(markers_answer[0]["kind"], "peak");
  EXPECT_EQ(markers_answer[1]["kind"], "next_peak");
  EXPECT_EQ(markers_answer[1]["of"], "m1");
  EXPECT_EQ(markers_answer[3]["track"], false);
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 4; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_EQ(measure["traces"][0]["mode"], "average");
  EXPECT_EQ(measure["traces"][0]["average_count"], 4);
  auto const &peak = measure["markers"][0];
  EXPECT_TRUE(peak["found"].get<bool>());
  EXPECT_NEAR(peak["x"].get<double>(), 100e6, 20e3); // the sim's tone
  EXPECT_NEAR(peak["y"].get<double>(), -40.0, 1.0);
  EXPECT_EQ(peak["unit"], "dBm");
  auto const &next = measure["markers"][1];
  EXPECT_TRUE(next["found"].get<bool>());
  EXPECT_LT(next["dy"].get<double>(), -40.0); // a noise peak, far below the tone: excursion 0 takes any peak
  auto const &ndb = measure["markers"][2];
  EXPECT_TRUE(ndb["found"].get<bool>());
  EXPECT_NEAR(ndb["bandwidth"].get<double>(), ndb["right"].get<double>() - ndb["left"].get<double>(), 1);
  auto const &fixed = measure["markers"][3];
  EXPECT_TRUE(fixed["found"].get<bool>());
  EXPECT_NEAR(fixed["x"].get<double>(), 100e6, 20e3); // placed once on the tone, then an x marker there

  // Reset restarts the average.
  EXPECT_TRUE(counts_anew_after_a_reset(*manager, client, device));
  manager->request(client, request(52, "measure.set", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) { return !head.contains("measure"); }).has_value());
}

TEST_F(Server, LimitLinesReachTheFrameHeaderWithTheirVerdicts) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The sim's tone is at −40 dBm.
  manager->request(
      client, request(50, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header =
      wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("limits"); });
  ASSERT_TRUE(header.has_value());
  auto const &limits = (*header)["measure"]["limits"];
  EXPECT_FALSE(limits["passed"].get<bool>());
  auto const &failing = limits["lines"][0];
  EXPECT_EQ(failing["id"], "L1");
  EXPECT_EQ(failing["name"], "test line");
  EXPECT_FALSE(failing["passed"].get<bool>());
  EXPECT_NEAR(failing["worst_margin"].get<double>(), -10.0, 3.0); // the tone stands 10 dB above the line
  EXPECT_GT(failing["ranges"].size(), 0U);
  EXPECT_EQ(failing["unit"], "dBm");
  EXPECT_TRUE(failing["worst_x"].get<double>() > 0);
  manager->request(
      client, request(51, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-30.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 51).has_value());
  auto const passing = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(passing.has_value());
  EXPECT_NEAR((*passing)["measure"]["limits"]["lines"][0]["worst_margin"].get<double>(), 10.0, 3.0);
  // A line in a unit the trace does not have is skipped.
  auto other = limit_params(-30.0);
  other["unit"] = "dBuV";
  manager->request(client, request(52, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({other})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  auto const skipped = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") &&
           !head["measure"]["limits"]["lines"][0]["reason"].get<std::string>().empty();
  });
  ASSERT_TRUE(skipped.has_value());
  EXPECT_FALSE((*skipped)["measure"]["limits"].contains("passed"));
}

TEST_F(Server, AMarkerShowsAndGoesWithoutWaitingForASweep) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &header) { return !header.contains("swept"); }).has_value());
  manager->request(
      client, request(50, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"continuous", false})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  while(next_message(*manager, client, std::chrono::milliseconds(200)).has_value()) {
  }
  nlohmann::json const peak{{"id", "M1"}, {"kind", "peak"}};
  nlohmann::json const fixed{{"id", "M2"}, {"kind", "x"}, {"x", 1e8}};
  auto const markers_after = [&](int id, nlohmann::json const &markers) {
    manager->request(client, request(id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"markers", markers}}));
    auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; });
    return header.has_value() && header->contains("measure") ? (*header)["measure"]["markers"].size() : 0;
  };
  EXPECT_EQ(markers_after(51, nlohmann::json::array({peak, fixed})), 2U);
  EXPECT_EQ(markers_after(52, nlohmann::json::array({peak})), 1U);
}

TEST_F(Server, ARunningSweepShowsOverTheSweepBeforeIt) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client, request(50, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep_time", 0.5})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const levels = [&](bool complete, bool swept) -> std::vector<float> {
    for(int attempt = 0; attempt < 60; ++attempt) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(!message.has_value() || message->frame == nullptr || frame_header(message->frame)["provenance"]["sweep_time"] != 0.5) {
        continue;
      }
      auto const decoded = rfbench::device::decode_frame(*message->frame);
      if(decoded.has_value() && decoded->second.complete == complete && decoded->second.swept.has_value() == swept) {
        return std::get<std::vector<float>>(decoded->second.channels.front().data);
      }
    }
    return {};
  };
  auto const first = levels(false, true);
  ASSERT_FALSE(first.empty());
  EXPECT_TRUE(std::isnan(first.back()));
  auto const whole = levels(true, false);
  auto const next = levels(false, true);
  ASSERT_FALSE(next.empty());
  EXPECT_EQ(next.back(), whole.back());
  EXPECT_NE(next.front(), whole.front());
}

TEST_F(Server, ALevelOffsetMovesTheTraceAndTheHeaderSaysByHowMuch) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const set = [&](int id, std::string const &stream, nlohmann::json const &offset) {
    manager->request(client, request(id, "measure.set", {{"device", device}, {"stream", stream}, {"level_offset", offset}}));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  ASSERT_TRUE(set(60, "spectrum", 20).contains("result"));
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("level_offset"); });
  ASSERT_TRUE(header.has_value());
  EXPECT_DOUBLE_EQ((*header)["measure"]["level_offset"].get<double>(), 20);
  EXPECT_FALSE((*header)["measure"].contains("transducers"));
  EXPECT_DOUBLE_EQ((*header)["provenance"]["level_offset"].get<double>(), 20);
  EXPECT_EQ(set(61, "spectrum", "20")["error"]["message"], "level_offset is not a number");
  EXPECT_EQ(set(62, "spectrum", 201)["error"]["message"], "level_offset is not within -200-200");
  std::string const vna = open_device(client, "sim:vna?speed=1000");
  manager->request(client, request(63, "measure.set", {{"device", vna}, {"stream", "s_parameters"}, {"level_offset", 3}}));
  auto const refused = wait_answer(*manager, client, 63);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["message"], "level_offset does not apply to an S-parameter stream");
}

TEST_F(Server, ATransducerCorrectsTheTraceAndTheHeaderNamesTheChain) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The −40 dBm tone fails a −35 dBm line only with the 10 dB loss added.
  manager->request(client, request(50, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"limits", nlohmann::json::array({limit_params(-35.0)})},
                                    {"transducers", nlohmann::json::array({loss_params()})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("transducers") && head["measure"].contains("limits");
  });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  EXPECT_EQ(measure["transducers"]["factors"][0]["name"], "cable");
  EXPECT_EQ(measure["transducers"]["factors"][0]["kind"], "loss");
  EXPECT_TRUE(measure["transducers"]["warnings"].empty());
  EXPECT_EQ((*header)["provenance"]["transducers"], "cable (loss)");
  EXPECT_FALSE(measure["limits"]["passed"].get<bool>());
  EXPECT_NEAR(measure["limits"]["lines"][0]["worst_margin"].get<double>(), -5.0, 3.0);
}

TEST_F(Server, TheTransducerRevisionFollowsTheValuesAndNotTheNames) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 600;
  auto const revision_of = [&](nlohmann::json const &factor) {
    manager->request(client,
                     request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"transducers", nlohmann::json::array({factor})}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    auto const header = wait_frame_header(*manager, client, [&factor](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"].contains("transducers") &&
             head["measure"]["transducers"]["factors"][0]["name"] == factor["name"];
    });
    return header.has_value() ? (*header)["measure"]["transducers"]["revision"] : nlohmann::json{};
  };
  auto factor = loss_params();
  auto const first = revision_of(factor);
  factor["name"] = "renamed";
  EXPECT_EQ(revision_of(factor), first);
  factor["points"][0][1] = 11;
  factor["name"] = "edited";
  EXPECT_NE(revision_of(factor), first);
}

TEST_F(Server, TheVnaFormatsAndDelayReachTheFrameHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const first = wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; });
  ASSERT_TRUE(first.has_value()); // the span rules read the device's last frame from here on
  nlohmann::json const markers = nlohmann::json::array({{{"id", "m1"}, {"kind", "x"}, {"x", 1500000000.0}}});
  manager->request(client, request(50, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}}));
  ASSERT_TRUE(wait_answer(*manager, client, 50).has_value());
  auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("delay") && head["measure"]["markers"].size() == 1;
  });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_EQ(measure["delay"].size(), (*header)["channels"].size());
  EXPECT_EQ(measure["delay"][0].size(), 501U);            // the sim VNA's default points
  EXPECT_TRUE(measure["delay"][0][250].is_number());      // the band centre, a finite delay
  EXPECT_LE(measure["delay"][0][250].dump().size(), 15U); // six significant digits at most
  ASSERT_EQ(measure["unwrap"].size(), (*header)["channels"].size());
  EXPECT_EQ(measure["unwrap"][0].size(), 501U);
  auto const &formats = measure["markers"][0]["formats"];
  for(char const *key : {"logmag", "mag", "phase", "unwrap", "re", "im", "swr", "rl", "z_r", "z_x", "z_mag", "g", "b", "y_mag", "delay"}) {
    EXPECT_TRUE(formats.contains(key)) << key;
  }
  EXPECT_GE(formats["phase"].get<double>(), -180.0);
  EXPECT_LE(formats["phase"].get<double>(), 180.0);
  auto const phase_line = [](double level) {
    nlohmann::json const pts = nlohmann::json::array({nlohmann::json{{"x", 1.5e9}, {"y", level}}, nlohmann::json{{"x", 3.5e9}, {"y", level}}});
    return nlohmann::json{{"id", "L1"}, {"kind", "upper"}, {"format", "phase"}, {"unit", "°"}, {"points", pts}};
  };
  manager->request(
      client,
      request(51, "measure.set",
              {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}, {"limits", nlohmann::json::array({phase_line(180.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 51).has_value());
  auto const passing = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(passing.has_value());
  auto const &pass_line = (*passing)["measure"]["limits"]["lines"][0];
  EXPECT_EQ(pass_line["unit"], "°");
  auto const marker_phase = (*passing)["measure"]["markers"][0]["formats"]["phase"].get<double>();
  manager->request(client, request(52, "measure.set",
                                   {{"device", device},
                                    {"stream", "s_parameters"},
                                    {"markers", markers},
                                    {"limits", nlohmann::json::array({phase_line(marker_phase - 10.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 52).has_value());
  auto const failing = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && !head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(failing.has_value());
  // The log-mag ripple of the span is far above 0.05 dB and far below 100.
  nlohmann::json const vna_bands = nlohmann::json::array(
      {nlohmann::json{{"f1", 1.5e9}, {"f2", 3.5e9}, {"max", 0.05}}, nlohmann::json{{"f1", 2.44e9}, {"f2", 2.46e9}, {"max", 100.0}}});
  nlohmann::json const vna_table = nlohmann::json{{"id", "R1"}, {"trace_no", 1}, {"bands", vna_bands}};
  manager->request(client,
                   request(53, "measure.set",
                           {{"device", device}, {"stream", "s_parameters"}, {"markers", markers}, {"ripple", nlohmann::json::array({vna_table})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 53).has_value());
  auto const rippled =
      wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("ripple"); });
  ASSERT_TRUE(rippled.has_value());
  auto const &report = (*rippled)["measure"]["ripple"];
  ASSERT_EQ(report["tables"].size(), 1U);
  auto const &table = report["tables"][0];
  ASSERT_EQ(table["bands"].size(), 2U);
  EXPECT_GT(table["bands"][0]["measured"].get<double>(), 0.05);
  EXPECT_FALSE(table["bands"][0]["passed"].get<bool>());
  EXPECT_LT(table["bands"][1]["measured"].get<double>(), 100.0);
  EXPECT_TRUE(table["bands"][1]["passed"].get<bool>());
  EXPECT_FALSE(report["passed"].get<bool>());
  // A 5 GHz aperture in a 2 GHz window, a band beyond it.
  manager->request(
      client, request(54, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"delay_aperture", 5e9}, {"delay_aperture_unit", "hz"}}));
  auto const wide = wait_answer(*manager, client, 54);
  ASSERT_TRUE(wide.has_value());
  EXPECT_EQ((*wide)["error"]["code"], "bad_request");
  EXPECT_EQ((*wide)["error"]["message"], "delay aperture is wider than the span");
  nlohmann::json const far_band = nlohmann::json{{"f1", 9e9}, {"f2", 1e10}, {"max", 1.0}};
  nlohmann::json const far_table = nlohmann::json{{"id", "R1"}, {"bands", nlohmann::json::array({far_band})}};
  manager->request(client,
                   request(55, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"ripple", nlohmann::json::array({far_table})}}));
  auto const outside = wait_answer(*manager, client, 55);
  ASSERT_TRUE(outside.has_value());
  EXPECT_EQ((*outside)["error"]["code"], "bad_request");
  EXPECT_EQ((*outside)["error"]["message"], "ripple R1: band 1 is outside the span");
}

TEST_F(Server, StopOnFailStopsTheContinuousRun) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // The server writes `continuous` false, as the Stop button does.
  manager->request(
      client,
      request(90, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}, {"stop_on_fail", true}}));
  ASSERT_TRUE(wait_answer(*manager, client, 90).has_value());
  auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("limits") && !head["measure"]["limits"]["passed"].get<bool>();
  });
  ASSERT_TRUE(header.has_value());
  // The value event may queue ahead of the failing frame, which a frame wait skips: read the cache instead.
  auto const end = std::chrono::steady_clock::now() + limit;
  bool stopped = false;
  while(!stopped && std::chrono::steady_clock::now() < end) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.read", {{"device", device}, {"ids", nlohmann::json::array()}}));
    auto const answer = wait_answer(*manager, client, id, std::chrono::milliseconds(500));
    if(answer.has_value() && (*answer)["result"].contains("values")) {
      auto const &values = (*answer)["result"]["values"];
      stopped = values.contains("continuous") && !values["continuous"].get<bool>();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_TRUE(stopped);
}

TEST_F(Server, ADeviceStopsMeasuringWhenItsLastWatcherLeaves) {
  using Leave = std::function<void(ClientId const &, std::string const &)>;
  std::vector<std::pair<char const *, Leave>> const ways{
      {"unwatch",
       [this](ClientId const &client, std::string const &device) {
         manager->request(client, request(170, "device.unwatch", {{"device", device}}));
         ASSERT_TRUE(wait_answer(*manager, client, 170).has_value());
       }},
      {"close",
       [this](ClientId const &client, std::string const &device) {
         manager->request(client, request(170, "device.close", {{"device", device}}));
         ASSERT_TRUE(wait_answer(*manager, client, 170).has_value());
       }},
      {"disconnect", [this](ClientId const &client, std::string const &) { manager->disconnect(client); }},
  };
  ClientId const keeper = hello(); // holds the device open without watching
  std::string const device = open_device(keeper, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  auto const any = [](nlohmann::json const &) { return true; };
  for(auto const &[name, leave] : ways) {
    SCOPED_TRACE(name);
    ClientId const client = hello();
    ASSERT_EQ(open_device(client, "sim:analyzer?speed=1000"), device);
    watch(client, device);
    ASSERT_TRUE(wait_frame_header(*manager, client, any).has_value());
    leave(client, device);
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the measurement that was running
    auto const next_sequence = [&] {
      ClientId const looker = hello();
      watch(looker, device);
      auto const frame = wait_frame_header(*manager, looker, any);
      manager->disconnect(looker);
      return frame.has_value() ? (*frame)["sequence"].get<std::int64_t>() : -1;
    };
    auto const before = next_sequence();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto const after = next_sequence();
    EXPECT_GE(before, 0);
    EXPECT_LT(after - before, 10);
  }
}

TEST_F(Server, MeasureSetCarriesThePerTraceHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // Two traces on one source, the cheap way.
  nlohmann::json const traces =
      nlohmann::json::array({{{"id", 1}, {"mode", "max_hold"}}, {{"id", 2}, {"source", "trace[1]"}, {"mode", "average"}, {"count", 4}}});
  manager->request(client, request(92, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 92).has_value());
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 4; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_TRUE(measure.contains("traces"));
  ASSERT_EQ(measure["traces"].size(), 2U);
  EXPECT_EQ(measure["traces"][0]["id"], 1);
  EXPECT_EQ(measure["traces"][0]["source"], "trace[1]");
  EXPECT_EQ(measure["traces"][0]["mode"], "max_hold");
  EXPECT_EQ(measure["traces"][0]["average_count"], 10);
  EXPECT_EQ(measure["traces"][1]["id"], 2);
  EXPECT_EQ(measure["traces"][1]["source"], "trace[1]");
  EXPECT_EQ(measure["traces"][1]["mode"], "average");
  EXPECT_EQ(measure["traces"][1]["average_count"], 4);
  ASSERT_EQ((*header)["channels"].size(), 2U);
  EXPECT_EQ((*header)["channels"][0]["id"], "trace[1]");
  EXPECT_EQ((*header)["channels"][1]["id"], "trace[1]");
}

TEST_F(Server, MeasureSetWithOneTraceLeavesTheOthersBlank) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client,
      request(93, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 3}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 93).has_value());
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 3; });
  ASSERT_TRUE(header.has_value());
  auto const &measure = (*header)["measure"];
  ASSERT_EQ(measure["traces"].size(), 1U); // the other traces stay blank
  EXPECT_EQ(measure["traces"][0]["id"], 1);
  EXPECT_EQ(measure["traces"][0]["mode"], "average");
  EXPECT_EQ(measure["traces"][0]["average_count"], 3);
}

TEST_F(Server, MeasureSetParsesTheMeasurementAndCarriesItInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client, request(142, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 4}}})},
                                    {"measurement", measurement_of({{"id", "channel_power"}, {"start", 99e6}, {"stop", 101e6}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 142).has_value());
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("measurement"); });
  ASSERT_TRUE(header.has_value());
  auto const &measurement = (*header)["measure"]["measurement"];
  EXPECT_EQ(measurement["id"], "channel_power");
  EXPECT_EQ(measurement["unit"], "dBm");
  EXPECT_TRUE(measurement.contains("value"));
  // the sim carries the RBW, so the density per Hz is computed
  EXPECT_TRUE(by_id(measurement)["row"]["density"].contains("value"));
}

TEST_F(Server, MeasureSetCarriesTheAclrResultInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const adjacent = nlohmann::json::array({nlohmann::json{{"offset", 1e6}, {"bandwidth", 1e6}}});
  manager->request(client,
                   request(143, "measure.set",
                           {{"device", device},
                            {"stream", "spectrum"},
                            {"measurement", measurement_of({{"id", "aclr"}, {"start", 99.9e6}, {"stop", 100.1e6}, {"adjacent", adjacent}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 143).has_value());
  auto const header = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("measurement"); });
  ASSERT_TRUE(header.has_value());
  auto const &measurement = (*header)["measure"]["measurement"];
  EXPECT_EQ(measurement["id"], "aclr");
  EXPECT_TRUE(measurement.contains("value")); // the worse adjacent channel against the main one
  auto const rows = by_id(measurement)["row"];
  EXPECT_TRUE(rows["channel_power"].contains("value"));
  EXPECT_TRUE(rows["a1_lower"].contains("value"));
  EXPECT_TRUE(rows["a1_upper"].contains("value"));
  EXPECT_LT(rows["a1_lower_rel"]["value"].get<double>(), -20); // the adjacent bands hold the noise floor, far below the tone
  EXPECT_LT(rows["a1_upper_rel"]["value"].get<double>(), -20);
}

TEST_F(Server, MeasureSetCarriesTheTransmitterResultsInTheHeader) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  // A noise density needs a detector with a known correction.
  manager->request(
      client, request(149, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"detector", "rms"})})}}));
  auto const written = wait_answer(*manager, client, 149);
  ASSERT_TRUE(written.has_value() && !written->contains("error")) << written->dump();
  int id = 150;
  auto const result_of = [&](nlohmann::json const &flat) {
    manager->request(client, request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"measurement", measurement_of(flat)}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    auto const header = wait_frame_header(*manager, client, [&](nlohmann::json const &head) {
      return head.contains("measure") && head["measure"].contains("measurement") && head["measure"]["measurement"]["id"] == flat["id"];
    });
    return by_id(header.has_value() ? (*header)["measure"]["measurement"] : nlohmann::json::object());
  };
  nlohmann::json const offsets = nlohmann::json::array({{{"offset", 1e3}}, {{"offset", 10e6}, {"limit", -20}}});
  auto const noise = result_of({{"id", "phase_noise"}, {"offsets", offsets}, {"sides", "better"}});
  EXPECT_NEAR(noise["row"]["carrier"].value("x", 0.0), 100e6, 1e5);
  EXPECT_EQ(noise["row"]["offset1"]["reason"], "below 3 RBW");
  auto const &far = noise["row"]["offset2"];
  EXPECT_TRUE(far.contains("value"));
  EXPECT_EQ(far["bound"], "max"); // 10 MHz off the sim's tone there is only the floor
  EXPECT_FALSE(noise["curve"].empty());
  EXPECT_TRUE(noise["row"]["jitter_deg"].contains("value"));
  // The floor bound lies far under the limit.
  EXPECT_FALSE(noise["row"]["offset1"].contains("limit"));
  EXPECT_EQ(far["limit"], -20);
  EXPECT_GT(far["margin"].get<double>(), 0);
  EXPECT_TRUE(far["passed"].get<bool>());
  EXPECT_TRUE(noise["passed"].get<bool>());
  EXPECT_EQ(noise["row"]["worst"]["x"], 10e6);
  EXPECT_EQ(noise["row"]["worst"]["value"], far["margin"]);

  nlohmann::json const segment{{"start", 1e6},      {"stop", 5e6},   {"side", "upper"}, {"level", -20},
                               {"from", "carrier"}, {"unit", "dBc"}, {"bandwidth", 1e6}};
  auto const mask =
      result_of({{"id", "sem"}, {"start", 99e6}, {"stop", 101e6}, {"reference", "peak"}, {"segments", nlohmann::json::array({segment})}});
  EXPECT_TRUE(mask["passed"].get<bool>());
  EXPECT_GT(mask["row"]["segment1"]["margin"].get<double>(), 0);
  EXPECT_TRUE(mask["row"]["segment1"].contains("limit"));

  nlohmann::json const range{{"start", 90e6}, {"stop", 110e6}, {"level", -60}};
  auto const spurious = result_of({{"id", "spurious"}, {"ranges", nlohmann::json::array({range})}, {"margin", 0}});
  EXPECT_NEAR(spurious["row"]["spur1"]["x"].get<double>(), 100e6, 1e5); // nothing excluded: the tone itself
  EXPECT_GE(spurious["row"]["found"]["value"].get<int>(), 1);
}

TEST_F(Server, MeasureHeaderNamesTheDeviceTraceModeOnceItIsNotClearWrite) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(
      client,
      request(120, "measure.set",
              {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 1}, {"mode", "average"}, {"count", 4}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 120).has_value());
  auto const clear = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 2; });
  ASSERT_TRUE(clear.has_value());
  EXPECT_FALSE((*clear)["measure"].contains("device_trace_mode"));

  manager->request(client, request(121, "device.write",
                                   {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"trace[1].mode", "average"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 121).has_value());
  auto const averaged = wait_frame_header(
      *manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("device_trace_mode"); });
  ASSERT_TRUE(averaged.has_value());
  EXPECT_EQ((*averaged)["measure"]["device_trace_mode"], "average");
}

TEST_F(Server, TheTimeDomainReachesTheFrameHeaderAndProvenance) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const first = wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; });
  ASSERT_TRUE(first.has_value());
  // The gate has to sit inside the alias-free range 1/Δf.
  auto const &axis_x = (*first)["x"];
  ASSERT_TRUE(axis_x.contains("start") && axis_x.contains("stop") && axis_x.contains("count")) << axis_x.dump();
  double const delta_f = (axis_x["stop"].get<double>() - axis_x["start"].get<double>()) / (axis_x["count"].get<int>() - 1);
  double const alias_free = 1.0 / delta_f;
  int id = 50;
  manager->request(
      client, request(++id, "measure.set",
                      {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"window", "rect"}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const plain = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("time_domain") && !head["measure"].contains("time_gate");
  });
  ASSERT_TRUE(plain.has_value());
  auto const &readout = (*plain)["measure"]["time_domain"];
  EXPECT_EQ(readout["mode"], "bandpass");
  EXPECT_EQ(readout["reason"], "");
  EXPECT_TRUE(readout["warnings"].is_array());
  EXPECT_EQ(readout["time"].size(), 1001U); // the default point count
  EXPECT_TRUE(readout["distance"]["reflection"].is_array());
  EXPECT_TRUE(readout["distance"]["transmission"].is_array());
  EXPECT_EQ(readout["channels"].size(), (*plain)["channels"].size());
  EXPECT_EQ(readout["faults"].size(), (*plain)["channels"].size());
  EXPECT_FALSE((*plain)["provenance"].contains("time_gate"));
  nlohmann::json const gate{{"on", true}, {"start", 0.1 * alias_free}, {"stop", 0.2 * alias_free}, {"shape", "rect"}, {"type", "bandpass"}};
  manager->request(client,
                   request(++id, "measure.set",
                           {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"gate", gate}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const gated = wait_frame_header(*manager, client,
                                       [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("time_gate"); });
  ASSERT_TRUE(gated.has_value());
  EXPECT_DOUBLE_EQ((*gated)["measure"]["time_gate"]["start"].get<double>(), 0.1 * alias_free);
  EXPECT_DOUBLE_EQ((*gated)["measure"]["time_gate"]["stop"].get<double>(), 0.2 * alias_free);
  auto const &prov = (*gated)["provenance"]["time_gate"];
  ASSERT_TRUE(prov.is_object()) << prov.dump();
  EXPECT_EQ(prov["columns"], nlohmann::json::array({"start", "stop"}));
  ASSERT_EQ(prov["rows"].size(), 1U);
  EXPECT_DOUBLE_EQ(prov["rows"][0][0].get<double>(), 0.1 * alias_free);
  EXPECT_DOUBLE_EQ(prov["rows"][0][1].get<double>(), 0.2 * alias_free);
  // The stop below the start: refused per frame, with the reason in the header.
  nlohmann::json const bad_gate{{"on", true}, {"start", 0.2 * alias_free}, {"stop", 0.1 * alias_free}, {"shape", "rect"}, {"type", "bandpass"}};
  manager->request(
      client, request(++id, "measure.set",
                      {{"device", device}, {"stream", "s_parameters"}, {"time_domain", nlohmann::json{{"mode", "bandpass"}, {"gate", bad_gate}}}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const refused = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("time_domain") &&
           !head["measure"]["time_domain"]["reason"].get<std::string>().empty();
  });
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["measure"]["time_domain"]["reason"], "the gate's stop is not above its start");
  EXPECT_FALSE((*refused)["measure"].contains("time_gate"));
  EXPECT_FALSE((*refused)["provenance"].contains("time_gate"));
}

} // namespace
