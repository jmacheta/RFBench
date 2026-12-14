// The server's layer-2 hardware tests (doc/server.md#tests, doc/development/hardware_bench.md#setup-names): the
// LibreVNA's S21 of the thru (port 1 through 3 dB to port 2) divided by its stored memory reads ≈ 0 dB / 0° over the
// sweep, through the manager's measure.store and the memory_math setting; and the FSH's own noise marker agrees with
// the layer-2 noise marker over the quiet band fsh_input_10db (Q7k, doc/plugins/fsh.md §5). They skip unless
// RFBENCH_HARDWARE=1 and RFBENCH_RF_SETUP names their setup; the fixtures end the devices at their end, also on failure.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <print>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/test_support/hw_tiers.hpp"

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
using namespace rfbench::test_support;
namespace device = rfbench::device;

// Every wait of a test ends here; the manager answers far inside it, and a LibreVNA sweep takes seconds.
constexpr auto limit = std::chrono::seconds(30);

// One message a client received: a text message or an encoded frame.
struct Message {
  nlohmann::json text;
  std::shared_ptr<std::string const> frame;
};

/**
 * Waits for the next message of a client.
 *
 * @param manager the manager the client is connected to
 * @param client the client
 * @param timeout at most this long
 *
 * @return the message, or nullopt when nothing came
 */
std::optional<Message> next_message(DeviceManager &manager, ClientId const &client,
                                    std::chrono::milliseconds timeout = limit) {
  auto const queue = manager.queue(client);
  if (queue == nullptr) {
    return std::nullopt;
  }
  auto const outgoing = queue->pop(timeout);
  if (!outgoing) {
    return std::nullopt;
  }
  Message message;
  if (std::holds_alternative<nlohmann::json>(*outgoing)) {
    message.text = std::get<nlohmann::json>(*outgoing);
  } else {
    message.frame = std::get<rfbench::server::EncodedFrame>(*outgoing);
  }
  return message;
}

/**
 * Waits for the answer of one request, skipping the events and frames that come with it.
 *
 * @param manager the manager
 * @param client the client
 * @param id the id of the request
 * @param timeout at most this long
 *
 * @return the message with that id, or nullopt when it did not come
 */
std::optional<nlohmann::json> wait_answer(DeviceManager &manager, ClientId const &client, int id,
                                          std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if (left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if (!message || message->frame != nullptr) {
      continue;
    }
    if (message->text.contains("id") && message->text["id"] == id) {
      nlohmann::json answer = message->text;
      return std::optional<nlohmann::json>{std::move(answer)};
    }
  }
}

/**
 * The header of an encoded frame message: its first four bytes name the JSON header's length.
 *
 * @param bytes the message
 *
 * @return the header
 */
nlohmann::json frame_header(std::string const &bytes) {
  std::uint32_t length = 0;
  for (std::size_t const byte : {0U, 1U, 2U, 3U}) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(byte))) << (8U * byte);
  }
  return nlohmann::json::parse(bytes.substr(4, length));
}

/**
 * Waits for the next frame of a client whose header passes a test, and decodes it.
 *
 * @param manager the manager
 * @param client the client
 * @param accept the test on the header
 *
 * @return the decoded frame, or nullopt when none came within the limit
 */
std::optional<device::Frame> wait_decoded_frame(DeviceManager &manager, ClientId const &client,
                                                std::function<bool(nlohmann::json const &)> const &accept) {
  auto const end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client, std::chrono::milliseconds(200));
    if (!message.has_value() || message->frame == nullptr) {
      continue;
    }
    if (!accept(frame_header(*message->frame))) {
      continue;
    }
    auto decoded = device::decode_frame(*message->frame);
    if (!decoded.has_value()) {
      return std::nullopt;
    }
    return std::move(decoded.value().second);
  }
  return std::nullopt;
}

