// The plugin replayed against sessions recorded on the bench LibreVNA: the recordings are real sessions of the hardware
// tests, copied from the files they recorded, and replay strictly — a send that differs from the recording fails the
// test. The steps of each test are the steps of the hardware test of the same name. The replay tests use the
// recordings, not the fake device; the last one scripts a failing fake to check the error lines the recorder writes. No
// hardware is touched.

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

// The recording a test replays, or nothing when the bench has not re-made it yet.
std::filesystem::path recording(std::string const &name) { return std::filesystem::path{RFBENCH_UT_LIBREVNA_DATA} / ("ALibreVna" + name + ".jsonl"); }

// Whether a recording predates the stored-table and frequency-correction reads: read({}) asks for those tables and the
// correction, and a recording whose sends carry none of the three request types is stale — the bench re-makes it and
// the replay follows.
bool recording_predates_stored_table_reads(std::filesystem::path const &path) {
  std::ifstream file(path);
  std::string line;
  bool saw_stored_table_request = false;
  while(std::getline(file, line) && !saw_stored_table_request) {
    if(line.find(R"("dir":"tx")") == std::string::npos) {
      continue;
    }
    auto const hex_start = line.find(R"("hex":")");
    if(hex_start == std::string::npos || line.size() < hex_start + 7 + 8) {
      continue;
    }
    // The type byte is the fourth of the packet: the hex characters 6-7 of the line's hex field.
    std::string const type_hex = line.substr(hex_start + 7 + 6, 2);
    saw_stored_table_request =
        type_hex == "10" || type_hex == "11" || type_hex == "15"; // RequestSourceCal, RequestReceiverCal, RequestFrequencyCorrection
  }
  return !saw_stored_table_request;
}

// The value of a read as the type the test expects; a missing entry or the wrong type fails the test and the return is
// not looked at.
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

// A device opened on a recording through the replaying link.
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
  if(!std::filesystem::exists(recording("IsDiscoveredAndOpens"))) {
    GTEST_SKIP() << "the recording is re-made by the bench run";
  }
  if(recording_predates_stored_table_reads(recording("IsDiscoveredAndOpens"))) {
    GTEST_SKIP() << "the recording is re-made by the bench run (it predates the stored-table reads)";
  }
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
  if(!std::filesystem::exists(recording("SwitchesModes"))) {
    GTEST_SKIP() << "the recording is re-made by the bench run";
  }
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

// The recorder writes an error line's message under "data", the shape transport::record uses and event_from_line reads
// (stream.hpp:63); under "hex" the message would be lost on the replay.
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
