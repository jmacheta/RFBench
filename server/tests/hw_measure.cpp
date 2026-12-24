// The server's layer-2 hardware tests: the LibreVNA's S21 of the thru (port 1 through 3 dB to port 2) divided by its
// stored memory reads ≈ 0 dB / 0° over the sweep, through the manager's measure.store and the memory_math setting; and
// the FSH's own noise marker agrees with the layer-2 noise marker over the quiet band fsh_input_10db; and the LibreVNA
// calibrated with the LibreCAL reads the module's standards as its factory coefficients say; and the level calibration of a
// LimeSDR with a tinySA shows the generator's level. They skip unless
// RFBENCH_HARDWARE=1 and RFBENCH_RF_SETUP names their setup; the fixtures end the devices at their end, also on
// failure.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <print>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/test_support/posix.hpp"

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
std::optional<Message> next_message(DeviceManager &manager, ClientId const &client, std::chrono::milliseconds timeout = limit) {
  auto const queue = manager.queue(client);
  if(queue == nullptr) {
    return std::nullopt;
  }
  auto const outgoing = queue->pop(timeout);
  if(!outgoing) {
    return std::nullopt;
  }
  Message message;
  if(std::holds_alternative<nlohmann::json>(*outgoing)) {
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
std::optional<nlohmann::json> wait_answer(DeviceManager &manager, ClientId const &client, int id, std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!message || message->frame != nullptr) {
      continue;
    }
    if(message->text.contains("id") && message->text["id"] == id) {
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
  for(std::size_t const byte : {0U, 1U, 2U, 3U}) {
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
  while(std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client, std::chrono::milliseconds(200));
    if(!message.has_value() || message->frame == nullptr) {
      continue;
    }
    if(!accept(frame_header(*message->frame))) {
      continue;
    }
    auto decoded = device::decode_frame(*message->frame);
    if(!decoded.has_value()) {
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
    if(!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    if(!rf_setup("librevna_thru")) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
    }
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_HW_MEASURE_PLUGINS}, std::vector<std::string>{});
    client = manager->connect();
    manager->request(client, request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
    ASSERT_TRUE(wait_answer(*manager, client, 1).has_value());
    manager->request(client, request(2, "devices.discover"));
    auto const found = wait_answer(*manager, client, 2);
    ASSERT_TRUE(found.has_value());
    ASSERT_TRUE(found->contains("result")) << found->dump();
    for(auto const &entry : (*found)["result"]["devices"]) {
      auto const address = entry.value("address", std::string{});
      if(address.starts_with("librevna:")) {
        device = address;
        break;
      }
    }
    if(device.empty()) {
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
    if(!device.empty()) {
      // The bench rule: every output off at the end of the test, also on failure. A mode switch sends SetIdle: the
      // device stops every acquisition and switches every output off; the generator.output write covers a mode that
      // carries it (the VNA mode's schema does not).
      manager->request(client, request(90, "device.take_control", {{"device", device}}));
      wait_answer(*manager, client, 90);
      manager->request(client,
                       request(91, "device.write",
                               {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"generator.output", false})})}}));
      wait_answer(*manager, client, 91);
      manager->request(client, request(92, "device.write",
                                       {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "analyzer"})})}}));
      wait_answer(*manager, client, 92);
    }
    manager.reset();
  }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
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
  manager->request(
      client,
      request(5, "device.write",
              {{"device", device},
               {"changes", nlohmann::json::array({nlohmann::json::array({"mode", "network_analyzer"}), nlohmann::json::array({"sweep.start", 400e6}),
                                                  nlohmann::json::array({"sweep.stop", 500e6}), nlohmann::json::array({"sweep.points", 101}),
                                                  nlohmann::json::array({"if_bandwidth", 10e3}), nlohmann::json::array({"trace[1].average_count", 1}),
                                                  nlohmann::json::array({"generator.level", -30.0})})}}));
  auto const written = wait_answer(*manager, client, 5);
  ASSERT_TRUE(written.has_value());
  ASSERT_TRUE(written->contains("result")) << written->dump();
  for(auto const &result : (*written)["result"]["results"]) {
    EXPECT_NE(result.value("outcome", std::string{}), "rejected")
        << result.value("id", std::string{}) << ": " << result.value("message", std::string{});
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
    return head.contains("measure") && head["measure"].contains("memory_math") && head["measure"]["memory_math"]["reason"].get<std::string>().empty();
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
  for(auto const &point : *points) {
    magnitudes.push_back(20.0 * std::log10(std::abs(point)));
    phases.push_back(std::atan2(point.imag(), point.real()) * 180.0 / std::numbers::pi);
  }
  std::ranges::sort(magnitudes);
  std::ranges::sort(phases);
  std::println("[M] the medians of the S21 divided by the memory: {:.2f} dB, {:.1f}°", magnitudes.at(magnitudes.size() / 2),
               phases.at(phases.size() / 2));
  // The two sweeps differ by the receiver noise at the test's IF bandwidth.
  EXPECT_NEAR(magnitudes.at(magnitudes.size() / 2), 0.0, 1.0) << "the median |S21| of the thru divided by its memory";
  EXPECT_NEAR(phases.at(phases.size() / 2), 0.0, 15.0) << "the median phase of the thru divided by its memory";
}

