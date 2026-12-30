#ifndef RFBENCH_PLUGIN_ESR_INTERNAL_HPP
#define RFBENCH_PLUGIN_ESR_INTERNAL_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/scan_ranges.hpp"
#include "rfbench/device/scpi_instrument.hpp"
#include "rfbench/plugins/esr/esr_device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::esr {

using namespace device::scpi;
using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

inline constexpr std::string_view receiver_mode = "receiver";
inline constexpr std::string_view analyzer_mode = "analyzer";
inline constexpr std::size_t max_traces = 6;
inline constexpr std::size_t max_levels = 3; // detectors of the receiver's readings
inline constexpr std::size_t max_ranges = 10;
inline constexpr std::string_view level_unit = "*"; // of a setting: whatever unit.power selects

[[nodiscard]] std::vector<Setting> settings_of(std::string_view mode, double max_frequency_hz);
[[nodiscard]] std::span<Token const> receiver_detectors();
[[nodiscard]] std::optional<std::string_view> unit_symbol(std::string_view scpi);

/** `level[2].detector` is 2; nothing for another id. */
[[nodiscard]] std::optional<std::size_t> index_in(std::string_view id, std::string_view name, std::string_view field);

[[nodiscard]] inline device::Error error_of(device::Code code, std::string_view message, device::Id id = {}) {
  return device::Error{.code = code, .message = "esr: " + std::string{message}, .id = std::move(id)};
}
[[nodiscard]] inline std::unexpected<device::Error> fail(device::Code code, std::string_view message, device::Id id = {}) {
  return std::unexpected{error_of(code, message, std::move(id))};
}

/** One entry of the peak list or of the final results. */
struct Peak {
  double frequency_hz = 0;
  std::int64_t trace = 1;
  double level = 0; // in the selected unit
  std::string detector;
};

class EsrDevice final : public device::Device {
public:
  EsrDevice(std::unique_ptr<transport::Stream> stream, device::Host &host, EsrOptions options);
  EsrDevice(EsrDevice const &) = delete;
  EsrDevice &operator=(EsrDevice const &) = delete;
  EsrDevice(EsrDevice &&) = delete;
  EsrDevice &operator=(EsrDevice &&) = delete;
  ~EsrDevice() override;

  device::Result<void> open(device::Progress &progress);

  device::Schema schema() override;
  using Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  /** The progress of the running call, whose stop ends every wait. */
  struct Current {
    Current(EsrDevice &device, device::Progress &progress) : owner{&device}, previous{std::exchange(device.current, &progress)} {}
    ~Current() { owner->current = previous; }
    Current(Current const &) = delete;
    Current &operator=(Current const &) = delete;
    Current(Current &&) = delete;
    Current &operator=(Current &&) = delete;
    EsrDevice *owner;
    device::Progress *previous;
  };

  /** One measurement the instrument runs. */
  struct Pending {
    SteadyTime start;
    WallTime wall_start;
    std::uint64_t sequence = 0;
    double expected_s = 0; // NaN when unknown
    bool single = false;
  };

  // exchange.cpp
  device::Result<std::string> ask(std::string_view query);
  device::Result<void> send(std::string_view command);
  device::Result<std::vector<float>> ask_block(std::string_view query);
  device::Result<std::vector<double>> ask_list(std::string_view query);
  device::Result<void> wait_ready(std::chrono::milliseconds limit);
  device::Result<bool> measurement_ended();

