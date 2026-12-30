#ifndef RFBENCH_PLUGIN_NANOVNA_DEVICE_HPP
#define RFBENCH_PLUGIN_NANOVNA_DEVICE_HPP

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::nanovna {

// How the instrument is spoken to: the text shell of the NanoVNA-H and H4, or the registers of the NanoVNA V2 and the LiteVNA.
enum class Dialect { shell, registers };

struct NanoVnaOptions {
  Dialect dialect = Dialect::shell;
  std::string product;                    // the USB product name
  std::optional<double> max_frequency_hz; // unset: what the model is known to reach
};

/**
 * Opens a NanoVNA over a stream the caller chose. Reads identity and settings; changes nothing on the device.
 *
 * @param stream the byte stream, already recorded when the address asked for it
 * @param options the dialect, the USB product name and the upper frequency limit
 * @param host where to log
 * @param progress of the open call
 *
 * @return the open device, or why the device is not one this plugin drives
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_nanovna(std::unique_ptr<transport::Stream> stream, NanoVnaOptions const &options,
                                                                           device::Host &host, device::Progress &progress)
    RFBENCH_PRE(stream != nullptr);

// The driver of the nanovna plugin. discover matches USB 0483:5740 with a product "NanoVNA…", and 04b4:0008.
class NanoVnaDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::nanovna

#endif
