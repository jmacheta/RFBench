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
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/transport/stream.hpp"

// The tinysa plugin's internal interface: the TinySaDevice class, the shell constants, the model table and the helpers
// that more than one source file shares; everything else stays file-local.

namespace rfbench::plugins::tinysa {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

constexpr std::string_view prompt = "ch> ";           // the shell prompt after every reply
constexpr auto slice = std::chrono::milliseconds(50); // the longest wait without a stop check
constexpr auto scan_wait = std::chrono::minutes(10);  // the least wait for a scan's output before it is given up
constexpr double scan_limit_factor = 3;               // or this many times its estimate, when that is longer
constexpr double display_divisions = 10;              // the screen's vertical divisions; the display range is the scale times this
constexpr double max_attenuation_db = 31.0;           // the attenuate command's highest step
constexpr double min_sweep_time_s = 0.003;            // the sweeptime command's lowest value
constexpr double max_sweep_time_s = 60.0;             // the sweeptime command's highest value
constexpr double min_display_range_db = 5.0;          // the display.range parameter's lowest value
constexpr double max_display_range_db = 200.0;        // the display.range parameter's highest value
constexpr double min_ext_gain_db = -100.0;            // the ext_gain parameter's lowest value
constexpr double max_ext_gain_db = 100.0;             // the ext_gain parameter's highest value
constexpr double min_modulation_hz = 100.0;           // the modulation command's lowest frequency
constexpr double max_modulation_hz = 6000.0;          // the modulation command's highest frequency
constexpr double max_depth_percent = 100.0;           // the AM depth's highest value
constexpr double min_deviation_hz = 100.0;            // the deviation's step on the device
constexpr double max_deviation_hz = 100e3;            // the plugin's bound; the firmware documents none
constexpr double max_level_change_db = 90.0;          // the levelchange command's widest delta

constexpr double min_channel_width_hz = 100.0;     // the narrowest channel offered
constexpr double default_channel_width_hz = 200e3; // the channel width before a write

// The words the firmware takes: the modulations of the Ultra and of the Basic, and the calibration output's frequencies in MHz.
inline constexpr std::array<std::string_view, 3> ultra_modulations = {"off", "am", "fm"};
inline constexpr std::array<std::string_view, 4> basic_modulations = {"off", "am", "nfm", "wfm"};
inline constexpr std::array<std::string_view, 8> calibration_outputs = {"off", "30", "15", "10", "4", "3", "2", "1"};

// The `calc 1` modes the firmware offers: the plugin sends and accepts these, and reads them back.
inline constexpr std::array<std::string_view, 10> calc_modes = {"off", "minh", "maxh", "maxd", "aver4", "aver16", "aver", "quasi", "log", "lin"};

// The plugin's view of the models; the identity fixes the ranges and the RBW ladder.
enum class Model { ultra_zs407, ultra_other, basic };

struct ModelInfo {
  double f_min_hz = 0;
  double f_max_hz = 0;
  std::int64_t max_points = 0;
  std::vector<double> rbw_allowed_khz; // the plugin's allowed list; the device rounds other values
  double generator_f_max_hz = 0;       // the low output's highest frequency, where its level is specified
  double generator_level_min_dbm = 0;
  double generator_level_max_dbm = 0;
  double max_input_dbm = 0; // the absolute maximum input level at 0 dB internal attenuation
};

// The model table: the frequency range and the points of each model.
constexpr double zs407_max_hz = 7.3e9;
constexpr double ultra_max_hz = 6e9;
constexpr double basic_min_hz = 0.1e6;
constexpr double basic_max_hz = 350e6;
constexpr std::int64_t ultra_points = 450;
constexpr std::int64_t basic_points = 290;

// The generator's low output, where its level is specified, per model.
constexpr double generator_min_hz = 100e3;
constexpr double generator_basic_max_hz = 350e6;
constexpr double generator_ultra_other_max_hz = 800e6;
constexpr double generator_zs407_max_hz = 900e6;
constexpr double generator_level_min_dbm = -115.0;
constexpr double generator_level_max_dbm = -19.0;
constexpr double generator_basic_level_min_dbm = -76.0;
constexpr double generator_basic_level_max_dbm = -7.0;

// The maximum safe input per model: the data sheets' absolute maximum, used at every attenuation.
constexpr double ultra_max_input_dbm = 6.0;
constexpr double basic_max_input_dbm = 10.0;

// The RBW ladders in kHz. NOLINT: naming every step of a documented ladder would say less than the values themselves.
// NOLINTNEXTLINE(readability-magic-numbers) the Ultras' ladder
constexpr std::array<double, 9> ultra_rbw_ladder_khz = {0.2, 1, 3, 10, 30, 100, 300, 600, 850};
// NOLINTNEXTLINE(readability-magic-numbers) the Basic's ladder
constexpr std::array<double, 6> basic_rbw_ladder_khz = {3, 10, 30, 100, 300, 600};

inline ModelInfo model_info(Model model) {
  switch(model) {
  case Model::ultra_zs407:
    return {0,
            zs407_max_hz,
            ultra_points,
            {ultra_rbw_ladder_khz.begin(), ultra_rbw_ladder_khz.end()},
            generator_zs407_max_hz,
            generator_level_min_dbm,
            generator_level_max_dbm,
            ultra_max_input_dbm};
  case Model::ultra_other:
    return {0,
            ultra_max_hz,
            ultra_points,
            {ultra_rbw_ladder_khz.begin(), ultra_rbw_ladder_khz.end()},
            generator_ultra_other_max_hz,
            generator_level_min_dbm,
            generator_level_max_dbm,
            ultra_max_input_dbm};
  case Model::basic:
    return {basic_min_hz,
            basic_max_hz,
            basic_points,
            {basic_rbw_ladder_khz.begin(), basic_rbw_ladder_khz.end()},
            generator_basic_max_hz,
            generator_basic_level_min_dbm,
            generator_basic_level_max_dbm,
            basic_max_input_dbm};
  }
  return {};
}

// The shell text helpers (shell.cpp): trimming, the reply's lines, the numbers with and without units, and the formats
// the device's commands take.
[[nodiscard]] std::string_view trim(std::string_view text);
[[nodiscard]] std::string first_line(std::string_view text);
// What follows the line that echoes command, nullopt for another command's reply. The echo of a discarded trigger scan and
// the flushed `{}` may stand ahead of it.
[[nodiscard]] std::optional<std::string_view> after_echo(std::string_view reply, std::string_view command);
[[nodiscard]] std::optional<double> parse_with_unit(std::string_view text);
[[nodiscard]] std::string_view value_line(std::string_view body);
[[nodiscard]] std::optional<std::array<double, 3>> parse_window(std::string_view text);
// The two numbers of a usage line such as `usage: level -76..-6`.
[[nodiscard]] std::optional<std::pair<double, double>> parse_range(std::string_view text);
[[nodiscard]] std::string format_hz(double frequency_hz);
[[nodiscard]] std::string format_khz(double rbw_hz);
[[nodiscard]] std::string format_seconds(double seconds);
[[nodiscard]] std::string format_plain(double value);

// The `channel` reply, three lines `channel[n] : <power>`; nullopt for any other text.
[[nodiscard]] std::optional<std::array<double, 3>> parse_channels(std::string_view text);

// The Error factory of the plugin's messages.
inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "tinysa: " + std::move(message), .id = std::move(id)};
}