// A manager over the plugin directory the build puts the modules in, one client that said hello, and the LibreVNA on
// the bus opened by its address.
class HwMeasure : public ::testing::Test {
protected:
  void SetUp() override {
    if (!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    if (!rf_setup("librevna_thru")) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
    }
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_HW_MEASURE_PLUGINS},
                                               std::vector<std::string>{});
    client = manager->connect();
    manager->request(client, request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
    ASSERT_TRUE(wait_answer(*manager, client, 1).has_value());
    manager->request(client, request(2, "devices.discover"));
    auto const found = wait_answer(*manager, client, 2);
    ASSERT_TRUE(found.has_value());
    ASSERT_TRUE(found->contains("result")) << found->dump();
    for (auto const &entry : (*found)["result"]["devices"]) {
      auto const address = entry.value("address", std::string{});
      if (address.starts_with("librevna:")) {
        device = address;
        break;
      }
    }
    if (device.empty()) {
      GTEST_SKIP() << "no LibreVNA (USB 1209:4121) on the bus";
    }
    manager->request(client, request(3, "device.open", {{"address", device}}));
    auto const opened = wait_answer(*manager, client, 3);
    ASSERT_TRUE(opened.has_value());
    ASSERT_TRUE(opened->contains("result")) << opened->dump();
    device = (*opened)["result"].value("device", std::string{});
    ASSERT_FALSE(device.empty()) << opened->dump();
  }

  void TearDown() override {
    if (!device.empty()) {
      // The bench rule: every output off at the end of the test, also on failure. A mode switch sends SetIdle: the
      // device stops every acquisition and switches every output off; the generator.output write covers a mode that
      // carries it (the VNA mode's schema does not).
      manager->request(client, request(90, "device.take_control", {{"device", device}}));
      wait_answer(*manager, client, 90);
      manager->request(client, request(91, "device.write",
                                       {{"device", device},
                                        {"changes", nlohmann::json::array({nlohmann::json::array({"generator.output", false})})}}));
      wait_answer(*manager, client, 91);
      manager->request(client, request(92, "device.write",
                                       {{"device", device},
                                        {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "analyzer"})})}}));
      wait_answer(*manager, client, 92);
    }
    manager.reset();
  }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method,
                                              nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::string device; // the device id once opened, the address before
};

