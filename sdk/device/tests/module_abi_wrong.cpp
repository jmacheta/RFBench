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

  [[nodiscard]] std::vector<rfbench::device::Found> discover(rfbench::device::DiscoveryContext const &) override { return {}; }

  [[nodiscard]] rfbench::device::Result<std::unique_ptr<rfbench::device::Device>>
  open(std::string_view, rfbench::device::Host &, rfbench::device::Progress &) override {
    return std::unexpected(rfbench::device::Error{
        .code = rfbench::device::Code::unsupported, .message = "the test module opens nothing", .id = ""});
  }
};

rfbench::device::Driver *create() { return new WrongAbiDriver; }

void destroy(rfbench::device::Driver *driver) { delete driver; }

} // namespace

extern "C" __attribute__((visibility("default"))) rfbench::device::PluginRecord const *rfbench_plugin_entry() {
  static rfbench::device::PluginRecord const record{rfbench::device::abi_version + 1,
                                                    static_cast<std::uint32_t>(_GLIBCXX_RELEASE),
                                                    static_cast<std::uint32_t>(_GLIBCXX_USE_CXX11_ABI),
                                                    RFBENCH_PLUGIN_GLIBCXX_DEBUG,
                                                    static_cast<std::uint64_t>(__cplusplus),
                                                    &create,
                                                    &destroy};
  return &record;
}
