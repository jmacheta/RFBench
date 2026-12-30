#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/scpi_instrument.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::device::scpi;

constexpr std::array<Token, 3> words{{{.scpi = "POS", .id = "peak", .label = "Peak", .tag_value = "peak"},
                                      {.scpi = "QUAS", .id = "quasi_peak", .label = "Quasi-peak", .tag_value = "quasi_peak"},
                                      {.scpi = "OHM50", .id = "50", .label = "50 Ω", .tag_value = ""}}};

Setting setting(Type type) {
  Setting made;
  made.id = "it";
  made.command = "IT";
  made.type = type;
  made.tokens = words;
  made.range = Range{.min = 0, .max = 10, .step = 0};
  return made;
}

TEST(ScpiInstrument, AnAddressHasAHostAndPerhapsAPort) {
  EXPECT_EQ(parse_endpoint("10.0.0.7").value().port, 5025);
  EXPECT_EQ(parse_endpoint("esr.lab:5555").value().port, 5555);
  for(auto const *const wrong : {"", ":5025", "host:", "host:0", "host:70000", "host:5025x"}) {
    EXPECT_FALSE(parse_endpoint(wrong).has_value()) << wrong;
  }
}

TEST(ScpiInstrument, AChoiceIsReadInItsShortAndLongForm) {
  EXPECT_EQ(id_of(words, "POS"), "peak");
  EXPECT_EQ(id_of(words, "positive\r"), "peak");
  EXPECT_EQ(id_of(words, "QUASi"), "quasi_peak");
  EXPECT_EQ(id_of(words, "OHM75"), "ohm75");
  EXPECT_EQ(scpi_of(words, "peak"), "POS");
  EXPECT_EQ(scpi_of(words, "ohm75"), "OHM75");
}

TEST(ScpiInstrument, AReplyIsReadInTheFormOfItsSetting) {
  EXPECT_TRUE(same_value(value_of(setting(Type::boolean), "ON").value(), Value{true}));
  EXPECT_TRUE(same_value(value_of(setting(Type::boolean), "0").value(), Value{false}));
  EXPECT_TRUE(same_value(value_of(setting(Type::integer), "+12.0").value(), Value{std::int64_t{12}}));
  EXPECT_TRUE(same_value(value_of(setting(Type::real), " 1.5E3 ").value(), Value{1500.0}));
  EXPECT_TRUE(same_value(value_of(setting(Type::text), "\" SOLT1\"").value(), Value{std::string{"SOLT1"}}));
  EXPECT_FALSE(value_of(setting(Type::boolean), "2").has_value());
  EXPECT_FALSE(value_of(setting(Type::real), "1.5 dBm").has_value());
  EXPECT_FALSE(value_of(setting(Type::real), "nan").has_value());
  EXPECT_FALSE(value_of(setting(Type::choice), "").has_value());
}

TEST(ScpiInstrument, AnArgumentStaysInItsRange) {
  EXPECT_EQ(argument_of(setting(Type::real), Value{99.0}), "10");
  EXPECT_EQ(argument_of(setting(Type::integer), Value{2.6}), "3");
  EXPECT_EQ(argument_of(setting(Type::boolean), Value{true}), "ON");
  EXPECT_EQ(argument_of(setting(Type::choice), Value{std::string{"quasi_peak"}}), "QUAS");
}

TEST(ScpiInstrument, AHeldChoiceIsAlwaysOffered) {
  EXPECT_EQ(parameter_of(setting(Type::choice), "", "peak").choices.size(), 3U);
  auto const parameter = parameter_of(setting(Type::choice), "", "rms");
  ASSERT_EQ(parameter.choices.size(), 4U);
  EXPECT_EQ(parameter.choices.back().label, "RMS");
}

TEST(ScpiInstrument, AnOpenAddressIsListedWithoutAsking) {
  DiscoveryContext context;
  context.configured = {"it:HOST:5025", "it:host", "other:host"};
  context.open = {"it:host"};
  context.deadline = std::chrono::steady_clock::now();
  auto const found = discover_endpoints(context, "it", [](std::string_view) { return std::optional<Named>{}; }, "An instrument");
  ASSERT_EQ(found.size(), 1U);
  EXPECT_TRUE(found.front().in_use);
  EXPECT_EQ(found.front().label, "An instrument");
}

} // namespace