TEST_F(HwMeasure, ALibreVnaThruDividedByItsStoredMemoryReadsZero) {
  // The network analyzer settings of the bench's thru test (hw_librevna.cpp): 400–500 MHz, 101 points, 10 kHz IFBW, the
  // stimulus at −30 dBm (bench rule 3).
  manager->request(client, request(4, "device.take_control", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, 4).has_value());
  manager->request(client, request(5, "device.write",
                                   {{"device", device},
                                    {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "network_analyzer"}),
                                                                      nlohmann::json::array({"sweep.start", 400e6}),
                                                                      nlohmann::json::array({"sweep.stop", 500e6}),
                                                                      nlohmann::json::array({"sweep.points", 101}),
                                                                      nlohmann::json::array({"if_bandwidth", 10e3}),
                                                                      nlohmann::json::array({"trace[1].average_count", 1}),
                                                                      nlohmann::json::array({"generator.level", -30.0})})}}));
  auto const written = wait_answer(*manager, client, 5);
  ASSERT_TRUE(written.has_value());
  ASSERT_TRUE(written->contains("result")) << written->dump();
  for (auto const &result : (*written)["result"]["results"]) {
    EXPECT_NE(result.value("outcome", std::string{}), "rejected") << result.value("id", std::string{}) << ": " << result.value("message", std::string{});
  }
  manager->request(client, request(6, "device.watch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, 6).has_value());
  // The first frame of the sweep: the client has no layer-2 settings yet, so it receives the device's frame, and the
  // store copies it into MEM1.
  ASSERT_TRUE(wait_decoded_frame(*manager, client, [](nlohmann::json const &head) {
    return head.value("stream", std::string{}) == "s_parameters" && head.value("complete", false);
  }).has_value());
  manager->request(client, request(7, "measure.store", {{"device", device}, {"stream", "s_parameters"}, {"slot", "MEM1"}}));
  auto const stored = wait_answer(*manager, client, 7);
  ASSERT_TRUE(stored.has_value());
  ASSERT_TRUE(stored->contains("result")) << stored->dump();
  // The math: the S21 of the next sweep divided by the stored one.
  manager->request(client, request(8, "measure.set", {{"device", device}, {"stream", "s_parameters"}, {"memory_math", "MEM1"}}));
  ASSERT_TRUE(wait_answer(*manager, client, 8).has_value());
  auto const result = wait_decoded_frame(*manager, client, [](nlohmann::json const &head) {
    return head.contains("measure") && head["measure"].contains("memory_math") &&
           head["measure"]["memory_math"]["reason"].get<std::string>().empty();
  });
  ASSERT_TRUE(result.has_value()) << "no frame with the math applied within the limit";
  auto const s21 = std::ranges::find_if(result->channels, [](auto const &channel) { return channel.id == "s21"; });
  ASSERT_NE(s21, result->channels.end());
  auto const *points = std::get_if<std::vector<std::complex<float>>>(&s21->data);
  ASSERT_TRUE(points != nullptr);
  std::vector<double> magnitudes;
  std::vector<double> phases;
  magnitudes.reserve(points->size());
  phases.reserve(points->size());
  for (auto const &point : *points) {
    magnitudes.push_back(20.0 * std::log10(std::abs(point)));
    phases.push_back(std::atan2(point.imag(), point.real()) * 180.0 / std::numbers::pi);
  }
  std::ranges::sort(magnitudes);
  std::ranges::sort(phases);
  std::println("[M] the medians of the S21 divided by the memory: {:.2f} dB, {:.1f}°", magnitudes.at(magnitudes.size() / 2),
               phases.at(phases.size() / 2));
  // The two sweeps differ by the receiver noise at the test's IF bandwidth (doc/server.md#tests).
  EXPECT_NEAR(magnitudes.at(magnitudes.size() / 2), 0.0, 1.0) << "the median |S21| of the thru divided by its memory";
  EXPECT_NEAR(phases.at(phases.size() / 2), 0.0, 15.0) << "the median phase of the thru divided by its memory";
}

// The Q7k advanced tier (doc/plugins/fsh.md §5, doc/measurement.md): the FSH's own noise marker against the
// layer-2 noise marker over the quiet band fsh_input_10db, 16 pairs per detector. It skips unless
// RFBENCH_HARDWARE=1, RFBENCH_FSH_HOST names the unit and RFBENCH_RF_SETUP names the setup; the fixture closes the
// device at its end, also on failure.
class HwMeasureFsh : public ::testing::Test {
protected:
  void SetUp() override {
    if (!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    char const *host = std::getenv("RFBENCH_FSH_HOST"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
    if (host == nullptr || std::string_view{host}.empty()) {
      GTEST_SKIP() << "RFBENCH_FSH_HOST is not set";
    }
    if (!rf_setup("fsh_input_10db")) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP=fsh_input_10db is not set: port 2 through the 10 dB attenuator to port 1 is not cabled";
    }
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_HW_MEASURE_PLUGINS},
                                              std::vector<std::string>{"fsh:" + std::string{host}});
    client = manager->connect();
    manager->request(client, request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
    ASSERT_TRUE(wait_answer(*manager, client, 1).has_value());
    manager->request(client, request(2, "device.open", {{"address", "fsh:" + std::string{host}}}));
    auto const opened = wait_answer(*manager, client, 2);
    ASSERT_TRUE(opened.has_value());
    ASSERT_TRUE(opened->contains("result")) << opened->dump();
    device = (*opened)["result"].value("device", std::string{});
    ASSERT_FALSE(device.empty()) << opened->dump();
    manager->request(client, request(3, "device.take_control", {{"device", device}}));
    ASSERT_TRUE(wait_answer(*manager, client, 3).has_value());
  }

  void TearDown() override {
    if (!device.empty()) {
      manager->request(client, request(90, "device.close", {{"device", device}}));
      wait_answer(*manager, client, 90); // the plugin's close ends the sweep state; the actions restored the markers
    }
    manager.reset();
  }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method,
                                              nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  // A write of [[id, value]] pairs; every entry must be applied.
  void write_ok(nlohmann::json changes, std::string const &what) {
    int const id = next_request++;
    manager->request(client, request(id, "device.write", {{"device", device}, {"changes", std::move(changes)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << what;
    ASSERT_TRUE(answer->contains("result")) << what << ": " << (answer.has_value() ? answer->dump() : std::string{});
    for (auto const &result : (*answer)["result"]["results"]) {
      EXPECT_NE(result.value("outcome", std::string{}), "rejected")
          << what << ": " << result.value("id", std::string{}) << ": " << result.value("message", std::string{});
    }
  }

  // The result of the operation.done event of one operation; nullopt on an error or no result value.
  std::optional<nlohmann::json> wait_operation(std::string const &operation) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(200));
      if (!message.has_value() || message->frame != nullptr) {
        continue;
      }
      if (message->text.value("event", std::string{}) != "operation.done") {
        continue;
      }
      auto const &params = message->text["params"];
      if (params.value("operation", std::string{}) != operation) {
        continue;
      }
      if (params.contains("error")) {
        ADD_FAILURE() << "the operation failed: " << params["error"].dump();
        return std::nullopt;
      }
      auto const found = params.find("result");
      if (found != params.end()) {
        return std::optional<nlohmann::json>{*found};
      }
      return std::optional<nlohmann::json>{};
    }
    ADD_FAILURE() << "no operation.done for " << operation;
    return std::nullopt;
  }

  // Drops the messages queued so far, so that the next frame waited for is a new one.
  void drain() {
    auto const end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(100));
      if (!message.has_value()) {
        break;
      }
    }
  }

  // One pair: the `noise_marker` action's result against the newest processed frame's layer-2 density at 433.92 MHz.
  std::optional<double> take_pair() {
    drain();
    int const id = next_request++;
    manager->request(client, request(id, "device.run",
                                     {{"device", device}, {"action", "noise_marker"},
                                      {"arguments", {{"frequency", 433.92e6}}}}));
    auto const started = wait_answer(*manager, client, id);
    if (!started.has_value() || !started->contains("result")) {
      ADD_FAILURE() << "device.run was not answered";
      return std::nullopt;
    }
    auto const result = wait_operation((*started)["result"].value("operation", std::string{}));
    if (!result.has_value()) {
      return std::nullopt;
    }
    std::optional<double> fsh;
    if (result->contains("noise") && (*result)["noise"].is_number()) {
      fsh = (*result)["noise"].get<double>();
    }
    std::optional<double> layer;
    auto const frame_end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < frame_end && !layer.has_value()) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(200));
      if (!message.has_value() || message->frame == nullptr) {
        continue;
      }
      auto const head = frame_header(*message->frame);
      auto const &markers = head.value("measure", nlohmann::json::object()).value("markers", nlohmann::json::array());
      for (auto const &marker : markers) {
        if (marker.value("id", std::string{}) == "nm" && marker.value("found", false) && marker.contains("noise") &&
            marker["noise"].is_number()) {
          layer = marker["noise"].get<double>();
        }
      }
    }
    if (!fsh.has_value() || !layer.has_value()) {
      ADD_FAILURE() << "a pair carries no value: the action " << (fsh.has_value() ? "answered" : "found none")
                    << ", the frame " << (layer.has_value() ? "answered" : "carries no density");
      return std::nullopt;
    }
    return *layer - *fsh;
  }

  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::string device;
  int next_request = 10;
};

