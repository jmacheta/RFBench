// A module the host refuses: its build sets which field of the record is wrong.
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/plugin.hpp"

// NOLINTBEGIN(cppcoreguidelines-macro-usage): the build sets them
#ifndef WRONG_ABI
#define WRONG_ABI 0
#endif
#ifndef WRONG_DEBUG
#define WRONG_DEBUG 0
#endif
#ifndef WRONG_CPLUSPLUS
#define WRONG_CPLUSPLUS 0
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

namespace {

class WrongAbiDriver final : public rfbench::device::Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "device_test"; }

  [[nodiscard]] std::vector<rfbench::device::Found> discover([[maybe_unused]] rfbench::device::DiscoveryContext const &context) override {
    return {};
  }

  [[nodiscard]] rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>
  open([[maybe_unused]] std::string_view address, [[maybe_unused]] rfbench::device::Host &host,
       [[maybe_unused]] rfbench::device::Progress &progress) override {
    return std::unexpected(rfbench::device::Error{.code = rfbench::device::Code::unsupported, .message = "the test module opens nothing", .id = ""});
  }
};

rfbench::device::Driver *create() { return new WrongAbiDriver; }

void destroy(rfbench::device::Driver *driver) { delete driver; }

} // namespace

extern "C" RFBENCH_PLUGIN_EXPORT rfbench::device::PluginRecord const *rfbench_plugin_entry() {
  static rfbench::device::PluginRecord const record{.abi_version = rfbench::device::abi_version + WRONG_ABI,
                                                    .glibcxx_release = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_RELEASE),
                                                    .glibcxx_cxx11_abi = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI),
                                                    .glibcxx_debug = RFBENCH_PLUGIN_GLIBCXX_DEBUG + WRONG_DEBUG,
                                                    .cplusplus = static_cast<std::uint64_t>(__cplusplus) + WRONG_CPLUSPLUS,
#ifdef WRONG_NO_CREATE
                                                    .create = nullptr,
#else
                                                    .create = &create,
#endif
                                                    .destroy = &destroy};
  return &record;
}
