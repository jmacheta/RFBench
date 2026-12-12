#ifndef RFBENCH_PLUGIN_LIBREVNA_INTERNAL_HPP
#define RFBENCH_PLUGIN_LIBREVNA_INTERNAL_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_device.hpp"
#include "rfbench/transport/process.hpp"
#include "rfbench/transport/scpi.hpp"

// The librevna plugin's internal interface: the LibreVnaDevice class, the tables of the GUI's choices, and the helpers that more than one
// source file shares; everything else stays file-local.

namespace rfbench::plugins::librevna {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

constexpr std::chrono::milliseconds slice{10};         // the longest sleep without a stop check
constexpr std::chrono::milliseconds poll_interval{20}; // between two `FIN?` queries of a sweep
constexpr std::chrono::milliseconds progress_interval{250};
constexpr std::chrono::milliseconds connection_interval{2000}; // between two `DEV:CONN?` queries of a sweep
constexpr std::chrono::milliseconds attach_timeout{3000};
constexpr std::chrono::milliseconds gui_start_limit{10000};
constexpr std::chrono::milliseconds gui_stop_grace{100};
constexpr std::int64_t analyzer_points = 1001;      // what the analyzer mode delivers
constexpr std::uint16_t usb_vendor_id = 0x1209;
constexpr std::uint16_t usb_product_id = 0x4121;
constexpr std::string_view not_connected = "Not connected";

// The three modes of the GUI.
enum class Mode { vna, sa, gen };

[[nodiscard]] std::string_view mode_command(Mode mode);              // `VNA`, `SA`, `GEN`
[[nodiscard]] std::string_view mode_id(Mode mode);                   // `network_analyzer`, `analyzer`, `generator`
[[nodiscard]] std::string_view mode_prefix(Mode mode);               // the command prefix of the acquisition: `VNA` or `SA`
[[nodiscard]] std::optional<Mode> mode_from_command(std::string_view text);
[[nodiscard]] std::optional<Mode> mode_from_id(std::string_view id);

// A choice of the GUI: the option id of the schema, the word the GUI uses and the tag value.
struct Option {
  std::string_view id;
  std::string_view word;
  std::string_view tag_value;
};

inline constexpr std::array<Option, 5> detectors{{{"peak", "+PEAK", "peak"},
                                                  {"neg_peak", "-PEAK", "neg_peak"},
                                                  {"normal", "NORMAL", "normal"},
                                                  {"sample", "SAMPLE", "sample"},
                                                  {"average", "AVERAGE", "vendor:average"}}};
inline constexpr std::array<Option, 4> dft_windows{
    {{"none", "NONE", ""}, {"kaiser", "KAISER", ""}, {"hann", "HANN", ""}, {"flattop", "FLATTOP", ""}}};
inline constexpr std::array<Option, 3> trace_modes{
    {{"clear_write", "OVERWRITE", "clear_write"}, {"max_hold", "MAXHOLD", "max_hold"}, {"min_hold", "MINHOLD", "min_hold"}}};

[[nodiscard]] Option const *option_by_id(std::span<Option const> options, std::string_view id);
[[nodiscard]] Option const *option_by_word(std::span<Option const> options, std::string_view word);

// What the device reports about itself (`DEV:INF:LIM:*`), in the GUI's units.
struct Limits {
  double min_frequency_hz = 0;
  double max_frequency_hz = 0;
  double min_power_dbm = 0;
  double max_power_dbm = 0;
  double min_rbw_hz = 0;
  double max_rbw_hz = 0;
  double min_if_bandwidth_hz = 0;
  double max_if_bandwidth_hz = 0;
  std::int64_t max_points = 0;
};

// One trace of the GUI's table: its name and the parameter it shows (`S11`, `PORT1`), upper case.
struct Trace {
  std::string name;
  std::string parameter;
};

// The settings of the current mode as the last read of them found them.
struct Settings {
  double start_hz = 0;
  double stop_hz = 0;
  std::int64_t points = 0;      // network analyzer
  double bandwidth_hz = 0;      // IF bandwidth (network analyzer) or RBW (analyzer)
  std::int64_t average_count = 1;
  double level_dbm = 0;         // the stimulus (network analyzer), the tracking generator (analyzer) or the generator level
  std::string calibration;      // network analyzer
  std::string dft_window;       // analyzer, option id
  std::string detector;         // analyzer, option id
  std::string trace_mode;       // analyzer, option id
  double generator_frequency_hz = 0; // generator mode
  double generator_offset_hz = 0;    // tracking generator
  std::int64_t generator_port = 1;   // 1 or 2: the port the output uses, also while it is off
  bool generator_output = false;     // generator mode or tracking generator
};

// What the GUI held when the plugin attached and what the plugin has set since: acquire sends only the commands the state needs.
struct GuiState {
  bool single_vna = false; // single sweep mode of the network analyzer
  bool single_sa = false;
  std::string connected;   // the answer of `DEV:CONN?` at open
  std::string sweep = "FREQUENCY";
  std::string sweep_type = "LIN";
};

// A sweep that was started and whose frame has not been delivered.
struct Pending {
  SteadyTime started{};
  WallTime wall_started{};
  std::uint64_t sequence = 1;
  Settings settings;
  device::Values provenance;
  bool uncalibrated = false;
  std::vector<std::pair<std::string, std::string>> channels; // the channel ids and the traces they read
  double last_frequency_hz = -1;
  SteadyTime last_moved{};
  SteadyTime last_progress{};
  SteadyTime last_connection{};
  bool restarted = false; // a sweep that did not start was stopped and started once more
};

// The window a write's start, stop, center and span entries end with.
struct WindowPlan {
  std::vector<std::size_t> indices;  // the entries, in request order
  double start_hz = 0;
  double stop_hz = 0;
  bool collapsed = false;            // an entry inverted the window and no later edge entry restored it
  bool rejected = false;             // a negative span leaves no edge to keep
};

// The text helpers of parse.cpp: numbers, lists and the replies of the GUI.
[[nodiscard]] std::string_view trim(std::string_view text);
[[nodiscard]] std::optional<double> parse_number(std::string_view text);
[[nodiscard]] std::optional<bool> parse_bool(std::string_view text);
[[nodiscard]] std::vector<std::string> split_list(std::string_view text);
[[nodiscard]] std::string upper(std::string_view text);
[[nodiscard]] std::string lower(std::string_view text);
[[nodiscard]] std::string format_integer(double value);
[[nodiscard]] std::string format_general(double value);

// The points of a trace reply `[a,b,c],[a,b,c],...`; `second` is empty for two numbers per point.
struct TracePoints {
  std::vector<double> frequency_hz;
  std::vector<float> first;
  std::vector<float> second;
};
[[nodiscard]] std::optional<TracePoints> parse_trace_data(std::string_view text, std::size_t numbers);

// The GUI program and its private configuration (gui_process.cpp).
[[nodiscard]] std::vector<std::filesystem::path> default_gui_folders();
[[nodiscard]] device::Result<std::filesystem::path> find_gui(std::vector<std::filesystem::path> const &folders);

// The private GUI of a serial-form open.
struct PrivateGui {
  std::unique_ptr<transport::ChildProcess> process;
  std::unique_ptr<transport::Stream> stream;
  std::filesystem::path folder;
  std::uint16_t port = 0;
};
[[nodiscard]] device::Result<PrivateGui> start_private_gui(std::filesystem::path const &program, std::string const &serial,
                                                           device::Host &host, device::Progress &progress);
void remove_private_folder(std::filesystem::path const &folder);

// The window rule of a write (window.cpp): the valid entries `sweep.start`, `sweep.stop`, `sweep.center` and `sweep.span` of `changes` applied
// in request order to the window the device holds.
struct HzRange {
  double low_hz;
  double high_hz;
};
[[nodiscard]] WindowPlan plan_window(device::Values const &changes, std::vector<bool> const &valid, HzRange held, HzRange allowed);

// The Error factory of the plugin's messages.
inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "librevna: " + std::move(message), .id = std::move(id)};
}

