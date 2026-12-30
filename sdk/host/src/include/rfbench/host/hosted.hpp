#ifndef RFBENCH_HOST_HOSTED_HPP
#define RFBENCH_HOST_HOSTED_HPP

// A plugin module in a process of its own: a Driver whose discover and open each start the host program, and a Device
// that forwards every call to the Device in that process. A module that hangs or crashes takes only its host with it.

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::host {

// Never loads the module itself. A host that ends unasked gives Code::disconnected; one that does not return from a call
// is killed a few seconds after the close was asked for.
class HostedDriver final : public device::Driver {
public:
  /**
   * @param name the driver's name, which the module must report
   * @param module the module file
   * @param program the host program, rfb-plugin-host
   */
  HostedDriver(std::string name, std::filesystem::path module, std::filesystem::path program) RFBENCH_PRE(!name.empty() && !program.empty())
      : driver_name(std::move(name)), module(std::move(module)), program(std::move(program)) {}

  [[nodiscard]] std::string_view name() const override { return driver_name; }
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;

private:
  std::string driver_name;
  std::filesystem::path module;
  std::filesystem::path program;
};

} // namespace rfbench::host

#endif
