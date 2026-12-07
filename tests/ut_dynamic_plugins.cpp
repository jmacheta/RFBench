// Plugins loaded from modules. The registry is process-wide, so each test checks what changed while it ran.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include <gtest/gtest.h>

#include "rfbench/plugins.hpp"

namespace {

/**
 * Looks a plugin up by name.
 *
 * @param name the plugin name
 *
 * @return the plugin, or an empty one when no plugin has the name
 */
[[nodiscard]] rfbench::PluginInfo find(std::string_view name) {
  auto const all = rfbench::plugins();
  auto const found = std::ranges::find(all, name, &rfbench::PluginInfo::name);
  return found == all.end() ? rfbench::PluginInfo{} : *found;
}

/**
 * Tells whether a text contains a part.
 *
 * @param text the text
 * @param part the part
 *
 * @return true when part occurs in text
 */
[[nodiscard]] bool contains(std::string const &text, std::string_view part) { return text.find(part) != std::string::npos; }

constexpr RfbenchPlugin wrong_abi{.struct_size = sizeof(RfbenchPlugin),
                                  .revision = RFBENCH_PLUGIN_ABI_REVISION + 1,
                                  .name = "wrong_abi",
                                  .version = "1",
                                  .drivers = nullptr,
                                  .driver_count = 0,
                                  .reserved0 = 0,
                                  .shutdown = nullptr};
constexpr RfbenchPlugin no_name{.struct_size = sizeof(RfbenchPlugin),
                                .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                .name = nullptr,
                                .version = "1",
                                .drivers = nullptr,
                                .driver_count = 0,
                                .reserved0 = 0,
                                .shutdown = nullptr};
constexpr RfbenchPlugin too_small{.struct_size = 8,
                                  .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                  .name = "too_small",
                                  .version = "1",
                                  .drivers = nullptr,
                                  .driver_count = 0,
                                  .reserved0 = 0,
                                  .shutdown = nullptr};

RfbenchStatus discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) { return RFBENCH_OK; }
RfbenchStatus open(RfbenchHost const *, char const *, RfbenchInstrument *, RfbenchError *) { return RFBENCH_OK; }

constexpr RfbenchDriver good_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "dup", .discover = discover, .open = open};
constexpr RfbenchDriver colon_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "a:b", .discover = discover, .open = open};
constexpr RfbenchDriver small_driver{.struct_size = 4, .flags = 0, .name = "small", .discover = discover, .open = open};
constexpr RfbenchDriver unknown_flags_driver{
    .struct_size = sizeof(RfbenchDriver), .flags = 1U << 31U, .name = "flagged", .discover = discover, .open = open};
constexpr RfbenchDriver const *good_list[] = {&good_driver};
constexpr RfbenchDriver const *colon_list[] = {&colon_driver};
constexpr RfbenchDriver const *small_list[] = {&small_driver};

/**
 * Describes a plugin that contributes drivers.
 *
 * @param name the plugin name
 * @param drivers the drivers, or nullptr
 * @param count the driver count
 *
 * @return the description
 */
[[nodiscard]] constexpr RfbenchPlugin with_drivers(char const *name, RfbenchDriver const *const *drivers, uint32_t count) {
  return {.struct_size = sizeof(RfbenchPlugin),
          .revision = RFBENCH_PLUGIN_ABI_REVISION,
          .name = name,
          .version = "1",
          .drivers = drivers,
          .driver_count = count,
          .reserved0 = 0,
          .shutdown = nullptr};
}

constexpr RfbenchPlugin null_list = with_drivers("null_list", nullptr, 1);
constexpr RfbenchPlugin colon_name = with_drivers("colon_name", colon_list, 1);
constexpr RfbenchPlugin small_struct = with_drivers("small_struct", small_list, 1);
constexpr RfbenchPlugin first_dup = with_drivers("first_dup", good_list, 1);
constexpr RfbenchPlugin second_dup = with_drivers("second_dup", good_list, 1);
constexpr RfbenchDriver const *unknown_flags_list[] = {&unknown_flags_driver};

std::atomic<int> shutdowns_of_refused{0};
void count_shutdown() { ++shutdowns_of_refused; }

