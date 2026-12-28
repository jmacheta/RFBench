// The simulated network analyzer behind its error box, cabled to the simulated calibration module: a corrected frame must equal
// the simulated device under test.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"

#include "rfbench/test_support/posix.hpp"
#include "sim_internal.hpp"

#include "calibration.hpp"
#include "calibration_internal.hpp"

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
namespace device = rfbench::device;
using nlohmann::json;

constexpr auto limit = std::chrono::seconds(30);

class CalibrationTest : public ::testing::Test {
protected:
  void SetUp() override {
    data = std::filesystem::temp_directory_path() /
           ("rfbench_cal_" + std::to_string(getpid()) + "_" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(data);
    setenv("XDG_DATA_HOME", data.string().c_str(), 1); // NOLINT(concurrency-mt-unsafe): no other thread runs yet
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{"sim:ecal"});
    client = hello();
  }

  void TearDown() override {
    manager.reset();
    std::filesystem::remove_all(data);
  }

  ClientId hello() {
    ClientId const who = manager->connect();
    call("hello", {{"client", "test"}, {"protocol", 2}}, who);
    return who;
  }

  // Every message of a client goes through here, so that no event is lost between two waits.
  std::optional<json> next(ClientId const &who, std::chrono::milliseconds timeout) {
    auto const outgoing = manager->queue(who)->pop(timeout);
    if(!outgoing) {
      return std::nullopt;
    }
    if(auto const *text = std::get_if<json>(&*outgoing); text != nullptr) {
      if(who == client && text->value("event", std::string{}) == "calibration.manual") {
        sessions.push_back((*text)["params"]);
      }
      return std::optional<json>{std::in_place, *text};
    }
    auto decoded = device::decode_frame(*std::get<rfbench::server::EncodedFrame>(*outgoing));
    if(decoded.has_value() && who == client) {
      frame = std::move(decoded->second);
    }
    return std::optional<json>{std::in_place, json::object()};
  }

  std::optional<json> wait(std::function<bool(json const &)> const &wanted, ClientId const &who) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      if(auto const message = next(who, std::chrono::milliseconds(50)); message && wanted(*message)) {
        return std::optional<json>{std::in_place, *message};
      }
    }
    return std::nullopt;
  }

  json call(std::string const &method, json params, ClientId const &who) {
    int const id = ++next_id;
    manager->request(who, {{"id", id}, {"method", method}, {"params", std::move(params)}});
    auto const answer = wait([id](json const &message) { return message.value("id", 0) == id; }, who);
    EXPECT_TRUE(answer.has_value()) << method;
    return answer.value_or(json::object());
  }

  json call(std::string const &method, json params = json::object()) { return call(method, std::move(params), client); }

  json ok(std::string const &method, json params = json::object()) {
    json const answer = call(method, std::move(params));
    EXPECT_TRUE(answer.contains("result")) << method << " " << answer.dump();
    return answer.value("result", json::object());
  }

  static std::string code_of(json const &answer) { return answer.contains("error") ? answer["error"].value("code", std::string{}) : std::string{}; }

  std::string open(std::string const &address) {
    std::string const id = ok("device.open", {{"address", address}}).value("device", std::string{});
    return id;
  }

  // A manager that is given the VNA's address knows its serial, which a saved calibration needs.
  void configure(std::string const &address) {
    manager =
        std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{"sim:ecal", address});
    client = hello();
  }

  // The VNA is watched so that its frames arrive.
  void bench(std::string const &vna_options = "speed=20&ecal=12", std::string const &ecal_options = "") {
    ecal = open("sim:ecal" + (ecal_options.empty() ? "" : "?" + ecal_options));
    vna = open("sim:vna?" + vna_options);
    ok("device.watch", {{"device", vna}});
  }

  json values(std::string const &device_id) { return ok("device.read", {{"device", device_id}, {"refresh", true}}).value("values", json::object()); }

  void write(std::string const &device_id, std::string const &id, json value) {
    ok("device.write", {{"device", device_id}, {"changes", json::array({json::array({id, std::move(value)})})}});
  }

  [[nodiscard]] json request(json const &extra = json::object()) const {
    json params{{"device", vna}, {"ecal", ecal}, {"stimulus_dbm", -20}};
    params.update(extra);
    return params;
  }

  // `on_note` runs on every progress note.
  json operate(std::string const &method, json params,
               std::function<void(std::string const &note, std::string const &operation)> const &on_note = {}) {
    notes.clear();
    json started = call(method, std::move(params));
    if(!started.contains("result")) {
      return started;
    }
    std::string const operation = started["result"].value("operation", std::string{});
    auto const done = wait(
        [&](json const &message) {
          if(message.value("event", std::string{}) == "operation.progress") {
            notes.push_back(message["params"].value("note", std::string{}));
            double const fraction = message["params"].value("fraction", -1.0);
            EXPECT_GE(fraction, notes.size() == 1 ? 0 : last_fraction) << notes.back();
            EXPECT_LE(fraction, 1) << notes.back();
            last_fraction = fraction;
            if(on_note) {
              on_note(notes.back(), operation);
            }
          }
          return message.value("event", std::string{}) == "operation.done" && message["params"].value("operation", std::string{}) == operation;
        },
        client);
    EXPECT_TRUE(done.has_value()) << method << " never ended";
    return done ? (*done)["params"] : json::object();
  }

  static std::string error_of(json const &done) { return done.contains("error") ? done["error"].value("message", std::string{}) : std::string{}; }

  // Of a sweep that starts now, by the VNA's clock.
  std::optional<device::Frame> fresh_frame() {
    auto const begin = std::chrono::system_clock::now() + vna_clock_offset;
    frame.reset();
    bool const came = wait([&](json const &) { return frame.has_value() && frame->time_start >= begin; }, client).has_value();
    EXPECT_TRUE(came);
    return came ? std::exchange(frame, std::nullopt) : std::nullopt;
  }

  static std::string provenance(device::Frame const &one, std::string const &id) {
    for(auto const &[key, value] : one.provenance) {
      if(key == id && std::holds_alternative<std::string>(value)) {
        return std::get<std::string>(value);
      }
    }
    return {};
  }

  // Over the points within [from, until].
  static double distance(device::Frame const &one, std::string const &channel, double from = 0, double until = 6e9) {
    static constexpr std::array<std::string_view, 4> names{"s11", "s21", "s12", "s22"};
    auto const slot = static_cast<std::size_t>(std::ranges::find(names, channel) - names.begin());
    auto const found = std::ranges::find(one.channels, channel, &device::Channel::id);
    if(found == one.channels.end()) {
      ADD_FAILURE() << "no channel " << channel;
      return 1e9;
    }
    auto const &data = std::get<std::vector<std::complex<float>>>(found->data);
    auto const &grid = std::get<device::Grid>(one.x.points);
    double worst = 0;
    for(std::size_t point = 0; point < data.size(); ++point) {
      double const frequency = grid.start + ((grid.stop - grid.start) * static_cast<double>(point) / (grid.count - 1));
      if(frequency >= from && frequency <= until) {
        auto const truth = rfbench::plugins::sim::band_pass_s_parameters(frequency).at(slot);
        worst = std::max(worst, std::abs(std::complex<double>{data[point]} - truth));
      }
    }
    return worst;
  }

  void expect_ports_none() {
    json const now = values(ecal);
    for(int port = 1; port <= 4; ++port) {
      EXPECT_EQ(now.value("port[" + std::to_string(port) + "].standard", std::string{}), "none") << "port " << port;
    }
  }

  std::filesystem::path data;
  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::string vna;
  std::string ecal;
  std::optional<device::Frame> frame;
  std::vector<std::string> notes;
  double last_fraction = 0;   // of the operation's progress
  std::vector<json> sessions; // the client's calibration.manual events, not yet looked at
  std::chrono::seconds vna_clock_offset{0};
  int next_id = 0;
};

