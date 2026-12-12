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

// The R&S FSH4, FSH8, FSH13 and FSH20 of doc/plugins/fsh.md in spectrum mode, over SCPI on a TCP socket. The device is private to
// the plugin's sources; tests reach it through open_fsh with a replay stream.

namespace rfbench::plugins::fsh {

// The host and port of an address `fsh:<host>[:<port>]`.
struct FshLocator {
  std::string host;
  std::uint16_t port = 5555;
};

// The 22 values of the settings query, in the order of fsh.md §2.
struct FshSettings {
  double center_hz = 0;
  double span_hz = 0;
  double rbw_hz = 0;
  bool rbw_auto = false;
  double vbw_hz = 0;
  bool vbw_auto = false;
  std::string detector;   // APE, POS, NEG, SAMP or RMS
  std::string trace_mode; // WRIT, MAXH, MINH or AVER
  std::int64_t sweep_count = 1;
  double ref_level = 0;          // in the selected unit (DBM, DBUV, …)
  double ref_level_offset_db = 0;
  double display_range_db = 0;
  double attenuation_db = 0;
  bool attenuation_auto = false;
  bool preamp = false;
  double sweep_time_s = 0;
  bool sweep_time_auto = false;
  std::string trigger_source; // IMM or EXT
  std::string trigger_slope;  // POS or NEG
  double impedance_ohm = 0;
  std::string reference; // INT or EXT
  std::string unit;      // the level unit, the manual's spelling (fsh.md §4)
};

// What the questionable-status replies of a sweep say (fsh.md §2d).
struct FshFlags {
  bool uncalibrated = false;
  bool overload = false;
};

// What the continuous status poll reads in one line (fsh.md §2d step 1).
struct FshPoll {
  FshFlags flags;
  double ref_level = 0;     // in the selected unit
  double display_range_db = 0;
  std::string unit;         // the level unit, the manual's spelling
};

// One file of the transducer catalog of `MMEM:CAT?` in `\Public\Transducers` (fsh.md §3): the name and the
// extension, `pritrd` for a primary factor, `sectrd` for a secondary, `isotrd` for an isotropic one.
struct FshTransducerFile {
  std::string name;
  std::string extension;
};

// Tuning of the waits of an open device; the defaults are the product's, tests shorten them.
struct FshOptions {
  std::chrono::milliseconds status_interval{10000}, sweep_limit_floor{60000}, mode_switch_limit{18000};
};

/**
 * Splits the locator of an FSH address.
 *
 * @param locator `<host>[:<port>]`, the part of the address between `fsh:` and `?`
 *
 * @return the host and port (default 5555), or Code::invalid_argument naming the faulty part
 */
[[nodiscard]] device::Result<FshLocator> parse_fsh_locator(std::string_view locator);

/**
 * Tells whether an `*IDN?` reply is that of an FSH4, FSH8, FSH13 or FSH20.
 *
 * @param reply the reply without its terminator
 *
 * @return true for four comma-separated parts, `Rohde&Schwarz` and one of the four models
 */
[[nodiscard]] bool is_fsh_idn(std::string_view reply);

/**
 * Takes the reply of the settings query apart.
 *
 * @param reply the 22 values separated by `;`
 *
 * @return the settings, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshSettings> parse_fsh_settings(std::string_view reply);

/**
 * Takes the reply of the continuous status poll apart.
 *
 * @param reply the two status flags, the reference level in the selected unit, the display range in dB and the level unit, separated by `;`
 *
 * @return the flags, the two display values and the unit, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshPoll> parse_fsh_poll(std::string_view reply);

/**
 * Reads the flags of the reply to `STAT:QUES?;:STAT:QUES:POW?`.
 *
 * @param reply two integers separated by `;`
 *
 * @return uncalibrated (bit 10 or 4 of the first) and overload (bit 2 of the second), or Code::device_error
 */
[[nodiscard]] device::Result<FshFlags> fsh_flags(std::string_view reply);

/**
 * Reads the reply of `TRAC:DATA? TRACE1`.
 *
 * @param reply comma-separated levels in the selected unit
 *
 * @return the 631 levels, or Code::device_error when there are other numbers
 */
[[nodiscard]] device::Result<std::vector<float>> parse_fsh_trace(std::string_view reply);

/**
 * Reads the reply of `TRAC:DATA? TRACE1` in `FORM REAL,32`: an IEEE definite-length block.
 *
 * @param reply `#4`, four digits naming 2524 bytes, the 631 levels as float32 little endian, `\n`
 *
 * @return the 631 levels, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<std::vector<float>> parse_fsh_real32_trace(std::string_view reply);

/**
 * Reads the reply of `SYST:POW:STAT?`.
 *
 * @param reply the charge in percent, 99.1e+36 without a battery
 *
 * @return the percent, nothing when there is no battery, or Code::device_error for a number outside 0-100
 */
[[nodiscard]] device::Result<std::optional<double>> parse_fsh_charge(std::string_view reply);

/**
 * Takes the reply of `MMEM:CAT?` in the transducer directory apart: the two disk numbers, then name, extension,
 * size, date and time per file (fsh.md §3).
 *
 * @param reply one line, the fields separated by `,`
 *
 * @return the files, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<std::vector<FshTransducerFile>> parse_fsh_transducer_catalog(std::string_view reply);

/**
 * Opens an FSH over a stream the caller chose: the real device through Driver::open, a test through transport::replay. Checks the
 * identity, enters the spectrum analyzer mode, reads all values (fsh.md §2b).
 *
 * @param stream the byte stream, already recorded when the address asked for it
 * @param host where to log
 * @param progress reports the open; busy_until there covers the mode switch
 * @param options the waits
 *
 * @return the open analyzer, or why the device is not one this plugin drives
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>>
open_fsh(std::unique_ptr<transport::Stream> stream, device::Host &host, device::Progress &progress, FshOptions options = {});

// The driver of the fsh plugin: name "fsh"; discover asks configured addresses for their identity and lists FSHs on USB.
class FshDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>>
  open(std::string_view address, device::Host &host, device::Progress &progress) override;
};

} // namespace rfbench::plugins::fsh

#endif
