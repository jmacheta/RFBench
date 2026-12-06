// The sim plugin linked into the executable. The registry is process-wide, so each test checks what changed while it ran.
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/plugins.hpp"

namespace {

std::vector<std::string> shutdown_order; // the names of the plugins in the order they were shut down

constexpr RfbenchPlugin first{.struct_size = sizeof(RfbenchPlugin),
                              .abi_version = RFBENCH_PLUGIN_ABI_VERSION,
                              .name = "first",
                              .version = "1",
                              .drivers = nullptr,
                              .driver_count = 0,
                              .reserved0 = 0,
                              .shutdown = [] { shutdown_order.emplace_back("first"); }};
constexpr RfbenchPlugin second{.struct_size = sizeof(RfbenchPlugin),
                               .abi_version = RFBENCH_PLUGIN_ABI_VERSION,
                               .name = "second",
                               .version = "1",
                               .drivers = nullptr,
                               .driver_count = 0,
                               .reserved0 = 0,
                               .shutdown = [] { shutdown_order.emplace_back("second"); }};

[[maybe_unused]] bool const first_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &first; });
[[maybe_unused]] bool const second_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &second; });

// Shuts the plugins down after the last test, as the engine does before main returns.
class Shutdown final : public testing::Environment {
public:
  void TearDown() override;
};

void Shutdown::TearDown() {
  rfbench::shutdown_plugins();
  EXPECT_EQ(shutdown_order, (std::vector<std::string>{"second", "first"}));
  EXPECT_TRUE(rfbench::plugins().empty());
}

[[maybe_unused]] testing::Environment *const shutdown =
    testing::AddGlobalTestEnvironment(new Shutdown); // NOLINT(cppcoreguidelines-owning-memory): gtest takes ownership

} // namespace

TEST(BuiltinPlugins, RegistersAtStartup) {
  auto const all = rfbench::plugins();
  ASSERT_EQ(all.size(), 3U);
  for(rfbench::PluginInfo const &plugin : all) {
    EXPECT_EQ(plugin.origin, "built-in");
  }
}

TEST(BuiltinPlugins, RefusesTheSamePluginFromAModule) {
  auto const loaded = rfbench::load_plugin(RFBENCH_SIM_PLUGIN_PATH);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_NE(loaded.error().find("already registered by built-in"), std::string::npos) << loaded.error();
  EXPECT_EQ(rfbench::plugins().size(), 3U);
}
