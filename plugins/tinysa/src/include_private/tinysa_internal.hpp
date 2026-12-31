#ifndef RFBENCH_PLUGIN_TINYSA_INTERNAL_HPP
#define RFBENCH_PLUGIN_TINYSA_INTERNAL_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::tinysa {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

constexpr std::string_view prompt = "ch> ";
constexpr auto slice = std::chrono::milliseconds(50);   // the longest wait without a stop check
constexpr int sweep_time_decimals = 3;                  // the sweeptime command takes milliseconds
constexpr auto capture_wait = std::chrono::seconds(10); // a whole screen takes under a second
constexpr auto scan_wait = std::chrono::minutes(10);    // the least wait for a scan's output before it is given up
constexpr double scan_limit_factor = 3;                 // or this many times its estimate, when that is longer
constexpr double display_divisions = 10;
constexpr double enbw_ratio = 1.065; // assumed Gaussian: the filter's shape is not documented
constexpr double max_attenuation_db = 31.0;
constexpr double min_sweep_time_s = 0.003;
constexpr double max_sweep_time_s = 60.0;
constexpr double min_display_range_db = 5.0;
constexpr double max_display_range_db = 200.0;
constexpr double min_ext_gain_db = -100.0;
constexpr double max_ext_gain_db = 100.0;
constexpr double min_modulation_hz = 50.0; // CTCSS tones start at 67 Hz
constexpr double max_modulation_hz = 6000.0;
constexpr double max_depth_percent = 100.0;
constexpr double min_deviation_hz = 100.0;   // the deviation's step on the device
constexpr double max_deviation_hz = 100e3;   // the plugin's bound; the firmware documents none
constexpr double max_level_change_db = 90.0; // the levelchange command's widest delta
constexpr double min_burst_on_time_s = 1e-6; // ON and OFF time
constexpr double min_burst_period_s = 2 * min_burst_on_time_s;
constexpr double max_burst_period_s = 89.0; // the keying timer's longest period
constexpr int burst_time_decimals = 9;
constexpr double max_burst_count = 65535;
constexpr double max_repeat = 10000; // the most samples the firmware averages for one point

constexpr double min_channel_width_hz = 100.0;
constexpr double default_channel_width_hz = 200e3;

enum class Model { ultra_zs407, ultra_other, basic };

struct ModelInfo {
  double f_min_hz = 0;
  double f_max_hz = 0;
  std::int64_t max_points = 0;
  std::span<double const> rbw_allowed_khz; // the device rounds other values
  double generator_f_max_hz = 0;           // of the low output, where its level is specified
  double generator_level_min_dbm = 0;
  double generator_level_max_dbm = 0;
  double max_input_dbm = 0; // absolute maximum at 0 dB internal attenuation
};

constexpr double zs407_max_hz = 7.3e9;
constexpr double ultra_max_hz = 6e9;
constexpr double basic_min_hz = 0.1e6;
constexpr double basic_max_hz = 350e6;
constexpr std::int64_t ultra_points = 450;
constexpr std::int64_t basic_points = 290;

// `capture` sends it row by row, two bytes a pixel.
constexpr std::uint32_t ultra_screen_width = 480;
constexpr std::uint32_t ultra_screen_height = 320;
constexpr std::uint32_t basic_screen_width = 320;
constexpr std::uint32_t basic_screen_height = 240;

// The low output, where its level is specified.
constexpr double generator_min_hz = 100e3;
constexpr double generator_basic_max_hz = 350e6;
constexpr double generator_ultra_other_max_hz = 800e6;
constexpr double generator_zs407_max_hz = 900e6;
constexpr double generator_level_min_dbm = -115.0;
constexpr double generator_level_max_dbm = -19.0;
constexpr double generator_basic_level_min_dbm = -76.0;
constexpr double generator_basic_level_max_dbm = -7.0;

// The data sheets' absolute maximum, used at every attenuation.
constexpr double ultra_max_input_dbm = 6.0;
constexpr double basic_max_input_dbm = 10.0;

// The RBW ladders in kHz. NOLINT: naming every step of a documented ladder would say less than the values themselves.
// NOLINTNEXTLINE(readability-magic-numbers) the Ultras' ladder
constexpr std::array<double, 9> ultra_rbw_ladder_khz = {0.2, 1, 3, 10, 30, 100, 300, 600, 850};
// NOLINTNEXTLINE(readability-magic-numbers) the Basic's ladder
constexpr std::array<double, 6> basic_rbw_ladder_khz = {3, 10, 30, 100, 300, 600};

