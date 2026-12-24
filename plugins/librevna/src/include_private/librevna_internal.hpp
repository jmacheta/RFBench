#ifndef RFBENCH_PLUGIN_LIBREVNA_INTERNAL_HPP
#define RFBENCH_PLUGIN_LIBREVNA_INTERNAL_HPP

#include <array>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_device.hpp"
#include "rfbench/plugins/librevna/librevna_protocol.hpp"

// The librevna plugin's internal interface: the LibreVnaDevice class, the tables of the schema's choices, and the helpers that more than one
// source file shares; everything else stays file-local.

namespace rfbench::plugins::librevna {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

[[nodiscard]] inline SteadyTime steady_now() { return std::chrono::steady_clock::now(); }

constexpr std::chrono::milliseconds slice{10};               // the longest sleep without a stop check
constexpr std::chrono::milliseconds link_slice{20};          // the longest a single read of the link waits
constexpr std::chrono::milliseconds progress_interval{250};  // between two progress reports of a cycle
constexpr std::chrono::milliseconds read_pass_limit{50};     // the read pass of an acquire with nothing to do
constexpr std::chrono::milliseconds observation_window{100}; // the passive look at open
constexpr std::int64_t analyzer_points = 1001;               // the analyzer's default point count (GUI librevnadriver.cpp:556)
constexpr std::int64_t max_average_count = 65535;
constexpr double max_input_level_dbm = 10.0;          // the user manual's limit on every port
constexpr std::int64_t max_acquisition_limit = 65535; // acquisition.limit counts frames in an int16-sized range
constexpr std::uint16_t usb_vendor_id = 0x1209;
constexpr std::uint16_t usb_product_id = 0x4121;

// The three modes of the device.
enum class Mode { vna, sa, gen };

[[nodiscard]] std::string_view mode_id(Mode mode); // `network_analyzer`, `analyzer`, `generator`
[[nodiscard]] std::optional<Mode> mode_from_id(std::string_view id);

// A choice of the schema: the option id, its UI label, the tag value and the number the device takes, 0 when the choice is the plugin's own.
struct Option {
  std::string_view id;
  std::string_view label;
  std::string_view tag_value;
  std::int64_t code = 0;
};

// The detector options and the window options carry the firmware's numbers (FW SpectrumAnalyzer.hpp:8, FPGA.hpp:98).
inline constexpr std::array<Option, 5> detectors{{{"peak", "+PEAK", "peak", 0},
                                                  {"neg_peak", "-PEAK", "neg_peak", 1},
                                                  {"normal", "NORMAL", "normal", 3},
                                                  {"sample", "SAMPLE", "sample", 2},
                                                  {"average", "AVERAGE", "vendor:average", 4}}};
inline constexpr std::array<Option, 4> dft_windows{
    {{"none", "NONE", "", 0}, {"kaiser", "KAISER", "", 1}, {"hann", "HANN", "", 2}, {"flattop", "FLATTOP", "", 3}}};
inline constexpr std::array<Option, 3> trace_modes{
    {{"clear_write", "Clear/write", "clear_write", 0}, {"max_hold", "Max hold", "max_hold", 0}, {"min_hold", "Min hold", "min_hold", 0}}};

[[nodiscard]] Option const *option_by_id(std::span<Option const> options, std::string_view id);

// What the device holds in one mode: the plugin's copy of what it sent last and the answer of every read but the
// status. The three modes keep their copies apart, as the GUI's settings do; a fresh open fills them with what a fresh
// GUI held.
struct ModeSettings {
  double start_hz = 0;
  double stop_hz = 0;
  std::int64_t average_count = 1;         // trace[1].average_count, both sweep modes
  std::int64_t points = 0;                // sweep.points, both sweep modes
  double if_bandwidth_hz = 0;             // network analyzer: if_bandwidth
  double stimulus_dbm = 0;                // network analyzer: generator.level, the stimulus of the sweep
  std::string sparameters = "forward";    // network analyzer: s_parameters.select
  double rbw_hz = 0;                      // analyzer: rbw
  bool rbw_auto = true;                   // analyzer: rbw.auto, the RBW follows the span
  std::string detector = "peak";          // analyzer: detector
  std::string dft_window = "kaiser";      // analyzer: dft_window
  std::string trace_mode = "clear_write"; // trace[1].mode, both sweep modes
  double tracking_level_dbm = 0;          // analyzer: generator.level, the tracking generator's
  double tracking_offset_hz = 0;          // analyzer: generator.offset
  double frequency_hz = 0;                // generator mode: generator.frequency
  double level_dbm = 0;                   // generator mode: generator.level
  std::int64_t port = 1;                  // analyzer and generator mode: generator.port
  bool output = false;                    // analyzer and generator mode: generator.output
  // The network analyzer's settings: the log spacing, the power sweep, the dwell time and the two GUI-derived bits; the
  // defaults are the GUI's startup ones.
  bool log_spacing = false;      // sweep.spacing: linear false, log true
  bool power_sweep = false;      // sweep.type: frequency false, power true
  double stimulus_freq_hz = 1e9; // sweep.stimulus_frequency, the power sweep's fixed frequency
  double power_start_dbm = -30;  // sweep.power_start
  double power_stop_dbm = -10;   // sweep.power_stop
  bool fixed_power = true;       // sweep.fixed_power
  bool suppress_peaks = true;    // sweep.suppress_peaks
  double dwell_time_s = 0;       // dwell_time, seconds
  // The analyzer's settings: the signal ID and DFT defaults are the GUI's, the receiver correction the GUI's ARC, the
  // source correction the GUI never sets, and the PORT2 trace off until asked.
  bool signal_id = true;    // signal_id
  bool dft_mode = true;     // dft_mode, the GUI's SAUseDFT
  bool arc = true;          // apply_receiver_correction
  bool asc = false;         // apply_source_correction
  bool port2_trace = false; // trace[2].enabled
};

// One acquire cycle: the settings packet went out and the frame has not been delivered. The points accumulate by their
// point number; the frame carries the mean of the cycle's passes.
struct Cycle {
  SteadyTime started{};
  WallTime wall_started{};
  SteadyTime last_packet{};
  SteadyTime last_progress{};
  std::uint64_t sequence = 1; // the settings sequence at the cycle start
  ModeSettings settings;
  device::Values provenance;
  std::vector<std::string> channels;
  bool zero_span = false;
  std::int64_t points = 0;                             // the points one pass carries
  std::int64_t passes = 0;                             // the passes that arrived complete
  std::vector<std::vector<std::complex<double>>> sums; // [channel][point], the network analyzer
  std::vector<double> level_sums;                      // [point], the analyzer's linear levels
  std::vector<double> level2_sums;                     // [point], the analyzer's port 2 levels, trace[2]
  std::vector<double> power_dbm;                       // [point], the excitation of a power sweep, dBm
  std::vector<std::uint32_t> counts;                   // [point], the passes each point arrived in
  std::vector<double> frequencies;                     // [point], Hz
  std::vector<double> times_us;                        // [point], the device's µs in zero span
  bool lost = false;                                   // a point number was missed or repeated within a pass
  std::uint16_t next_point = 0;                        // the point number the next packet should carry
};

// The member of ModeSettings that holds a setting. A choice over a bool takes the second choice for true, a choice over
// an integer counts its choices from 1.
using Member = std::variant<double ModeSettings::*, std::int64_t ModeSettings::*, bool ModeSettings::*, std::string ModeSettings::*>;

// One setting a mode holds: what the schema says about it and where its value is. A setting that differs between the
// modes has one row per mode.
struct Setting {
  unsigned modes = 0; // the bits of the modes that have it, see in_mode
  std::string_view id;
  std::string_view label;
  Member member;
  std::string_view description;
  std::string_view unit{};
  std::string_view tag{};
  std::string_view group{};                                 // empty: the tag places it in the web UI
  std::span<Option const> choices{};                        // a choice when not empty
  device::Range (*range)(DeviceInfo const &info) = nullptr; // a number's limits; a write is clamped into them
  std::string_view only_in_sweep_type{};                    // in force only in this sweep.type
  std::string_view auto_of{};
  bool log_scale = false;
};

[[nodiscard]] constexpr unsigned in_mode(Mode mode) { return 1U << static_cast<unsigned>(mode); }

// The settings in the order of the schema, which is also the order a write applies them in (settings.cpp).
[[nodiscard]] std::span<Setting const> setting_table();
[[nodiscard]] Setting const *setting_of(std::string_view id, Mode mode); // nullptr when the mode has no such setting
[[nodiscard]] device::Value held_value(Setting const &setting, ModeSettings const &held);
// Puts a checked value into the copy, a number rounded and clamped as the setting says.
void hold_value(Setting const &setting, ModeSettings &held, device::Value const &value, DeviceInfo const &info);

// The frame channels of a mode's stream.
[[nodiscard]] std::vector<std::string> channels_of(Mode mode, ModeSettings const &held);

// The window a write's start, stop, center and span entries end with (window.cpp).
struct WindowPlan {
  std::vector<std::size_t> indices; // the entries, in request order
  double start_hz = 0;
  double stop_hz = 0;
  bool collapsed = false; // an entry inverted the window and no later edge entry restored it
  bool rejected = false;  // a negative span leaves no edge to keep
};

struct HzRange {
  double low_hz;
  double high_hz;
};
[[nodiscard]] WindowPlan plan_window(device::Values const &changes, std::vector<bool> const &valid, HzRange held, HzRange allowed);

// The Error factories of the plugin's messages.
inline device::Error stopped() { return device::Error{.code = device::Code::cancelled, .message = "librevna: stopped", .id = ""}; }
inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "librevna: " + std::move(message), .id = std::move(id)};
}
inline device::Error invalid_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::invalid_argument, .message = "librevna: " + std::move(message), .id = std::move(id)};
}
inline device::Error unsupported_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::unsupported, .message = "librevna: " + std::move(message), .id = std::move(id)};
}

