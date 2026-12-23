// The test-only module of the hosted rsa test: the plugin's device over the offline fake of the vendor library.

#include "fake_rsa.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace {

using namespace rfbench;

class FakeDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "rsa"; }
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const & /*context*/) override { return {}; }
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view /*address*/, device::Host &host,
                                                                     device::Progress &progress) override {
    plugins::rsa::fake::fake().settings.vbw = 1000.0; // the fake starts with VBW 0, outside the range the library reports
    return plugins::rsa::open_rsa(plugins::rsa::fake::make_api(), "B010676", host, progress, clock);
  }

private:
  device::SteadyClock clock;
};

} // namespace

RFBENCH_PLUGIN(FakeDriver)