// By Model.
constexpr std::array model_table{
    ModelInfo{.f_min_hz = 0,
              .f_max_hz = zs407_max_hz,
              .max_points = ultra_points,
              .rbw_allowed_khz = ultra_rbw_ladder_khz,
              .generator_f_max_hz = generator_zs407_max_hz,
              .generator_level_min_dbm = generator_level_min_dbm,
              .generator_level_max_dbm = generator_level_max_dbm,
              .max_input_dbm = ultra_max_input_dbm},
    ModelInfo{.f_min_hz = 0,
              .f_max_hz = ultra_max_hz,
              .max_points = ultra_points,
              .rbw_allowed_khz = ultra_rbw_ladder_khz,
              .generator_f_max_hz = generator_ultra_other_max_hz,
              .generator_level_min_dbm = generator_level_min_dbm,
              .generator_level_max_dbm = generator_level_max_dbm,
              .max_input_dbm = ultra_max_input_dbm},
    ModelInfo{.f_min_hz = basic_min_hz,
              .f_max_hz = basic_max_hz,
              .max_points = basic_points,
              .rbw_allowed_khz = basic_rbw_ladder_khz,
              .generator_f_max_hz = generator_basic_max_hz,
              .generator_level_min_dbm = generator_basic_level_min_dbm,
              .generator_level_max_dbm = generator_basic_level_max_dbm,
              .max_input_dbm = basic_max_input_dbm},
};

constexpr ModelInfo model_info(Model model) { return model_table.at(static_cast<std::size_t>(model)); }

// The `trace` reply `<n>: dBm <reflevel> <scale>`: the reference level and the dB per division.
[[nodiscard]] std::optional<std::array<double, 2>> parse_trace(std::string_view text);
// The levels in dBm of a `scanraw` reply, whose block is located by its length from the last `}`.
[[nodiscard]] device::Result<std::vector<float>> parse_scanraw(std::string_view output, std::int64_t points) RFBENCH_PRE(points > 0);

// `pixels`: RGB565 big endian.
[[nodiscard]] device::Bytes png_of_rgb565(std::string_view pixels, std::uint32_t width, std::uint32_t height)
    RFBENCH_PRE(pixels.size() >= std::size_t{2} * width * height);

[[nodiscard]] std::string_view trim(std::string_view text);
[[nodiscard]] std::string first_line(std::string_view text);
// nullopt for another command's reply. The echo of a discarded trigger scan and the flushed `{}` may stand ahead of it.
[[nodiscard]] std::optional<std::string_view> after_echo(std::string_view reply, std::string_view command);
[[nodiscard]] std::optional<double> parse_with_unit(std::string_view text);
[[nodiscard]] double parse_sweep_time(std::string_view text);
[[nodiscard]] std::string_view value_line(std::string_view body);
[[nodiscard]] std::optional<std::array<double, 3>> parse_window(std::string_view text);
// As in `usage: level -76..-6`.
[[nodiscard]] std::optional<std::pair<double, double>> parse_range(std::string_view text);
[[nodiscard]] std::string format_hz(double frequency_hz) RFBENCH_PRE(std::isfinite(frequency_hz));
[[nodiscard]] std::string format_khz(double rbw_hz);
// Trailing zeros cut, never `e` notation.
[[nodiscard]] std::string format_plain(double value, int decimals = 6) RFBENCH_PRE(std::isfinite(value) && decimals >= 1 && decimals <= 9);

// Three lines `channel[n] : <power>`.
[[nodiscard]] std::optional<std::array<double, 3>> parse_channels(std::string_view text);

inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "tinysa: " + std::move(message), .id = std::move(id)};
}

// In schema order.
[[nodiscard]] std::vector<device::Id> readable_ids(device::Schema const &schema);