// One open LibreVNA. Every method runs on the caller's one thread; no locks inside.
class LibreVnaDevice final : public device::Device {
public:
  LibreVnaDevice(std::unique_ptr<PacketLink> link, device::Host &host, LibreVnaOptions options);
  LibreVnaDevice(LibreVnaDevice const &) = delete;
  LibreVnaDevice &operator=(LibreVnaDevice const &) = delete;
  LibreVnaDevice(LibreVnaDevice &&) = delete;
  LibreVnaDevice &operator=(LibreVnaDevice &&) = delete;

  /** Closes without sending anything: it drops the buffered input and releases the link, which closes the handle. */
  ~LibreVnaDevice() override;

  /** Runs the open sequence on a device that has its link; on failure the device is destroyed and with it the link. */
  [[nodiscard]] device::Result<void> open(device::Progress &progress);

  device::Schema schema() override { return current_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Makes the running call's Progress the one the waits ask; the previous one is put back at the end.
  class Current {
  public:
    Current(LibreVnaDevice &device, device::Progress *progress) : device{device}, previous{device.current} { device.current = progress; }
    ~Current() { device.current = previous; }
    Current(Current const &) = delete;
    Current &operator=(Current const &) = delete;
    Current(Current &&) = delete;
    Current &operator=(Current &&) = delete;

  private:
    LibreVnaDevice &device;
    device::Progress *previous;
  };

  // The packet layer (librevna_device.cpp): every send passes the never-send guard.
  [[nodiscard]] device::Result<void> command(Packet const &packet, device::Sink *sink = nullptr);
  [[nodiscard]] device::Result<Packet> request(PacketType type, PacketType data_type, device::Sink *sink = nullptr);
  // The next packet of one of the wanted types before the deadline, nothing when the deadline passes; every other packet
  // is handled on the way.
  [[nodiscard]] device::Result<std::optional<Packet>> wait_for(SteadyTime deadline, std::initializer_list<PacketType> wanted, device::Sink *sink);
  // Dispatches one received packet: datapoints join the pending cycle, a status packet updates the copies.
  void handle_packet(Packet const &packet, device::Sink *sink);
  [[nodiscard]] bool stop_requested() const;
  // SetIdle without asking the caller's stop: the device goes idle although the call that asked to stop is ending.
  [[nodiscard]] device::Result<void> set_idle();
  static void accumulate_datapoint(VnaDatapoint const &point, Cycle &cycle);
  static void accumulate_result(SpectrumAnalyzerPoint const &point, Cycle &cycle);

  // The open sequence (librevna_device.cpp).
  device::Result<void> read_identity();
  device::Result<void> observe();
  void apply_defaults();
  // The analyzer's RBW from its span while rbw.auto is on.
  void couple_rbw();

  // The settings and the packets they build (settings.cpp).
  [[nodiscard]] ModeSettings &active();
  [[nodiscard]] ModeSettings const &active() const;
  [[nodiscard]] Packet sweep_packet() const;
  [[nodiscard]] Packet generator_packet() const;
  [[nodiscard]] Packet reference_packet() const;
  void apply_status(DeviceStatus const &status, device::Sink *sink);
  [[nodiscard]] std::uint16_t stages_word() const;

  // The stored-table read of a calibration request (read_write.cpp): the Ack, then one point packet per point, the
  // first naming the count; an empty table answers nothing and the deadline ends the collection.
  [[nodiscard]] device::Result<std::vector<CalPoint>> read_cal_points(PacketType request_type, PacketType point_type, device::Sink *sink);

  // The values and the schema (schema.cpp).
  [[nodiscard]] device::Schema build_schema(Mode target) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] static bool known_in_any_mode(device::Id const &id);

