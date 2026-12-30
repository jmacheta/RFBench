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

/** Empty when it cannot be opened. */
std::string read_whole_file(std::filesystem::path const &path) {
  std::ifstream const input{path};
  std::ostringstream held;
  held << input.rdbuf();
  return held.str();
}

/** The first backticked token of every `| ` row under `### <heading>` in doc/protocol.md. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): text is the whole document, heading names the table to read
std::set<std::string> doc_table_names(std::string const &text, std::string const &heading) {
  std::set<std::string> names;
  bool in_table = false;
  std::istringstream stream{text};
  std::string line;
  while(std::getline(stream, line)) {
    if(line.starts_with('#')) {
      in_table = line.starts_with("### " + heading);
      continue;
    }
    if(!in_table || !line.starts_with("| `")) {
      continue;
    }
    auto const open = line.find('`');
    auto const close = line.find('`', open + 1);
    if(open != std::string::npos && close != std::string::npos) {
      names.insert(line.substr(open + 1, close - open - 1));
    }
  }
  return names;
}

TEST(ProtocolDoc, EveryDispatchedMethodAndEventIsDocumented) {
  auto const methods_list = DeviceManager::methods();
  auto const events_list = DeviceManager::events();
  std::set<std::string> const methods(methods_list.begin(), methods_list.end());
  std::set<std::string> const events(events_list.begin(), events_list.end());
  auto const doc = read_whole_file(std::filesystem::path{RFBENCH_PROJECT_DOC} / "protocol.md");
  ASSERT_FALSE(doc.empty()) << "doc/protocol.md is empty or missing";
  EXPECT_EQ(methods, doc_table_names(doc, "Methods"));
  EXPECT_EQ(events, doc_table_names(doc, "Events"));
}

// Dotted; the entries of an array share their array's path.
void key_paths(nlohmann::json const &json, std::string const &prefix, std::set<std::string> &out) { // NOLINT(misc-no-recursion): as deep as the value
  if(json.is_object()) {
    for(auto const &[key, value] : json.items()) {
      out.insert(prefix + key);
      key_paths(value, prefix + key + ".", out);
    }
  } else if(json.is_array()) {
    for(auto const &value : json) {
      key_paths(value, prefix, out);
    }
  }
}

// Every key the server reads; a new key goes here.
nlohmann::json full_settings() {
  return nlohmann::json::parse(R"json({
    "traces": [{"id": 1, "source": "s11", "mode": "average", "count": 4, "math": "/T1M1", "offset": 0.5, "smoothing": 1}],
    "excursion": 6,
    "delay_aperture": 2,
    "delay_aperture_unit": "pts",
    "stop_on_fail": true,
    "measurement": {"id": "channel_power", "fields": {"start": 1, "stop": 2}},
    "markers": [{"id": "M1", "kind": "x", "channel": "s11", "memory": 2, "of": "M1", "reference": "M1", "x": 1, "db": 3,
                 "track": true, "enabled": true, "trace_no": 1}],
    "limits": [{"id": "L1", "kind": "upper", "interp": "lin", "format": "logmag", "name": "l", "unit": "dB", "channel": "s11",
                "reference": "M1", "relative": true, "points": [{"x": 1, "y": 1}], "trace_no": 1}],
    "ripple": [{"id": "R1", "name": "r", "format": "logmag", "trace_no": 1, "bands": [{"f1": 1, "f2": 2, "max": 1}]}],
    "time_domain": {"mode": "bandpass", "window": "hann", "kaiser_beta": 6, "velocity_factor": 1, "dtf_threshold": -30, "start": 0,
                    "stop": 1, "points": 101, "gate": {"on": true, "start": 0, "stop": 1, "shape": "rect", "type": "bandpass"}},
    "transducers": [{"name": "t", "kind": "loss", "enabled": true, "points": [[1, 1], [2, 1]]}],
    "level_offset": 1,
    "reference_ohm": 75,
    "port_extension": {"on": true, "ports": [{"delay": 0, "loss": 0, "loss_hz": 1, "dc_loss": 0},
                                            {"delay": 0, "loss": 0, "loss_hz": 1, "dc_loss": 0}]},
    "fixtures": [{"name": "f", "mode": "deembed", "port": 1, "vna_side": 1, "enabled": true,
                  "points": [[1, 0, 0, 1, 0, 1, 0, 0, 0], [2, 0, 0, 1, 0, 1, 0, 0, 0]]}],
    "spectrum": {"rbw": 0, "window": "hann", "detector": "peak"},
    "iq_view": {"span": 0.001, "offset": 0, "bandwidth": 0, "demod": "fm", "low_pass": 0, "high_pass": 0, "deemphasis": 0, "source": "rx[1]"}
  })json");
}

// Every optional field set, one result per measurement.
std::set<std::string> result_keys() {
  namespace measure = rfbench::measure;
  std::set<std::string> keys;
  {
    measure::MeasurementResult one{.id = "toi", .label = "TOI"};
    one.value = 1.0;
    one.bound = measure::Bound::min;
    one.passed = true;
    measure::Row row{.id = "row", .label = "Row"};
    row.x = row.value = row.limit = row.margin = 1.0;
    row.bound = measure::Bound::max;
    row.passed = true;
    row.state = measure::LineState::pass;
    one.rows = {row};
    one.art = {.bands = {{.from = 0, .to = 1}},
               .lines = {1},
               .levels = {1},
               .limits = {{.from = 0, .to = 1, .y = 1, .y2 = 1}},
               .marks = {{.x = 1, .y = 1, .label = "f1"}}};
    one.curve = {{.x = 1, .y = 1}};
    one.unsuited_detector = true;
    // A result without a value carries its reason instead.
    measure::Result refused{};
    refused.measurement = measure::MeasurementResult{.id = "toi", .reason = "why"};
    key_paths(rfbench::server::measure_result_json(refused).at("measure"), "", keys);

    measure::Result result{};
    result.measurement = one;
    result.traces = {{.id = 1, .source = "s11", .math_reason = "why"}};
    result.device_trace_mode = "max_hold";
    // NOLINTBEGIN(clang-diagnostic-missing-designated-field-initializers): the rest keep their defaults
    measure::Readout marker{.id = "M1", .channel = "s11", .memory = 2, .unit = "dB", .found = true, .y = {}};
    marker.y = 1.0;
    marker.formats = measure::PointFormats{};
    marker.dx = marker.dy = marker.left = marker.right = marker.noise = 1.0;
    result.markers = {marker};
    marker.y.reset();
    marker.value = std::complex<double>{1, 1};
    result.markers.push_back(marker);
    result.limits = measure::LimitsReport{.passed = true,
                                          .lines = {{.id = "L1",
                                                     .name = {},
                                                     .evaluated = true,
                                                     .worst_margin = 1,
                                                     .ranges = {{.start = 0, .end = 1}},
                                                     .shift = measure::LimitPoint{.x = 1, .y = 1}}}};
    result.ripple = measure::RippleReport{.passed = true, .tables = {{.id = "R1", .name = {}, .evaluated = true, .bands = {{.measured = 1}}}}};
    // NOLINTEND(clang-diagnostic-missing-designated-field-initializers)
    result.delay = {{1}};
    result.unwrap = {{1}};
    measure::TimeDomainResult time_domain{.mode = measure::TimeMode::bandpass};
    time_domain.time = {0};
    time_domain.reflection_distance = {1};
    time_domain.transmission_distance = {1};
    time_domain.values = {{1}};
    time_domain.faults = {{{.distance = 1, .level_db = 1}}};
    time_domain.gate = measure::TimeGateSpec{.on = true};
    result.time_domain = time_domain;
    result.corrected = true;
    result.correction_warnings = {"why"};
    key_paths(rfbench::server::measure_result_json(result).at("measure"), "", keys);
  }
  return keys;
}

// The x axis as a grid and as points.
std::set<std::string> frame_header_keys() {
  std::set<std::string> keys;
  rfbench::device::Frame frame;
  frame.stream = "s";
  frame.x = {.points = rfbench::device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
  frame.y = rfbench::device::Axis{.points = std::vector<double>{0, 1}, .unit = "s"};
  frame.device_sweep_count = 1;
  frame.swept = 1;
  frame.channels = {{.id = "c", .unit = "dB", .data = std::vector<float>{0, 1, 2, 3}}};
  auto const extra = rfbench::server::input_warning_json({.state = rfbench::measure::InputState::over, .level = 1, .max = 0});
  auto const message = rfbench::device::encode_frame(frame, "d", extra);
  std::swap(frame.x.points, frame.y->points);
  auto const swapped = rfbench::device::encode_frame(frame, "d", extra);
  for(auto const &one : {message, swapped}) {
    std::uint32_t length = 0;
    std::memcpy(&length, one.data(), sizeof(length));
    key_paths(nlohmann::json::parse(one.substr(sizeof(length), length)), "", keys);
  }
  return keys;
}

// The web UI's coverage test reads this file.
TEST(ProtocolGolden, TheNamesTheServerSpeaksAreTheOnesTheWebUiKnows) {
  auto const request = full_settings();
  std::string why;
  auto const settings = rfbench::server::settings_keys_read(request, why);
  EXPECT_EQ(why, "");
  std::set<std::string> given;
  key_paths(request, "", given);
  for(auto const &key : settings) {
    EXPECT_TRUE(given.contains(key)) << "full_settings() lacks the key the server reads: " << key;
  }
  auto golden = rfbench::server::protocol_names();
  auto methods = DeviceManager::methods();
  std::ranges::sort(methods);
  golden["methods"] = methods;
  golden["events"] = DeviceManager::events();
  golden["measure_set"] = settings;
  golden["measure_result"] = result_keys();
  golden["frame_header"] = frame_header_keys();
  rfbench::conformance::expect_golden("protocol.json", golden);
}

} // namespace
