// What more than one file of the server tests needs.
#pragma once

#include "iq_job.hpp"
#include "manager_test.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"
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

namespace server_test {

inline nlohmann::json frame_header(std::string const &bytes) { return frame_header(std::make_shared<std::string const>(bytes)); }

// The evtest module alone, with the watchdog's spans lowered: a call past its expected end reports after about 400 ms.
class EvTest : public ManagerTest {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(
        std::vector<std::filesystem::path>{RFBENCH_UT_EVTEST}, std::vector<std::string>{},
        device::WatchdogTiming{.heartbeat_span = std::chrono::milliseconds(200), .unresponsive_after = std::chrono::milliseconds(200)});
  }

  void discover(ClientId const &client) {
    int const id = ++next_id;
    manager->request(client, request(id, "devices.discover"));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }

  void close_device(ClientId const &client, std::string const &device) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.close", {{"device", device}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }
};

/** {"id": ..., the other keys as "fields"}. */
inline nlohmann::json measurement_of(nlohmann::json flat) {
  nlohmann::json out{{"id", flat["id"]}};
  flat.erase("id");
  out["fields"] = std::move(flat);
  return out;
}

/** With the rows by their ids in "row". */
inline nlohmann::json by_id(nlohmann::json result) {
  if(result.contains("rows")) {
    for(auto const &row : result["rows"]) {
      result["row"][row["id"].get<std::string>()] = row;
    }
  }
  return result;
}

// The floats after the header.
inline std::vector<float> frame_levels(std::string const &frame) {
  std::uint32_t length = 0;
  std::memcpy(&length, frame.data(), sizeof(length));
  std::size_t const data = (sizeof(length) + length + 3) / 4 * 4;
  std::vector<float> levels((frame.size() - data) / sizeof(float));
  std::memcpy(levels.data(), frame.data() + data, levels.size() * sizeof(float));
  return levels;
}

// Flat, over the whole frequency range.
inline nlohmann::json limit_params(double level) {
  nlohmann::json points = nlohmann::json::array();
  points.push_back(nlohmann::json{{"x", 0}, {"y", level}});
  points.push_back(nlohmann::json{{"x", 2e9}, {"y", level}});
  return nlohmann::json{{"id", "L1"}, {"name", "test line"}, {"kind", "upper"}, {"unit", "dBm"}, {"points", points}};
}

// Over the sim's whole range.
inline nlohmann::json loss_params(std::string const &kind = "loss") {
  return nlohmann::json{{"name", "cable"}, {"kind", kind}, {"points", {{1, 10}, {1e10, 10}}}};
}

inline std::optional<nlohmann::json> wait_values_of(DeviceManager &manager, ClientId const &client, std::string_view parameter,
                                                    std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto params = wait_event(manager, client, "device.values", std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!params) {
      return std::nullopt;
    }
    if(params->contains("values") && (*params)["values"].contains(parameter)) {
      return params;
    }
  }
}

/** From 3 counted sweeps or more. The device is stopped, as a running one may replace the first frames before the client takes them. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper
inline bool counts_anew_after_a_reset(DeviceManager &manager, ClientId const &client, std::string const &device) {
  int id = 9000;
  auto const ask = [&](char const *method, nlohmann::json params) {
    params["device"] = device;
    manager.request(client, {{"id", ++id}, {"method", method}, {"params", std::move(params)}});
  };
  auto const answered = [&] {
    auto const answer = wait_answer(manager, client, id);
    return answer.has_value() && answer->contains("result");
  };
  auto const run = [&](bool running) { ask("device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"continuous", running})})}}); };
  run(false);
  if(!answered()) {
    return false;
  }
  // the frames may come before the answers: the sweep that ran at the stop, and this one
  ask("measure.reset", {{"stream", "spectrum"}});
  ask("device.run", {{"action", "single_sweep"}});
  auto const anew = wait_frame_header(
      manager, client, [](nlohmann::json const &head) { return head.contains("measure") && head["measure"]["traces"][0]["count"].get<int>() < 3; });
  run(true);
  return answered() && anew.has_value();
}

} // namespace server_test
