#ifndef RFBENCH_PLUGIN_LIBREVNA_DEVICE_HPP
#define RFBENCH_PLUGIN_LIBREVNA_DEVICE_HPP

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/process.hpp"
#include "rfbench/transport/stream.hpp"

// The LibreVNA behind the SCPI server of LibreVNA-GUI: a spectrum analyzer with its tracking generator, a network analyzer and a generator. The device itself
// is private to the plugin's sources; tests reach it through open_librevna with a stream and the Device interface.

namespace rfbench::plugins::librevna {

// Where a LibreVNA is reached: the serial form names the LibreVNA and the plugin starts its own GUI (host empty, port 0); the attach form
// names the SCPI server of a running GUI (serial empty).
struct LibreVnaLocator {
  std::string serial;
  std::string host;
  std::uint16_t port = 0;
};

/**
 * Parses the locator of an address, the text between `librevna:` and the options.
 *
 * @param text `<serial>` (letters and digits) or `<host>:<port>` (a host name or IPv4 address, a decimal port 1-65535)
 *
 * @return the locator, or Code::invalid_argument naming the faulty part
 */
[[nodiscard]] device::Result<LibreVnaLocator> parse_librevna_locator(std::string_view text);

/**
 * Tells whether an `*IDN?` reply is the one of LibreVNA-GUI.
 *
 * @param reply the reply, `LibreVNA,LibreVNA-GUI,<serial>,<version>`
 *
 * @return true when the reply has exactly four comma-separated parts and the first two are `LibreVNA` and `LibreVNA-GUI`
 */
[[nodiscard]] bool is_librevna_idn(std::string_view reply);

/**
 * Tells whether a command is on the never-send list: it would reset the device, update its firmware, take manual control of its hardware
 * or write the stored configuration and the files of the GUI. The plugin refuses to send any such command.
 *
 * @param command the command line without its terminator, e.g. `DEV:UPDATE`
 *
 * @return true when the command must never be sent
 */
[[nodiscard]] bool is_never_sent(std::string_view command);

// How an open behaves; the defaults are the production values.
struct LibreVnaOptions {
  std::chrono::milliseconds status_interval{10000}; // how often an idle acquire polls the device status
  std::chrono::milliseconds stall_limit{60000};     // how long a sweep may stay at one frequency before it is abandoned
  std::chrono::milliseconds start_limit{2500};      // how long a sweep may stay at frequency 0 before it is stopped and started once more
  std::chrono::milliseconds connect_delay{500};     // the wait before the connect, so a previous session's disconnect has settled
  std::filesystem::path private_folder;             // the private GUI's configuration folder; removed with the device
  std::string serial;                               // the LibreVNA to connect, for the serial form (a started GUI)
};

/**
 * Opens a LibreVNA over a stream the caller chose: the SCPI connection of Driver::open, or a test's stream. Reads the GUI's state
 * and connects the LibreVNA; it changes nothing else.
 *
 * @param stream the SCPI stream of the GUI, already recorded when the address asked for it
 * @param gui the private GUI the plugin started (the serial form), or nullptr for a GUI that is already running (the attach form)
 * @param host where to log
 * @param progress reports the open to the caller and tells when to stop
 * @param options the serial of the serial form, the private folder and the timings
 *
 * @return the open device, or why the GUI is not one this plugin drives; a GUI started for it is stopped on failure
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>>
open_librevna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess> gui, device::Host &host,
              device::Progress &progress, LibreVnaOptions options = {});

// The driver of the librevna plugin: name "librevna"; discover lists the LibreVNAs on USB and the configured GUI addresses without
// connecting to anything.
class LibreVnaDriver final : public device::Driver {
public:
  // Looks for LibreVNA-GUI on PATH and in the usual install folders.
  LibreVnaDriver();

  /**
   * Looks for LibreVNA-GUI in the given folders only.
   *
   * @param gui_folders the folders to search, in order
   */
  explicit LibreVnaDriver(std::vector<std::filesystem::path> gui_folders);

  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>>
  open(std::string_view address, device::Host &host, device::Progress &progress) override;

private:
  std::vector<std::filesystem::path> gui_folders;
};

} // namespace rfbench::plugins::librevna

#endif
