// `device.schema`'s jobs: what they are for every plugin's schema, and that a request is refused as unsupported exactly
// when its job is not offered.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "job_internal.hpp"
#include "jobs_internal.hpp"
#include "manager_test.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"

namespace {

namespace device = rfbench::device;
using nlohmann::json;
using rfbench::server::jobs_of;
using server_test::wait_event;

json jobs(json const &schema) {
  auto const decoded = device::schema_from_json(schema);
  EXPECT_TRUE(decoded.has_value()) << schema.dump();
  return decoded.has_value() ? jobs_of(*decoded) : json();
}

TEST(Jobs, ADevicesNumberThatIsNotFiniteIsNone) {
  using namespace std::chrono_literals;
  using rfbench::server::patience_of;
  double const infinity = std::numeric_limits<double>::infinity();
  double const none = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(rfbench::server::number_in({{"rate", device::Value{none}}}, "rate"), std::nullopt);
  EXPECT_EQ(rfbench::server::number_in({{"rate", device::Value{infinity}}}, "rate"), std::nullopt);
  EXPECT_EQ(patience_of(none), 0s);
  EXPECT_EQ(patience_of(-1), 0s);
  EXPECT_EQ(patience_of(0.5), 500ms);
  EXPECT_EQ(patience_of(infinity), 24h);
  EXPECT_EQ(patience_of(1e300), 24h);
}

// The web UI's coverage test reads this file.
TEST(JobsGolden, OfEveryPluginsSchema) {
  std::filesystem::path const fixtures = std::filesystem::path{RFBENCH_PROJECT_DOC} / ".." / "webui" / "src" / "lib" / "fixtures";
  json out = json::object();
  for(auto const &file : std::filesystem::directory_iterator{fixtures}) {
    std::ifstream stream{file.path()};
    auto const schema = json::parse(stream, nullptr, false);
    if(file.path().filename() != "jobs.json" && schema.is_object() && schema.contains("parameters")) {
      out[file.path().stem().string()] = jobs(schema);
    }
  }
  EXPECT_GT(out.size(), 25U);
  rfbench::conformance::expect_golden("jobs.json", out);
}

json tagged(std::string const &tag, json extra = json::object()) {
  extra.update({{"id", tag}, {"tag", tag}});
  return extra;
}

json without(json schema, std::string const &tag) {
  auto &list = schema["parameters"];
  list.erase(std::ranges::find_if(list, [&](json const &one) { return one["tag"] == tag; }));
  return schema;
}

TEST(Jobs, ANetworkAnalyzerAndACalibrationModuleGoByTheirTags) {
  json vna{{"actions", json::array({{{"id", "single"}, {"tag", "spectrum.single_sweep"}}})}, {"parameters", json::array()}};
  for(char const *const tag :
      {"vna.calibration", "spectrum.start", "spectrum.stop", "spectrum.points", "vna.if_bandwidth", "generator.level", "spectrum.continuous"}) {
    vna["parameters"].push_back(tagged(tag));
  }
  vna["parameters"].push_back(tagged("vna.parameters", {{"type", "choice"}, {"choices", {{{"id", "all"}, {"tag_value", "s11,s21,s12,s22"}}}}}));
  EXPECT_EQ(jobs(vna)["vna"], json({{"ports", 2}}));
  EXPECT_FALSE(jobs(vna).contains("ecal"));
  EXPECT_FALSE(jobs(without(vna, "vna.if_bandwidth")).contains("vna"));
  EXPECT_FALSE(jobs(without(vna, "vna.calibration")).contains("vna"));
  EXPECT_FALSE(jobs(without(vna, "spectrum.continuous")).contains("vna"));

  json const ecal{{"parameters", {tagged("ecal.port_standard"), tagged("ecal.coefficient_set"), tagged("ecal.coefficients"), tagged("ecal.stable")}}};
  EXPECT_EQ(jobs(ecal), json({{"ecal", {{"ports", 1}}}}));
  EXPECT_EQ(jobs(without(ecal, "ecal.coefficients")), json::object());
}

TEST(Jobs, ALevelCalibrationIsForAReceiverThatReadsFullScale) {
  json const stream{{"id", "iq"}, {"kind", "iq"}, {"channels", json::array({"iq"})}};
  json const sdr{{"streams", json::array({stream})},
                 {"parameters",
                  {tagged("spectrum.center"), tagged("iq.center", {{"access", "read"}}), tagged("iq.sample_rate"),
                   tagged("spectrum.ref_level", {{"unit", "dBFS"}})}}};
  EXPECT_EQ(jobs(sdr)["level"], json({{"limit_dbm", -20.0}, {"margin_db", 20.0}}));
  EXPECT_TRUE(jobs(sdr)["response"]);
  EXPECT_TRUE(jobs(sdr)["record"]);
  json dbm = sdr;
  dbm["parameters"][3]["unit"] = "dBm";
  EXPECT_FALSE(jobs(dbm).contains("level"));
  json no_stream = sdr;
  no_stream["streams"] = json::array();
  EXPECT_FALSE(jobs(no_stream).contains("level"));
  EXPECT_FALSE(jobs(without(sdr, "spectrum.center")).contains("level")); // the IQ center cannot be written
  json replay = sdr;
  replay["parameters"][2]["access"] = "read";
  EXPECT_FALSE(jobs(replay).contains("record")) << "a recording is not recorded again";
}

TEST(Jobs, ASweptSpectrumIsNotANetworkAnalyzers) {
  json const analyzer{{"streams", {{{"id", "spectrum"}, {"channels", {"trace"}}}, {{"id", "empty"}}}},
                      {"parameters", {tagged("spectrum.start"), tagged("spectrum.stop"), tagged("spectrum.center"), tagged("spectrum.span")}}};
  EXPECT_EQ(jobs(analyzer), json({{"autoset", true}, {"response", true}, {"run", {"spectrum"}}}));
  EXPECT_FALSE(jobs(without(analyzer, "spectrum.span")).contains("response"));
  json network = analyzer;
  network["parameters"].push_back(tagged("vna.parameters"));
  EXPECT_EQ(jobs(network), json::object());
}

// Every request of a job, on every simulated device in every mode.
class JobRequests : public server_test::Server {
protected:
  void SetUp() override {
    // the module is listed only when configured
    manager = std::make_unique<server_test::DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS},
                                                           std::vector<std::string>{"sim:ecal"});
  }

  // Refused as unsupported or not; an operation it started is ended.
  bool accepted(std::string const &method, json params) {
    auto const answer = call(method, std::move(params));
    last = answer.dump();
    EXPECT_TRUE(answer.contains("result") || answer.contains("error")) << method;
    if(answer.contains("error")) {
      EXPECT_NE(answer["error"]["code"], "busy") << method << answer.dump();
      return answer["error"]["code"] != "unsupported";
    }
    if(answer["result"].contains("operation")) {
      // not waited for: the operation may be done before the answer comes
      manager->request(client, request(++next_id, "operation.cancel", {{"operation", answer["result"]["operation"]}}));
      EXPECT_TRUE(wait_event(*manager, client, "operation.done").has_value()) << method;
    } else if(method == "record.start") {
      auto const name = answer["result"]["name"];
      call("record.stop", {{"device", params_device}});
      // the writer ends on its own time; one that got no samples leaves no file
      auto const end = std::chrono::steady_clock::now() + server_test::limit;
      while(call("recordings.delete", {{"name", name}}).value(json::json_pointer("/error/code"), "") == "busy" &&
            std::chrono::steady_clock::now() < end) {
      }
    }
    return true;
  }

  // The jobs of the schema the device has now.
  json watch_jobs(std::string const &id) {
    manager->request(client, request(++next_id, "device.watch", {{"device", id}}));
    auto const event = wait_event(*manager, client, "device.schema");
    call("device.unwatch", {{"device", id}});
    EXPECT_TRUE(event.has_value());
    return event.has_value() ? event->value("jobs", json()) : json();
  }

  std::string params_device;
  std::string last; // the answer to the last request of a job
};