TEST_F(CalibrationTest, DetectionFindsSwappedPortsAndRestoresBothDevices) {
  bench("speed=20&ecal=31");
  json const before = values(vna);
  json const done = operate("calibration.detect", request());
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["ports"], (json{{{"port", 1}, {"ecal_port", 3}}, {{"port", 2}, {"ecal_port", 1}}}));
  EXPECT_TRUE(done["result"]["problem"].is_null());
  EXPECT_EQ(done["result"]["deviations"]["1"].size(), 4U);
  EXPECT_EQ(notes.size(), 5U);
  EXPECT_EQ(values(vna), before);
  expect_ports_none();
}

TEST_F(CalibrationTest, ItWatchesTheVnaItself) {
  bench();
  ok("device.unwatch", {{"device", vna}});
  EXPECT_TRUE(operate("calibration.run", request()).contains("result"));
}

TEST_F(CalibrationTest, DetectionLeavesAHandSetPortAndAnUncabledOneAlone) {
  bench("speed=20&ecal=30");
  json done = operate("calibration.detect", request());
  EXPECT_EQ(done["result"]["ports"][1]["ecal_port"], nullptr) << done.dump();
  done = operate("calibration.detect", request({{"ports", {{"1", 2}, {"2", "unused"}}}}));
  EXPECT_EQ(done["result"]["ports"][0]["ecal_port"], 2) << done.dump();
  EXPECT_TRUE(notes.empty()) << "nothing is left to detect, so nothing is switched";
}