// The value as a number: an integer counts for a real parameter.
inline std::optional<double> parse_scalar_real(device::Value const &value) {
  if(auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

// The schema queries read and write share (schema.cpp).
[[nodiscard]] std::vector<device::Id> readable_ids(device::Schema const &schema);
[[nodiscard]] device::Parameter const *find_parameter(device::Schema const &schema, device::Id const &id);

// A scan this plugin owns: sent, deaf while the device prints, read in slices. The levels are parsed from the complete
// `{ … }` block when the prompt arrives; an interrupted scan stays so a later call or acquire finishes it.
struct Scan {
  bool active = false;
  std::uint64_t sequence = 1; // the settings sequence when the scan was sent
  double start_hz = 0;        // the window the scan was told to sweep
  double stop_hz = 0;
  double sweep_time_s = 0; // the sweep time the scan was told to take; the x axis of a zero-span frame
  std::int64_t points = 0;
  bool zero_span_trigger = false; // a zero-span scan under trigger.mode normal or single: the device waits for its trigger
  bool waiting_trigger = false;   // the wait is announced: busy_until(max, "waiting for trigger"), no 10 min limit
  SteadyTime scan_start{};
  SteadyTime announced_end{}; // the end the plugin announced, or the overdue threshold before the first announcement
  double wait_s = 0;          // max(estimate, 2 s), grown by 50 % each time the scan runs past it
  SteadyTime give_up{};       // past it the scan is dropped as lost
  WallTime wall_start{};
  device::Values provenance; // the shapes_data values when the scan was sent
  std::string command;       // the line sent, which the reply echoes
  std::string raw;           // the block's bytes read so far
  std::vector<float> levels; // the parsed levels, one per point
};

// The duration of the last finished scan; the estimate for the same settings sequence is it plus 20 %.
struct TimedScan {
  std::uint64_t sequence = 0;
  double seconds = 0;
};

// The window a write's start/stop/center/span entries end with: the candidate applied in request order, the entries
// whose value left the model range and why the entries can be rejected.
struct WindowPlan {
  std::vector<std::size_t> indices; // the window entry indices, in request order
  std::vector<std::size_t> clamped; // the entries whose written or derived value left the model range
  double start_hz = 0;
  double stop_hz = 0;
  bool coerced = false;    // an entry collapsed the window onto the written edge
  bool valid_types = true; // every entry holds a number
  bool nonfinite = false;  // a non-finite edge rejects the window; it must not reach format_hz
  bool rejected = false;   // a negative span leaves no edge to keep
};

// The entries of a write whose window cannot be applied stay rejected with the reason; window.cpp.
void reject_window_entries(device::Values const &changes, WindowPlan const &window, std::vector<device::WriteResult> &results);

// What one write's entries share while they are applied: the results filled in, the device read-backs they ask for,
// the entries whose read-back may coerce the value and the progress the device calls report to.
struct WriteState {
  std::vector<device::WriteResult> &results;
  std::vector<std::pair<std::size_t, double>> &round_check;
  device::Progress &progress;
  bool read_back_rbw = false;
  bool read_back_attenuation = false;
  bool read_back_sweep_time = false;
  bool read_back_trace = false;
  bool read_back_ext_gain = false; // an ext_gain write reads the value back: the device reports it
  bool read_back_calc = false;     // a trace[1].mode write reads the mode back: the device reports it
  bool schema_changed = false;     // a mode write changed the schema
};

// One open tinySA. Every method runs on the caller's one thread; no locks inside.
class TinySaDevice final : public device::Device {
public:
  explicit TinySaDevice(std::unique_ptr<transport::Stream> stream) : stream(std::move(stream)) {}

  // open_tinysa drives the open sequence through these; the class is private to the plugin's sources.
  // at_least lengthens the reply's time limit for a command the device answers after a sweep.
  device::Result<std::string> ask(std::string_view command, device::Progress &progress, std::chrono::milliseconds at_least = {});
  device::Result<void> sync_input(device::Progress &progress);
  [[nodiscard]] static device::Result<std::unique_ptr<device::Device>> open_device(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                                   device::Progress &progress,
                                                                                   std::chrono::steady_clock::duration scan_limit);

  device::Schema schema() override { return current_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // The output of command's own reply; the replies of earlier commands that come first are skipped.
  device::Result<std::string> read_reply(std::string_view command, device::Progress &progress, std::chrono::milliseconds timeout);
  device::Result<void> drain_stale_input(device::Progress &progress);

  // true: the prompt arrived; false: pause or idle ended the wait, or for a command the scan waits for its trigger
  device::Result<bool> read_scan(device::Progress &progress, bool for_command = false);
  void extend_overdue_scan(SteadyTime now, device::Progress &progress);
  device::Result<std::optional<device::Frame>> finish_scan(device::Progress &progress); // the pending scan's frame, none when no scan
  device::Result<void> start_scan(device::Progress &progress);
  void record_duration(Scan const &finished);
  double estimate_s() const;
  static device::Frame build_frame(Scan const &finished);
  device::Result<bool> finish_running_scan(device::Sink &sink); // the running scan's frame; false: a stop ended the wait
  device::Result<void> poll_stopped_values(device::Sink &sink); // the battery and display poll while stopped

  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  // The value of a generator or calibration output id: the device reports none, so the plugin answers what it wrote.
  [[nodiscard]] device::Value value_of_generator(device::Id const &id) const;
  [[nodiscard]] device::Values provenance_now() const; // every readable shapes_data value now
  [[nodiscard]] device::Schema build_schema() const;
  // The model's table, with the generator's level range as the device printed it.
  [[nodiscard]] ModelInfo info() const {
    ModelInfo table = model_info(model);
    if(level_range_dbm.has_value()) {
      std::tie(table.generator_level_min_dbm, table.generator_level_max_dbm) = *level_range_dbm;
    }
    return table;
  }

  device::Result<void> refresh_rbw(device::Progress &);
  device::Result<void> refresh_attenuation(device::Progress &);
  device::Result<void> refresh_sweep_time(device::Progress &);
  device::Result<void> refresh_trace(device::Progress &);
  device::Result<void> refresh_ext_gain(device::Progress &);
  device::Result<void> refresh_calc(device::Progress &);
  device::Result<void> refresh_for_read(device::Id const &id, device::Progress &progress, bool &trace_refreshed);

  // A generator number: clamped to [min, max], rounded when integral, sent after the command; the plugin's copy answers.
  device::Result<device::WriteResult> write_generator_number(device::Id const &id, std::string_view command, double min, double max, bool integral,
                                                             device::Value const &value, std::optional<double> &copy, std::size_t index,
                                                             WriteState &state);
  device::Result<device::WriteResult> write_generator_sweep(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_calibration_output(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> apply_generator_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  // Channel power: the device's own measurement, over its own window of three channels around the window's middle.
  [[nodiscard]] std::string measure_command() const;
  device::Result<device::WriteResult> write_measurement(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_channel_width(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<void> refresh_channel_power(device::Progress &);
  // The write of one non-window entry, dispatched by its id; an error ends the whole write.
  device::Result<device::WriteResult> apply_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_points(device::Value const &value);
  device::Result<device::WriteResult> write_rbw(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_rbw_auto(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_attenuation(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_attenuation_auto(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_sweep_time(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_ref_level(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_display_range(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_preamp(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_spur_removal(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_ext_gain(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_trace_mode(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_trigger_level(device::Value const &value, std::size_t index, WriteState &state);
  // A word-taking setting the device accepts silently and reports none of it: the plugin's copy answers.
  device::Result<device::WriteResult> write_word_choice(device::Id const &id, std::string_view command, std::span<std::string_view const> allowed,
                                                        device::Value const &value, std::optional<std::string> &copy, std::size_t index,
                                                        WriteState &state);
  device::Result<device::WriteResult> write_continuous(device::Value const &value);
  device::Result<device::WriteResult> write_mode(device::Value const &value, std::size_t index, WriteState &state);
  device::Result<device::WriteResult> write_generator_output(device::Value const &value, std::size_t index, WriteState &state);
  // The acquisition sends the mode it needs when the plugin does not know the device is in the low input.
  device::Result<bool> ensure_low_input(device::Progress &progress);
  device::Result<void> refresh_after_mode(device::Sink &sink);
  device::Result<void> start_next_scan(device::Sink &sink);
  // finish_scan for read, write and run: the finished scan's frame stays for the next acquire.
  device::Result<void> keep_pending_scan(device::Progress &progress);
  [[nodiscard]] bool in_generator_mode() const { return mode.has_value() && *mode == "generator"; }

  // Sends one command of a write and records the answer.
  device::Result<bool> send_command(std::string const &command, std::size_t index, WriteState &state);
  // Sends the window's two edges and lands them in the copies.
  device::Result<void> send_window(WindowPlan const &window, device::Progress &progress);
  // Reads back what the changes can affect; the device's answer is the value.
  device::Result<void> read_back_entries(WriteState &state, bool window_applied, device::Progress &progress);

  // The window a write's entries end with, applied in request order on the window the device holds now.
  [[nodiscard]] WindowPlan plan_window(device::Values const &changes) const;
  // One window entry's place in the candidate window and the collapse it may cause.
  void place_window_entry(device::Id const &id, double wanted, std::size_t index, WindowPlan &plan) const;
  // The report's entries: the window an applied write holds, the values as read back, and what a shaping change moved.
  void report_window_entry(device::Id const &id, std::size_t index, WindowPlan const &window, WriteState &state);
  void report_read_back_values(WriteState &state);
  [[nodiscard]] bool collect_changes(device::Values const &before, device::WriteReport &report);

  void set_busy(device::Progress &progress, SteadyTime until);
  void clear_busy(device::Progress &progress);

  std::unique_ptr<transport::Stream> stream;
  Model model = Model::ultra_other;
  std::string device_label;
  device::Schema current_schema;

  // The plugin's copies of start, stop, points and every value it read are the source of truth.
  double start_hz = 0;
  double stop_hz = 0;
  std::int64_t points = ultra_points;
  double rbw_hz = 0;
  std::optional<bool> rbw_auto; // no value until a write: the device does not report the auto state
  double attenuation_db = 0;
  std::optional<bool> attenuation_auto; // no value until a write: the device does not report the auto state
  double sweep_time_s = 0;
  double ref_level_dbm = 0;                     // the top of the screen, read from `trace`
  double scale_db_per_div = 0;                  // the vertical scale, read from `trace`; the display range is it times display_divisions
  std::optional<bool> lna;                      // no value until a write: the device does not report its state
  std::optional<std::string> spur_removal;      // no value until a write: the device does not report its state
  std::optional<double> ext_gain_db;            // no value until the first read of the id or a write: the open reads neither
  std::optional<std::string> lna2;              // no value until a write: the device does not report its state
  std::optional<std::string> agc;               // no value until a write
  std::optional<std::string> avoid;             // no value until a write
  std::optional<std::string> ultra;             // no value until a write
  std::optional<std::string> calc_mode;         // no value until the first read of the id or a write
  std::optional<std::string> trigger_mode;      // no value until a write: the device does not report its state
  std::optional<double> trigger_level_dbm;      // no value until a write
  std::optional<std::string> mode;              // no value until the plugin knows it: the device prints no mode
  std::optional<double> generator_frequency_hz; // the generator's values the plugin writes; the device reports none
  std::optional<double> generator_level_dbm;
  bool generator_output = false;
  std::optional<std::pair<double, double>> level_range_dbm; // from the usage of `level`, which only the generator mode prints
  std::optional<std::string> modulation;                    // no value until a write, as the other generator settings below
  std::optional<double> modulation_hz;
  std::optional<double> modulation_depth;
  std::optional<double> modulation_deviation_hz;
  std::optional<double> level_change_db;
  std::optional<double> sweep_start_hz; // the generator's sweep window as the device reports it after a write
  std::optional<double> sweep_stop_hz;
  std::optional<std::string> calibration_output; // no value until a write: unknown, not off
  std::optional<std::string> measurement;        // no value until a write: the device does not report it
  double channel_width_hz = default_channel_width_hz;
  std::optional<std::array<double, 3>> channel_power_dbm; // lower, main and upper channel, as the last read got them
  [[nodiscard]] bool measuring() const { return measurement.has_value() && *measurement == "channel_power"; }
  // A mode change resets the generator's settings on the device, and the RBW and attenuation with their autos: the copies
  // no longer say what it holds.
  void forget_reset_settings() {
    rbw_auto.reset();
    attenuation_auto.reset();
    modulation.reset();
    modulation_hz.reset();
    modulation_depth.reset();
    modulation_deviation_hz.reset();
    level_change_db.reset();
    sweep_start_hz.reset();
    sweep_stop_hz.reset();
  }
  std::chrono::steady_clock::duration scan_limit = scan_wait; // the least wait for a scan's output
  bool continuous = true;
  bool armed = false; // the single_sweep action armed one scan
  double battery_v = 0;
  std::string status;
  std::uint64_t settings_sequence = 1;
  bool busy_announced = false;
  bool slow_reply = false; // the first reply after a discarded trigger wait gets 10 s: the firmware answers it seconds later

  Scan scan;
  std::optional<device::Frame> pending_frame; // a finished scan whose frame the next acquire delivers
  std::optional<TimedScan> timed_scan;        // the duration of the last finished scan
  SteadyTime last_vbat{};
};

} // namespace rfbench::plugins::tinysa

#endif
