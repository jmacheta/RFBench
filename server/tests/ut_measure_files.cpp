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

/** One channel on a 2-point grid; two_dimensional adds a y axis of 2 rows. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): stream and channel are different protocol fields; a wrapper type adds noise
device::Frame load_test_frame(device::Id const &stream, device::Id const &channel, std::string const &unit, bool two_dimensional = false) {
  device::Frame frame;
  frame.stream = stream;
  frame.sequence = 1;
  frame.settings_sequence = 1;
  frame.x = device::Axis{.points = device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
  if(two_dimensional) {
    frame.y = device::Axis{.points = device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "s"};
    frame.channels.push_back(device::Channel{.id = channel, .unit = unit, .data = std::vector<float>{-10.0F, -20.0F, -30.0F, -40.0F}});
  } else {
    frame.channels.push_back(device::Channel{.id = channel, .unit = unit, .data = std::vector<float>{-10.0F, -20.0F}});
  }
  return frame;
}

/** {"base64": ...}; `extra` holds the header fields beyond the frame's own. */
nlohmann::json frame_file(device::Frame const &frame, nlohmann::json const &extra = nullptr) {
  return file_json(device::encode_frame(frame, "d1", extra));
}

TEST_F(Server, LimitImportParsesCsvAndExportReturnsTheLine) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 60;
  manager->request(
      client,
      request(++id, "measure.limit.import",
              {{"device", device}, {"stream", "spectrum"}, {"file", file_json("# unit=dBm interp=lin kind=upper\nx,y\n9e6,-10\n1.1e8,-30\n")}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &lines = (*answer)["result"]["limits"];
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(lines[0]["id"], "L1");
  EXPECT_EQ(lines[0]["kind"], "upper");
  EXPECT_EQ(lines[0]["unit"], "dBm");
  EXPECT_EQ(lines[0]["interp"], "lin");
  ASSERT_EQ(lines[0]["points"].size(), 2U);
  EXPECT_DOUBLE_EQ(lines[0]["points"][0]["x"].get<double>(), 9e6);
  EXPECT_DOUBLE_EQ(lines[0]["points"][1]["y"].get<double>(), -30.0);
  auto const header =
      wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"].contains("limits"); });
  ASSERT_TRUE(header.has_value());
  ASSERT_EQ((*header)["measure"]["limits"]["lines"].size(), 1U);
  EXPECT_EQ((*header)["measure"]["limits"]["lines"][0]["id"], "L1");
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L1"}}));
  auto const json_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(json_answer.has_value());
  auto const exported = nlohmann::json::parse(file_text((*json_answer)["result"]["file"]));
  EXPECT_EQ(exported["id"], "L1");
  EXPECT_EQ(exported["unit"], "dBm");
  ASSERT_EQ(exported["points"].size(), 2U);
  EXPECT_DOUBLE_EQ(exported["points"][0]["y"].get<double>(), -10.0);
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L1"}, {"format", "csv"}}));
  auto const csv_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(csv_answer.has_value());
  EXPECT_EQ(file_text((*csv_answer)["result"]["file"]), "# unit=dBm interp=lin kind=upper\nx,y\n9e+06,-10\n1.1e+08,-30\n");
  manager->request(client, request(++id, "measure.limit.export", {{"device", device}, {"stream", "spectrum"}, {"id", "L9"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "bad_request");
  EXPECT_EQ((*missing)["error"]["message"], "the stream has no limit line L9");
}

TEST_F(Server, ARelativeLimitLineKeepsItsReferenceThroughCsv) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    return this->call(method, std::move(params), client);
  };
  nlohmann::json const line{{"id", "L1"},
                            {"kind", "upper"},
                            {"unit", "dB"},
                            {"points", {{{"x", 9e7}, {"y", -30}}, {{"x", 1.1e8}, {"y", -30}}}},
                            {"channel", "trace[1]"},
                            {"trace_no", 2},
                            {"relative", true},
                            {"reference", "M1"}};
  nlohmann::json const markers = nlohmann::json::array({{{"id", "M1"}, {"kind", "peak"}}});
  auto const set = ask("measure.set", {{"markers", markers}, {"limits", nlohmann::json::array({line})}});
  ASSERT_TRUE(set.contains("result")) << set.dump();
  auto const exported = ask("measure.limit.export", {{"id", "L1"}, {"format", "csv"}});
  ASSERT_TRUE(exported.contains("result")) << exported.dump();
  auto const imported = ask("measure.limit.import", {{"file", exported["result"]["file"]}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  nlohmann::json const &back = imported["result"]["limits"].back();
  for(char const *key : {"channel", "trace_no", "relative", "reference"}) {
    EXPECT_EQ(back.value(key, nlohmann::json{}), line[key]) << key << ": " << back.dump();
  }
}

TEST_F(Server, LimitImportMergesJsonLinesAndRefusesBrokenRules) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 70;
  // The JSON import replaces L1 by its id and appends a second.
  manager->request(
      client, request(++id, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"limits", nlohmann::json::array({limit_params(-50.0)})}}));
  ASSERT_TRUE(wait_answer(*manager, client, id).has_value());
  auto const flat = [](std::string const &id, std::string const &kind, double level) {
    nlohmann::json points = nlohmann::json::array();
    points.push_back(nlohmann::json{{"x", 0}, {"y", level}});
    points.push_back(nlohmann::json{{"x", 2e9}, {"y", level}});
    return nlohmann::json{{"id", id}, {"kind", kind}, {"unit", "dBm"}, {"points", points}};
  };
  auto const replaced = nlohmann::json::array({flat("L1", "lower", -60.0), flat("L2", "upper", -20.0)});
  manager->request(client, request(++id, "measure.limit.import", {{"device", device}, {"stream", "spectrum"}, {"file", file_json(replaced.dump())}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &lines = (*answer)["result"]["limits"];
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines[0]["id"], "L1");
  EXPECT_EQ(lines[0]["kind"], "lower"); // the imported L1 replaced the set one
  EXPECT_EQ(lines[1]["id"], "L2");
  manager->request(
      client,
      request(
          ++id, "measure.limit.import",
          {{"device", device},
           {"stream", "spectrum"},
           {"file",
            file_json(
                R"({"id": "L3", "kind": "upper", "unit": "dB", "relative": true, "reference": "m9", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})")}}));
  auto const refused = wait_answer(*manager, client, id);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ((*refused)["error"]["code"], "bad_request");
  EXPECT_EQ((*refused)["error"]["message"], "limit L3: reference names no marker");
}

// The fuzz target's feed, kept as regression cases.
TEST_F(Server, LimitImportRefusesMalformedFiles) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string many_points = "# unit=dBm interp=lin\nx,y\n";
  for(int index = 0; index < 257; ++index) {
    many_points += std::format("{},0\n", index);
  }
  std::string too_large = "# unit=dBm interp=lin\nx,y\n";
  while(too_large.size() <= 65536) {
    too_large += "1e6,-1\n";
  }
  std::string nine_lines = "[";
  for(int index = 0; index < 9; ++index) {
    nine_lines += std::format(R"({{"id": "L{}", "kind": "upper", "unit": "dBm", "points": [{{"x": 0, "y": 0}}, {{"x": 1, "y": 0}}]}}{})", index,
                              index == 8 ? "" : ",");
  }
  nine_lines += "]";
  std::vector<std::pair<std::string, std::string>> const refused = {
      {"", "the CSV needs a header row"},
      {"not a limit file", "the CSV needs a header row"},
      {"{ broken", "the file is not JSON"},
      {"[1, 2]", "a limit must be an object with the limit fields"},
      {R"({"id": "L1", "kind": "sometimes", "unit": "dBm", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})", "limit L1: kind is not upper or lower"},
      {R"({"id": "L1", "kind": "upper", "interp": "cubic", "unit": "dBm", "points": [{"x": 0, "y": 0}, {"x": 1, "y": 0}]})",
       "limit L1: interp is not lin or log"},
      {"# unit=dBm interp=cubic\nx,y\n1,2\n3,4\n", "the CSV header's interp is not lin or log"},
      {"# unit=dBm interp=lin kind=sideways\nx,y\n1,2\n3,4\n", "the CSV header's kind is not upper or lower"},
      {"# interp=lin\nx,y\n1,2\n3,4\n", "the CSV needs a header row"},
      {"# unit=dBm interp=lin\n1,2\n3,4\n", "the CSV row is not x,y"},
      {"# unit=dBm interp=lin\nx,y\n1,2,3\n", "the CSV row is not x,y"},
      {"# unit=dBm interp=lin\nx,y\na,b\n", "the CSV row is not x,y"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 1}, {"y": 2}]})", "limit L1: points are not {x, y} numbers"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 0, "y": 0}]})", "limit L1: a line needs at least 2 points"},
      {R"({"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 1, "y": 0}, {"x": 0, "y": 0}]})",
       "limit L1: the points are not ascending in x"},
      {many_points, "limit L1: a line holds more than 256 points"},
      {too_large, "the file is too large"},
      {nine_lines, "more than 8 limit lines"},
  };
  int id = 80;
  for(auto const &[file, reason] : refused) {
    manager->request(client, request(++id, "measure.limit.import", {{"device", device}, {"stream", "spectrum"}, {"file", file_json(file)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << file;
    ASSERT_TRUE(answer->contains("error")) << file << " " << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file;
    EXPECT_EQ((*answer)["error"]["message"], reason) << file;
  }
}

TEST_F(Server, TransducerFilesImportAndExportAndAStoredCorrectedTraceLoadsBack) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    return this->call(method, std::move(params), client);
  };
  auto const imported = ask("measure.transducer.import", {{"file", file_json("# kind=antenna name=Horn 1\nf,db\n1,10\n1e10,10\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["transducers"][0]["name"], "Horn 1");
  EXPECT_EQ(imported["result"]["transducers"][0]["kind"], "antenna");
  auto const csv = ask("measure.transducer.export", {{"name", "Horn 1"}, {"format", "csv"}});
  EXPECT_EQ(file_text(csv["result"]["file"]), "# kind=antenna name=Horn 1\nf,db\n1,10\n1e+10,10\n");
  auto const json = ask("measure.transducer.export", {{"name", "Horn 1"}});
  auto const again = ask("measure.transducer.import", {{"file", file_json(file_text(json["result"]["file"]))}});
  EXPECT_EQ(again["result"]["transducers"].size(), 1U) << again.dump(); // the same name replaces
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"].contains("transducers");
              }).has_value());
  // The corrected trace is in dBµV/m, the device's in dBm: its file still loads.
  auto const stored = ask("measure.store", nlohmann::json::object());
  ASSERT_TRUE(stored.contains("result")) << stored.dump();
  auto const loaded = ask("measure.load", {{"trace", 2}, {"file", stored["result"]["file"]}});
  EXPECT_TRUE(loaded.contains("result")) << loaded.dump();
  auto const missing = ask("measure.transducer.export", {{"name", "nothing"}});
  EXPECT_EQ(missing["error"]["message"], "the stream has no transducer nothing");
  auto const broken = ask("measure.transducer.import", {{"file", file_json("# kind=cable name=x\nf,db\n")}});
  EXPECT_EQ(broken["error"]["message"], "the CSV header's kind is not loss, gain or antenna");
}

TEST_F(Server, AChainOfDisabledFactorsIsKeptForExportAndImport) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto off = loss_params();
  off["enabled"] = false;
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    return this->call(method, std::move(params), client);
  };
  ASSERT_TRUE(ask("measure.set", {{"transducers", nlohmann::json::array({off})}}).contains("result"));
  auto const exported = ask("measure.transducer.export", {{"name", "cable"}});
  ASSERT_TRUE(exported.contains("result")) << exported.dump();
  auto const imported = ask("measure.transducer.import", {{"file", file_json("# kind=loss name=pad\nf,db\n1,1\n2,1\n")}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  EXPECT_EQ(imported["result"]["transducers"].size(), 2U) << imported.dump();
}

TEST_F(Server, ATransducerFileWithAMissingOrOutOfRangeNumberIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  int id = 500;
  for(std::string const row : {"100,", ",1", "100,1e999", "1e999,1"}) {
    manager->request(client,
                     request(++id, "measure.transducer.import",
                             {{"device", device}, {"stream", "spectrum"}, {"file", file_json("# kind=loss name=x\nf,db\n1,1\n" + row + "\n")}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["message"], "the CSV row is not f,db") << row;
  }
}

TEST_F(Server, ThePortExtensionAndFixturesCorrectAnSParameterStreamAndTheHeaderSaysSo) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  manager->request(client,
                   request(698, "device.write",
                           {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"s_parameters.select", "full"})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 698).has_value());
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head["channels"].size() == 4; }).has_value());
  auto const ask = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "s_parameters";
    return this->call(method, std::move(params), client);
  };
  // The sim's DUT is no open.
  auto const fit = ask("measure.extension.auto", {{"port", 1}});
  ASSERT_TRUE(fit.contains("error")) << fit.dump();
  EXPECT_TRUE(fit["error"]["message"].get<std::string>().starts_with("the reflection is not close to total")) << fit.dump();
  EXPECT_EQ(ask("measure.extension.auto", {{"port", 3}})["error"]["message"], "port is not 1 or 2");

  auto const bad = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", file_json("# GHz RI\n1 0 0\n")}});
  EXPECT_EQ(bad["error"]["message"], "line 2: a two-port line holds 9 numbers");
  std::string const through = "# GHz S RI R 50\n0.000001 0 0 0.5 0 0.5 0 0 0\n10 0 0 0.5 0 0.5 0 0 0\n";
  auto const imported = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", file_json(through)}});
  ASSERT_TRUE(imported.contains("result")) << imported.dump();
  nlohmann::json fixtures = imported["result"]["fixtures"];
  ASSERT_EQ(fixtures.size(), 1U);
  // Port 2 and its other side are ports too.
  nlohmann::json other = fixtures[0];
  other["port"] = 2;
  other["vna_side"] = 2;
  other["name"] = "other";
  other["points"] = nlohmann::json::array(
      {nlohmann::json::array({1e6, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8}), nlohmann::json::array({2e9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.1})});
  ASSERT_TRUE(ask("measure.set", {{"fixtures", {fixtures[0], other}}}).contains("result"));
  auto const again = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", file_json(through)}});
  ASSERT_TRUE(again.contains("result")) << again.dump();
  auto const kept = std::ranges::find_if(again["result"]["fixtures"], [](nlohmann::json const &one) { return one["name"] == "other"; });
  ASSERT_NE(kept, again["result"]["fixtures"].end());
  EXPECT_EQ((*kept)["points"], other["points"]);
  EXPECT_EQ((*kept)["port"], 2);
  EXPECT_EQ((*kept)["vna_side"], 2);
  ASSERT_TRUE(ask("measure.set", {{"fixtures", fixtures}}).contains("result"));
  EXPECT_EQ(fixtures[0]["mode"], "deembed");
  EXPECT_EQ(fixtures[0]["vna_side"], 1);
  EXPECT_EQ(fixtures[0]["points"][1], nlohmann::json::array({10e9, 0.0, 0.0, 0.5, 0.0, 0.5, 0.0, 0.0, 0.0}));
  // Frames of the two fixtures may still be on their way.
  auto const header = wait_frame_header(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("deembed") && head["provenance"].value("fixtures", "") == "port 1: de-embed pad";
  });
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ((*header)["measure"]["deembed"]["warnings"], nlohmann::json::array());
  EXPECT_EQ((*header)["provenance"]["fixtures"], "port 1: de-embed pad");

  // A file as a VNA exports it: 2001 points with full numbers.
  std::string wide = "# HZ S RI R 50\n";
  for(int index = 0; index < 2001; ++index) {
    wide += std::to_string(1000000 + (index * 3000000LL));
    wide += " 1.2345678901234e-01 -1.2345678901234e-01 9.8765432109876e-01 -1.2345678901234e-02 9.8765432109876e-01 "
            "-1.2345678901234e-02 1.2345678901234e-01 -1.2345678901234e-01\n";
  }
  auto const replaced = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", file_json(wide)}});
  ASSERT_TRUE(replaced.contains("result")) << replaced.dump();
  EXPECT_EQ(replaced["result"]["fixtures"][0]["points"].size(), 2001U);
  auto const more = ask("measure.fixture.import", {{"port", 1}, {"name", "pad"}, {"file", file_json(wide + "9e9 0 0 1 0 1 0 0 0\n")}});
  EXPECT_EQ(more["error"]["message"], "fixture pad: a fixture holds 2-2001 points");

  nlohmann::json const extension{{"on", true}, {"ports", {{{"delay", 1e-10}}, {{"loss", 0.5}, {"loss_hz", 1e9}}}}};
  auto const set = ask("measure.set", {{"fixtures", fixtures}, {"port_extension", extension}});
  ASSERT_TRUE(set.contains("result")) << set.dump();
  EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("provenance") && head["provenance"].contains("port_extension") && head["provenance"].contains("fixtures");
              }).has_value());
  fixtures[0]["mode"] = "add";
  EXPECT_EQ(ask("measure.set", {{"fixtures", fixtures}})["error"]["message"], "a fixture must be an object with the fixture fields");
  EXPECT_EQ(ask("measure.set", {{"port_extension", {{"on", 1}}}})["error"]["message"],
            "port_extension is not {on, ports: [port 1, port 2]} with numbers");
  ASSERT_TRUE(ask("measure.set", nlohmann::json::object()).contains("result"));
  EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return !head.contains("provenance") || !head["provenance"].contains("port_extension");
              }).has_value());
}

