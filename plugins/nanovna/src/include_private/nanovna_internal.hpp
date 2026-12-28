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

/** One dialect: the settings it has beside the sweep window, and its sweep. */
class Instrument {
public:
  explicit Instrument(Line line) : line{std::move(line)} {}
  Instrument(Instrument const &) = delete;
  Instrument &operator=(Instrument const &) = delete;
  Instrument(Instrument &&) = delete;
  Instrument &operator=(Instrument &&) = delete;
  virtual ~Instrument() = default;

  /** Fills the members below; sends queries only. */
  [[nodiscard]] virtual device::Result<void> open(device::Progress &progress) = 0;
  [[nodiscard]] virtual device::Result<void> refresh(device::Id const &id, device::Progress &progress) = 0;
  /** Sends the value and reads it back into `values`. */
  [[nodiscard]] virtual device::Result<void> set(device::Id const &id, device::Value const &value, device::Progress &progress) = 0;
  /** Measures the next points of the sweep, for a fraction of a second. */
  [[nodiscard]] virtual device::Result<void> advance(Sweep &sweep, device::Progress &progress) = 0;
  /** The device kept sweeping with nobody reading. */
  virtual void interrupted() {}
  /** The last frequency the device measures for a window. */
  [[nodiscard]] virtual double last_frequency(Window const &window) const { return window.stop_hz; }
  [[nodiscard]] virtual bool corrected() const { return false; }

  std::string firmware;
  device::Range frequencies;
  std::int64_t max_points = 0;
  std::optional<Window> loaded; // where to begin, and what a stored setup brought
  std::vector<device::Parameter> parameters;
  device::Values values; // of `parameters`, in their order

protected:
  Line line;
};

[[nodiscard]] std::unique_ptr<Instrument> make_shell(Line line, NanoVnaOptions const &options);
[[nodiscard]] std::unique_ptr<Instrument> make_registers(Line line, NanoVnaOptions const &options);

[[nodiscard]] std::unexpected<device::Error> failure(device::Code code, std::string_view message, device::Id const &id = {});

} // namespace rfbench::plugins::nanovna

#endif