TEST_F(HwMeasureFsh, AFshNoiseMarkerAgreesWithTheLayerTwoNoiseMarker) {
  // The standard write of the plugin's tests plus the unit the comparison needs (P5h2 rule 1: the test writes the
  // unit its assertions need).
  write_ok(nlohmann::json::array({nlohmann::json::array({"sweep.center", 433.92e6}),
                                  nlohmann::json::array({"sweep.span", 2e6}),
                                  nlohmann::json::array({"rbw.auto", false}),
                                  nlohmann::json::array({"rbw", 30e3}),
                                  nlohmann::json::array({"vbw.auto", true}),
                                  nlohmann::json::array({"trace[1].mode", "clear_write"}),
                                  nlohmann::json::array({"trace[1].average_count", 1}),
                                  nlohmann::json::array({"unit.power", "DBM"}),
                                  nlohmann::json::array({"ref_level", -30.0}),
                                  nlohmann::json::array({"attenuation.auto", false}),
                                  nlohmann::json::array({"attenuation", 10.0}),
                                  nlohmann::json::array({"preamp", false}),
                                  nlohmann::json::array({"sweep_time.auto", true})}),
           "the standard write");
  int const watch_id = next_request++;
  manager->request(client, request(watch_id, "device.watch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, watch_id).has_value());
  int const markers_id = next_request++;
  manager->request(client, request(markers_id, "measure.set",
                                   {{"device", device},
                                    {"stream", "spectrum"},
                                    {"trace_mode", "clear_write"},
                                    {"markers",
                                     nlohmann::json::array(
                                         {nlohmann::json({{"id", "nm"}, {"kind", "noise"}, {"channel", "trace[1]"},
                                                          {"x", 433.92e6}})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, markers_id).has_value());

  // 16 pairs per detector; the tolerances are the ones fsh.md §5 fixes from the 2026-12-14 probe's spreads.
  for (auto const &[detector, tolerance] : {std::pair<std::string, double>{"sample", 3.0}, {"rms", 1.5}}) {
    write_ok(nlohmann::json::array({nlohmann::json::array({"detector", detector})}), "the detector " + detector);
    std::vector<double> diffs;
    for (int pair = 0; pair < 16; ++pair) {
      auto const diff = take_pair();
      ASSERT_TRUE(diff.has_value()) << "the pair " << pair << " of the detector " << detector << " carries no value";
      diffs.push_back(*diff);
    }
    double sum = 0;
    for (double const diff : diffs) {
      sum += diff;
    }
    double const mean = sum / static_cast<double>(diffs.size());
    double squares = 0;
    for (double const diff : diffs) {
      squares += (diff - mean) * (diff - mean);
    }
    double const standard_error = std::sqrt(squares / (static_cast<double>(diffs.size()) *
                                                       static_cast<double>(diffs.size() - 1)));
    std::println("[M] the detector {}: the layer-2 minus FSH difference {:+.2f} ± {:.2f} dB (mean ± SE, n = {})",
                 detector, mean, standard_error, diffs.size());
    EXPECT_LE(std::abs(mean), tolerance) << "the mean difference of the detector " << detector << " exceeds the tolerance";
  }
}

} // namespace