TEST_F(Server, RippleImportParsesCsvAndExportReturnsTheTable) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  int id = 100;
  manager->request(
      client, request(++id, "measure.ripple.import",
                      {{"device", device}, {"stream", "spectrum"}, {"file", file_json("# trace=1 format=logmag\nf1,f2,max\n9e6,1.08e8,0.5\n")}}));
  auto const answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  auto const &tables = (*answer)["result"]["ripple"];
  ASSERT_EQ(tables.size(), 1U);
  EXPECT_EQ(tables[0]["id"], "R1");
  EXPECT_EQ(tables[0]["trace_no"], 1);
  ASSERT_EQ(tables[0]["bands"].size(), 1U);
  EXPECT_DOUBLE_EQ(tables[0]["bands"][0]["f1"].get<double>(), 9e6);
  EXPECT_DOUBLE_EQ(tables[0]["bands"][0]["max"].get<double>(), 0.5);
  EXPECT_FALSE(tables[0].contains("format")); // the default format is not written
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R1"}}));
  auto const json_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(json_answer.has_value());
  auto const exported = nlohmann::json::parse(file_text((*json_answer)["result"]["file"]));
  EXPECT_EQ(exported["id"], "R1");
  ASSERT_EQ(exported["bands"].size(), 1U);
  EXPECT_DOUBLE_EQ(exported["bands"][0]["f2"].get<double>(), 1.08e8);
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R1"}, {"format", "csv"}}));
  auto const csv_answer = wait_answer(*manager, client, id);
  ASSERT_TRUE(csv_answer.has_value());
  EXPECT_EQ(file_text((*csv_answer)["result"]["file"]), "# trace=1\nf1,f2,max\n9e+06,1.08e+08,0.5\n");
  manager->request(client, request(++id, "measure.ripple.export", {{"device", device}, {"stream", "spectrum"}, {"id", "R9"}}));
  auto const missing = wait_answer(*manager, client, id);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ((*missing)["error"]["code"], "bad_request");
  EXPECT_EQ((*missing)["error"]["message"], "the stream has no ripple table R9");
}

