// The server's layer-2 hardware test (doc/server.md#tests, doc/development/hardware_bench.md#setup-names): the
// LibreVNA's S21 of the thru (port 1 through 3 dB to port 2) divided by its stored memory reads ≈ 0 dB / 0° over the
// sweep, through the manager's measure.store and the memory_math setting. It skips unless RFBENCH_HARDWARE=1 and
// RFBENCH_RF_SETUP names librevna_thru; the fixture switches the outputs off at its end, also when it fails.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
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

} // namespace