// The plugin replayed against sessions recorded on the bench LibreVNA (doc/plugins/librevna.md §5): the recordings are real sessions of the
// hardware tests, copied from the files they recorded. The steps of each test are the steps of the hardware test of the same name.

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;

Value text(std::string value) { return Value{std::move(value)}; }

// A device opened on a recording in the serial form: a harmless program stands in for the GUI.
struct Replayed {
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;
  std::filesystem::path folder;

  bool open(std::string const &name) {
    auto stream = rfbench::transport::replay(std::filesystem::path{RFBENCH_UT_LIBREVNA_DATA} / ("ALibreVna" + name + ".jsonl"));
    if (!stream.has_value()) {
      return false;
    }
    std::string pattern = (std::filesystem::temp_directory_path() / "rfbench-librevna-replayXXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      return false;
    }
    folder = pattern;
    LibreVnaOptions options = test_options();
    options.private_folder = folder;
    options.serial = "209D30805532";
    auto process = rfbench::transport::ChildProcess::start("/bin/sleep", {"31337"}, {});
    if (!process.has_value()) {
      return false;
    }
    auto opened = open_librevna(std::move(stream.value()), std::make_unique<rfbench::transport::ChildProcess>(std::move(process.value())), host, sink,
                                std::move(options));
    if (!opened.has_value()) {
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
  EXPECT_EQ(schema.device_label, "LibreVNA 1 Rev.B (firmware 1.6.5, GUI 1.6.5)");
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"s11", "s21", "s12", "s22"}));
  auto const values = session.device->read({}, session.sink);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "mode")), "network_analyzer");
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "generator.level")), -40.0);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(values.value(), "sweep.points")), 501);
  session.device.reset();
  EXPECT_FALSE(std::filesystem::exists(session.folder));
}

TEST(LibreVna, ARecordedSwitchOfModesFollowsTheCommandsOfTheBench) {
  Replayed session;
  ASSERT_TRUE(session.open("SwitchesModes"));
  for (auto const *mode : {"analyzer", "network_analyzer", "analyzer", "generator", "analyzer"}) {
    auto const report = session.device->write({{"mode", text(mode)}}, session.sink);
    ASSERT_TRUE(report.has_value()) << mode << ": " << report.error().message;
    auto const values = session.device->read({"mode"}, session.sink);
    ASSERT_TRUE(values.has_value()) << mode << ": " << values.error().message;
    EXPECT_EQ(std::get<std::string>(values.value().front().second), mode);
  }
}

}