TEST_F(Server, RippleImportRefusesMalformedFiles) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::vector<std::pair<std::string, std::string>> const refused = {
      {"", "the CSV needs a header row"},
      {"not a ripple file", "the CSV needs a header row"},
      {"{ broken", "the file is not JSON"},
      {"[1, 2]", "a ripple table must be an object with the ripple table fields"},
      {"# format=logmag\nf1,f2,max\n1,2,3\n", "the CSV needs a header row"},
      {"# trace=1 format=sometimes\nf1,f2,max\n1,2,3\n", "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {"# trace=1\nf1,f2\n1,2\n", "the CSV row is not f1,f2,max"},
      {"# trace=1\nf1,f2,max\n1,2\n", "the CSV row is not f1,f2,max"},
      {"# trace=1\nf1,f2,max\na,b,c\n", "the CSV row is not f1,f2,max"},
      {R"({"id": "R1", "bands": [{"f1": 0, "f2": 1}]})", "ripple R1: bands are not {f1, f2, max} numbers"},
      {R"({"id": "R1", "bands": []})", "ripple R1: a table needs at least one band"},
      {R"({"id": "R1", "format": "sometimes", "bands": [{"f1": 0, "f2": 1, "max": 1}]})",
       "ripple R1: format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {R"({"id": "R1", "trace_no": 13, "bands": [{"f1": 0, "f2": 1, "max": 1}]})", "ripple R1: trace_no is not within 1-12"},
  };
  int id = 110;
  for(auto const &[file, reason] : refused) {
    manager->request(client, request(++id, "measure.ripple.import", {{"device", device}, {"stream", "spectrum"}, {"file", file_json(file)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << file;
    ASSERT_TRUE(answer->contains("error")) << file << " " << answer->dump();
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file;
    EXPECT_EQ((*answer)["error"]["message"], reason) << file;
  }
}

TEST_F(Server, MeasureStoreClearSaveLoadRoundTrip) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(80, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const stored = wait_answer(*manager, client, 80);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const first = (*stored)["result"].value("file", nlohmann::json{});
  ASSERT_TRUE(first.contains("base64")) << first.dump();
  // byte-exact
  manager->request(client, request(81, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const saved = wait_answer(*manager, client, 81);
  ASSERT_TRUE(saved.has_value());
  EXPECT_EQ((*saved)["result"]["file"], first);
  manager->request(client, request(82, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"file", first}}));
  auto const loaded = wait_answer(*manager, client, 82);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], first);
  manager->request(client, request(83, "measure.save", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const again = wait_answer(*manager, client, 83);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ((*again)["result"]["file"], first);
  manager->request(client, request(84, "measure.clear", {{"device", device}, {"stream", "spectrum"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 84).has_value());
  manager->request(client, request(85, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const emptied = wait_answer(*manager, client, 85);
  ASSERT_TRUE(emptied.has_value());
  EXPECT_EQ((*emptied)["error"]["code"], "bad_request");
  EXPECT_EQ((*emptied)["error"]["message"], "trace 1 has no memory 1");
}

TEST_F(Server, MeasureLoadRefusesAMalformedOrMismatchedFile) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  std::vector<std::pair<nlohmann::json, std::string>> const refused = {
      {nlohmann::json{{"base64", "not base64!"}}, "a base64 string has a length that is a multiple of 4"},
      {nlohmann::json(nullptr), "there is no file"},
      {frame_file(load_test_frame("rx", "trace[1]", "dBm")), "the file's stream is not spectrum"},
      {frame_file(load_test_frame("spectrum", "trace[1]", "dBµV")), "the file's channels do not match the stream's"},
      {frame_file(load_test_frame("spectrum", "trace[1]", "dBm", true)), "the file's frame is 2-D"},
  };
  int id = 86;
  for(auto const &[file, why] : refused) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", file}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request") << file.dump();
    EXPECT_EQ((*answer)["error"]["message"], why) << file.dump();
  }
}

TEST_F(Server, MeasureLoadRefusesAMemoryWithoutPoints) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  device::Frame frame;
  frame.stream = "s_parameters";
  frame.x = device::Axis{.points = std::vector<double>{}, .unit = "Hz"};
  frame.channels.push_back(device::Channel{.id = "s11", .unit = "", .data = std::vector<std::complex<float>>{}});
  frame.provenance.emplace_back(device::Id{"touchstone"}, device::Value{true});
  auto const loaded = call("measure.load", {{"device", device}, {"stream", "s_parameters"}, {"trace", 1}, {"file", frame_file(frame)}}, client);
  EXPECT_NE(loaded.dump().find("the file's frame has no points"), std::string::npos) << loaded.dump();
  call("measure.set", {{"device", device}, {"stream", "s_parameters"}, {"traces", nlohmann::json::array({{{"id", 1}, {"math", "/T1M1"}}})}}, client);
  EXPECT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) { return head.contains("measure"); }).has_value());
}

nlohmann::json file_measure(nlohmann::json const &file) { return frame_header(file_text(file)).at("measure"); }

TEST_F(Server, MeasureStoreFromATraceRecordsItsMode) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  // The list names trace 2 only, so every other is blank.
  manager->request(client,
                   request(94, "measure.set",
                           {{"device", device}, {"stream", "spectrum"}, {"traces", nlohmann::json::array({{{"id", 2}, {"mode", "max_hold"}}})}}));
  ASSERT_TRUE(wait_answer(*manager, client, 94).has_value());
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 3;
              }).has_value());
  std::vector<std::pair<std::uint32_t, std::string>> const refusals{
      {13, "trace is not within 1-12"}, {1, "trace 1 is blank"}, {3, "trace 3 is blank"}};
  int id = 110;
  for(auto const &[trace, message] : refusals) {
    manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", trace}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    EXPECT_EQ((*answer)["error"]["message"], message);
  }
  manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const stored = wait_answer(*manager, client, id);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const measure = file_measure((*stored)["result"]["file"]);
  EXPECT_EQ(measure["trace_mode"], "max_hold");
  manager->request(client, request(++id, "measure.save", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}}));
  auto const saved = wait_answer(*manager, client, id);
  ASSERT_TRUE(saved.has_value());
  EXPECT_EQ((*saved)["result"]["file"], (*stored)["result"]["file"]);
  auto const third = [&](std::string const &method, nlohmann::json const &extra) {
    nlohmann::json params{{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"memory", 3}};
    params.update(extra);
    return this->call(method, std::move(params), client);
  };
  EXPECT_EQ(third("measure.save", nlohmann::json::object())["error"]["message"], "trace 2 has no memory 3");
  EXPECT_EQ(third("measure.load", {{"file", (*stored)["result"]["file"]}})["result"]["file"], (*stored)["result"]["file"]);
  EXPECT_TRUE(third("measure.clear", {{"memory", 1}}).contains("result"));
  EXPECT_EQ(third("measure.save", nlohmann::json::object())["result"]["file"], (*stored)["result"]["file"]);
  EXPECT_EQ(third("measure.save", {{"memory", 1}})["error"]["message"], "trace 2 has no memory 1");
  EXPECT_EQ(third("measure.save", {{"memory", 5}})["error"]["message"], "memory is not within 1-4");
}