// The advanced tier: the calibration on the bench, the LibreVNA's ports 1 and 2 on the LibreCAL's ports 1 and 2. After
// SOLT over 1 MHz – 6 GHz every standard is measured again by a sweep of its own, corrected by the server, and compared
// with the module's factory coefficients. The stimulus is −20 dBm; the module's ports end `none`, the VNA idle.
class HwCalibration : public ::testing::Test {
protected:
  void SetUp() override {
    if(!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    if(!rf_setup("librevna_librecal")) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_librecal is not set: the LibreVNA is not cabled to the LibreCAL";
    }
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_HW_MEASURE_PLUGINS}, std::vector<std::string>{});
    client = manager->connect();
    call("hello", {{"client", "test"}, {"protocol", 1}});
    for(auto const &entry : call("devices.discover").value("devices", nlohmann::json::array())) {
      auto const address = entry.value("address", std::string{});
      if(address.starts_with("librevna:")) {
        vna = address;
      } else if(address.starts_with("librecal:")) {
        ecal = address;
      }
    }
    if(vna.empty() || ecal.empty()) {
      vna.clear();
      ecal.clear();
      GTEST_SKIP() << "the LibreVNA and the LibreCAL are not both on the bus";
    }
    for(auto *device : {&vna, &ecal}) {
      *device = call("device.open", {{"address", *device}}).value("device", std::string{});
      ASSERT_FALSE(device->empty());
      call("device.take_control", {{"device", *device}});
    }
    call("device.watch", {{"device", vna}});
  }

  void TearDown() override {
    if(!ecal.empty()) {
      switch_ports({"none", "none", "none", "none"});
      write(vna, {{"mode", "analyzer"}}); // SetIdle: every output off
    }
    manager.reset();
  }

  nlohmann::json call(std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    int const id = ++next_id;
    manager->request(client, {{"id", id}, {"method", method}, {"params", std::move(params)}});
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value() && answer->contains("result")) << method << " " << (answer ? answer->dump() : "no answer");
    return answer ? answer->value("result", nlohmann::json::object()) : nlohmann::json::object();
  }

  void write(std::string const &device, std::vector<std::pair<std::string, nlohmann::json>> const &changes) {
    nlohmann::json list = nlohmann::json::array();
    for(auto const &[id, value] : changes) {
      list.push_back(nlohmann::json::array({id, value}));
    }
    auto const result = call("device.write", {{"device", device}, {"changes", std::move(list)}});
    for(auto const &one : result.value("results", nlohmann::json::array())) {
      EXPECT_NE(one.value("outcome", std::string{}), "rejected") << one.dump();
    }
  }

  void switch_ports(std::array<std::string, 4> const &standards) {
    std::vector<std::pair<std::string, nlohmann::json>> changes;
    for(std::size_t port = 0; port < standards.size(); ++port) {
      if(!standards.at(port).empty()) {
        changes.emplace_back("port[" + std::to_string(port + 1) + "].standard", standards.at(port));
      }
    }
    write(ecal, changes);
  }

  // A frame of a sweep armed now.
  std::optional<device::Frame> sweep() {
    auto const begin = std::chrono::system_clock::now();
    manager->request(client, {{"id", ++next_id}, {"method", "device.run"}, {"params", {{"device", vna}, {"action", "single_sweep"}}}});
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto frame = wait_decoded_frame(*manager, client, [](nlohmann::json const &) { return true; });
      if(frame.has_value() && frame->time_start >= begin) {
        EXPECT_TRUE(frame->complete);
        return frame;
      }
    }
    return std::nullopt;
  }

  // Starts a calibration operation and returns what its operation.done carries.
  nlohmann::json operate(std::string const &method) {
    auto const begin = std::chrono::steady_clock::now();
    call(method, {{"device", vna}, {"ecal", ecal}, {"stimulus_dbm", -20}});
    while(std::chrono::steady_clock::now() - begin < std::chrono::minutes(4)) {
      auto const message = next_message(*manager, client);
      if(message && message->text.is_object() && message->text.value("event", std::string{}) == "operation.done") {
        std::println("[M] {}: {:.1f} s", method, std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
        return message->text["params"];
      }
    }
    return nlohmann::json::object();
  }

  // A factory coefficient table as the module's plugin delivers it: the rows of frequency and re/im pairs.
  nlohmann::json coefficients(std::string const &name) {
    return call("device.read", {{"device", ecal}, {"ids", {"coefficients." + name}}})["values"]["coefficients." + name]["rows"];
  }

  // S-parameter `slot` (0: the first after the frequency) of a table at a frequency, interpolated linearly.
  static std::complex<double> at(nlohmann::json const &rows, double frequency, std::size_t slot) {
    auto const above = std::ranges::upper_bound(rows, frequency, {}, [](nlohmann::json const &row) { return row[0].get<double>(); });
    auto const high = above == rows.end() ? rows.size() - 1 : static_cast<std::size_t>(above - rows.begin());
    auto const low = high == 0 ? 0 : high - 1;
    auto const value = [&](std::size_t row) {
      return std::complex<double>{rows[row][1 + (2 * slot)].get<double>(), rows[row][2 + (2 * slot)].get<double>()};
    };
    double const from = rows[low][0].get<double>();
    double const till = rows[high][0].get<double>();
    double const weight = till > from ? std::clamp((frequency - from) / (till - from), 0.0, 1.0) : 0.0;
    return value(low) + (weight * (value(high) - value(low)));
  }

  // Prints the largest and the median |ΔS| of one parameter per band and holds them against the limits.
  static void compare(std::string const &what, device::Frame const &frame, std::string const &channel,
                      std::function<std::complex<double>(double)> const &expected, double max_limit, double median_limit) {
    auto const found = std::ranges::find(frame.channels, channel, &device::Channel::id);
    ASSERT_NE(found, frame.channels.end()) << what << " " << channel;
    auto const &data = std::get<std::vector<std::complex<float>>>(found->data);
    auto const &grid = std::get<device::Grid>(frame.x.points);
    static constexpr std::array<double, 5> edges{1e6, 100e6, 1e9, 3e9, 6e9};
    std::string line = "[M] " + what + " " + channel + " max/median |dS|:";
    for(std::size_t band = 0; band + 1 < edges.size(); ++band) {
      std::vector<double> errors;
      for(std::size_t point = 0; point < data.size(); ++point) {
        double const frequency = grid.start + ((grid.stop - grid.start) * static_cast<double>(point) / (grid.count - 1));
        if(frequency >= edges.at(band) - 1 && (frequency < edges.at(band + 1) || band + 2 == edges.size())) {
          errors.push_back(std::abs(std::complex<double>{data[point]} - expected(frequency)));
        }
      }
      ASSERT_FALSE(errors.empty());
      std::ranges::sort(errors);
      double const median = errors[errors.size() / 2];
      line += std::format("  {:g}-{:g} MHz {:.4f}/{:.4f}", edges.at(band) / 1e6, edges.at(band + 1) / 1e6, errors.back(), median);
      EXPECT_LT(errors.back(), max_limit) << what << " " << channel << " from " << edges.at(band);
      EXPECT_LT(median, median_limit) << what << " " << channel << " from " << edges.at(band);
    }
    std::println("{}", line);
  }

  // The auto extension of a port on the open or the short against the same fit over the factory coefficients.
  void expect_auto_extension(std::string const &what, device::Frame frame, int port, nlohmann::json const &table) {
    auto const answer = call("measure.extension.auto", {{"device", vna}, {"stream", frame.stream}, {"port", port}});
    ASSERT_TRUE(answer.contains("delay")) << what << " port " << port << ": " << answer.dump();
    auto const channel = std::ranges::find(frame.channels, std::format("s{0}{0}", port), &device::Channel::id);
    ASSERT_NE(channel, frame.channels.end());
    auto &data = std::get<std::vector<std::complex<float>>>(channel->data);
    auto const &grid = std::get<device::Grid>(frame.x.points);
    for(std::size_t point = 0; point < data.size(); ++point) {
      data[point] = std::complex<float>{at(table, grid.start + ((grid.stop - grid.start) * static_cast<double>(point) / (grid.count - 1)), 0)};
    }
    auto const factory = rfbench::measure::auto_extension(frame, static_cast<unsigned>(port));
    ASSERT_TRUE(factory.has_value()) << factory.error();
    double const delay = answer["delay"].get<double>();
    double const loss = answer["loss"].get<double>();
    std::println("[M] auto extension on the {} of port {}: {:.2f} ps, {:.3f} dB; factory {:.2f} ps, {:.3f} dB", what, port, delay * 1e12, loss,
                 factory->extension.delay * 1e12, factory->extension.loss);
    EXPECT_NEAR(delay, factory->extension.delay, 1e-12) << what << " port " << port;
    EXPECT_NEAR(loss, factory->extension.loss, 0.1) << what << " port " << port;
  }

  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::string vna;
  std::string ecal;
  int next_id = 0;
};