  // Write (read_write.cpp).
  struct WriteState;
  device::Result<void> drop_pending();
  // The schema of the mode and channel set the copies hold now; the write's report or the next acquire announces it.
  void rebuild_schema();
  device::Result<void> apply_mode(WriteState &state);
  device::Result<void> apply_sparameters(WriteState &state);
  device::Result<void> apply_window(WriteState &state);
  device::Result<void> apply_entries(WriteState &state);
  // The packet that sets the write's entries: a Nack refuses them.
  device::Result<void> send_setting_packet(Packet const &packet, WriteState &state, std::span<std::size_t const> indices);
  void conclude(WriteState &state);
  [[nodiscard]] bool validate_entries(WriteState &state);
  [[nodiscard]] device::WriteReport report_of(WriteState &state);
  [[nodiscard]] static std::optional<std::string> reject_reason(device::Id const &id, device::Value const &value, Mode target,
                                                                device::Schema const &target_schema);

  // Acquire (acquire.cpp).
  [[nodiscard]] bool acquisition_limit_reached() const; // the continuous run delivered its frames
  // The cycle the loop needs: starts one, or does the read pass when none starts (no arm, or the limit reached);
  // false when acquire returns at once after it.
  device::Result<bool> begin_cycle(device::Sink &sink);
  // Tells the owner `sweeping` when it differs from what it was last told.
  void announce_sweeping(device::Sink &sink);
  device::Result<void> start_cycle(device::Sink &sink);
  void report_progress(Cycle const &cycle, device::Sink &sink); // and the partial frame of a growing sweep
  device::Result<void> finish_cycle(device::Sink &sink);
  device::Result<void> read_pass(device::Sink &sink);
  [[nodiscard]] device::Result<bool> wait_for_cycle(device::Sink &sink); // true: the cycle's passes are all in
  // `partial`: the sweep is still running; the points that have not arrived are NaN and the trace hold is left alone.
  [[nodiscard]] device::Frame build_frame(Cycle const &cycle, WallTime finished, bool partial = false);