std::vector<float> channel_levels(std::string const &bytes, std::size_t channel) {
  auto const decoded = device::decode_frame(bytes);
  EXPECT_TRUE(decoded.has_value());
  if(!decoded.has_value()) {
    return {};
  }
  return std::get<std::vector<float>>(decoded->second.channels.at(channel).data);
}

TEST_F(Server, AStoreKeepsTheChannelOfTheNamedTraceAlone) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array({{{"id", 1}}, {{"id", 2}, {"mode", "min_hold"}}, {{"id", 3}, {"mode", "average"}}});
  manager->request(client, request(150, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 150).has_value());
  std::string last;
  for(auto const end = std::chrono::steady_clock::now() + limit; last.empty() && std::chrono::steady_clock::now() < end;) {
    if(auto const message = next_message(*manager, client, std::chrono::milliseconds(200)); message.has_value() && message->frame != nullptr) {
      auto const head = frame_header(message->frame);
      if(head.contains("measure") && head["measure"]["traces"].size() == 3 &&
         head["measure"]["traces"][1]["count"].get<int>() >= 2) { // a hold of one sweep is the sweep
        last = *message->frame;                                   // the last one already, when the device stops before the next
      }
    }
  }
  ASSERT_FALSE(last.empty());
  // Stopped, so that the last frame message is the frame the store takes: under "latest" an earlier one may be dropped.
  manager->request(
      client, request(151, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"continuous", false})})}}));
  while(auto const message = next_message(*manager, client, std::chrono::milliseconds(500))) {
    if(message->frame != nullptr) {
      last = *message->frame;
    }
  }
  auto const live = device::decode_frame(last);
  ASSERT_TRUE(live.has_value());
  ASSERT_EQ(live->second.channels.size(), 3U);
  EXPECT_NE(channel_levels(last, 0), channel_levels(last, 1));
  int id = 160;
  for(std::uint32_t const trace : {1U, 2U, 3U}) {
    manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", trace}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    ASSERT_TRUE(answer->contains("result")) << answer->dump();
    auto const bytes = std::get<device::Bytes>(device::value_from_json((*answer)["result"]["file"], device::Type::bytes).value());
    std::string file(bytes.size(), '\0');
    std::ranges::transform(bytes, file.begin(), [](std::byte byte) { return std::to_integer<char>(byte); });
    auto const stored = device::decode_frame(file);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->second.sequence, live->second.sequence);
    ASSERT_EQ(stored->second.channels.size(), 1U) << "trace " << trace;
    EXPECT_EQ(channel_levels(file, 0), channel_levels(last, trace - 1)) << "trace " << trace;
  }
}

