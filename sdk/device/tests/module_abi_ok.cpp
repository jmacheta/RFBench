// A plugin module built against the current ABI, for the loader test.
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/plugin.hpp"

namespace {

class TestDriver final : public rfbench::device::Driver {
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

} // namespace

RFBENCH_PLUGIN(TestDriver)