  std::unique_ptr<PacketLink> link;
  device::Host &host;
  LibreVnaOptions options;
  device::Progress *current = nullptr;

  DeviceInfo info;
  std::string firmware;
  std::string hardware;
  Mode mode = Mode::vna;
  std::array<ModeSettings, 3> settings; // indexed by the mode
  device::Schema current_schema;
  bool continuous = true;
  bool armed = false;
  bool sweeping = false;           // true from a settings packet until SetIdle
  bool told_sweeping = false;      // `sweeping` as the owner last got it, by a write's report or a changed event
  bool schema_unannounced = false; // a failed write left a schema no write report carried
  bool pll_unlocked = false;
  bool level_error = false;
  bool adc_overload = false;
  double temp_source_c = 0;                          // temperature.source, from every DeviceStatus packet
  double temp_lo_c = 0;                              // temperature.lo
  double temp_cpu_c = 0;                             // temperature.cpu
  std::string clock_source = "internal";             // clock.source, the device's power-on state
  std::string reference_output = "0";                // reference.output, MHz: "0", "10", "100"
  std::int64_t acquisition_limit = 0;                // acquisition.limit: 0 unlimited, else the frames a continuous run delivers
  std::int64_t frames_delivered = 0;                 // the count since the last start-over
  std::optional<double> frequency_correction;        // frequency.correction, ppm, monostate until a read fetches it
  std::optional<device::Table> calibration_source;   // calibration.source, monostate until a read fetches it
  std::optional<device::Table> calibration_receiver; // calibration.receiver, monostate until a read fetches it
  std::uint64_t settings_sequence = 1;
  std::optional<Cycle> pending;
  std::vector<float> trace_hold;                                 // the analyzer's held linear levels, reset by a shapes_data write
  std::vector<std::vector<std::complex<float>>> sparameter_hold; // [channel][point], reset like trace_hold
};

} // namespace rfbench::plugins::librevna

#endif