// The device is deaf while it prints. An interrupted scan stays, so that a later call or acquire finishes it.
struct Scan {
  bool active = false;
  std::uint64_t sequence = 1;
  double start_hz = 0;
  double stop_hz = 0;
  double sweep_time_s = 0;
  std::int64_t points = 0;
  bool zero_span_trigger = false; // zero span under trigger.mode normal or single: the device waits for its trigger
  bool waiting_trigger = false;   // announced as "waiting for trigger", no 10 min limit
  SteadyTime scan_start{};
  SteadyTime announced_end{}; // the overdue threshold before the first announcement
  double wait_s = 0;          // max(estimate, 2 s), grown by 50 % each time the scan runs past it
  SteadyTime give_up{};       // past it the scan is dropped as lost
  WallTime wall_start{};
  device::Values provenance; // as the scan was sent
  std::string command;       // the line sent, which the reply echoes
  std::uint32_t shown = 0;   // the points of the last running frame
  std::vector<float> levels;
};

// The estimate for the same settings sequence.
struct TimedScan {
  std::uint64_t sequence = 0;
  double seconds = 0;
};

// The read-backs a write owes, in the order they are asked.
constexpr unsigned read_rbw = 1U << 0U;
constexpr unsigned read_attenuation = 1U << 1U;
constexpr unsigned read_sweep_time = 1U << 2U;
constexpr unsigned read_trace = 1U << 3U;
constexpr unsigned read_ext_gain = 1U << 4U;
constexpr unsigned read_calc = 1U << 5U;

struct WriteState {
  device::Progress &progress;
  std::vector<device::WriteResult> results;
  std::vector<std::pair<std::size_t, double>> round_check{}; // entries whose device read-back may differ
  std::size_t index = 0;                                     // the entry being applied
  unsigned read_back = 0;
};

// Every method runs on the caller's one thread.
class TinySaDevice final : public device::Device {
public:
  explicit TinySaDevice(std::unique_ptr<transport::Stream> stream) : stream(std::move(stream)) {}

  // at_least lengthens the time limit for a command the device answers after a sweep.
  device::Result<std::string> ask(std::string_view command, device::Progress &progress, std::chrono::milliseconds at_least = {});
  device::Result<void> sync_input(device::Progress &progress);
  [[nodiscard]] static device::Result<std::unique_ptr<device::Device>> open_device(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                                   device::Progress &progress, TinySaOptions options);

  device::Schema schema() override { return current_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Where the plugin's copy of a parameter stands.
  using Copy = std::variant<std::optional<std::string> TinySaDevice::*, std::optional<double> TinySaDevice::*, std::optional<bool> TinySaDevice::*,
                            std::optional<std::int64_t> TinySaDevice::*, std::string TinySaDevice::*, double TinySaDevice::*, bool TinySaDevice::*,
                            std::int64_t TinySaDevice::*>;
  struct Setting {
    std::string_view id;
    std::string_view command; // the value follows it; empty: the write has a method of its own
    Copy copy;
    bool whole = false;
    bool resets_with_mode = false; // the device resets it on a mode change
    int decimals = 6;
    unsigned read_back = 0;
  };
  [[nodiscard]] static std::span<Setting const> settings();
  [[nodiscard]] static Setting const *find_setting(std::string_view id);
  // `sent` holds the copy's type, a number for a whole one.
  void keep(Copy const &copy, device::Value const &sent);

  // The replies of earlier commands that come first are skipped.
  device::Result<std::string> read_reply(std::string_view command, device::Progress &progress, std::chrono::milliseconds timeout);
  device::Result<void> drain_stale_input(device::Progress &progress);

  device::Result<device::Bytes> capture_screen(device::Progress &progress);
  // On a firmware that lists them.
  void add_burst_settings(device::Schema &schema) const;
  device::Result<device::WriteResult> write_burst_time(device::Parameter const &parameter, double wanted, WriteState &state);
  device::Result<device::WriteResult> write_setting(device::Parameter const &parameter, double wanted, WriteState &state);
  device::Result<void> refresh_ctcss(device::Progress &);
  // From the usage line; asked in the generator mode.
  device::Result<void> refresh_modulations(device::Progress &);

  // False: pause or idle ended the wait, or for a command the scan waits for its trigger.
  device::Result<bool> read_scan(device::Progress &progress, device::Sink *sink); // sink: null for a command
  device::Result<bool> parse_scan(std::string_view reply, device::Progress &progress) RFBENCH_PRE(scan.active);
  void show_running_scan(device::Sink &sink) RFBENCH_PRE(scan.active);
  void extend_overdue_scan(SteadyTime now, device::Progress &progress);
  device::Result<std::optional<device::Frame>> finish_scan(device::Progress &progress); // none when no scan
  device::Result<void> start_scan(device::Progress &progress) RFBENCH_PRE(!scan.active && points > 0);
  void record_duration(Scan const &finished);
  double estimate_s() const;
  static device::Frame build_frame(Scan const &finished)
      RFBENCH_PRE(finished.start_hz <= finished.stop_hz && std::cmp_less_equal(finished.levels.size(), finished.points));
  device::Frame complete_scan();
  device::Result<bool> finish_running_scan(device::Sink &sink); // false: a stop ended the wait
  device::Result<void> poll_stopped_values(device::Sink &sink);

  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] device::Schema build_schema() const; // the current mode's
  void add_generator_settings(device::Schema &schema) const;
  static void add_calibration_output(device::Schema &schema);
  void add_analyzer_settings(device::Schema &schema) const;
  // With the generator's level range as the device printed it.
  [[nodiscard]] ModelInfo info() const {
    ModelInfo table = model_info(model);
    if(level_range_dbm.has_value()) {
      std::tie(table.generator_level_min_dbm, table.generator_level_max_dbm) = *level_range_dbm;
    }
    return table;
  }