  // state.cpp
  [[nodiscard]] bool receiving() const { return mode == receiver_mode; }
  [[nodiscard]] std::string init_command() const { return receiving() ? "INIT2" : "INIT"; }
  [[nodiscard]] bool in_force(Setting const &setting) const;
  [[nodiscard]] std::string held_text(std::string_view id) const;
  [[nodiscard]] double held_number(std::string_view id, double otherwise) const;
  [[nodiscard]] double grid_height(Setting const &setting) const;
  [[nodiscard]] std::string unit() const;
  [[nodiscard]] std::vector<std::size_t> shown_traces() const;
  [[nodiscard]] device::ScanLimits scan_limits() const;
  [[nodiscard]] device::Values values() const;
  /** What the host does not know yet; from here on it does. */
  struct News {
    device::Values values;
    bool schema = false;
  };
  News take_news();
  device::Result<void> read_mode();
  device::Result<void> refresh();
  device::Result<void> reread();
  device::Result<void> read_settings(bool conditional);
  device::Result<void> read_line(bool conditional);
  device::Result<void> read_levels();
  device::Result<void> probe_range_columns();
  device::Result<device::ScanRange> read_range(int number);
  device::Result<device::ScanRange> range_of_receiver();
  device::Result<void> read_ranges();
  device::Result<void> read_lists();
  device::Result<std::vector<Peak>> read_list(std::string_view name, std::size_t trace);

  // schema.cpp
  void add_receiver(device::Schema &schema) const;
  void add_peaks(device::Schema &schema) const;
  [[nodiscard]] device::Parameter parameter_of(Setting const &setting) const;
  [[nodiscard]] static device::Table list_table(std::vector<Peak> const &list, bool final);

  // write.cpp
  std::expected<void, std::string> apply(device::Id const &id, device::Value const &value);
  std::expected<void, std::string> write_level(std::size_t index, std::string const &detector);
  std::expected<void, std::string> write_ranges(device::Table const &table);
  std::expected<void, std::string> write_peaks(device::Table const &table);
  device::Result<void> switch_mode(std::string_view target, device::Progress &progress);
  device::Result<device::Values> preset(device::Progress &progress);
  device::Result<device::Values> measure_peaks(device::Progress &progress);

  // acquire.cpp
  device::Result<void> start_measurement();
  device::Result<void> step_measurement(device::Sink &sink, Pending measurement);
  device::Result<void> look_for_changes(device::Sink &sink);
  device::Result<void> idle_step(device::Sink &sink);
  void abort_measurement();
  void release();
  [[nodiscard]] double expected_seconds() const;
  [[nodiscard]] device::Frame frame_of(std::string_view stream, WallTime start) const;
  [[nodiscard]] std::optional<std::pair<double, double>> held_window() const;
  device::Result<std::optional<device::Frame>> measured_frame(Pending const &measurement);
  device::Result<std::vector<double>> scan_axis(std::size_t points);
  device::Result<void> read_level_frame(device::Sink &sink);

  transport::Stream *stream; // owned by scpi
  device::Host &host;        // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members) it outlives the device
  EsrOptions options;
  device::Progress *current = nullptr;
  transport::Scpi scpi;
  SteadyTime opened = std::chrono::steady_clock::now();

  EsrIdentity identity;
  std::string installed; // *OPT?
  std::string mode;
  std::map<std::string, std::vector<Setting>, std::less<>> tables; // of each mode
  std::map<std::string, device::Value, std::less<>> held;
  std::array<std::string, max_levels> levels{"off", "off", "off"};
  std::vector<device::ScanRange> ranges;
  std::vector<bool> range_columns; // which of range_queries the receiver answers; empty until asked
  bool ranges_in_use = false;      // else the scan follows the settings of the receiver itself
  std::vector<Peak> peaks;
  std::vector<Peak> finals;
  device::Values told; // what the host knows
  device::Schema told_schema;
  bool look_due = false; // something changed outside a write; the next acquire tells

  bool continuous = false;
  bool armed = false;
  bool found_continuous = false; // on the instrument, before this plugin ran a single measurement
  bool taken = false;            // the instrument was switched to single measurements
  bool readings_refused = false;
  bool lists_due = false; // after a change of the mode
  std::optional<Pending> pending;
  std::uint64_t sequence = 1;
  SteadyTime last_look;
  SteadyTime next_reading;
  std::vector<double> asked_axis; // of a scan whose points only the instrument knows
  std::uint64_t axis_sequence = 0;
};

} // namespace rfbench::plugins::esr

#endif
