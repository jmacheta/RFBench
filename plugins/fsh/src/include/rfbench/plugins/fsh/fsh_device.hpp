#ifndef RFBENCH_PLUGIN_FSH_DEVICE_HPP
#define RFBENCH_PLUGIN_FSH_DEVICE_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/stream.hpp"

// The R&S FSH4, FSH8, FSH13 and FSH20 in the spectrum analyzer and the network analyzer mode, over SCPI on a TCP
// socket. The device is private to the plugin's sources; tests reach it through open_fsh with a replay stream.

namespace rfbench::plugins::fsh {

// Tuning of the waits of an open device; the defaults are the product's, tests shorten them.
struct FshOptions {
  std::chrono::milliseconds status_interval{10000}, sweep_limit_floor{60000}, mode_switch_limit{18000};
  std::chrono::milliseconds reply_limit{5000};     // a reply or a trace not complete after this is given up
  std::chrono::milliseconds poll_interval{20};     // the pause between two *ESR? polls, and before a trace is asked again
  std::chrono::milliseconds mode_reply_wait{1000}; // the wait for one INST? reply while the instrument switches modes
};

/**
 * Opens an FSH over a stream the caller chose: the real device through Driver::open, a test through transport::replay. Checks the
 * identity, enters the spectrum analyzer mode, reads all values.
 *
 * @param stream the byte stream, already recorded when the address asked for it
 * @param host where to log
 * @param progress reports the open; busy_until there covers the mode switch
 * @param options the waits
 *
 * @return the open analyzer, or why the device is not one this plugin drives
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_fsh(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                       device::Progress &progress, FshOptions options = {});

// The driver of the fsh plugin: name "fsh"; discover asks configured addresses for their identity and lists FSHs on USB.
class FshDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::fsh

#endif