// Descriptions that the engine refuses: with a shutdown the engine calls, with one it must not call (too small, another ABI).
constexpr RfbenchPlugin refused_with_shutdown{.struct_size = sizeof(RfbenchPlugin),
                                              .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                              .name = "refused_with_shutdown",
                                              .version = "1",
                                              .drivers = colon_list,
                                              .driver_count = 1,
                                              .reserved0 = 0,
                                              .shutdown = count_shutdown};
constexpr RfbenchPlugin too_small_with_shutdown{.struct_size = offsetof(RfbenchPlugin, shutdown),
                                                .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                                .name = "too_small_with_shutdown",
                                                .version = "1",
                                                .drivers = nullptr,
                                                .driver_count = 0,
                                                .reserved0 = 0,
                                                .shutdown = count_shutdown};
constexpr RfbenchPlugin other_abi_with_shutdown{.struct_size = sizeof(RfbenchPlugin),
                                                .revision = RFBENCH_PLUGIN_ABI_REVISION + 1,
                                                .name = "other_abi_with_shutdown",
                                                .version = "1",
                                                .drivers = nullptr,
                                                .driver_count = 0,
                                                .reserved0 = 0,
                                                .shutdown = count_shutdown};
constexpr RfbenchPlugin unknown_flags = with_drivers("unknown_flags", unknown_flags_list, 1);

constexpr RfbenchPlugin checks_the_host{.struct_size = sizeof(RfbenchPlugin),
                                        .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                        .name = "checks_the_host",
                                        .version = "1",
                                        .drivers = nullptr,
                                        .driver_count = 0,
                                        .reserved0 = 0,
                                        .shutdown = nullptr};

} // namespace

TEST(DynamicPlugins, LoadsAModuleOnce) {
  std::string const path = std::filesystem::path{RFBENCH_SIM_PLUGIN_PATH}.string(); // ASCII in the build tree
  if(find("sim").name.empty()) {
    auto const loaded = rfbench::load_plugin(path);
    ASSERT_TRUE(loaded.has_value()) << loaded.error();
  }
  EXPECT_EQ(find("sim").origin, path);
  auto const again = rfbench::load_plugin(path);
  ASSERT_FALSE(again.has_value());
  EXPECT_TRUE(contains(again.error(), "already registered")) << again.error();
}

TEST(DynamicPlugins, ReportsAMissingFile) {
  auto const before = rfbench::plugins().size();
  EXPECT_FALSE(rfbench::load_plugin("no_such_plugin.module").has_value());
  EXPECT_EQ(rfbench::plugins().size(), before);
}

TEST(DynamicPlugins, RefusesAnotherAbiRevision) {
  auto const loaded = rfbench::load_plugin(RFBENCH_OTHER_ABI_PLUGIN_PATH);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_TRUE(contains(loaded.error(), "plugin ABI revision " + std::to_string(RFBENCH_PLUGIN_ABI_REVISION + 1) + ", the core is " +
                                           std::to_string(RFBENCH_PLUGIN_ABI_REVISION)))
      << loaded.error();
}

TEST(DynamicPlugins, RefusesAModuleWhoseEntryRefusesTheHost) {
  auto const loaded = rfbench::load_plugin(RFBENCH_OTHER_HOST_PLUGIN_PATH);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_TRUE(contains(loaded.error(), "this module speaks plugin ABI revision 1 only")) << loaded.error();
}

TEST(DynamicPlugins, AnEntryRefusesAHostOfAnotherRevision) {
  // the entry body every plugin has: it refuses a host that does not speak its revision, and names the reason through the host
  auto const entry = +[](RfbenchHost const *host) -> RfbenchPlugin const * {
    RFBENCH_PLUGIN_CHECK_HOST(host);
    return &checks_the_host;
  };
  auto make_host = [](std::uint32_t revision, std::string &logged) {
    return RfbenchHost{
        .struct_size = sizeof(RfbenchHost),
        .revision = revision,
        .context = &logged,
        .log = [](void *context, RfbenchLogLevel, char const *message) { *static_cast<std::string *>(context) = message == nullptr ? "" : message; },
        .event = nullptr};
  };
  std::string logged;
  RfbenchHost const other = make_host(RFBENCH_PLUGIN_ABI_REVISION + 1, logged);
  EXPECT_EQ(entry(&other), nullptr);
  EXPECT_TRUE(contains(logged, "plugin ABI revision " + std::to_string(RFBENCH_PLUGIN_ABI_REVISION))) << logged;
  RfbenchHost const mine = make_host(RFBENCH_PLUGIN_ABI_REVISION, logged);
  EXPECT_EQ(entry(&mine), &checks_the_host);
  EXPECT_EQ(entry(nullptr), nullptr) << "no host at all is refused, without logging";
  RfbenchHost const tiny{.struct_size = 4, .revision = RFBENCH_PLUGIN_ABI_REVISION, .context = nullptr, .log = nullptr, .event = nullptr};
  EXPECT_EQ(entry(&tiny), nullptr) << "a host whose struct_size does not even cover the revision is refused";
}

