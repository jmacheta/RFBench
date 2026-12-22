// The hardware tests: the LibreCAL on this bench, found by discovery, with recordings for the unit tests. They skip
// unless RFBENCH_HARDWARE=1 and without a LibreCAL; with RFBENCH_RECORD_DIR set, each records to <dir>/<test>.jsonl.
// They send queries and switch standards only, and every test ends with all ports at none.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <print>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/librecal/librecal_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::librecal;

class BenchSink final : public Sink {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return StopReason::none; }
  void frame(Frame /*frame*/) override {}
  void changed(Values values, std::uint64_t /*settings_sequence*/) override { changes.push_back(std::move(values)); }
  void schema_changed() override {}
  std::vector<Values> changes;
};

class QuietHost final : public Host {
public:
  void log(Level /*level*/, std::string /*message*/) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

Id port_id(int port) { return "port[" + std::to_string(port) + "].standard"; }

class LibreCalHardware : public ::testing::Test {
protected:
  void SetUp() override {
    if (!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    DiscoveryContext context;
    context.serial_ports = transport::list_usb_serial_ports();
    auto const found = driver.discover(context);
    if (found.empty()) {
      GTEST_SKIP() << "no LibreCAL found";
    }
    address = found.front().address;
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
    if (char const *dir = std::getenv("RFBENCH_RECORD_DIR"); dir != nullptr && !std::string_view{dir}.empty()) {
      address += "?record=" + (std::filesystem::path{dir} /
                               (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} + ".jsonl"))
                                  .string();
    }
    auto opened = driver.open(address, host, sink);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(opened.value());
  }

  void TearDown() override {
    if (device == nullptr) {
      return;
    }
    Values none;
    for (int port = 1; port <= 4; ++port) {
      none.emplace_back(port_id(port), Value{std::string{"none"}});
    }
    auto const report = device->write(none, sink);
    EXPECT_TRUE(report.has_value());
    auto const read = device->read(std::vector<Id>{port_id(1), port_id(2), port_id(3), port_id(4)}, sink);
    ASSERT_TRUE(read.has_value());
    for (auto const &[id, value] : read.value()) {
      EXPECT_EQ(std::get<std::string>(value), "none") << id;
    }
  }

  std::string standard(int port) {
    auto const read = device->read(std::vector<Id>{port_id(port)}, sink);
    return read.has_value() ? std::get<std::string>(read->front().second) : read.error().message;
  }

  void write(Id const &id, std::string const &choice) {
    auto const report = device->write({{id, Value{choice}}}, sink);
    ASSERT_TRUE(report.has_value()) << report.error().message;
    ASSERT_EQ(report->results.size(), 1U);
    EXPECT_EQ(report->results.front().outcome, Outcome::applied) << report->results.front().message;
  }

  LibreCalDriver driver;
  QuietHost host;
  BenchSink sink;
  std::string address;
  std::unique_ptr<Device> device;
};

TEST_F(LibreCalHardware, ALibreCalReadsAllValues) {
  auto const values = device->read({}, sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto const one = device->read(std::vector<Id>{port_id(1)}, sink);
  ASSERT_TRUE(one.has_value());
  EXPECT_EQ(std::get<std::string>(one->front().second), "none");
  std::println("{}", device->schema().device_label);
}

TEST_F(LibreCalHardware, ALibreCalSwitchesAPort) {
  EXPECT_EQ(standard(1), "none");
  write(port_id(1), "open");
}

TEST_F(LibreCalHardware, ALibreCalSwitchesEveryStandardAndThrough) {
  for (int port = 1; port <= 4; ++port) {
    for (std::string const &choice : {std::string{"open"}, std::string{"short"}, std::string{"load"}, std::string{"none"}}) {
      write(port_id(port), choice);
      EXPECT_EQ(standard(port), choice) << port;
    }
    for (int other = 1; other <= 4; ++other) {
      if (other == port) {
        continue;
      }
      write(port_id(port), "through" + std::to_string(other));
      EXPECT_EQ(standard(port), "through" + std::to_string(other));
      EXPECT_EQ(standard(other), "through" + std::to_string(port));
      write(port_id(port), "none");
      EXPECT_EQ(standard(other), "none");
    }
  }
}

TEST_F(LibreCalHardware, ALibreCalThroughReportsBothPorts) {
  auto const report = device->write({{port_id(1), Value{std::string{"through2"}}}}, sink);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->changed.size(), 2U);
}

TEST_F(LibreCalHardware, ALibreCalReadsAReflectionAndAThroughTable) {
  auto const start = std::chrono::steady_clock::now();
  auto const read = device->read(std::vector<Id>{"coefficients.p1_open", "coefficients.p12_through"}, sink);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  std::println("two tables in {}", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start));
  for (auto const &[id, value] : read.value()) {
    auto const &table = std::get<Table>(value);
    EXPECT_EQ(table.rows.size(), 1202U) << id;
    EXPECT_EQ(std::get<double>(table.rows.front().front()), 9000.0) << id;
    EXPECT_EQ(std::get<double>(table.rows.back().front()), 8.5e9) << id;
  }
}

TEST_F(LibreCalHardware, ALibreCalReadsEveryTable) {
  for (auto const &entry : device->schema().parameters) {
    if (entry.type != Type::table) {
      continue;
    }
    auto const read = device->read(std::vector<Id>{entry.id}, sink);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    ASSERT_TRUE(std::holds_alternative<Table>(read->front().second)) << entry.id;
  }
}

TEST_F(LibreCalHardware, ALibreCalAcquirePollsWithoutFrames) {
  for (int pass = 0; pass < 3; ++pass) {
    auto const acquired = device->acquire(sink);
    EXPECT_TRUE(acquired.has_value()) << acquired.error().message;
  }
}

} // namespace