  device::Result<void> refresh_rbw(device::Progress &);
  device::Result<void> refresh_battery(device::Progress &progress);
  device::Result<void> refresh_status(device::Progress &progress);
  device::Result<void> refresh_attenuation(device::Progress &);
  device::Result<void> refresh_sweep_time(device::Progress &);
  device::Result<void> refresh_trace(device::Progress &);
  device::Result<void> refresh_ext_gain(device::Progress &);
  device::Result<void> refresh_calc(device::Progress &);
  device::Result<void> refresh_for_read(device::Id const &id, device::Progress &progress, bool &trace_refreshed);

  device::Result<device::WriteResult> send_entry(device::Id const &id, std::string const &command, bool coerced, WriteState &state);
  // The plugin's copy holds what was sent once the device has taken the command.
  template <class Copy, class Sent>
  device::Result<device::WriteResult> send_and_keep(device::Id const &id, std::string const &command, bool coerced, Copy &copy, Sent const &sent,
                                                    WriteState &state) {
    auto result = send_entry(id, command, coerced, state);
    if(result.has_value() && result->outcome != device::Outcome::rejected) {
      copy = sent;
    }
    return result;
  }
  // An error ends the whole write.
  device::Result<device::WriteResult> apply_entry(device::Id const &id, device::Value const &value, WriteState &state);
  device::Result<device::WriteResult> apply_boolean(device::Id const &id, bool wanted, WriteState &state);
  device::Result<device::WriteResult> apply_choice(device::Id const &id, std::string const &wanted, WriteState &state);
  device::Result<device::WriteResult> apply_number(device::Parameter const &parameter, double wanted, WriteState &state);
  device::Result<device::WriteResult> write_rbw(device::Parameter const &parameter, double wanted, WriteState &state)
      RFBENCH_PRE(!parameter.allowed.empty());
  device::Result<device::WriteResult> write_mode(std::string const &wanted, WriteState &state);
  device::Result<device::WriteResult> write_generator_sweep(device::Parameter const &parameter, double wanted, WriteState &state);
  device::Result<device::WriteResult> write_generator_output(bool wanted, WriteState &state);
  device::Result<device::WriteResult> write_calibration_output(std::string const &wanted, WriteState &state);
  // The device's own measurement, over three channels around the window's middle.
  [[nodiscard]] std::string measure_command() const;
  device::Result<device::WriteResult> write_measurement(std::string const &wanted, WriteState &state);
  device::Result<device::WriteResult> write_channel_width(device::Parameter const &parameter, double wanted, WriteState &state);
  device::Result<void> refresh_channel_power(device::Progress &) RFBENCH_PRE(measuring());
  device::Result<bool> ensure_low_input(device::Progress &progress);
  device::Result<void> refresh_after_mode(device::Sink &sink);

  [[nodiscard]] device::Result<device::Values> read_values(std::span<device::Id const> ids, device::Progress &progress);
  [[nodiscard]] device::Result<void> enter_unread_mode(device::Values const &changes, WriteState &state);
  [[nodiscard]] device::Result<device::WriteReport> write_values(device::Values const &changes, device::Progress &progress);