TEST_F(HwCalibration, TheCorrectedStandardsAgreeWithTheFactoryCoefficients) {
  write(vna, {{"mode", "network_analyzer"},
              {"continuous", false},
              {"sweep.start", 1e6},
              {"sweep.stop", 6e9},
              {"sweep.points", 501},
              {"if_bandwidth", 1e3},
              {"trace[1].average_count", 1},
              {"generator.level", -20.0},
              {"s_parameters.select", "full"}});

  auto const detected = operate("calibration.detect");
  ASSERT_TRUE(detected.contains("result")) << detected.dump();
  EXPECT_EQ(detected["result"]["ports"], (nlohmann::json{{{"port", 1}, {"ecal_port", 1}}, {{"port", 2}, {"ecal_port", 2}}}));
  std::println("[M] deviations {}", detected["result"]["deviations"].dump());

  auto const done = operate("calibration.run");
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["calibration"], "SOLT 1,2 · 1 MHz–6 GHz");
  if(char const *fixture = std::getenv("RFBENCH_CAL_FIXTURE"); fixture != nullptr) { // NOLINT(concurrency-mt-unsafe): one thread reads it
    auto const file = call("calibration.save", {{"device", vna}})["file"];
    auto const bytes = std::get<device::Bytes>(*device::value_from_json(file, device::Type::bytes));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the file holds the bytes as they are
    std::ofstream{fixture, std::ios::binary}.write(reinterpret_cast<char const *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }

  // The limits are about three times what the bench measures: |ΔS| up to 0.008 and a median below 0.002 on the
  // standards, up to 0.013 between two open ports at 1-3 GHz, which the calibration does not correct (no isolation).
  // Each standard by a sweep of its own. The reflections check the one-port terms; the through, beside them, the load
  // match and the transmission tracking; between the open or short ports there is nothing, which checks S21 and S12.
  auto const through = coefficients("p12_through");
  for(std::string const standard : {"open", "short", "load"}) {
    switch_ports({standard, standard, "", ""});
    auto const frame = sweep();
    ASSERT_TRUE(frame.has_value()) << standard;
    EXPECT_FALSE(frame->uncalibrated);
    for(int const port : {1, 2}) {
      auto const table = coefficients("p" + std::to_string(port) + "_" + standard);
      std::string const channel = "s" + std::to_string(port) + std::to_string(port);
      compare(standard, *frame, channel, [&](double hertz) { return at(table, hertz, 0); }, 0.025, 0.005);
      if(standard != "load") {
        expect_auto_extension(standard, *frame, port, table);
      }
    }
    for(std::string const channel : {"s21", "s12"}) {
      compare(standard, *frame, channel, [](double) { return std::complex<double>{}; }, 0.04, 0.005);
    }
  }
  switch_ports({"through2", "", "", ""});
  auto const frame = sweep();
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->uncalibrated);
  std::size_t slot = 0;
  for(std::string const channel : {"s11", "s21", "s12", "s22"}) {
    compare("through", *frame, channel, [&, slot](double hertz) { return at(through, hertz, slot); }, 0.025, 0.005);
    ++slot;
  }
}