TEST_F(Server, AStoredVnaMemoryCarriesTheServersDelay) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  int id = 140;
  manager->request(client, request(++id, "measure.store", {{"device", device}, {"stream", "s_parameters"}}));
  auto const stored = wait_answer(*manager, client, id);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  auto const measure = file_measure((*stored)["result"]["file"]);
  EXPECT_EQ(measure["trace_mode"], "clear_write");
  ASSERT_TRUE(measure.contains("delay")) << measure.dump();
  ASSERT_EQ(measure["delay"].size(), 1U);
  EXPECT_EQ(measure["delay"][0].size(), 501U);
  EXPECT_TRUE(measure["delay"][0][250].is_number());
  ASSERT_EQ(measure["unwrap"].size(), 1U) << measure.dump();
  EXPECT_EQ(measure["unwrap"][0].size(), 501U);
  EXPECT_TRUE(measure["unwrap"][0][250].is_number());
  manager->request(
      client, request(++id, "measure.load", {{"device", device}, {"stream", "s_parameters"}, {"trace", 2}, {"file", (*stored)["result"]["file"]}}));
  auto const loaded = wait_answer(*manager, client, id);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], (*stored)["result"]["file"]);
}

TEST_F(Server, ATouchstoneFileIsLoadedAsAMemory) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:vna?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  int id = 160;
  auto const load = [&](std::string const &source, std::string_view text) {
    nlohmann::json const traces = nlohmann::json::array({{{"id", 2}, {"mode", "clear_write"}, {"source", source}}});
    manager->request(client, request(++id, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"traces", traces}}));
    auto const set = wait_answer(*manager, client, id).value_or(nlohmann::json::object());
    EXPECT_TRUE(set.contains("result")) << set.dump();
    manager->request(client,
                     request(++id, "measure.load", {{"device", device}, {"stream", "s_parameters"}, {"trace", 2}, {"file", file_json(text)}}));
    return wait_answer(*manager, client, id).value_or(nlohmann::json::object());
  };
  std::string_view const two = "! two ports\n# MHz S RI R 50\n1 0.1 0 0.2 0 0.3 0 0.4 0\n2 0.1 0 0.2 -0.5 0.3 0 0.4 0\n";
  auto const loaded = load("s21", two);
  ASSERT_TRUE(loaded.contains("result")) << loaded.dump();
  auto const frame = device::decode_frame(file_text(loaded["result"]["file"]));
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(std::get<std::vector<double>>(frame->second.x.points), (std::vector<double>{1e6, 2e6}));
  EXPECT_EQ(frame->second.channels.front().id, "s21");
  EXPECT_EQ(std::get<std::vector<std::complex<float>>>(frame->second.channels.front().data),
            (std::vector<std::complex<float>>{{0.2F, 0.0F}, {0.2F, -0.5F}}));
  std::string_view const one = "# Hz S DB R 50\n1000000 -20 0\n2000000 -20 90\n";
  auto const single = load("s11", one);
  EXPECT_TRUE(single.contains("result")) << single.dump();
  EXPECT_EQ(load("s21", one)["error"]["message"], "the file has one port and no s21");
  EXPECT_EQ(load("s11", "# Hz S DB R 50\n1 2\n")["error"]["message"], "line 2: a two-port line holds 9 numbers");
}

