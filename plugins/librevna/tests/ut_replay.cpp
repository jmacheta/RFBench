// Sessions of the hardware tests on the bench LibreVNA: a send that differs from the recording fails the test.

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include <gtest/gtest.h>

#include "link.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;

// Nothing when the bench has not made it yet.
std::filesystem::path recording(std::string const &name) { return std::filesystem::path{RFBENCH_UT_LIBREVNA_DATA} / ("ALibreVna" + name + ".jsonl"); }

template <class T> T read_typed(Values const &held, std::string const &id) {
  auto const *found = find_value(held, id);
  if(found == nullptr) {
    ADD_FAILURE() << "no value for " << id;
    return T{};
  }
  auto const *typed = std::get_if<T>(found);
  if(typed == nullptr) {
    ADD_FAILURE() << id << " is not the type the test reads";
    return T{};
  }
  return *typed;
}

struct Replayed {
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;

  bool open(std::string const &name) {
    auto link = replay_link(recording(name));
    if(!link.has_value()) {
      ADD_FAILURE() << link.error().message;
      return false;
    }
    auto opened = open_librevna(std::move(link.value()), host, sink);
    if(!opened.has_value()) {
      ADD_FAILURE() << opened.error().message;
      return false;
    }
    device = std::move(opened.value());
    return true;
  }
};

TEST(LibreVna, ARecordedOpenOfTheBenchLibreVnaGivesItsSchema) {
  Replayed session;
  ASSERT_TRUE(session.open("IsDiscoveredAndOpens"));
  auto const schema = session.device->schema();
  EXPECT_EQ(schema.device_label, "LibreVNA 1 Rev.B (firmware 1.6.5)");
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams.front().id, "s_parameters");
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"s11", "s21"}));
  auto const values = session.device->read({}, session.sink);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(read_typed<std::string>(values.value(), "mode"), "network_analyzer");
  EXPECT_DOUBLE_EQ(read_typed<double>(values.value(), "generator.level"), -40.0);
  EXPECT_EQ(read_typed<std::int64_t>(values.value(), "sweep.points"), 501);
  session.device.reset(); // close sends nothing: the replay ends with the recording
}

TEST(LibreVna, ARecordedSwitchOfModesFollowsTheSendsOfTheBench) {
  Replayed session;
  ASSERT_TRUE(session.open("SwitchesModes"));
  for(auto const *mode : {"analyzer", "network_analyzer", "analyzer", "generator", "analyzer"}) {
    auto const report = session.device->write({{"mode", Value{std::string{mode}}}}, session.sink);
    ASSERT_TRUE(report.has_value()) << mode << ": " << report.error().message;
    auto const values = session.device->read({"mode"}, session.sink);
    ASSERT_TRUE(values.has_value()) << mode << ": " << values.error().message;
    EXPECT_EQ(std::get<std::string>(values.value().front().second), mode);
  }
}

// The writes of hw_librevna.cpp's standard network analyzer sweep.
std::optional<Frame> replay_sweep(Replayed &session, Values const &changes) {
  auto const report = session.device->write(changes, session.sink);
  if(!report.has_value()) {
    ADD_FAILURE() << report.error().message;
    return std::nullopt;
  }
  TestSink one;
  one.request_after_frames(1, StopReason::pause);
  auto const acquired = session.device->acquire(one);
  EXPECT_TRUE(acquired.has_value()) << (acquired.has_value() ? "" : acquired.error().message);
  auto frames = one.received_frames();
  if(frames.empty()) {
    return std::nullopt;
  }
  return std::move(frames.back());
}

Values standard_network_analyzer() {
  return {{"mode", Value{std::string{"network_analyzer"}}},
          {"sweep.start", 400e6},
          {"sweep.stop", 500e6},
          {"sweep.points", std::int64_t{101}},
          {"if_bandwidth", 10e3},
          {"trace[1].average_count", std::int64_t{1}},
          {"generator.level", -30.0}};
}

TEST(LibreVna, ARecordedNetworkSweepOfTheBenchGivesAWholeFrame) {
  Replayed session;
  ASSERT_TRUE(session.open("SweepsTheNetworkAnalyzerOnce"));
  auto const frame = replay_sweep(session, standard_network_analyzer());
  ASSERT_TRUE(frame.has_value());
  EXPECT_TRUE(frame->complete);
  ASSERT_EQ(frame->channels.size(), 2U);
  auto const *grid = std::get_if<Grid>(&frame->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(grid->count, 101U);
  EXPECT_NEAR(grid->start, 400e6, 1.0);
  EXPECT_NEAR(grid->stop, 500e6, 1.0);
  // Point 50 of the recording, P1 and P2 over the reference, worked out by hand.
  auto const s11 = std::get<std::vector<std::complex<float>>>(frame->channels.at(0).data).at(50);
  auto const s21 = std::get<std::vector<std::complex<float>>>(frame->channels.at(1).data).at(50);
  EXPECT_NEAR(s11.real(), -0.0031257F, 1e-6);
  EXPECT_NEAR(s11.imag(), 0.0469696F, 1e-6);
  EXPECT_NEAR(s21.real(), 0.2361868F, 1e-6);
  EXPECT_NEAR(s21.imag(), -0.5010474F, 1e-6);
}

TEST(LibreVna, ARecordedLogSweepOfTheBenchGivesItsFrequencyList) {
  Replayed session;
  ASSERT_TRUE(session.open("SweepsLogAndPowerAndPort2"));
  auto changes = standard_network_analyzer();
  ASSERT_TRUE(session.device->write(changes, session.sink).has_value());
  auto const frame = replay_sweep(session, {{"sweep.spacing", Value{std::string{"log"}}}});
  ASSERT_TRUE(frame.has_value());
  auto const *frequencies = std::get_if<std::vector<double>>(&frame->x.points);
  ASSERT_TRUE(frequencies != nullptr);
  EXPECT_EQ(frequencies->size(), 101U);
  EXPECT_NEAR(frequencies->front(), 400e6, 1.0);
  EXPECT_LT(frequencies->at(50), 450e6);
}

// Under "hex" the message would be lost on the replay.
TEST(LibreVna, ARecordedErrorLineCarriesItsMessageUnderData) {
  auto fake = std::make_shared<FakeDevice>();
  fake->fail_receive = Error{.code = Code::io_error, .message = "the link broke", .id = ""};
  auto const path = std::filesystem::temp_directory_path() / ("librevna_recorder_error_line_" + std::to_string(std::random_device{}()) + ".jsonl");
  {
    auto recorded = record_packets(std::make_unique<FakeLink>(fake), path);
    ASSERT_TRUE(recorded.has_value()) << (recorded.has_value() ? "" : recorded.error().message);
    auto const result = recorded.value()->receive(std::chrono::milliseconds(1));
    ASSERT_FALSE(result.has_value());
  }
  std::ifstream file(path);
  std::string line;
  bool saw_error = false;
  bool message_under_data = false;
  bool message_under_hex = false;
  while(std::getline(file, line)) {
    if(line.find(R"("dir":"error")") != std::string::npos) {
      saw_error = true;
      message_under_data = line.find(R"("data":"the link broke")") != std::string::npos;
      message_under_hex = line.find(R"("hex":"the link broke")") != std::string::npos;
    }
  }
  file.close();
  std::filesystem::remove(path);
  EXPECT_TRUE(saw_error);
  EXPECT_TRUE(message_under_data);
  EXPECT_FALSE(message_under_hex);
}

} // namespace