TEST(DynamicPlugins, RefusesALibraryThatIsNoPlugin) {
  auto const loaded = rfbench::load_plugin(RFBENCH_NOT_A_PLUGIN_PATH);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_TRUE(contains(loaded.error(), "not an RFBench plugin")) << loaded.error();
}

TEST(DynamicPlugins, RefusesBadDescriptions) {
  auto const errors_before = rfbench::plugin_errors().size();
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return nullptr; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &wrong_abi; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &no_name; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &too_small; });
  auto const errors = rfbench::plugin_errors();
  ASSERT_EQ(errors.size(), errors_before + 4);
  EXPECT_TRUE(contains(errors[errors_before], "no description"));
  EXPECT_TRUE(contains(errors[errors_before + 1], "plugin ABI revision " + std::to_string(RFBENCH_PLUGIN_ABI_REVISION + 1)));
  EXPECT_TRUE(contains(errors[errors_before + 2], "no name"));
  EXPECT_TRUE(contains(errors[errors_before + 3], "too small"));
}

TEST(DynamicPlugins, ListsWhileAModuleLoads) {
  bool const was_loaded = !find("sim").name.empty();
  std::atomic<bool> done{false};
  std::thread reader{[&done] {
    while(!done) {
      std::ignore = rfbench::plugins(); // only the reading matters: TSan checks it against the load
    }
  }};
  auto const loaded = rfbench::load_plugin(RFBENCH_SIM_PLUGIN_PATH);
  done = true;
  reader.join();
  EXPECT_EQ(loaded.has_value(), !was_loaded);
  EXPECT_FALSE(find("sim").name.empty());
}

TEST(DynamicPlugins, RefusalNamesTheLoggedError) {
  auto const errors_before = rfbench::plugin_errors().size();
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *host) -> RfbenchPlugin const * {
    host->log(host->context, RFBENCH_LOG_ERROR, "no device library");
    return nullptr;
  });
  auto const errors = rfbench::plugin_errors();
  ASSERT_EQ(errors.size(), errors_before + 1);
  EXPECT_TRUE(contains(errors[errors_before], "no description: no device library")) << errors[errors_before];
}

TEST(DynamicPlugins, RefusesBadDrivers) {
  auto const errors_before = rfbench::plugin_errors().size();
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &null_list; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &colon_name; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &small_struct; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &first_dup; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &second_dup; });
  auto const errors = rfbench::plugin_errors();
  ASSERT_EQ(errors.size(), errors_before + 4);
  EXPECT_TRUE(contains(errors[errors_before], "no drivers"));
  EXPECT_TRUE(contains(errors[errors_before + 1], "':'"));
  EXPECT_TRUE(contains(errors[errors_before + 2], "too small"));
  EXPECT_TRUE(contains(errors[errors_before + 3], "driver dup is already registered"));
  EXPECT_EQ(find("first_dup").drivers, std::vector<std::string>{"dup"});
}

TEST(DynamicPlugins, RefusesUnknownDriverFlags) {
  auto const errors_before = rfbench::plugin_errors().size();
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &unknown_flags; });
  auto const errors = rfbench::plugin_errors();
  ASSERT_EQ(errors.size(), errors_before + 1);
  EXPECT_TRUE(contains(errors[errors_before], "flags this core does not know"));
}

TEST(DynamicPlugins, CallsTheShutdownOfARefusedDescriptionThatHasOne) {
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &refused_with_shutdown; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &too_small_with_shutdown; });
  std::ignore = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &other_abi_with_shutdown; });
  auto const errors = rfbench::plugin_errors(); // checks the descriptions
  EXPECT_GE(errors.size(), 3U);
  EXPECT_EQ(shutdowns_of_refused, 1) << "only the description that is of this ABI and large enough to have a shutdown";
}