TEST_F(Server, MeasureLoadFitsAProcessedFrameByChannelId) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  nlohmann::json const traces = nlohmann::json::array({{{"id", 1}, {"mode", "max_hold"}}, {{"id", 2}, {"mode", "average"}, {"count", 4}}});
  manager->request(client, request(120, "measure.set", {{"device", device}, {"stream", "spectrum"}, {"traces", traces}}));
  ASSERT_TRUE(wait_answer(*manager, client, 120).has_value());
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &head) {
                return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() >= 3;
              }).has_value());
  manager->request(client, request(121, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const stored = wait_answer(*manager, client, 121);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  // The load fits the channel by id, not by position.
  manager->request(client,
                   request(122, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"trace", 2}, {"file", (*stored)["result"]["file"]}}));
  auto const loaded = wait_answer(*manager, client, 122);
  ASSERT_TRUE(loaded.has_value());
  ASSERT_TRUE(loaded->contains("result")) << loaded->dump();
  EXPECT_EQ((*loaded)["result"]["file"], (*stored)["result"]["file"]);
}

TEST_F(Server, MeasureLoadRefusesAFileHeaderWhoseTraceModeIsNotValid) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  auto file = [](nlohmann::json const &measure) {
    device::Frame const frame = load_test_frame("spectrum", "trace[1]", "dBm");
    return file_json(device::encode_frame(frame, "d1", nlohmann::json{{"measure", measure}}));
  };
  std::vector<std::pair<nlohmann::json, std::string>> const refused = {
      {file({{"trace_mode", "blank"}}), "the file's trace_mode is not a trace mode"},
      {file(nlohmann::json::object()), "the file's trace_mode is not a trace mode"},
  };
  int id = 131;
  for(auto const &[bad_file, message] : refused) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", bad_file}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    EXPECT_EQ((*answer)["error"]["message"], message);
  }
}

