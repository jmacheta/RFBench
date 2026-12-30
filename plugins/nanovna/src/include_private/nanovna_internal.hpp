#ifndef RFBENCH_PLUGIN_NANOVNA_INTERNAL_HPP
#define RFBENCH_PLUGIN_NANOVNA_INTERNAL_HPP

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/nanovna/nanovna_device.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::nanovna {

using std::chrono::milliseconds;

constexpr auto reply_timeout = milliseconds(2000);
constexpr std::int64_t default_points = 201;

struct Window {
  double start_hz = 0; // whole Hz: both dialects take no fraction
  double stop_hz = 0;
  std::int64_t points = 0;
};

struct Sweep {
  Window window;
  std::uint64_t settings_sequence = 0;
  std::chrono::system_clock::time_point begun;
  std::vector<std::complex<float>> s11 = {}; // the points measured so far
  std::vector<std::complex<float>> s21 = {};
};

/** The byte stream with the stop check and the timeouts of a device call. */
class Line {
public:
  explicit Line(std::unique_ptr<transport::Stream> stream) : stream{std::move(stream)} {}

  [[nodiscard]] device::Result<void> send(std::string_view bytes);
  /** Up to and including the delimiter; only a close ends the wait early, because the device answers anyway. */
  [[nodiscard]] device::Result<std::string> until(std::string_view delimiter, milliseconds timeout, device::Progress const &progress);
  /** Drops what an earlier session left on its way. */
  void drain();

private:
  std::unique_ptr<transport::Stream> stream;
};

/** What an open learns about a device. */
struct Identity {
  std::string firmware;
  device::Range frequencies;
  std::int64_t max_points = 0;
  Window window; // where to begin
};

/** The text shell: the settings it has beside the sweep window, and its sweep. */
class Shell {
public:
  Shell(std::unique_ptr<transport::Stream> stream, NanoVnaOptions const &options);
  Shell(Shell const &) = delete;
  Shell &operator=(Shell const &) = delete;
  Shell(Shell &&) = delete;
  Shell &operator=(Shell &&) = delete;
  /** A scan stops the device's own sweep, and older firmware keeps the scan's points. */
  ~Shell();

  /** Sends queries only. */
  [[nodiscard]] device::Result<Identity> open(device::Progress &progress);
  [[nodiscard]] device::Result<void> refresh(device::Id const &id, device::Progress &progress);
  /** Sends the value and reads it back; `brought` gets the window of a stored setup, also when a later query fails. */
  [[nodiscard]] device::Result<void> set(device::Id const &id, device::Value const &value, std::optional<Window> &brought,
                                         device::Progress &progress);
  /** Measures the next points of the sweep, for a fraction of a second. */
  [[nodiscard]] device::Result<void> advance(Sweep &sweep, device::Progress &progress);
  /** The device kept sweeping with nobody reading. */
  void interrupted() {}
  /** The last frequency the device measures for a window. */
  [[nodiscard]] static double last_frequency(Window const &window) { return window.stop_hz; }
  [[nodiscard]] bool corrected() const;
  [[nodiscard]] std::vector<device::Parameter> const &parameters() const { return settings; }
  [[nodiscard]] device::Values const &values() const { return held; } // of parameters(), in their order

private:
  /** The output without the echo and the prompt. */
  [[nodiscard]] device::Result<std::string> ask(std::string_view command, device::Progress const &progress, milliseconds timeout = reply_timeout);
  /** An empty slot loads the defaults of the firmware, and is then not the one held. */
  [[nodiscard]] device::Result<void> recall(std::string const &slot, std::optional<Window> &brought, device::Progress &progress);
  [[nodiscard]] device::Result<Window> read_window(device::Progress &progress);
  [[nodiscard]] double bandwidth_hz() const;
  [[nodiscard]] std::int64_t chunk_points() const;
  [[nodiscard]] milliseconds scan_timeout(std::int64_t points) const;

  Line line;
  device::Range frequencies;
  std::vector<device::Parameter> settings;
  device::Values held;
  bool stale = false; // a reply may still be on its way
  bool scanned = false;
  std::string own_sweep; // the device's sweep as it said it
};

/** The register protocol; the same calls as Shell. */
class Registers {
public:
  Registers(std::unique_ptr<transport::Stream> stream, NanoVnaOptions options);
  Registers(Registers const &) = delete;
  Registers &operator=(Registers const &) = delete;
  Registers(Registers &&) = delete;
  Registers &operator=(Registers &&) = delete;
  ~Registers();

  [[nodiscard]] device::Result<Identity> open(device::Progress &progress);
  [[nodiscard]] static device::Result<void> refresh(device::Id const &id, device::Progress &progress);
  [[nodiscard]] device::Result<void> set(device::Id const &id, device::Value const &value, std::optional<Window> &brought,
                                         device::Progress &progress);
  // The device sweeps on by itself: its records are taken in order, and a hole starts the sweep again at the next record 0.
  [[nodiscard]] device::Result<void> advance(Sweep &sweep, device::Progress &progress);
  void interrupted() { configured.reset(); }
  [[nodiscard]] static double last_frequency(Window const &swept);
  [[nodiscard]] static bool corrected() { return false; }
  [[nodiscard]] std::vector<device::Parameter> const &parameters() const { return settings; }
  [[nodiscard]] device::Values const &values() const { return held; }

private:
  /** `size` bytes of answer; the mark behind them may also stand among them. */
  [[nodiscard]] device::Result<std::string> ask(std::string const &command, std::size_t size, milliseconds timeout, device::Progress const &progress);
  [[nodiscard]] device::Result<void> configure(Sweep &sweep);
  void restart(Sweep &sweep);
  void take(Sweep &sweep, std::string_view record, std::int64_t each);
  [[nodiscard]] std::int64_t averages() const;

  Line line;
  NanoVnaOptions options;
  std::vector<device::Parameter> settings;
  device::Values held;
  bool usb_mode = false;                   // the first sweep switches the screen of the device to it
  std::optional<std::uint64_t> configured; // the settings sequence the device sweeps under
  std::int64_t taken = 0;                  // the records of the point being averaged
  std::complex<double> sum_s11;
  std::complex<double> sum_s21;
  std::int64_t skipped = 0; // records that made no point since the last whole sweep
};

[[nodiscard]] std::unexpected<device::Error> failure(device::Code code, std::string_view message, device::Id const &id = {});

} // namespace rfbench::plugins::nanovna

#endif