// The value as a number: an integer counts for a real parameter.
[[nodiscard]] std::optional<double> number_of(device::Value const &value);

// One open LibreVNA. Every method runs on the caller's one thread (device model §4.1); no locks inside.
class LibreVnaDevice final : public device::Device {
public:
  LibreVnaDevice(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess> gui, device::Host &host,
                 LibreVnaOptions options);
  LibreVnaDevice(LibreVnaDevice const &) = delete;
  LibreVnaDevice &operator=(LibreVnaDevice const &) = delete;
  LibreVnaDevice(LibreVnaDevice &&) = delete;
  LibreVnaDevice &operator=(LibreVnaDevice &&) = delete;

  /** Puts the GUI and the LibreVNA in the state the plugin's document names for close; it reads nothing and waits for nothing. */
  ~LibreVnaDevice() override;

  /** Runs the open sequence on a device that has its stream; on failure the device is destroyed and with it the GUI it started. */
  [[nodiscard]] device::Result<void> open(device::Progress &progress);

  device::Schema schema() override { return current_schema; }
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Makes the running call's Progress the one the Scpi abort callback asks; the previous one is put back at the end.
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

  // The commands (librevna_device.cpp): every one passes the never-send guard.
  [[nodiscard]] device::Result<std::string> ask(std::string_view query);
  [[nodiscard]] device::Result<double> ask_number(std::string_view query);
  [[nodiscard]] device::Result<std::vector<double>> ask_numbers(std::initializer_list<std::string_view> queries);
  [[nodiscard]] device::Result<bool> ask_bool(std::string_view query);
  [[nodiscard]] device::Result<void> check(std::string_view command);
  [[nodiscard]] device::Result<void> send(std::string_view command);
  void send_ignored(std::string_view command);
  [[nodiscard]] bool stop_requested() const;
  [[nodiscard]] device::Result<void> sleep_checked(std::chrono::milliseconds duration);