TEST_F(Server, MeasureStoreRefusesTheTraceBeforeTheNoFrameYet) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // No watch: the memory holds no frame, and the refusals still name the trace first.
  manager->request(client, request(132, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 3}}));
  auto const blank = wait_answer(*manager, client, 132);
  ASSERT_TRUE(blank.has_value());
  EXPECT_EQ((*blank)["error"]["code"], "bad_request");
  EXPECT_EQ((*blank)["error"]["message"], "trace 3 is blank");
  manager->request(client, request(133, "measure.store", {{"device", device}, {"stream", "spectrum"}, {"trace", 13}}));
  auto const ranged = wait_answer(*manager, client, 133);
  ASSERT_TRUE(ranged.has_value());
  EXPECT_EQ((*ranged)["error"]["code"], "bad_request");
  EXPECT_EQ((*ranged)["error"]["message"], "trace is not within 1-12");
}

TEST_F(Server, MeasureStoreWithNoFrameYetIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(3, "measure.store", {{"device", device}, {"stream", "spectrum"}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "no frame yet");
}

TEST_F(Server, MeasureLoadOfAFileWithoutAMeasureHeaderIsAccepted) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(
      client,
      request(3, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[1]", "dBm"))}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  manager->request(client, request(4, "measure.save", {{"device", device}, {"stream", "spectrum"}}));
  auto const saved = wait_answer(*manager, client, 4);
  ASSERT_TRUE(saved.has_value());
  auto const value = device::value_from_json((*saved)["result"]["file"]);
  ASSERT_TRUE(value.has_value());
  auto const &raw = std::get<device::Bytes>(value.value());
  std::string bytes(raw.size(), '\0');
  for(std::size_t index = 0; index < raw.size(); ++index) {
    bytes[index] = static_cast<char>(raw[index]);
  }
  EXPECT_EQ(frame_header(bytes)["measure"]["trace_mode"], "clear_write");
}

TEST_F(Server, MeasureLoadRefusesAFileThatIsNoFrameMessage) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  // The bytes "hello".
  manager->request(client,
                   request(3, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", nlohmann::json{{"base64", "aGVsbG8="}}}}));
  auto const answer = wait_answer(*manager, client, 3);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "a frame message holds fewer bytes than its header length names");
}

TEST_F(Server, MeasureLoadWithoutAFileIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client, request(140, "measure.load", {{"device", device}, {"stream", "spectrum"}}));
  auto const answer = wait_answer(*manager, client, 140);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("error")) << answer->dump();
  EXPECT_EQ((*answer)["error"]["code"], "bad_request");
  EXPECT_EQ((*answer)["error"]["message"], "file is missing");
}

TEST_F(Server, MeasureLoadChecksUnitsOnlyAgainstAFrameTheDeviceHas) {
  // None is checked while the device has no frame yet.
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  manager->request(client,
                   request(141, "measure.load",
                           {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[1]", "dBµV"))}}));
  auto const answer = wait_answer(*manager, client, 141);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
}

TEST_F(Server, MeasureLoadFitsAChannelTheDevicesLastFrameLacks) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer?speed=1000");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  ASSERT_TRUE(wait_frame_header(*manager, client, [](nlohmann::json const &) { return true; }).has_value());
  manager->request(client, request(150, "device.unwatch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, 150).has_value());
  // Trace 2 comes on after the last frame was taken: the frame has trace[1] only.
  manager->request(client, request(151, "device.write",
                                   {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"trace[2].enabled", true})})}}));
  auto const written = wait_answer(*manager, client, 151);
  ASSERT_TRUE(written.has_value());
  ASSERT_TRUE(written->contains("result")) << written->dump();
  manager->request(client,
                   request(152, "measure.load",
                           {{"device", device}, {"stream", "spectrum"}, {"file", frame_file(load_test_frame("spectrum", "trace[2]", "dBµV"))}}));
  auto const answer = wait_answer(*manager, client, 152);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
}