TEST_F(CalibrationTest, ACalibratedFrameEqualsTheDeviceUnderTest) {
  bench();
  auto const raw = fresh_frame();
  ASSERT_TRUE(raw.has_value());
  EXPECT_GT(distance(*raw, "s11"), 0.05) << "the error box is in the way";
  EXPECT_EQ(provenance(*raw, "calibration.active"), "None");

  json const done = operate("calibration.run", request());
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  EXPECT_EQ(notes.size(), 10U) << "5 detection steps, the coefficients and 4 standards";
  expect_ports_none();

  write(vna, "s_parameters.select", "full");
  auto const corrected = fresh_frame();
  ASSERT_TRUE(corrected.has_value());
  EXPECT_FALSE(corrected->uncalibrated);
  EXPECT_EQ(provenance(*corrected, "calibration.active"), "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  for(std::string const channel : {"s11", "s21", "s12", "s22"}) {
    EXPECT_LT(distance(*corrected, channel), 1e-3) << channel;
  }
  EXPECT_EQ(values(vna)["calibration.active"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  // A client that comes later gets it from the cache.
  ClientId const other = hello();
  call("device.watch", {{"device", vna}}, other);
  auto const seen = wait([](json const &message) { return message.value("event", std::string{}) == "device.values"; }, other);
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ((*seen)["params"]["values"]["calibration.active"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");

  // Another stimulus level is noted, and so is a parameter the sweep does not measure.
  write(vna, "generator.level", -10);
  auto const louder = fresh_frame();
  ASSERT_TRUE(louder.has_value());
  EXPECT_EQ(provenance(*louder, "calibration.active"), "SOLT 1,2 · 1.5 GHz–3.5 GHz · level differs from -40 dBm");
  EXPECT_EQ(values(vna)["calibration.active"], "SOLT 1,2 · 1.5 GHz–3.5 GHz · level differs from -40 dBm");

  // Outside the calibrated span the points stay raw.
  write(vna, "generator.level", -40);
  write(vna, "sweep.start", 1e9);
  auto const wider = fresh_frame();
  ASSERT_TRUE(wider.has_value());
  EXPECT_TRUE(wider->uncalibrated);
  EXPECT_LT(distance(*wider, "s11", 1.6e9, 3.4e9), 1e-2);
  EXPECT_GT(distance(*wider, "s11", 1e9, 1.45e9), 0.05);

  write(vna, "s_parameters.select", "forward");
  auto const forward = fresh_frame();
  ASSERT_TRUE(forward.has_value());
  EXPECT_TRUE(forward->uncalibrated);
  EXPECT_NE(provenance(*forward, "calibration.active").find("not applied"), std::string::npos);

  ok("calibration.clear", {{"device", vna}});
  EXPECT_EQ(values(vna)["calibration.active"], "None");
  auto const cleared = fresh_frame();
  ASSERT_TRUE(cleared.has_value());
  EXPECT_TRUE(cleared->uncalibrated);
  EXPECT_EQ(provenance(*cleared, "calibration.active"), "None");
}

TEST_F(CalibrationTest, ARefreshTellsTheOtherWatchersNothingNewAboutTheCalibration) {
  bench();
  ASSERT_TRUE(operate("calibration.run", request()).contains("result"));
  ClientId const other = hello();
  call("device.watch", {{"device", vna}}, other);
  // Answered behind everything queued so far; frames keep coming, so there is no quiet to wait for.
  call("device.read", {{"device", vna}}, other);
  values(vna); // a refresh
  std::vector<std::string> told;
  auto const end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while(std::chrono::steady_clock::now() < end) {
    if(auto const message = next(other, std::chrono::milliseconds(50));
       message && message->value("event", std::string{}) == "device.values" && (*message)["params"]["values"].contains("calibration.active")) {
      told.push_back((*message)["params"]["values"]["calibration.active"].get<std::string>());
    }
  }
  EXPECT_TRUE(told.empty()) << told.front();
}

TEST_F(CalibrationTest, OnePortCalibratesThatPortAlone) {
  bench();
  json const done = operate("calibration.run", request({{"ports", {{"2", "unused"}}}}));
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["calibration"], "SOL 1 · 1.5 GHz–3.5 GHz");
  auto const corrected = fresh_frame();
  ASSERT_TRUE(corrected.has_value());
  // One port cannot undo the load match of port 2 behind the filter.
  EXPECT_LT(distance(*corrected, "s11"), 0.2);
  EXPECT_TRUE(corrected->uncalibrated) << "s21 beside it is raw";
}

// A power sweep with equal end levels is zero span: its axis is in seconds, its frequency still the stimulus one.
TEST(CalibrationStimulus, APowerSweepIsCorrectedAtItsStimulusFrequencyWhateverTheAxis) {
  device::Schema schema;
  auto &start = schema.parameters.emplace_back();
  start.id = "sweep.start";
  start.tag = "spectrum.start";
  device::Frame zero_span;
  zero_span.x.unit = "s";
  zero_span.provenance = {
      {"sweep.start", device::Value{1e9}}, {"sweep.type", device::Value{std::string{"power"}}}, {"sweep.stimulus_frequency", device::Value{2e9}}};
  EXPECT_EQ(rfbench::server::fixed_frequency(zero_span, schema), 2e9);
  zero_span.provenance[1].second = device::Value{std::string{"frequency"}};
  EXPECT_EQ(rfbench::server::fixed_frequency(zero_span, schema), 1e9);
}

// The VNA's clock may be another machine's: only a frame's own duration counts.
TEST_F(CalibrationTest, ASweepThatStartedBeforeItsStandardIsNotTakenWhateverTheVnaClockSays) {
  for(int const offset : {0, 600, -600}) {
    SCOPED_TRACE(offset);
    vna_clock_offset = std::chrono::seconds{offset};
    configure("sim:vna");
    bench("speed=1&ecal=12&clock_offset=" + std::to_string(offset));
    write(vna, "s_parameters.select", "full");
    write(vna, "sweep.points", 201); // 0.2 s: a sweep is under way when the run begins, and no write below drops it
    frame.reset();
    ASSERT_TRUE(fresh_frame().has_value());
    json const done = operate("calibration.run", request({{"ports", {{"1", 1}, {"2", 2}}}}));
    ASSERT_TRUE(done.contains("result")) << done.dump();
    auto const corrected = fresh_frame();
    ASSERT_TRUE(corrected.has_value());
    EXPECT_LT(distance(*corrected, "s11"), 1e-3);
    EXPECT_LT(distance(*corrected, "s21"), 1e-3);
  }
}

TEST_F(CalibrationTest, ASavedCalibrationLoadsOnlyForItsVna) {
  configure("sim:vna?speed=20&ecal=12");
  bench();
  EXPECT_EQ(code_of(call("calibration.save", {{"device", vna}})), "bad_request");
  EXPECT_EQ(code_of(call("calibration.load", {{"device", vna}})), "bad_request") << "nothing is saved yet";
  ASSERT_TRUE(operate("calibration.run", request()).contains("result"));
  json const file = ok("calibration.save", {{"device", vna}}).value("file", json::object());
  ok("calibration.clear", {{"device", vna}});

  // From the server's copy, and from the bytes the client kept.
  EXPECT_EQ(ok("calibration.load", {{"device", vna}})["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  ok("calibration.clear", {{"device", vna}});
  EXPECT_EQ(ok("calibration.load", {{"device", vna}, {"file", file}})["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  write(vna, "s_parameters.select", "full");
  auto const corrected = fresh_frame();
  ASSERT_TRUE(corrected.has_value());
  EXPECT_LT(distance(*corrected, "s21"), 1e-3);

  auto const bytes = std::get<device::Bytes>(*device::value_from_json(file, device::Type::bytes));
  std::string const text{reinterpret_cast<char const *>(bytes.data()), bytes.size()}; // NOLINT
  auto const load = [&](std::string const &changed, bool force = false) {
    device::Bytes out;
    for(char const byte : changed) {
      out.push_back(static_cast<std::byte>(byte));
    }
    return call("calibration.load", {{"device", vna}, {"file", device::to_json(device::Value{out})}, {"force", force}});
  };
  json other = json::parse(text);
  other["vna_serial"] = "another";
  json const refused = load(other.dump());
  EXPECT_EQ(code_of(refused), "bad_request");
  EXPECT_NE(refused["error"].value("message", std::string{}).find("another"), std::string::npos);
  EXPECT_TRUE(load(other.dump(), true).contains("result"));

  ok("calibration.clear", {{"device", vna}});
  std::vector<std::pair<std::string, std::function<void(json &)>>> const damages{
      {"format", [](json &damaged) { damaged["format"] = "x"; }},
      {"level", [](json &damaged) { damaged["level_dbm"] = "0"; }},
      {"no ports", [](json &damaged) { damaged["ports"] = json::array(); }},
      {"port number", [](json &damaged) { damaged["ports"][0]["vna_port"] = 9; }},
      {"short sweep", [](json &damaged) { damaged["ports"][0]["raw_open"].erase(0); }},
      {"not a number", [](json &damaged) { damaged["ports"][0]["raw_load"][0] = "1"; }},
      {"coefficient", [](json &damaged) { damaged["ports"][1]["open"]["values"] = json::array(); }},
      {"through", [](json &damaged) { damaged["throughs"][0]["first"] = -1; }},
      {"missing through", [](json &damaged) { damaged["throughs"] = json::array(); }},
      {"order", [](json &damaged) { damaged["frequencies"][0] = 1e12; }}};
  for(auto const &[name, damage] : damages) {
    json damaged = json::parse(text);
    damage(damaged);
    EXPECT_EQ(code_of(load(damaged.dump())), "bad_request") << name;
  }
  EXPECT_EQ(code_of(load(text.substr(0, text.size() / 2))), "bad_request");
  EXPECT_EQ(code_of(load(text + std::string(17U << 20U, ' '))), "bad_request") << "larger than any calibration";
  EXPECT_EQ(values(vna)["calibration.active"], "None") << "a refused file changes nothing";
}

TEST_F(CalibrationTest, ACopyThatCannotBeKeptOrReadAndASharedModuleAreReported) {
  configure("sim:vna?speed=20&ecal=12");
  bench();
  std::string const second = open("sim:vna?speed=20&seed=2");
  bool checked = false;
  json const done = operate("calibration.run", request(), [&](std::string const &note, std::string const &) {
    if(note == "measuring open") {
      checked = true;
      json const busy = call("calibration.run", request({{"device", second}}));
      EXPECT_EQ(busy["error"].value("message", std::string{}), ecal + " is in use by a calibration") << busy.dump();
    }
  });
  ASSERT_TRUE(checked);
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(code_of(call("calibration.load", {{"device", vna}, {"file", 5}})), "bad_request");
  EXPECT_EQ(code_of(call("calibration.load", {{"device", vna}, {"file", nullptr}})), "bad_request");
  EXPECT_EQ(code_of(call("calibration.run", request({{"device", "nothing"}}))), "no_such_device");

  ok("calibration.save", {{"device", vna}});
  std::filesystem::path copy;
  for(auto const &item : std::filesystem::recursive_directory_iterator{data}) {
    if(item.path().extension() == ".json") {
      copy = item.path();
    }
  }
  ASSERT_FALSE(copy.empty());
  std::filesystem::resize_file(copy, std::uintmax_t{17} << 20U);
  json const large = call("calibration.load", {{"device", vna}});
  EXPECT_EQ(large["error"].value("message", std::string{}), "the calibration file is too large") << large.dump();
  std::filesystem::remove(copy);
  std::filesystem::create_directory(copy);
  json const unwritten = call("calibration.save", {{"device", vna}});
  EXPECT_EQ(code_of(unwritten), "io_error") << unwritten.dump();
  EXPECT_NE(values(vna)["calibration.active"], "None") << "the calibration stays";
}

// A LibreVNA and a LibreCAL on the bench: every fifth sweep point, the coefficients around them.
TEST_F(CalibrationTest, ARecordedBenchCalibrationLoadsForItsOwnVnaOnly) {
  bench();
  std::ifstream recorded{RFBENCH_UT_SERVER_DATA "/librevna_librecal_solt.json", std::ios::binary};
  std::string const text{std::istreambuf_iterator<char>{recorded}, {}};
  ASSERT_FALSE(text.empty());
  device::Bytes bytes;
  for(char const byte : text) {
    bytes.push_back(static_cast<std::byte>(byte));
  }
  json const file = device::to_json(device::Value{bytes});
  EXPECT_EQ(code_of(call("calibration.load", {{"device", vna}, {"file", file}})), "bad_request");
  EXPECT_EQ(ok("calibration.load", {{"device", vna}, {"file", file}, {"force", true}})["calibration"], "SOLT 1,2 · 1 MHz–6 GHz");
}

TEST_F(CalibrationTest, ACancelInAnyStepRestoresBothDevicesAndKeepsTheCalibration) {
  bench("speed=1&ecal=12");
  write(vna, "sweep.points", 101);
  ASSERT_TRUE(operate("calibration.run", request()).contains("result"));
  json const before = values(vna);
  for(std::string const step : {"detecting ports: all open", "detecting ports: calibration module port 3 short", "reading coefficients",
                                "measuring open", "measuring short", "measuring load", "measuring through 1-2"}) {
    json const done = operate("calibration.run", request(), [&](std::string const &note, std::string const &operation) {
      if(note == step) {
        ok("operation.cancel", {{"operation", operation}});
      }
    });
    EXPECT_EQ(done["error"].value("code", std::string{}), "cancelled") << step << " " << done.dump();
    EXPECT_EQ(notes.back(), step);
    expect_ports_none();
    EXPECT_EQ(values(vna), before) << step;
  }
  EXPECT_EQ(before["calibration.active"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
}

TEST_F(CalibrationTest, NobodyElseWritesWhileItRuns) {
  bench("speed=1&ecal=12");
  bool checked = false;
  json const done = operate("calibration.run", request(), [&](std::string const &note, std::string const & /*operation*/) {
    if(note != "measuring open") {
      return;
    }
    checked = true;
    EXPECT_EQ(code_of(call("device.write", {{"device", vna}, {"changes", json::array({json::array({"sweep.points", 11})})}})), "busy");
    EXPECT_EQ(code_of(call("device.write", {{"device", ecal}, {"changes", json::array({json::array({"port[1].standard", "load"})})}})), "busy");
    EXPECT_EQ(code_of(call("device.run", {{"device", vna}, {"action", "single_sweep"}})), "busy");
    EXPECT_EQ(code_of(call("device.close", {{"device", ecal}})), "busy");
    EXPECT_EQ(code_of(call("calibration.clear", {{"device", vna}})), "busy");
    EXPECT_EQ(code_of(call("calibration.run", request())), "busy");
  });
  EXPECT_TRUE(checked);
  EXPECT_TRUE(done.contains("result")) << done.dump();
  write(vna, "sweep.points", 11);
}

TEST_F(CalibrationTest, AnyClientCancelsIt) {
  bench("speed=1&ecal=12");
  ClientId const other = hello();
  bool cancelled = false;
  json const done = operate("calibration.run", request(), [&](std::string const &note, std::string const &operation) {
    if(note == "measuring open" && !cancelled) {
      cancelled = true;
      EXPECT_TRUE(call("operation.cancel", {{"operation", operation}}, other).contains("result"));
    }
  });
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(done.value("/error/code"_json_pointer, std::string{}), "cancelled") << done.dump();
  expect_ports_none();
}

TEST_F(CalibrationTest, AClientThatLeavesEndsItsCalibration) {
  bench("speed=1&ecal=12");
  ClientId const watcher = hello();
  call("device.watch", {{"device", ecal}}, watcher);
  json const started = call("calibration.run", request());
  ASSERT_TRUE(started.contains("result")) << started.dump();
  ASSERT_TRUE(wait(
      [](json const &event) {
        return event.value("event", std::string{}) == "operation.progress" && event["params"].value("note", std::string{}) == "measuring open";
      },
      client));
  manager->disconnect(client);
  client = hello();
  // The calibration is gone once the devices take writes again.
  auto const end = std::chrono::steady_clock::now() + limit;
  auto const write_nothing = [&] { return call("device.write", {{"device", ecal}, {"changes", json::array()}}); };
  json answer = write_nothing();
  while(code_of(answer) == "busy" && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    answer = write_nothing();
  }
  EXPECT_TRUE(answer.contains("result")) << answer.dump();
  expect_ports_none();
  EXPECT_EQ(values(vna)["calibration.active"], "None");
}

TEST_F(CalibrationTest, ShuttingDownRestoresTheModule) {
  bench("speed=1&ecal=12");
  ASSERT_TRUE(call("calibration.run", request()).contains("result"));
  ASSERT_TRUE(wait(
      [](json const &event) {
        return event.value("event", std::string{}) == "operation.progress" && event["params"].value("note", std::string{}) == "measuring open";
      },
      client));
  manager.reset(); // joins the calibration's thread while the runners still take its writes; it must not hang
}

TEST_F(CalibrationTest, ALostVnaEndsTheRunAndFreesTheModule) {
  for(std::string const sweeps : {"2", "7"}) { // in the detection, and among the standards
    bench("speed=20&ecal=12&disconnect_after=" + sweeps);
    write(vna, "continuous", false);
    json const done = operate("calibration.run", request());
    EXPECT_EQ(done["error"].value("code", std::string{}), "disconnected") << done.dump();
    expect_ports_none();
    write(ecal, "port[1].standard", "load");
    write(ecal, "port[1].standard", "none");
  }
}

TEST_F(CalibrationTest, AModuleThatStopsAnsweringEndsTheRunAndBothAreRestored) {
  bench("speed=20&ecal=12", "fail_write=8");
  json const before = values(vna);
  json const done = operate("calibration.run", request());
  EXPECT_NE(error_of(done).find("did not answer"), std::string::npos) << done.dump();
  EXPECT_EQ(notes.back(), "measuring short");
  expect_ports_none();
  EXPECT_EQ(values(vna), before);
}

// The module's last write of a detection is the one that puts its ports back.
TEST_F(CalibrationTest, AFailedRestoreIsReportedBesideTheResult) {
  bench("speed=20&ecal=12", "fail_write=7");
  json const done = operate("calibration.detect", request());
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_NE(done.value("restore_problem", std::string{}).find("the module did not answer"), std::string::npos) << done.dump();
}

TEST_F(CalibrationTest, AFailedRestoreIsReportedBesideTheError) {
  bench("speed=0.02&ecal=12", "fail_write=2");
  json const done = operate("calibration.detect", request(), [&](std::string const &, std::string const &operation) {
    // Cancelled within the first, long sweep: the module's first write is done and the restoring one is the second.
    auto const until = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while(values(ecal).value("port[1].standard", std::string{"none"}) == "none" && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    manager->request(client, {{"id", ++next_id}, {"method", "operation.cancel"}, {"params", {{"operation", operation}}}});
  });
  EXPECT_EQ(done["error"].value("code", std::string{}), "cancelled") << done.dump();
  EXPECT_EQ(error_of(done).find("did not answer"), std::string::npos) << done.dump();
  EXPECT_NE(done.value("restore_problem", std::string{}).find("the module did not answer"), std::string::npos) << done.dump();
}

TEST_F(CalibrationTest, AnUnstableTemperatureIsRefusedUnlessAllowed) {
  bench("speed=20&ecal=12", "unstable=1");
  json const done = operate("calibration.run", request());
  EXPECT_NE(error_of(done).find("temperature"), std::string::npos) << done.dump();
  EXPECT_TRUE(notes.empty());
  EXPECT_TRUE(operate("calibration.run", request({{"allow_unstable", true}})).contains("result"));
}

TEST_F(CalibrationTest, AnIncompleteSweepEndsTheRun) {
  bench("speed=20&ecal=12&incomplete=1");
  json const done = operate("calibration.run", request());
  EXPECT_NE(error_of(done).find("incomplete"), std::string::npos) << done.dump();
  expect_ports_none();
}

TEST_F(CalibrationTest, WrongAssignmentsAreReported) {
  bench();
  EXPECT_NE(error_of(operate("calibration.run", request({{"ports", {{"1", 2}, {"2", 2}}}}))).find("multiple"), std::string::npos);
  EXPECT_NE(error_of(operate("calibration.run", request({{"ports", {{"1", "unused"}, {"2", "unused"}}}}))).find("at least one"), std::string::npos);
  // VNA port 1 is on box port 1, not 3: the standards never reach it.
  json const wrong = operate("calibration.run", request({{"ports", {{"1", 3}, {"2", "unused"}}}}));
  EXPECT_NE(error_of(wrong).find("does not see"), std::string::npos) << wrong.dump();
  expect_ports_none();
  json const before = values(vna);
  json const loud = operate("calibration.run", request({{"stimulus_dbm", 100}}));
  EXPECT_NE(error_of(loud).find("did not take"), std::string::npos) << loud.dump();
  EXPECT_EQ(values(vna), before);
  expect_ports_none();
}

TEST_F(CalibrationTest, RefusesWhatIsNotAVnaOrAModuleAndMalformedRequests) {
  bench();
  std::string const analyzer = open("sim:analyzer");
  EXPECT_EQ(code_of(call("calibration.run", request({{"device", analyzer}}))), "unsupported");
  EXPECT_EQ(code_of(call("calibration.run", request({{"ecal", analyzer}}))), "unsupported");
  EXPECT_EQ(code_of(call("calibration.run", request({{"ecal", "nothing"}}))), "no_such_device");
  EXPECT_EQ(code_of(call("calibration.run", {{"device", vna}})), "bad_request");
  for(json const &bad : {json{{"ports", 1}}, json{{"ports", {{"3", "auto"}}}}, json{{"ports", {{"1", 5}}}}, json{{"ports", {{"1", "yes"}}}},
                         json{{"set", 1}}, json{{"stimulus_dbm", "0"}}, json{{"allow_unstable", 1}}}) {
    EXPECT_EQ(code_of(call("calibration.detect", request(bad))), "bad_request") << bad.dump();
  }
  EXPECT_NE(error_of(operate("calibration.run", request({{"set", "nothing"}}))).find("coefficients.set"), std::string::npos);
}

// The standards are switched by ordinary writes, as by the user's hand; the Touchstone kit holds the module's coefficients.
class ManualCalibrationTest : public CalibrationTest {
protected:
  // The oldest not looked at.
  json session_event() {
    if(sessions.empty()) {
      EXPECT_TRUE(wait([this](json const &) { return !sessions.empty(); }, client).has_value()) << "no calibration.manual";
    }
    if(sessions.empty()) {
      return {{"session", nullptr}};
    }
    json first = sessions.front();
    sessions.erase(sessions.begin());
    return first;
  }

  std::string through = "through2";

  void connect_standard(std::string const &step) {
    std::string const standard = step.substr(0, step.find(':'));
    if(standard == "through" || standard == "line") {
      write(ecal, "port[1].standard", standard == "line" ? "line2" : through);
      return;
    }
    write(ecal, "port[" + step.substr(step.find(':') + 1) + "].standard", standard);
  }

  json measure(std::string const &step) {
    json done = operate("calibration.manual.measure", {{"device", vna}, {"step", step}});
    EXPECT_EQ(done["result"]["step"], step) << done.dump();
    return done;
  }

  std::string touchstone(std::string const &name) {
    json const read = ok("device.read", {{"device", ecal}, {"ids", json::array({"coefficients." + name})}, {"refresh", true}});
    std::string text = "# Hz S RI R 50\n";
    for(auto const &row : read["values"]["coefficients." + name]["rows"]) {
      for(auto const &cell : row) {
        text += cell.dump() + " ";
      }
      text += "\n";
    }
    return text;
  }

  void save_module_kit() {
    ok("calibration.kit.save", {{"kit",
                                 {{"name", "module"},
                                  {"open", {{"touchstone", touchstone("p1_open")}}},
                                  {"short", {{"touchstone", touchstone("p1_short")}}},
                                  {"load", {{"touchstone", touchstone("p1_load")}}},
                                  {"through", {{"touchstone", touchstone("p12_through")}}}}}});
  }

  [[nodiscard]] json start(json const &ports = {1, 2}) const {
    return {{"device", vna}, {"ports", ports}, {"kits", std::vector<std::string>(ports.size(), "module")}};
  }

  void expect_calibrated(double within = 1e-3) {
    write(vna, "s_parameters.select", "full");
    auto const corrected = fresh_frame();
    ASSERT_TRUE(corrected.has_value());
    EXPECT_FALSE(corrected->uncalibrated);
    for(std::string const channel : {"s11", "s21", "s12", "s22"}) {
      EXPECT_LT(distance(*corrected, channel), within) << channel;
    }
  }
};

TEST_F(ManualCalibrationTest, StepsInAnyOrderWithARepeatGiveTheDeviceUnderTest) {
  bench();
  save_module_kit();
  json const before = values(vna);
  ok("calibration.manual.start", start({2, 1}));
  EXPECT_EQ(call("calibration.manual.solve", {{"device", vna}})["error"]["message"], "open:1 is not measured");

  connect_standard("short:1");
  ASSERT_TRUE(measure("open:1").contains("result")); // the wrong standard, repeated below
  for(std::string const step : {"through:1-2", "load:2", "short:1", "open:2", "load:1", "short:2", "open:1"}) {
    connect_standard(step);
    measure(step);
    json const now = values(vna);
    for(std::string const id : {"s_parameters.select", "continuous", "sweep.points"}) {
      EXPECT_EQ(now[id], before[id]) << id;
    }
  }
  json const solved = ok("calibration.manual.solve", {{"device", vna}});
  EXPECT_EQ(solved["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  write(ecal, "port[1].standard", "none"); // the device under test again
  write(ecal, "port[2].standard", "none");
  expect_calibrated();
  EXPECT_EQ(code_of(call("calibration.manual.solve", {{"device", vna}})), "bad_request") << "the session is over";

  json const saved = ok("calibration.save", {{"device", vna}});
  ok("calibration.clear", {{"device", vna}});
  EXPECT_EQ(ok("calibration.load", {{"device", vna}, {"file", saved["file"]}})["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  expect_calibrated();
}

TEST_F(ManualCalibrationTest, AnUnknownThroughNeedsNoTableOfItsOwn) {
  bench();
  save_module_kit();
  json kit = ok("calibration.kit.list")["kits"][0];
  kit.erase("through"); // the module's has 230 ps and is not ideal
  ok("calibration.kit.save", {{"kit", kit}});
  for(bool const unknown : {true, false}) {
    json request = start();
    request["unknown_through"] = unknown;
    sessions.clear();
    ok("calibration.manual.start", request);
    json const session = session_event()["session"];
    EXPECT_EQ(session["unknown_through"], unknown);
    for(auto const &step : session["steps"]) {
      connect_standard(step["step"]);
      measure(step["step"]);
    }
    ok("calibration.manual.solve", {{"device", vna}});
    write(ecal, "port[1].standard", "none");
    write(ecal, "port[2].standard", "none");
    if(unknown) {
      expect_calibrated();
    } else {
      auto const corrected = fresh_frame();
      ASSERT_TRUE(corrected.has_value());
      EXPECT_GT(distance(*corrected, "s21"), 0.1);
    }
  }
  json request = start();
  request["unknown_through"] = 1;
  EXPECT_EQ(code_of(call("calibration.manual.start", request)), "bad_request");
}

TEST_F(ManualCalibrationTest, AThroughAReflectionAndALineNeedNoKit) {
  bench("speed=20&ecal=12", "line=1");
  through = "zero2";
  json request{{"device", vna}, {"ports", {2, 1}}, {"line_delay_ps", 90}}; // 100 in truth
  ok("calibration.manual.start", request);
  json const session = session_event()["session"];
  EXPECT_EQ(session["line_delay_ps"], 90);
  json steps = json::array();
  for(auto const &step : session["steps"]) {
    steps.push_back(step["step"]);
    connect_standard(step["step"]);
    measure(step["step"]);
  }
  EXPECT_EQ(steps, (json{"short:1", "short:2", "through:1-2", "line:1-2"}));
  EXPECT_EQ(ok("calibration.manual.solve", {{"device", vna}})["calibration"], "TRL 1,2 · 1.5 GHz–3.5 GHz");
  write(ecal, "port[1].standard", "none");
  write(ecal, "port[2].standard", "none");
  expect_calibrated();
  json const saved = ok("calibration.save", {{"device", vna}});
  ok("calibration.clear", {{"device", vna}});
  EXPECT_EQ(ok("calibration.load", {{"device", vna}, {"file", saved["file"]}})["calibration"], "TRL 1,2 · 1.5 GHz–3.5 GHz");
  expect_calibrated();

  for(json const &wrong : {json(0), json(-5), json("90"), json(true)}) {
    request["line_delay_ps"] = wrong;
    EXPECT_EQ(code_of(call("calibration.manual.start", request)), "bad_request") << wrong.dump();
  }
  EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", vna}, {"ports", {1}}, {"line_delay_ps", 90}})), "bad_request");
}

TEST_F(ManualCalibrationTest, EveryPortHasItsOwnKit) {
  bench();
  save_module_kit();
  // The module stands for the kit of port 1 alone; port 2 is taken for an ideal one, which its standards are not.
  ok("calibration.manual.start", {{"device", vna}, {"ports", {2, 1}}, {"kits", json::array({"", "module"})}});
  json const session = session_event()["session"];
  EXPECT_EQ(session["ports"], json::array({1, 2}));
  EXPECT_EQ(session["kits"], json::array({"module", ""}));
  for(auto const &step : session["steps"]) {
    connect_standard(step["step"]);
    measure(step["step"]);
  }
  ok("calibration.manual.solve", {{"device", vna}});
  write(ecal, "port[1].standard", "none");
  write(ecal, "port[2].standard", "none");
  write(vna, "s_parameters.select", "full");
  auto const corrected = fresh_frame();
  ASSERT_TRUE(corrected.has_value());
  EXPECT_LT(distance(*corrected, "s11") * 3, distance(*corrected, "s22"));
}

TEST_F(ManualCalibrationTest, OnePortAsksForThreeStandardsOfTheIdealKit) {
  bench();
  ok("calibration.manual.start", {{"device", vna}, {"ports", {2}}});
  json const state = session_event()["session"];
  EXPECT_EQ(state["kits"], json::array({""}));
  json steps = json::array();
  for(auto const &step : state["steps"]) {
    steps.push_back(step["step"]);
    EXPECT_EQ(step["done"], false);
  }
  EXPECT_EQ(steps, (json{"open:2", "short:2", "load:2"}));
  for(std::string const step : {"open:2", "short:2", "load:2"}) {
    connect_standard(step);
    measure(step);
  }
  EXPECT_EQ(session_event()["session"]["steps"][0]["done"], true);
  EXPECT_EQ(ok("calibration.manual.solve", {{"device", vna}})["calibration"], "SOL 2 · 1.5 GHz–3.5 GHz");
}

TEST_F(ManualCalibrationTest, AReloadedPageGoesOnWithTheSameSession) {
  bench();
  save_module_kit();
  ok("calibration.manual.start", start({1}));
  connect_standard("open:1");
  measure("open:1");

  manager->disconnect(client);
  client = hello();
  sessions.clear();
  ok("device.watch", {{"device", vna}});
  json const state = session_event()["session"];
  EXPECT_EQ(state["kits"], json::array({"module"}));
  EXPECT_EQ(state["steps"][0]["done"], true);
  EXPECT_EQ(state["steps"][1]["done"], false);
  for(std::string const step : {"short:1", "load:1"}) {
    connect_standard(step);
    measure(step);
  }
  EXPECT_EQ(ok("calibration.manual.solve", {{"device", vna}})["calibration"], "SOL 1 · 1.5 GHz–3.5 GHz");
}

TEST_F(ManualCalibrationTest, AHeldSettingIsRefusedOrEndsTheSessionAndSoDoesAnotherClientsAbandon) {
  bench();
  ok("calibration.manual.start", {{"device", vna}, {"ports", {1}}});
  json const refused = call("device.write", {{"device", vna}, {"changes", json::array({json::array({"sweep.points", 201})})}});
  EXPECT_EQ(code_of(refused), "busy") << refused.dump();
  EXPECT_NE(refused["error"]["message"].get<std::string>().find("sweep.points"), std::string::npos);
  write(vna, "continuous", false); // not held

  session_event(); // the start's
  write(vna, "sweep.center", 2e9);
  json const gone = session_event();
  EXPECT_TRUE(gone["session"].is_null()) << gone.dump();
  EXPECT_NE(gone.value("reason", std::string{}).find("changed"), std::string::npos);
  EXPECT_EQ(code_of(call("calibration.manual.measure", {{"device", vna}, {"step", "open:1"}})), "bad_request");

  ok("calibration.manual.start", {{"device", vna}, {"ports", {1}}});
  session_event();
  EXPECT_TRUE(call("calibration.manual.abandon", {{"device", vna}}, hello()).contains("result"));
  EXPECT_TRUE(session_event()["session"].is_null());
}

TEST_F(ManualCalibrationTest, NothingConnectedCannotBeSolvedAndTheSessionStays) {
  bench();
  ok("calibration.manual.start", {{"device", vna}, {"ports", {1}}});
  for(std::string const step : {"open:1", "short:1", "load:1"}) {
    measure(step);
  }
  json const answer = call("calibration.manual.solve", {{"device", vna}});
  EXPECT_EQ(code_of(answer), "device_error") << answer.dump();
  EXPECT_NE(answer["error"]["message"].get<std::string>().find("does not see"), std::string::npos);
  EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", vna}, {"ports", {1}}})), "busy");
  EXPECT_EQ(code_of(call("calibration.run", request())), "busy");
  ok("calibration.manual.abandon", {{"device", vna}});
  EXPECT_EQ(code_of(call("calibration.manual.abandon", {{"device", vna}})), "bad_request");
}

TEST_F(ManualCalibrationTest, AStepUnderWayKeepsOthersOutAndAbandonEndsIt) {
  bench("speed=1&ecal=12");
  ok("calibration.manual.start", {{"device", vna}, {"ports", {1}}});
  json const before = values(vna);
  json const done = operate("calibration.manual.measure", {{"device", vna}, {"step", "open:1"}},
                            [&](std::string const & /*note*/, std::string const & /*operation*/) {
                              EXPECT_EQ(code_of(call("calibration.manual.measure", {{"device", vna}, {"step", "load:1"}})), "busy");
                              ok("calibration.manual.abandon", {{"device", vna}});
                            });
  EXPECT_EQ(done["error"]["code"], "cancelled") << done.dump();
  EXPECT_EQ(values(vna), before);
}

TEST_F(ManualCalibrationTest, MalformedRequestsAndKitsAreRefused) {
  bench();
  for(json const &ports : {json::array(), json::array({3}), json{1, 1}, json("1")}) {
    EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", vna}, {"ports", ports}})), "bad_request") << ports.dump();
  }
  EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", vna}, {"ports", {1}}, {"kits", json::array({"none such"})}})), "bad_request");
  EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", vna}, {"ports", {1, 2}}, {"kits", json::array({""})}})), "bad_request");
  EXPECT_EQ(code_of(call("calibration.manual.start", {{"device", ecal}, {"ports", {1}}})), "unsupported");
  for(json const &kit : {json{{"open", json::object()}}, json{{"name", "a"}, {"open", {{"c9", 1}}}}, json{{"name", "a"}, {"short", {{"c0", 1}}}},
                         json{{"name", "a"}, {"load", {{"z0_ohm", 0}}}}, json{{"name", "a"}, {"open", {{"touchstone", "junk"}}}},
                         json{{"name", "a"}, {"open", {{"touchstone", "# Hz S RI R 50\n1 0 0 0 0 0 0 0 0\n"}}}}}) {
    EXPECT_EQ(code_of(call("calibration.kit.save", {{"kit", kit}})), "bad_request") << kit.dump();
  }
  EXPECT_EQ(ok("calibration.kit.list")["kits"], json::array());
}

TEST_F(ManualCalibrationTest, AKitIsReadInTheUnitsOfADatasheet) {
  ok("calibration.kit.save", {{"kit",
                               {{"name", "units"},
                                {"open", {{"c0", 2}, {"c1", 3}, {"c2", 4}, {"c3", 5}, {"delay_ps", 30}, {"loss_gohm_s", 2}, {"z0_ohm", 51}}},
                                {"short", {{"l0", 2}, {"l1", 3}, {"l2", 4}, {"l3", 5}}},
                                {"load", {{"l0", 3}, {"r_ohm", 50.2}}}}}});
  auto const kit = rfbench::server::stored_kit("units");
  ASSERT_TRUE(kit.has_value());
  auto const expect = [](auto const &polynomial, std::array<double, 4> const &wanted) {
    for(auto const [index, value] : std::views::enumerate(wanted)) {
      EXPECT_DOUBLE_EQ(polynomial[static_cast<std::size_t>(index)], value) << index;
    }
  };
  expect(kit->open.polynomial, {2e-15, 3e-27, 4e-36, 5e-45});
  expect(kit->shorted.polynomial, {2e-12, 3e-24, 4e-33, 5e-42});
  expect(kit->load.polynomial, {3e-12, 0, 0, 0});
  EXPECT_DOUBLE_EQ(kit->open.delay_s, 30e-12);
  EXPECT_DOUBLE_EQ(kit->open.loss_ohm_s, 2e9);
  EXPECT_DOUBLE_EQ(kit->open.z0_ohm, 51);
  EXPECT_DOUBLE_EQ(kit->load.resistance_ohm, 50.2);
}

TEST_F(ManualCalibrationTest, KitsAreKeptReplacedAndDeleted) {
  json const first{{"name", "85033"}, {"open", {{"c0", 49.43}, {"delay_ps", 29.243}, {"loss_gohm_s", 2.2}}}};
  json const second{{"name", "other"}};
  ok("calibration.kit.save", {{"kit", first}});
  ok("calibration.kit.save", {{"kit", second}});
  json replaced = first;
  replaced["load"] = {{"r_ohm", 50.2}, {"l0", 3}};
  ok("calibration.kit.save", {{"kit", replaced}});
  configure("sim:vna"); // another run of the server reads the same file
  EXPECT_EQ(ok("calibration.kit.list")["kits"], (json{replaced, second}));
  ok("calibration.kit.delete", {{"name", "85033"}});
  EXPECT_EQ(ok("calibration.kit.list")["kits"], json::array({second}));
  EXPECT_EQ(code_of(call("calibration.kit.delete", {{"name", "85033"}})), "bad_request");

  std::ofstream{data / "rfbench" / "calibration_kits" / "kits.json"} << "{broken";
  EXPECT_EQ(code_of(call("calibration.kit.save", {{"kit", second}})), "io_error") << "a damaged file is not written over";
}

} // namespace
