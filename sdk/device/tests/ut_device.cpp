// The device model: what a Value can hold, how addresses are parsed, how transport errors map, and how a plugin module is
// loaded and refused.
#include <cstdint>
#include <ostream>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/device.hpp"
#include "rfbench/device/plugin.hpp"

namespace {

using rfbench::device::abi_version;
using rfbench::device::Bytes;
using rfbench::device::Code;
using rfbench::device::parse_address;
using rfbench::device::PluginLibrary;
using rfbench::device::Scalar;
using rfbench::device::Table;
using rfbench::device::to_device_error;
using rfbench::device::Value;
using rfbench::transport::Status;

TEST(DeviceValue, AValueHoldsEachAlternative) {
  Table table;
  table.columns = {"frequency", "level"};
  table.rows = {{Scalar{100.0}, Scalar{-30.0}}};
  std::vector<Value> const values{Value{std::monostate{}},
                                  Value{true},
                                  Value{std::int64_t{7}},
                                  Value{2.5},
                                  Value{std::string{"auto"}},
                                  Value{std::vector<double>{1.0, 2.0}},
                                  Value{std::vector<std::int64_t>{1, 2}},
                                  Value{Bytes{std::byte{0xff}}},
                                  Value{table}};

  EXPECT_TRUE(std::holds_alternative<std::monostate>(values[0]));
  EXPECT_TRUE(std::holds_alternative<bool>(values[1]));
  ASSERT_TRUE(std::holds_alternative<std::int64_t>(values[2]));
  EXPECT_EQ(std::get<std::int64_t>(values[2]), 7);
  ASSERT_TRUE(std::holds_alternative<double>(values[3]));
  EXPECT_EQ(std::get<double>(values[3]), 2.5);
  ASSERT_TRUE(std::holds_alternative<std::string>(values[4]));
  EXPECT_EQ(std::get<std::string>(values[4]), "auto");
  EXPECT_TRUE(std::holds_alternative<std::vector<double>>(values[5]));
  EXPECT_TRUE(std::holds_alternative<std::vector<std::int64_t>>(values[6]));
  EXPECT_TRUE(std::holds_alternative<Bytes>(values[7]));
  ASSERT_TRUE(std::holds_alternative<Table>(values[8]));
  EXPECT_EQ(std::get<Table>(values[8]).columns.size(), 2);
}

TEST(DeviceAddress, ParseAddressSplitsPluginLocatorAndOptions) {
  auto const with_option = parse_address("tinysa:/dev/ttyACM1?record=/tmp/s.jsonl");
  ASSERT_TRUE(with_option.has_value()) << with_option.error().message;
  EXPECT_EQ(with_option->plugin, "tinysa");
  EXPECT_EQ(with_option->locator, "/dev/ttyACM1");
  ASSERT_EQ(with_option->options.size(), 1);
  EXPECT_EQ(with_option->options.at("record"), "/tmp/s.jsonl");

  auto const with_options = parse_address("sim:analyzer?speed=1000&seed=1");
  ASSERT_TRUE(with_options.has_value()) << with_options.error().message;
  EXPECT_EQ(with_options->plugin, "sim");
  EXPECT_EQ(with_options->locator, "analyzer");
  ASSERT_EQ(with_options->options.size(), 2);
  EXPECT_EQ(with_options->options.at("speed"), "1000");
  EXPECT_EQ(with_options->options.at("seed"), "1");

  auto const without_options = parse_address("fsh:192.168.11.117");
  ASSERT_TRUE(without_options.has_value()) << without_options.error().message;
  EXPECT_EQ(without_options->locator, "192.168.11.117");
  EXPECT_TRUE(without_options->options.empty());
}

TEST(DeviceAddress, ParseAddressDecodesPercentEncoding) {
  auto const parsed = parse_address("relay:tinysa%3Fx%26y%3Dz%25w?inner=sim%3Fanalyzer%26speed%3D1");
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed->plugin, "relay");
  EXPECT_EQ(parsed->locator, "tinysa?x&y=z%w");
  ASSERT_EQ(parsed->options.size(), 1);
  EXPECT_EQ(parsed->options.at("inner"), "sim?analyzer&speed=1");

  auto const malformed = parse_address("sim:x%zz");
  ASSERT_FALSE(malformed.has_value());
  EXPECT_EQ(malformed.error().code, Code::invalid_argument);

  auto const malformed_value = parse_address("sim:x?a=%zz");
  ASSERT_FALSE(malformed_value.has_value());
  EXPECT_EQ(malformed_value.error().code, Code::invalid_argument);
}

TEST(DeviceAddress, ParseAddressRejectsAnAddressWithoutPlugin) {
  for (auto const &address : {std::string{"/dev/ttyACM1"}, std::string{":analyzer"}}) {
    auto const parsed = parse_address(address);
    ASSERT_FALSE(parsed.has_value()) << address;
    EXPECT_EQ(parsed.error().code, Code::invalid_argument) << address;
  }
}

// Parts the grammar of §1 demands: a locator, and a key=value after every '?' or '&'.
TEST(DeviceAddress, ParseAddressRejectsAnIncompleteAddress) {
  for (auto const &address : {"sim:x?a=1&", "sim:x?a=1&&b=2", "sim:x?=1", "sim:x?noequals", "sim:", "sim:x?"}) {
    auto const parsed = parse_address(address);
    ASSERT_FALSE(parsed.has_value()) << address;
    EXPECT_EQ(parsed.error().code, Code::invalid_argument) << address;
  }
}

// One row of the mapping table of §4.6; PrintTo names the instance in the test output.
struct StatusMapCase {
  Status status;
  Code code;
};

void PrintTo(StatusMapCase const &status_case, std::ostream *stream) {
  *stream << static_cast<int>(status_case.status) << "_to_" << static_cast<int>(status_case.code);
}

class TransportStatusMap : public ::testing::TestWithParam<StatusMapCase> {};

TEST_P(TransportStatusMap, TransportStatusesMapToCodes) {
  auto const error = to_device_error(rfbench::transport::Error{.status = GetParam().status, .message = "the stream failed"});
  EXPECT_EQ(error.code, GetParam().code);
  EXPECT_EQ(error.message, "the stream failed");
  EXPECT_EQ(error.id, "");
}

INSTANTIATE_TEST_SUITE_P(DeviceModel,
                         TransportStatusMap,
                         ::testing::Values(StatusMapCase{Status::timeout, Code::timeout},
                                           StatusMapCase{Status::disconnected, Code::disconnected},
                                           StatusMapCase{Status::in_use, Code::busy},
                                           StatusMapCase{Status::aborted, Code::cancelled},
                                           StatusMapCase{Status::device, Code::device_error},
                                           StatusMapCase{Status::failed, Code::io_error}));

TEST(DevicePlugin, ALibraryLoadsATestModuleAndCreatesItsDriver) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_OK);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  auto &driver = (*library)->driver();
  EXPECT_EQ(driver.name(), "device_test");
  EXPECT_TRUE(driver.discover({}).empty());
  EXPECT_EQ(&driver, &(*library)->driver()); // the driver is created once
}

TEST(DevicePlugin, ALibraryRefusesAModuleWithAnotherAbiVersion) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_WRONG);
  ASSERT_FALSE(library.has_value());
  EXPECT_EQ(library.error().code, Code::unsupported);
  std::string const &message = library.error().message;
  // The message names the field and both values, each labelled with its side.
  EXPECT_NE(message.find("abi_version: plugin " + std::to_string(abi_version + 1) + ", server " + std::to_string(abi_version)),
            std::string::npos)
      << message;
}

} // namespace