TEST_F(Server, AnUnreadableLimitRippleOrTransducerFileIsRefusedWithItsReason) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  std::string const header = "# unit=dBm interp=lin";
  std::vector<std::array<std::string, 3>> const imports{
      // method, file, the refusal
      {"limit", header + " format=loud\nx,y\n1,2\n", "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap"},
      {"limit", R"({"id":"L1","kind":"upper","points":[{"x":1,"y":2},{"x":2,"y":2}],"trace_no":13})", "limit L1: trace_no is not within 1-12"},
      {"ripple", "# trace=13\nf1,f2,max\n1,2,3\n", "ripple R1: trace_no is not within 1-12"},
      {"ripple", std::string(65537, ' '), "the file is too large"},
      {"transducer", "f,db\n1,2\n", "the CSV needs a header row"},
      {"transducer", "# kind=loss name=a\nx,y\n1,2\n", "the CSV row is not f,db"},
      {"transducer", "# kind=loss name=a\nf,db\n1;2\n", "the CSV row is not f,db"},
      {"transducer", "{", "the file is not JSON"},
      {"transducer", "[1]", "a transducer must be an object with the transducer fields"},
      {"transducer", R"({"name":"a","kind":"lens"})", "transducer a: kind is not loss, gain or antenna"},
      {"transducer", R"({"name":"a","kind":"loss","points":[[1]]})", "transducer a: points are not [Hz, dB] pairs"},
      {"transducer", R"({"name":"a","kind":"loss","points":1})", "transducer a: points are not [Hz, dB] pairs"},
      {"transducer", std::string(65537, ' '), "the file is too large"},
  };
  int id = 300;
  auto const refusal = [&](std::string const &method, nlohmann::json params) -> std::string {
    params["device"] = device;
    params["stream"] = "spectrum";
    manager->request(client, request(++id, method, std::move(params)));
    auto const answer = wait_answer(*manager, client, id);
    if(!answer.has_value() || !answer->contains("error")) {
      return "not refused";
    }
    EXPECT_EQ((*answer)["error"]["code"], "bad_request");
    return (*answer)["error"]["message"].get<std::string>();
  };
  for(auto const &[kind, file, why] : imports) {
    EXPECT_EQ(refusal("measure." + kind + ".import", {{"file", file_json(file)}}), why) << kind << ": " << file.substr(0, 80);
  }
  for(std::string const kind : {"limit", "ripple", "transducer"}) {
    EXPECT_EQ(refusal("measure." + kind + ".import", nlohmann::json::object()), "file is missing") << kind;
  }
  EXPECT_EQ(refusal("measure.limit.export", {{"id", 1}}), "id is not a string");
  EXPECT_EQ(refusal("measure.ripple.export", nlohmann::json::object()), "id is not a string");
  EXPECT_EQ(refusal("measure.limit.export", {{"id", "L1"}}), "the stream has no limit line L1");
  EXPECT_EQ(refusal("measure.ripple.export", {{"id", "R1"}}), "the stream has no ripple table R1");
  EXPECT_EQ(refusal("measure.transducer.export", {{"name", "a"}}), "the stream has no transducer a");
  // Windows line ends and blank rows.
  EXPECT_EQ(refusal("measure.limit.import", {{"file", file_json("# unit=dBm interp=lin\r\n\r\nx,y\r\n1,0\r\n2,0\r\n")}}), "not refused");
  EXPECT_EQ(refusal("measure.ripple.import", {{"file", file_json("# trace=1\nf1,f2,max\n99000000,101000000,3\n")}}), "not refused");
  EXPECT_EQ(refusal("measure.transducer.import", {{"file", file_json(R"({"name":"a","kind":"loss","points":[[1,0],[2,0]]})")}}), "not refused");
  EXPECT_EQ(refusal("measure.limit.export", {{"id", "L1"}, {"format", "xml"}}), "format is not json or csv");
  EXPECT_EQ(refusal("measure.ripple.export", {{"id", "R1"}, {"format", 1}}), "format is not json or csv");
  EXPECT_EQ(refusal("measure.transducer.export", {{"name", "a"}, {"format", "xml"}}), "format is not json or csv");
}

TEST_F(Server, AnExportedLimitLineAndRippleTableImportAsTheyWere) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  auto const call = [&](std::string const &method, nlohmann::json params) {
    params["device"] = device;
    params["stream"] = "spectrum";
    auto const answer = this->call(method, std::move(params), client);
    EXPECT_TRUE(answer.contains("result")) << method << answer.dump();
    return answer.value("result", nlohmann::json{});
  };
  auto const line = nlohmann::json::parse(
      R"({"id":"mask","name":"the mask","kind":"lower","interp":"log","unit":"dB","channel":"trace[1]","trace_no":2,
          "relative":true,"reference":"ref_level","points":[{"x":9000000,"y":-10},{"x":110000000,"y":-30.5}]})");
  auto const table =
      nlohmann::json::parse(R"({"id":"flat","name":"the band","format":"mag","trace_no":3,"bands":[{"f1":9000000,"f2":110000000,"max":1.5}]})");
  auto const imported_line = call("measure.limit.import", {{"file", file_json(line.dump())}})["limits"];
  auto const imported_table = call("measure.ripple.import", {{"file", file_json(table.dump())}})["ripple"];
  ASSERT_EQ(imported_line.size(), 1U);
  ASSERT_EQ(imported_table.size(), 1U);
  EXPECT_EQ(imported_line[0], line);
  EXPECT_EQ(imported_table[0], table);
  EXPECT_EQ(nlohmann::json::parse(file_text(call("measure.limit.export", {{"id", "mask"}})["file"])), line);
  EXPECT_EQ(nlohmann::json::parse(file_text(call("measure.ripple.export", {{"id", "flat"}})["file"])), table);
  EXPECT_EQ(file_text(call("measure.ripple.export", {{"id", "flat"}, {"format", "csv"}})["file"]),
            "# trace=3 format=mag\nf1,f2,max\n9e+06,1.1e+08,1.5\n");
}

TEST_F(Server, AMemoryFilesDelayKeepsNonFiniteValuesAndAMalformedOneIsRefused) {
  ClientId const client = hello();
  std::string const device = open_device(client, "sim:analyzer");
  ASSERT_FALSE(device.empty());
  watch(client, device);
  device::Frame const frame = load_test_frame("spectrum", "trace[1]", "dBm");
  auto const file = [&frame](nlohmann::json const &delay) {
    return frame_file(frame, nlohmann::json{{"measure", {{"trace_mode", "clear_write"}, {"delay", delay}}}});
  };
  int id = 500;
  auto const load = [&](nlohmann::json const &bytes) {
    manager->request(client, request(++id, "measure.load", {{"device", device}, {"stream", "spectrum"}, {"file", bytes}}));
    auto const answer = wait_answer(*manager, client, id);
    return answer.has_value() ? *answer : nlohmann::json{};
  };
  nlohmann::json const not_arrays = 1;
  for(auto const &delay : {not_arrays, nlohmann::json::array({1}), nlohmann::json::array({{1, "soon"}}), nlohmann::json::array({{1, true}})}) {
    auto const answer = load(file(delay));
    ASSERT_TRUE(answer.contains("error")) << delay.dump();
    EXPECT_EQ(answer["error"]["message"], "the file's delay is not an array of arrays") << delay.dump();
  }
  for(auto const &values : {nlohmann::json{"nan", "inf"}, nlohmann::json{"-inf", 2.5}}) {
    auto const answer = load(file(nlohmann::json::array({values})));
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
    auto const saved = file_text(answer["result"]["file"]);
    EXPECT_EQ(frame_header(saved)["measure"]["delay"][0], values) << saved.substr(4);
  }
}

} // namespace
