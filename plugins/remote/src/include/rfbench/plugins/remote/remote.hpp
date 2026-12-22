#ifndef RFBENCH_PLUGINS_REMOTE_REMOTE_HPP
#define RFBENCH_PLUGINS_REMOTE_REMOTE_HPP

// The remote plugin: the devices of another RFBench server as local ones.

#include <mutex>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

namespace rfbench::plugins::remote {

class RemoteDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "remote"; }
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;

private:
  std::mutex mutex;
  bool asking = false;              // a round is asking the servers now
  std::vector<device::Found> last;  // what the last finished round found
};

} // namespace rfbench::plugins::remote

#endif
