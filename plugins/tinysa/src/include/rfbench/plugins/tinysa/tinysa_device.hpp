#ifndef RFBENCH_PLUGIN_TINYSA_DEVICE_HPP
#define RFBENCH_PLUGIN_TINYSA_DEVICE_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

// The tinySA Basic and Ultra: a spectrum analyzer behind a serial shell. The device itself is private to the plugin's
// sources; tests reach it through open_tinysa with a replay stream and the Device interface.

namespace rfbench::plugins::tinysa {

/**
 * Takes the `trace` reply apart.
 *
 * @param text the reply body `<n>: dBm <reflevel> <scale> `, plain decimals
 *
 * @return the reference level in dBm and the scale in dB per division, nullopt when the text is not that shape
 */
[[nodiscard]] std::optional<std::array<double, 2>> parse_trace(std::string_view text);

/**
 * Takes the `scanraw` reply apart: the data block located by its length — the `{` exactly `points`·3 + 1 bytes before
 * the last `}` — and its `points` levels in dBm. Whatever precedes the block (the aborted-scan flush) is ignored.
 *
 * @param output the reply the device printed for one `scanraw`
 * @param points the points the scan asked for
 *
 * @return one level per point, or the device error when no `{ … }` block of that length is there
 */
[[nodiscard]] device::Result<std::vector<float>> parse_scanraw(std::string_view output, std::int64_t points) RFBENCH_PRE(points > 0);

// Tuning of the waits of an open device; the defaults are the product's, tests shorten them.
struct TinySaOptions {
  std::chrono::milliseconds command_timeout{2000};                           // the prompt wait after a command
  std::chrono::milliseconds drain_gap{300};                                  // the drain ends when this long passes without input
  std::chrono::milliseconds vbat_every{10000};                               // the battery and display poll while stopped
  std::chrono::steady_clock::duration scan_limit = std::chrono::minutes(10); // the least wait for a scan's output
};

/**
 * Opens a tinySA over a stream the caller chose: the real device through Driver::open, a test through transport::replay.
 * Reads all values; changes nothing on the device.
 *
 * @param stream the byte stream, already recorded when the address asked for it
 * @param host where to log
 * @param progress reports the open to the caller; busy_until there covers a scan the previous session left running
 * @param options the waits
 *
 * @return the open analyzer, or why the device is not one this plugin drives
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_tinysa(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                          device::Progress &progress, TinySaOptions options = {});

// The driver of the tinysa plugin: name "tinysa"; discover matches USB 0483:5740 with a product starting "tinySA".
class TinySaDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::tinysa

#endif
