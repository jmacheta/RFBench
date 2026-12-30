#ifndef RFBENCH_PLUGIN_LIBRECAL_DEVICE_HPP
#define RFBENCH_PLUGIN_LIBRECAL_DEVICE_HPP

#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

// The LibreCAL: an electronic calibration module behind a serial SCPI-like port. The device itself is private to the
// plugin's sources; tests reach it through open_librecal with a replay stream and the Device interface.

namespace rfbench::plugins::librecal {

/**
 * Takes a coefficient file apart, as the whole-file `:COEFFicient:GET?` delivers it between START and END: `!` comment
 * lines, the option line `# GHz S RI R 50.0` and one line per point, frequency in GHz then real and imaginary parts.
 *
 * @param file the lines between START and END
 * @param ports 1 for a reflection standard (S11), 2 for a through (S11, S21, S12, S22)
 * @param points the number of points the device announced
 *
 * @return the columns frequency (Hz) and the real and imaginary part of each S-parameter, or the device error when the
 *         option line is missing or different, a line has the wrong number of finite values, the frequency does not rise
 *         or the point count differs
 */
[[nodiscard]] device::Result<device::Table> parse_coefficients(std::string_view file, std::size_t ports, std::size_t points)
    RFBENCH_PRE(ports == 1 || ports == 2);

/**
 * Opens a LibreCAL over a stream the caller chose: the real device through Driver::open, a test through
 * transport::replay. Reads identity, sets and state; changes nothing on the device.
 *
 * @param stream the byte stream, already recorded when the address asked for it
 * @param host where to log
 * @param progress of the open call
 *
 * @return the open module, or why the device is not one this plugin drives
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_librecal(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                            device::Progress &progress) RFBENCH_PRE(stream != nullptr);

// The driver of the librecal plugin: name "librecal"; discover matches USB 1209:4122 and 0483:4122 with the product
// "LibreCAL".
class LibreCalDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::librecal

#endif