  /** Moves the settings sequence when a shaping value is another one; `filled_counts`: also when it was unknown before. */
  void note_changes(bool filled_counts);
  device::Result<void> start_next_scan(device::Sink &sink);
  // The finished scan's frame stays for the next acquire.
  device::Result<void> keep_pending_scan(device::Progress &progress);
  [[nodiscard]] bool in_generator_mode() const { return mode.has_value() && *mode == "generator"; }

  device::Result<void> confirm_window(device::Progress &progress);
  device::Result<void> send_window(device::WindowPlan const &window, device::Progress &progress)
      RFBENCH_PRE(std::isfinite(window.start_hz) && std::isfinite(window.stop_hz) && window.start_hz <= window.stop_hz);
  // The device's answer is the value.
  device::Result<void> read_back_entries(WriteState &state, device::Progress &progress);

  // The write's window entries, sent as one window.
  device::Result<void> apply_window(device::Values const &changes, WriteState &state);
  void report_read_back_values(device::Values const &changes, WriteState &state);
  void collect_changes(device::Values const &before, device::WriteReport &report);

  void set_busy(device::Progress &progress, SteadyTime until);
  void clear_busy(device::Progress &progress);

  std::unique_ptr<transport::Stream> stream;
  Model model = Model::ultra_other;
  std::string device_label;
  device::Schema current_schema;

  // Empty: not known. The device reports few of its settings, so most have no value until a write.
  double start_hz = 0;
  double stop_hz = 0;
  std::int64_t points = ultra_points;
  double rbw_hz = 0;
  std::optional<bool> rbw_auto;
  double attenuation_db = 0;
  std::optional<bool> attenuation_auto;
  double sweep_time_s = 0;
  double ref_level_dbm = 0; // the top of the screen
  double scale_db_per_div = 0;
  std::optional<bool> lna;
  std::optional<std::string> spur_removal;
  std::optional<double> ext_gain_db; // not read by the open
  std::optional<std::string> lna2;
  std::optional<std::string> agc;
  std::optional<std::string> avoid;
  std::optional<std::string> ultra;
  std::optional<std::string> calc_mode; // not read by the open
  std::optional<std::string> trigger_mode;
  std::optional<double> trigger_level_dbm;
  std::optional<std::string> mode; // the device prints no mode
  std::optional<double> generator_frequency_hz;
  std::optional<double> generator_level_dbm;
  bool generator_output = false;
  std::optional<std::pair<double, double>> level_range_dbm; // from the usage of `level`, which only the generator mode prints
  std::optional<std::string> modulation;
  std::optional<double> modulation_hz;
  std::optional<double> modulation_depth;
  std::optional<double> modulation_deviation_hz;
  bool takes_burst = false; // the firmware's modulation usage lists burst
  bool takes_ctcss = false;
  std::optional<double> burst_period_s;
  std::optional<double> burst_on_time_s;
  std::optional<std::int64_t> burst_count;
  std::optional<bool> ctcss;          // as `modulation ctcss` prints it
  std::optional<std::int64_t> repeat; // a bare `repeat` sets 1, so it is never asked
  std::optional<bool> direct;
  std::optional<double> direct_start_hz;
  std::optional<double> direct_stop_hz;
  std::optional<double> level_change_db;
  std::optional<double> sweep_start_hz; // as the device reports it after a write
  std::optional<double> sweep_stop_hz;
  std::optional<std::string> calibration_output;
  std::optional<std::string> measurement;
  double channel_width_hz = default_channel_width_hz;
  std::optional<std::array<double, 3>> channel_power_dbm; // lower, main and upper
  [[nodiscard]] bool measuring() const { return measurement.has_value() && *measurement == "channel_power"; }
  void forget_reset_settings(); // a mode change resets them on the device
  TinySaOptions options;
  bool continuous = true;
  bool window_unsure = false;   // zero span at open: perhaps the generator mode's one frequency
  bool window_replaced = false; // by the one the analyzer mode came back with
  bool armed = false;           // the single_sweep action armed one scan
  double battery_v = 0;
  std::string status;
  std::uint64_t settings_sequence = 1;
  device::Values sequenced; // the shaping values under that sequence
  bool busy_announced = false;
  bool slow_reply = false; // the first reply after a discarded trigger wait gets 10 s: the firmware answers it seconds later

  Scan scan;
  std::optional<device::Frame> pending_frame; // a finished scan's, for the next acquire
  std::optional<TimedScan> timed_scan;
  SteadyTime last_vbat{};
};

} // namespace rfbench::plugins::tinysa

#endif