  // The open sequence (librevna_device.cpp).
  device::Result<void> read_found_state();
  device::Result<void> read_running();
  device::Result<void> send_cls();
  device::Result<void> connect_device();
  device::Result<void> read_open_mode();
  device::Result<void> read_identity();
  device::Result<void> read_limits();

  // The state of a mode (settings.cpp).
  device::Result<void> read_mode_state(Mode target);
  device::Result<void> read_traces(Mode target);
  device::Result<void> read_settings();
  device::Result<void> read_status();
  device::Result<void> set_sparameters(bool full);
  [[nodiscard]] std::optional<std::string> trace_of(std::string_view parameter) const;
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> channels() const;
  [[nodiscard]] std::string sparameter_set() const;

  // The values and the schema (schema.cpp).
  [[nodiscard]] device::Schema build_schema(Mode target) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] bool known_in_any_mode(device::Id const &id) const;
  [[nodiscard]] double max_level_dbm() const;

  // Write (read_write.cpp).
  struct WriteState;
  device::Result<void> drop_pending();
  device::Result<void> apply_mode(WriteState &state);
  device::Result<void> apply_sparameters(WriteState &state);
  device::Result<void> apply_window(WriteState &state);
  device::Result<void> apply_entries(WriteState &state);
  device::Result<void> apply_command(WriteState &state, std::size_t index, std::string const &command);
  [[nodiscard]] std::string entry_command(std::string_view id, device::Value const &value);
  device::Result<std::optional<std::string>> read_live(std::vector<device::Id> const &wanted);
  void conclude(WriteState &state);
  [[nodiscard]] bool validate_entries(WriteState &state);
  [[nodiscard]] device::WriteReport report_of(WriteState &state);
  [[nodiscard]] std::optional<std::string> reject_reason(device::Id const &id, device::Value const &value, Mode target,
                                                         device::Schema const &target_schema) const;

  // Acquire (acquire.cpp).
  device::Result<bool> poll_status(device::Sink &sink); // true: the mode changed
  device::Result<void> start_sweep();
  device::Result<bool> wait_for_sweep(device::Sink &sink); // false: a stop ended the wait
  device::Result<bool> begin_sweep(device::Sink &sink);
  device::Result<void> restart_if_not_started(Pending &sweep);
  device::Result<void> deliver_sweep(device::Sink &sink);
  void report_progress(device::Sink &sink, Pending &sweep);
  device::Result<void> stop_sweep();
  device::Result<void> prepare_sweep();
  [[nodiscard]] device::Frame build_frame(Pending const &sweep, std::vector<TracePoints> const &data, WallTime finished) const;

  transport::Scpi scpi;
  std::unique_ptr<transport::ChildProcess> gui;
  device::Host &host;
  LibreVnaOptions options;
  device::Progress *current = nullptr;

  bool identified = false;
  bool connected_by_us = false;
  std::string gui_version;
  std::string firmware;
  std::string hardware;
  Limits limits;
  GuiState gui_state;

  Mode mode = Mode::vna;
  Settings settings;
  std::vector<Trace> traces;
  bool traces_changed = false; // a read found a trace table the schema does not describe
  device::Schema current_schema;
  bool continuous = true;
  bool armed = false;
  bool fresh_session = true; // no sweep has been started in this session: the first one starts from a stopped acquisition
  bool sweeping = false;
  bool pll_unlocked = false;
  bool level_error = false;
  bool adc_overload = false;
  std::uint64_t settings_sequence = 1;

  std::optional<Pending> pending;
  SteadyTime last_status{};
};

} // namespace rfbench::plugins::librevna

#endif