TEST_F(JobRequests, AJobIsOfferedExactlyWhenItsRequestIsNotUnsupported) {
  client = hello();
  auto const receiver = open_device(client, "sim:analyzer?speed=1000&seed=2");
  auto const vna = open_device(client, "sim:vna?speed=1000&ecal=12");
  auto const ecal_id = open_device(client, "sim:ecal");
  std::vector<std::string> const devices{open_device(client, "sim:analyzer?speed=1000"), vna, open_device(client, "sim:receiver?speed=1000"),
                                         ecal_id};
  std::set<std::string> offered;
  std::set<std::string> refused;
  for(auto const &id : devices) {
    ASSERT_FALSE(id.empty());
    auto const mode = call("device.read", {{"device", id}, {"ids", {"mode"}}, {"refresh", true}});
    std::vector<std::string> const modes =
        id == devices.front() ? std::vector<std::string>{"analyzer", "generator", "iq", "dpx"} : std::vector<std::string>{""};
    for(auto const &name : modes) {
      if(!name.empty()) {
        call("device.write", {{"device", id}, {"changes", json::array({json::array({"mode", name})})}});
      }
      json const has = watch_jobs(id);
      params_device = id;
      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a job and its method
      auto const check = [&](std::string const &job, std::string const &method, json params) {
        bool const offer = has.contains(job);
        (offer ? offered : refused).insert(job);
        EXPECT_EQ(accepted(method, std::move(params)), offer) << id << " " << name << " " << method << " " << has.dump();
      };
      check("autoset", "device.autoset", {{"device", id}});
      check("preset", "device.preset", {{"device", id}});
      check("run", "run.start", {{"device", id}, {"stream", "spectrum"}});
      check("level", "calibration.level.run", {{"device", id}});
      check("response", "response.run", {{"device", id}});
      check("record", "record.start", {{"device", id}, {"seconds", 1}});
      check("vna", "calibration.clear", {{"device", id}});
      // Its own request, a device that has one is the other side.
      bool const generator = has.contains("generator");
      (generator ? offered : refused).insert("generator");
      if(id != receiver) {
        bool const used = accepted("response.run", {{"device", receiver}, {"generator", id}, {"start", 90e6}, {"stop", 110e6}, {"level_dbm", -40}});
        EXPECT_EQ(used, generator) << id << " " << name;
      }
      bool const module_offered = has.contains("ecal");
      (module_offered ? offered : refused).insert("ecal");
      EXPECT_EQ(accepted("calibration.detect", {{"device", vna}, {"ecal", id}}), module_offered) << id << " " << name << " " << last;
    }
  }
  // Both sides of every job were seen.
  std::set<std::string> const all{"autoset", "ecal", "generator", "level", "preset", "record", "response", "run", "vna"};
  EXPECT_EQ(offered, all);
  EXPECT_EQ(refused, all);
}

} // namespace
