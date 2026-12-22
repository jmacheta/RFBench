// The unit tests of the hardware tier helpers: the environment parsing every hardware test's skip check runs on. The
// fixture saves and restores the two variables it touches.

#include <cstdlib>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/test_support/posix.hpp"

// NOLINTBEGIN(concurrency-mt-unsafe): the tests are single-threaded and own the two variables they set and unset
namespace {

using rfbench::test_support::hardware_requested;
using rfbench::test_support::rf_setup;
using rfbench::test_support::rf_setups;
using rfbench::test_support::rf_setup_parameter;

class HwTiers : public ::testing::Test {
protected:
  void SetUp() override {
    hardware_saved = take("RFBENCH_HARDWARE");
    setup_saved = take("RFBENCH_RF_SETUP");
    // The tests start from a clean environment: a shell that exported the hardware variables must not break them.
    unsetenv("RFBENCH_HARDWARE");
    unsetenv("RFBENCH_RF_SETUP");
  }
  void TearDown() override {
    restore("RFBENCH_HARDWARE", hardware_saved);
    restore("RFBENCH_RF_SETUP", setup_saved);
  }

  static void restore(char const *name, std::optional<std::string> const &saved) {
    if (saved.has_value()) {
      setenv(name, saved->c_str(), 1);
    } else {
      unsetenv(name);
    }
  }
  static std::optional<std::string> take(char const *name) {
    char const *value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): the test is single-threaded
    if (value == nullptr) {
      return std::nullopt;
    }
    return std::string{value};
  }

  std::optional<std::string> hardware_saved;
  std::optional<std::string> setup_saved;
};

TEST_F(HwTiers, HardwareRequestedFollowsTheVariable) {
  EXPECT_FALSE(hardware_requested());
  setenv("RFBENCH_HARDWARE", "1", 1);
  EXPECT_TRUE(hardware_requested());
  setenv("RFBENCH_HARDWARE", "0", 1);
  EXPECT_FALSE(hardware_requested());
  setenv("RFBENCH_HARDWARE", "yes", 1);
  EXPECT_FALSE(hardware_requested());
}

TEST_F(HwTiers, SetupsSplitTheList) {
  EXPECT_TRUE(rf_setups().empty());
  setenv("RFBENCH_RF_SETUP", "tinysa_antenna", 1);
  EXPECT_EQ(rf_setups(), (std::vector<std::string>{"tinysa_antenna"}));
  setenv("RFBENCH_RF_SETUP", "tinysa_antenna,librevna_thru", 1);
  EXPECT_EQ(rf_setups(), (std::vector<std::string>{"tinysa_antenna", "librevna_thru"}));
  setenv("RFBENCH_RF_SETUP", "a,,b,", 1); // an empty entry counts as nothing
  EXPECT_EQ(rf_setups(), (std::vector<std::string>{"a", "b"}));
  setenv("RFBENCH_RF_SETUP", "", 1);
  EXPECT_TRUE(rf_setups().empty());
}

TEST_F(HwTiers, SetupMatchesAWholeNameOnly) {
  setenv("RFBENCH_RF_SETUP", "tinysa_antenna,rsa_loopback_30db", 1);
  EXPECT_TRUE(rf_setup("tinysa_antenna"));
  EXPECT_TRUE(rf_setup("rsa_loopback_30db"));
  EXPECT_FALSE(rf_setup("rsa_loopback")); // a prefix is no name
  EXPECT_FALSE(rf_setup("tinysa"));
  EXPECT_FALSE(rf_setup("librevna_thru"));
}

TEST_F(HwTiers, SetupParameterReadsTheNumberFromTheName) {
  setenv("RFBENCH_RF_SETUP", "tinysa_antenna,rsa_loopback_30db", 1);
  auto const loopback = rf_setup_parameter("rsa_loopback_", "db");
  ASSERT_TRUE(loopback.has_value());
  EXPECT_DOUBLE_EQ(*loopback, 30.0);
  EXPECT_FALSE(rf_setup_parameter("rsa_loopback_", "m").has_value()); // another suffix is no match
  EXPECT_FALSE(rf_setup_parameter("tinysa_", "db").has_value());
  setenv("RFBENCH_RF_SETUP", "rsa_loopback_abc", 1);
  EXPECT_FALSE(rf_setup_parameter("rsa_loopback_", "db").has_value()); // no number parses
  setenv("RFBENCH_RF_SETUP", "rsa_loopback_", 1);
  EXPECT_FALSE(rf_setup_parameter("rsa_loopback_", "db").has_value()); // no number at all
  setenv("RFBENCH_RF_SETUP", "rsa_loopback_20.5db", 1);
  auto const fractional = rf_setup_parameter("rsa_loopback_", "db");
  ASSERT_TRUE(fractional.has_value());
  EXPECT_DOUBLE_EQ(*fractional, 20.5);
}

} // namespace
// NOLINTEND(concurrency-mt-unsafe)