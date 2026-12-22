// A plugin module whose record names another abi_version than the host, for the loader's refusal test.
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/plugin.hpp"

namespace {

class WrongAbiDriver final : public rfbench::device::Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "device_test"; }

  [[nodiscard]] std::vector<rfbench::device::Found>
  discover([[maybe_unused]] rfbench::device::DiscoveryContext const &context) override {
    return {};
  }

  [[nodiscard]] rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>
  open([[maybe_unused]] std::string_view address, [[maybe_unused]] rfbench::device::Host &host,
       [[maybe_unused]] rfbench::device::Progress &progress) override {
    return std::unexpected(rfbench::device::Error{
        .code = rfbench::device::Code::unsupported, .message = "the test module opens nothing", .id = ""});
  }
};

rfbench::device::Driver *create() { return new WrongAbiDriver; }

void destroy(rfbench::device::Driver *driver) { delete driver; }

} // namespace

extern "C" RFBENCH_PLUGIN_EXPORT rfbench::device::PluginRecord const *rfbench_plugin_entry() {
  static rfbench::device::PluginRecord const record{.abi_version = rfbench::device::abi_version + 1,
                                                    .glibcxx_release = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_RELEASE),
                                                    .glibcxx_cxx11_abi = static_cast<std::uint32_t>(RFBENCH_PLUGIN_GLIBCXX_CXX11_ABI),
                                                    .glibcxx_debug = RFBENCH_PLUGIN_GLIBCXX_DEBUG,
                                                    .cplusplus = static_cast<std::uint64_t>(__cplusplus),
                                                    .create = &create,
                                                    .destroy = &destroy};
  return &record;
}