// The advanced tier: the FSH's own noise marker against the layer-2 noise marker over the quiet band fsh_input_10db, 16
// pairs per detector. It skips unless RFBENCH_HARDWARE=1, RFBENCH_FSH_HOST names the unit and RFBENCH_RF_SETUP names
// the setup; the fixture closes the device at its end, also on failure.
class HwMeasureFsh : public ::testing::Test {
protected:
  void SetUp() override {
    if(!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    char const *host = std::getenv("RFBENCH_FSH_HOST"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
    if(host == nullptr || std::string_view{host}.empty()) {
      GTEST_SKIP() << "RFBENCH_FSH_HOST is not set";
    }
    if(!rf_setup("fsh_input_10db")) {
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
    if(!device.empty()) {
      manager->request(client, request(90, "device.close", {{"device", device}}));
      wait_answer(*manager, client, 90); // the plugin's close ends the sweep state; the actions restored the markers
    }
    manager.reset();
  }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  // A write of [[id, value]] pairs; every entry must be applied.
  void write_ok(nlohmann::json changes, std::string const &what) {
    int const id = next_request++;
    manager->request(client, request(id, "device.write", {{"device", device}, {"changes", std::move(changes)}}));
    auto const answer = wait_answer(*manager, client, id);
    ASSERT_TRUE(answer.has_value()) << what;
    ASSERT_TRUE(answer->contains("result")) << what << ": " << (answer.has_value() ? answer->dump() : std::string{});
    for(auto const &result : (*answer)["result"]["results"]) {
      EXPECT_NE(result.value("outcome", std::string{}), "rejected")
          << what << ": " << result.value("id", std::string{}) << ": " << result.value("message", std::string{});
    }
  }

  // The result of the operation.done event of one operation; nullopt on an error or no result value.
  std::optional<nlohmann::json> wait_operation(std::string const &operation) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(!message.has_value() || message->frame != nullptr) {
        continue;
      }
      if(message->text.value("event", std::string{}) != "operation.done") {
        continue;
      }
      auto const &params = message->text["params"];
      if(params.value("operation", std::string{}) != operation) {
        continue;
      }
      if(params.contains("error")) {
        ADD_FAILURE() << "the operation failed: " << params["error"].dump();
        return std::nullopt;
      }
      auto const found = params.find("result");
      if(found != params.end()) {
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
    while(std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(100));
      if(!message.has_value()) {
        break;
      }
    }
  }

  // One pair: the `noise_marker` action's result against the newest processed frame's layer-2 density at 433.92 MHz.
  std::optional<double> take_pair() {
    drain();
    int const id = next_request++;
    manager->request(client, request(id, "device.run", {{"device", device}, {"action", "noise_marker"}, {"arguments", {{"frequency", 433.92e6}}}}));
    auto const started = wait_answer(*manager, client, id);
    if(!started.has_value() || !started->contains("result")) {
      ADD_FAILURE() << "device.run was not answered";
      return std::nullopt;
    }
    auto const result = wait_operation((*started)["result"].value("operation", std::string{}));
    if(!result.has_value()) {
      return std::nullopt;
    }
    std::optional<double> fsh;
    if(result->contains("noise") && (*result)["noise"].is_number()) {
      fsh = (*result)["noise"].get<double>();
    }
    std::optional<double> layer;
    auto const frame_end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < frame_end && !layer.has_value()) {
      auto message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(!message.has_value() || message->frame == nullptr) {
        continue;
      }
      auto const head = frame_header(*message->frame);
      auto const &markers = head.value("measure", nlohmann::json::object()).value("markers", nlohmann::json::array());
      for(auto const &marker : markers) {
        if(marker.value("id", std::string{}) == "nm" && marker.value("found", false) && marker.contains("noise") && marker["noise"].is_number()) {
          layer = marker["noise"].get<double>();
        }
      }
    }
    if(!fsh.has_value() || !layer.has_value()) {
      ADD_FAILURE() << "a pair carries no value: the action " << (fsh.has_value() ? "answered" : "found none") << ", the frame "
                    << (layer.has_value() ? "answered" : "carries no density");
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
  // The standard write of the plugin's tests plus the unit the comparison needs.
  write_ok(nlohmann::json::array({nlohmann::json::array({"sweep.center", 433.92e6}), nlohmann::json::array({"sweep.span", 2e6}),
                                  nlohmann::json::array({"rbw.auto", false}), nlohmann::json::array({"rbw", 30e3}),
                                  nlohmann::json::array({"vbw.auto", true}), nlohmann::json::array({"trace[1].mode", "clear_write"}),
                                  nlohmann::json::array({"trace[1].average_count", 1}), nlohmann::json::array({"unit.power", "DBM"}),
                                  nlohmann::json::array({"ref_level", -30.0}), nlohmann::json::array({"attenuation.auto", false}),
                                  nlohmann::json::array({"attenuation", 10.0}), nlohmann::json::array({"preamp", false}),
                                  nlohmann::json::array({"sweep_time.auto", true})}),
           "the standard write");
  int const watch_id = next_request++;
  manager->request(client, request(watch_id, "device.watch", {{"device", device}}));
  ASSERT_TRUE(wait_answer(*manager, client, watch_id).has_value());
  int const markers_id = next_request++;
  manager->request(
      client,
      request(markers_id, "measure.set",
              {{"device", device},
               {"stream", "spectrum"},
               {"trace_mode", "clear_write"},
               {"markers", nlohmann::json::array({nlohmann::json({{"id", "nm"}, {"kind", "noise"}, {"channel", "trace[1]"}, {"x", 433.92e6}})})}}));
  ASSERT_TRUE(wait_answer(*manager, client, markers_id).has_value());

  // 16 pairs per detector; the tolerances are the ones the 2026-12-14 bench probe's spreads fix.
  for(auto const &[detector, tolerance] : {std::pair<std::string, double>{"sample", 3.0}, {"rms", 1.5}}) {
    write_ok(nlohmann::json::array({nlohmann::json::array({"detector", detector})}), "the detector " + detector);
    std::vector<double> diffs;
    for(int pair = 0; pair < 16; ++pair) {
      auto const diff = take_pair();
      ASSERT_TRUE(diff.has_value()) << "the pair " << pair << " of the detector " << detector << " carries no value";
      diffs.push_back(*diff);
    }
    double sum = 0;
    for(double const diff : diffs) {
      sum += diff;
    }
    double const mean = sum / static_cast<double>(diffs.size());
    double squares = 0;
    for(double const diff : diffs) {
      squares += (diff - mean) * (diff - mean);
    }
    double const standard_error = std::sqrt(squares / (static_cast<double>(diffs.size()) * static_cast<double>(diffs.size() - 1)));
    std::println("[M] the detector {}: the layer-2 minus FSH difference {:+.2f} ± {:.2f} dB (mean ± SE, n = {})", detector, mean, standard_error,
                 diffs.size());
    EXPECT_LE(std::abs(mean), tolerance) << "the mean difference of the detector " << detector << " exceeds the tolerance";
  }
}

// The level calibration on the bench: the tinySA through an attenuator into the LimeSDR's RX1, antenna LNAW. A short
// calibration above 30 MHz, then the shown dBm agrees with the generator's level less the attenuator at a frequency and a
// gain that were not measured.
class HwLevel : public ::testing::Test {
protected:
  void SetUp() override {
    if(!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const attenuation = rf_setup_parameter("tinysa_lime_", "db");
    if(!attenuation.has_value()) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP does not name tinysa_lime_<dB>db (the tinySA through <dB> dB into the LimeSDR's RX1, LNAW)";
    }
    loss_db = *attenuation;
    data = std::filesystem::temp_directory_path() / ("rfbench_hw_level_" + std::to_string(getpid()));
    setenv("XDG_DATA_HOME", data.string().c_str(), 1); // NOLINT(concurrency-mt-unsafe): no other thread runs yet
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_HW_MEASURE_PLUGINS}, std::vector<std::string>{});
    client = manager->connect();
    call("hello", {{"client", "test"}, {"protocol", 1}});
    std::string sdr_address;
    std::string generator_address;
    for(auto const &entry : call("devices.discover").value("devices", nlohmann::json::array())) {
      auto const address = entry.value("address", std::string{});
      if(address.starts_with("soapy:driver=lime")) {
        sdr_address = address;
      } else if(address.starts_with("tinysa:")) {
        generator_address = address;
      }
    }
    if(sdr_address.empty() || generator_address.empty()) {
      GTEST_SKIP() << "the LimeSDR and the tinySA are not both on the bus";
    }
    sdr = call("device.open", {{"address", sdr_address}}).value("device", std::string{});
    generator = call("device.open", {{"address", generator_address}}).value("device", std::string{});
    ASSERT_FALSE(sdr.empty());
    ASSERT_FALSE(generator.empty());
    call("device.take_control", {{"device", sdr}});
    call("device.take_control", {{"device", generator}});
  }

  void TearDown() override {
    if(!generator.empty()) {
      write(generator, {{"mode", "generator"}});
      write(generator, {{"generator.output", false}});
      write(generator, {{"mode", "analyzer"}});
    }
    manager.reset();
    std::error_code ignored;
    std::filesystem::remove_all(data, ignored);
  }

  nlohmann::json call(std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    int const id = ++next_id;
    manager->request(client, {{"id", id}, {"method", method}, {"params", std::move(params)}});
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value() && answer->contains("result")) << method << " " << (answer ? answer->dump() : "no answer");
    return answer ? answer->value("result", nlohmann::json::object()) : nlohmann::json::object();
  }

  void write(std::string const &device, std::vector<std::pair<std::string, nlohmann::json>> const &changes) {
    nlohmann::json list = nlohmann::json::array();
    for(auto const &[id, value] : changes) {
      list.push_back(nlohmann::json::array({id, value}));
    }
    auto const result = call("device.write", {{"device", device}, {"changes", std::move(list)}});
    for(auto const &one : result.value("results", nlohmann::json::array())) {
      EXPECT_NE(one.value("outcome", std::string{}), "rejected") << one.dump();
    }
  }

  // The parameters of the operation.done of an operation, empty when it did not come.
  nlohmann::json done(std::string const &operation) {
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(55);
    while(std::chrono::steady_clock::now() < end) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(message.has_value() && message->frame == nullptr && message->text.value("event", std::string{}) == "operation.done" &&
         message->text["params"].value("operation", std::string{}) == operation) {
        return message->text["params"];
      }
    }
    return nlohmann::json::object();
  }

  // The highest level and the unit of an IQ spectrum frame computed after the last write has settled.
  std::pair<double, std::string> peak() {
    auto const settled = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while(std::chrono::steady_clock::now() < settled) {
      next_message(*manager, client, std::chrono::milliseconds(50));
    }
    auto const frame =
        wait_decoded_frame(*manager, client, [](nlohmann::json const &head) { return head.value("stream", std::string{}) == "iq.spectrum"; });
    if(!frame.has_value()) {
      ADD_FAILURE() << "no spectrum";
      return {0, ""};
    }
    auto const &values = std::get<std::vector<float>>(frame->channels.front().data);
    return {*std::ranges::max_element(values), frame->channels.front().unit};
  }

  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::filesystem::path data;
  std::string sdr;
  std::string generator;
  double loss_db = 0;
  int next_id = 0;
};

TEST_F(HwLevel, ACalibratedLimeSdrShowsTheGeneratorsLevel) {
  constexpr double reference_gain_db = 45;
  constexpr double other_gain_db = 30;
  constexpr double check_hz = 173e6;
  constexpr double check_level_dbm = -30;
  constexpr double tolerance_db = 2; // the generator, the attenuator and the gain steps between two measured frequencies
  write(sdr, {{"antenna", "lnaw"}});
  write(sdr, {{"gain", reference_gain_db}});
  auto const operation = call("calibration.level.run", {{"device", sdr},
                                                        {"name", "bench"},
                                                        {"generator", generator},
                                                        {"loss_db", loss_db},
                                                        {"start_hz", 50e6},
                                                        {"stop_hz", 500e6},
                                                        {"points", 4},
                                                        {"max_points", 7},
                                                        {"gain_points", 2},
                                                        {"settle_ms", 200}})
                             .value("operation", std::string{});
  auto const end = done(operation);
  ASSERT_TRUE(end.contains("result")) << end.dump();
  EXPECT_FALSE(end.contains("restore_problem")) << end.dump();

  write(generator, {{"mode", "generator"}});
  write(generator, {{"generator.level", check_level_dbm}, {"generator.frequency", check_hz}});
  write(generator, {{"generator.output", true}});
  call("device.watch", {{"device", sdr}, {"streams", {{"iq.spectrum", "latest"}}}});
  call("measure.set", {{"device", sdr}, {"stream", "iq.spectrum"}, {"spectrum", {{"window", "flat_top"}}}});
  write(sdr, {{"sweep.span", 4e6}});
  write(sdr, {{"sweep.center", check_hz - 1e6}});
  for(double const gain : {reference_gain_db, other_gain_db}) {
    write(sdr, {{"gain", gain}});
    auto const [level, unit] = peak();
    std::println("[M] gain {:g} dB: {:.2f} {} for {:g} dBm at the input", gain, level, unit, check_level_dbm - loss_db);
    EXPECT_EQ(unit, "dBm");
    EXPECT_NEAR(level, check_level_dbm - loss_db, tolerance_db) << "gain " << gain;
  }
}

} // namespace
