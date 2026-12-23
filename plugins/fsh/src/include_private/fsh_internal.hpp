#ifndef RFBENCH_PLUGIN_FSH_INTERNAL_HPP
#define RFBENCH_PLUGIN_FSH_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"

// The fsh plugin's internal interface: the FshDevice class, the structs the measurement and the write run through, the
// constants and the helpers that more than one source file shares; everything else stays file-local.

namespace rfbench::plugins::fsh {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

// The port an address without one gets.
constexpr std::uint16_t default_port = 5555;
// The two transducers, in schema order.
constexpr std::size_t transducer_count = 2;
// The points one trace holds; the FSH always sweeps 631.
constexpr std::int64_t trace_points = 631;
// The longest wait without a stop check; an awaited reply older than this is abandoned.
constexpr auto slice = std::chrono::milliseconds(50);
constexpr auto reply_limit = std::chrono::milliseconds(5000);
// The sweep polls: *ESR? every 20 ms and a progress report every 200 ms, the estimate T adds 0.3 s to every sweep, and
// the progress never reaches 1 before the frame or the result; the error bits are *ESR? query, device, execution and
// command error.
constexpr auto poll_interval = std::chrono::milliseconds(20);
constexpr auto progress_interval = std::chrono::milliseconds(200);
constexpr unsigned error_bits = 0x3CU;
constexpr double sweep_overhead_s = 0.3;
constexpr double max_progress_fraction = 0.99;
// The top of the tuning range of each model.
constexpr double fsh4_max_frequency_hz = 3.6e9;
constexpr double fsh8_max_frequency_hz = 8e9;
constexpr double fsh13_max_frequency_hz = 13.6e9;
constexpr double fsh20_max_frequency_hz = 20e9;
// The four models the plugin drives.
constexpr std::array<std::string_view, 4> models{"FSH4", "FSH8", "FSH13", "FSH20"};
// The detector, the trace mode and the unit as the manual spells them, with the id the schema shows.
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> detectors{
    {{"APE", "auto_peak"}, {"POS", "peak"}, {"NEG", "neg_peak"}, {"SAMP", "sample"}, {"RMS", "rms"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> trace_modes{
    {{"WRIT", "clear_write"}, {"MAXH", "max_hold"}, {"MINH", "min_hold"}, {"AVER", "average"}}};
// The trigger source, slope and reference source as the manual spells them, with the id the schema shows; the bench
// refuses VID outside zero span, where the instrument answers -221 and the entry is rejected.
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> trigger_sources{
    {{"IMM", "free_run"}, {"EXT", "external"}, {"INT", "internal"}, {"VID", "video"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> trigger_slopes{{{"POS", "rising"}, {"NEG", "falling"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> reference_sources{{{"INT", "internal"}, {"EXT", "external"}}};
// The Y scale as the manual spells it, with the id the schema shows.
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> display_scales{{{"LOG", "log"}, {"LIN", "linear"}}};
// The measured S-parameter as the manual spells it, with the choice id the schema shows; the settings query's field 8
// also answers S11 and S21 on an instrument whose port allows them.
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> nan_selects{{{"S12", "transmission"}, {"S22", "reflection"}}};
// The units of UNIT:POW as the manual spells them, with the symbol the instrument shows. Which of them the schema
// offers follows the axis unit (unit_names).
constexpr std::array<std::pair<std::string_view, std::string_view>, 9> units{{{"DBM", "dBm"},
                                                                              {"DBUV", "dBµV"},
                                                                              {"DBMV", "dBmV"},
                                                                              {"V", "V"},
                                                                              {"W", "W"},
                                                                              {"DUVM", "dBµV/m"},
                                                                              {"DUAM", "dBµA/m"},
                                                                              {"V_M", "V/m"},
                                                                              {"W_M2", "W/m²"}}};
// The ids of the parameters, in schema order.
constexpr std::array<std::string_view, 49> readable{"mode",
                                                    "sweep.start",
                                                    "sweep.stop",
                                                    "sweep.center",
                                                    "sweep.span",
                                                    "sweep.points",
                                                    "freq.offset",
                                                    "sweep.center_step",
                                                    "rbw",
                                                    "rbw.auto",
                                                    "vbw",
                                                    "vbw.auto",
                                                    "detector",
                                                    "trace[1].mode",
                                                    "trace[1].average_count",
                                                    "unit.power",
                                                    "ref_level",
                                                    "ref_level.offset",
                                                    "display.range",
                                                    "display.scale",
                                                    "display.ref_position",
                                                    "attenuation",
                                                    "attenuation.auto",
                                                    "max_input_level",
                                                    "preamp",
                                                    "sweep_time",
                                                    "sweep_time.auto",
                                                    "continuous",
                                                    "trigger.source",
                                                    "trigger.level",
                                                    "trigger.slope",
                                                    "input_impedance",
                                                    "clock.source",
                                                    "correction.transducer[1].state",
                                                    "correction.transducer[1].select",
                                                    "correction.transducer[1].unit",
                                                    "correction.transducer[2].state",
                                                    "correction.transducer[2].select",
                                                    "correction.transducer[2].unit",
                                                    "options",
                                                    "power_source",
                                                    "battery_percent",
                                                    "gps.receiver",
                                                    "position.latitude",
                                                    "position.longitude",
                                                    "position.altitude",
                                                    "position.fix",
                                                    "position.satellites",
                                                    "gps.correction"};
// The ids of the network analyzer mode's schema, in schema order; the analyzer mode carries `readable`.
constexpr std::array<std::string_view, 12> nan_readable{
    "mode",       "sweep.start", "sweep.stop",   "sweep.points",   "if_bandwidth", "s_parameters.select", "generator.level", "calibration.active",
    "continuous", "options",     "power_source", "battery_percent"};

// The network analyzer settings query and the status poll of the network analyzer flow: the poll holds the two status
// numbers before the eleven fields, one round trip. Every query in them answers in `NAN`.
inline constexpr std::string_view nan_settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?";
inline constexpr std::string_view nan_status_poll = "STAT:QUES?;:STAT:QUES:POW?;:FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;"
                                                    ":DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?";

// Whether a trigger source waits for a signal trigger the FSH may never see: the external input or the video trigger;
// the immediate and the internal source start their sweep on their own.
inline bool waits_for_trigger(std::string_view scpi) { return scpi == "EXT" || scpi == "VID"; }

// The errors of the plugin; every message starts with "fsh: ".
inline device::Error invalid(std::string message) {
  return device::Error{.code = device::Code::invalid_argument, .message = "fsh: " + std::move(message), .id = ""};
}
inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "fsh: " + std::move(message), .id = std::move(id)};
}
inline std::unexpected<device::Error> cancelled(std::string what) {
  return std::unexpected{device::Error{.code = device::Code::cancelled, .message = "fsh: " + std::move(what), .id = ""}};
}

// A reply without its surrounding whitespace.
inline std::string_view trim(std::string_view text) {
  auto const space = [](char character) { return character == ' ' || character == '\t' || character == '\r' || character == '\n'; };
  while(!text.empty() && space(text.front())) {
    text.remove_prefix(1);
  }
  while(!text.empty() && space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

// A reply split at a separator, every part trimmed.
inline std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  for(std::size_t start = 0;;) {
    auto const end = text.find(separator, start);
    parts.push_back(trim(text.substr(start, end == std::string_view::npos ? end : end - start)));
    if(end == std::string_view::npos) {
      return parts;
    }
    start = end + 1;
  }
}

/**
 * Whether a FORM ASC trace reply holds all 631 values: an empty or short reply is the trace register not filled yet —
 * the first sweep after INIT:CONT ON or a settings change fills it over about a second — and the network analyzer's
 * watch asks again.
 *
 * @param reply the trace reply without its terminator
 *
 * @return true when the reply holds exactly 631 comma-separated values
 */
inline bool nan_trace_complete(std::string_view reply) {
  return !trim(reply).empty() && split(reply, ',').size() == static_cast<std::size_t>(trace_points);
}

// A number the way the FSH's SCPI answers it, without a leading '+'; nullopt when the text is no number.
inline std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  if(text.starts_with('+')) {
    text.remove_prefix(1);
  }
  double value = 0;
  auto const [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(ec != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

// A number the way the FSH's SCPI takes it; the patterns are the fixed literals of the write commands.
inline std::string format(char const *pattern, double value) {
  std::array<char, 64> buffer{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg,cert-err33-c): std::format has no %g and the command bytes must stay as the manual spells them; the buffer is far larger than one number
  std::snprintf(buffer.data(), buffer.size(), pattern, value);
  return buffer.data();
}

// A Value as a number, whether it holds a real or an integer.
inline std::optional<double> real_of(device::Value const &value) {
  if(auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

// The id a name of one of the tables above maps to, nullopt when the table holds no such name.
template <class Table> std::optional<std::string_view> find_name(Table const &table, std::string_view key) {
  for(auto const &[name, id] : table) {
    if(name == key) {
      return id;
    }
  }
  return std::nullopt;
}

// The name a table holds for one id, nullopt when it holds no such id.
template <class Table> std::optional<std::string_view> find_scpi(Table const &table, std::string_view id) {
  for(auto const &[name, value] : table) {
    if(value == id) {
      return name;
    }
  }
  return std::nullopt;
}

// The symbol a unit name of the manual shows on the instrument; DBM for a name no table holds.
inline std::string_view unit_label(std::string_view scpi) { return find_name(units, scpi).value_or("dBm"); }

// Value equality: the variant has no operator== because Table has none, so the alternatives are compared here.
inline bool value_equals(device::Value const &left, device::Value const &right) {
  if(left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &first) -> bool {
        using T = std::decay_t<decltype(first)>;
        if constexpr(std::is_same_v<T, device::Table>) {
          auto const &second = std::get<device::Table>(right);
          return first.columns == second.columns && first.rows == second.rows;
        } else {
          return first == std::get<T>(right);
        }
      },
      left);
}

// Numbers are equal when |a - b| <= 1e-6 + 1e-9 |a|.
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;

// Whether the requested and the read-back value are the same: numbers within their tolerance, others equal.
inline bool same_value(device::Value const &requested, device::Value const &read_back) {
  auto const requested_number = real_of(requested);
  auto const read_back_number = real_of(read_back);
  if(requested_number.has_value() && read_back_number.has_value() && requested.index() == read_back.index()) {
    return std::abs(*requested_number - *read_back_number) <= value_tolerance_abs + (value_tolerance_rel * std::abs(*requested_number));
  }
  return value_equals(requested, read_back);
}

// The message of a mode that is neither the analyzer's nor the network analyzer's.
inline std::string mode_message(std::string_view reply) { return "the FSH is in the mode " + std::string{reply} + "; write mode analyzer to return"; }

// The mode copy an `INST?` reply names, nullopt for a third mode.
inline std::optional<std::string> mode_of(std::string_view reply) {
  if(reply == "SAN") {
    return "analyzer";
  }
  if(reply == "NAN") {
    return "network_analyzer";
  }
  return std::nullopt;
}

// The stream's channel id from the selection's SCPI name: `S12` is the channel `s12`.
inline std::string nan_channel_id(std::string_view scpi) {
  std::string out{scpi};
  std::ranges::transform(out, out.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return out;
}

// The `calibration.active` value from the two queries: `approximated` when CAL:STAT? answers an approximation of the
// manual's names, else `user` with a user calibration, else `factory`. The reply matches a name case- insensitively as
// a prefix of at least three letters, as the GPS quality does.
inline std::string calibration_state(std::string_view cal_stat, bool user_calibration) {
  auto const prefix = [](std::string_view reply, std::string_view name) {
    if(reply.size() < 3 || reply.size() > name.size()) {
      return false;
    }
    return std::ranges::equal(reply, name.substr(0, reply.size()), [](char given, char manual) {
      return std::tolower(static_cast<unsigned char>(given)) == std::tolower(static_cast<unsigned char>(manual));
    });
  };
  if(prefix(trim(cal_stat), "APPROXIMATED")) {
    return "approximated";
  }
  return user_calibration ? "user" : "factory";
}

// The identity of an *IDN? reply when it is an FSH.
struct Identity {
  std::string model;
  std::string serial;
  std::string firmware;
};

inline std::optional<Identity> read_idn(std::string_view reply) {
  auto const parts = split(reply, ',');
  if(parts.size() != 4 || parts[0] != "Rohde&Schwarz" || std::ranges::find(models, parts[1]) == models.end()) {
    return std::nullopt;
  }
  return Identity{.model = std::string{parts[1]}, .serial = std::string{parts[2]}, .firmware = std::string{parts[3]}};
}

// One measurement started with INIT and not yet delivered.
struct Pending {
  SteadyTime start;
  WallTime wall_start;
  WallTime wall_end;
  std::uint64_t sequence = 1;
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::string unit; // the level symbol the trace comes in, captured at the start
  device::Values provenance;
  double estimate_s = 0; // T
  bool waiting = false;  // the trigger source waits for a signal trigger: the wait is bounded only by the user
  bool lost = false;
  SteadyTime last_report;
  FshFlags flags;
  std::vector<float> magnitudes; // the network analyzer measurement's TRACE1 reply, waiting for TRACE2
  bool nan = false;              // the measurement started in the network analyzer mode: its replies and frame follow it, not the live copy
  std::string channel;           // the network analyzer measurement's stream channel, captured at the start
};

// A trace read in progress in continuous mode: the query written, the bytes of its block read so far, and the window,
// sequence and provenance the frame carries.
struct TraceRead {
  SteadyTime query_time;
  std::string bytes;
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::uint64_t sequence = 1;
  std::string unit; // the level symbol the trace comes in, captured at the query
  device::Values provenance;
};

// The plugin's copy of one transducer: the selection, the state and the unit the last read holds. `select` is "" while
// no factor is selected, a file name the catalog holds or — when the device's label matches no catalog name — the label
// as the device answered it.
struct TransducerState {
  std::string select;
  bool state = false;
  std::optional<std::string> unit;
};

// The five marker values the save line reads before a marker result action changes anything, and puts back after it.
struct MarkerState {
  bool marker = false;
  bool counter = false;
  bool noise = false;
  bool ndb = false;
  double ndb_distance_db = 0;
  std::optional<double> position_hz; // read only while the marker is on
};

// The query whose reply the acquire loop awaits; the network analyzer flow adds its calibration state and the second
// trace's stages.
enum class Await : std::uint8_t { none, esr, flags, cal, trace, phase };

// What a network analyzer frame carries when its two traces are read: the window, sequence and provenance at the query
// and the flags of the last poll.
struct NanTrace {
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::uint64_t sequence = 1;
  device::Values provenance;
  FshFlags flags;
  std::string channel; // the stream's channel, the selection's
};

// The window a write ends with: its window entries applied in request order on the center and span of the last settings
// query. coerced: an edge collapsed onto the written one; rejected: a negative sweep.span, there is no edge to keep.
struct WindowPlan {
  double center = 0;
  double span = 0;
  bool coerced = false;
  bool rejected = false;
  std::vector<std::size_t> entries; // the indices of the window entries the write accepted
};

// One command a write sends, with the entries that asked for it.
struct WriteCommand {
  std::string text;
  std::vector<std::size_t> entries;
  int transducer = -1;    // 0 or 1: the command belongs to this transducer
  bool is_select = false; // a SELect command rather than a state one
};

// What a write accumulates as it validates, sends and reads back (write.cpp).
struct WriteState {
  std::vector<device::WriteResult> results;      // one per requested change, in request order
  std::map<std::string, std::size_t> valid;      // id -> index of the entries the plugin accepts
  std::array<bool, 2> select_sent{false, false}; // the SEL commands the FSH accepted
  std::array<bool, 2> state_sent{false, false};  // the state commands it accepted
  bool sent = false;                             // a command went to the device
  bool shapes_sent = false;                      // a command of a shapes_data parameter went
  bool gps_sent = false;                         // the accepted receiver switch command went (write.cpp)
};

// What a read must re-query on the device for the ids it was asked for (read.cpp); the two settings flags belong to
// the two modes and never hold at once.
struct ReadPlan {
  bool settings = false;
  bool nan_settings = false;
  bool mode = false;
  bool power = false;
  bool transducers = false;
  bool gps = false;
};

// One open FSH over SCPI on a TCP socket. Every method runs on the runner's one thread; no locks inside.
class FshDevice final : public device::Device {
public:
  FshDevice(std::unique_ptr<transport::Stream> stream, FshOptions options)
      : options{options}, raw_stream{stream.get()},
        scpi{std::move(stream),
             transport::ScpiDialect{
                 .terminator = "\n", .error_query = "SYST:ERR?", .errors = transport::ScpiErrors::queue, .timeout = std::chrono::milliseconds(5000)},
             // A pause or idle waits for the reply in flight: an aborted query's late reply would become the next
             // one's.
             [this] {
               if(current == nullptr) {
                 return false;
               }
               auto const stop = current->stop_requested();
               return stop == device::StopReason::close || stop == device::StopReason::cancel;
             }} {}

  ~FshDevice() override {
    if(pending.has_value()) {
      std::ignore = scpi.write("ABOR"); // leaves no running measurement behind; the reply of an awaited query is not read
    }
    if(real32) {
      std::ignore = scpi.write("FORM ASC"); // the watch's format ends with the watch
      real32 = false;
    }
    if(sweeping) {
      std::ignore = scpi.write("INIT:CONT ON"); // the watch's sweep state ends at the front panel's normal state
    }
  }
  FshDevice(FshDevice const &) = delete;
  FshDevice &operator=(FshDevice const &) = delete;
  FshDevice(FshDevice &&) = delete;
  FshDevice &operator=(FshDevice &&) = delete;

  /**
   * Opens an FSH on the stream: the identity and the options, the mode the instrument holds, and its values.
   *
   * @param stream the byte stream, already recorded when the address asked for it
   * @param host where to log
   * @param progress reports the open; busy_until there covers the mode switch
   * @param options the waits
   *
   * @return the open analyzer, or why the device is not one this plugin drives
   */
  [[nodiscard]] static device::Result<std::unique_ptr<device::Device>> open_device(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                                   device::Progress &progress, FshOptions options);

  device::Schema schema() override { return built_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Makes the running call's Progress the one the Scpi abort callback asks.
  struct Current {
    Current(FshDevice &device, device::Progress &progress) : owner{&device}, previous{device.current} { device.current = &progress; }
    ~Current() { owner->current = previous; }
    Current(Current const &) = delete;
    Current &operator=(Current const &) = delete;
    Current(Current &&) = delete;
    Current &operator=(Current &&) = delete;
    FshDevice *owner;
    device::Progress *previous;
  };

  static device::Error lift(transport::Error const &error) { return device::to_device_error(error); }

  // The SCPI layer (scpi.cpp): a query and a command, the waits and the awaited reply.
  device::Result<std::string> ask(std::string_view query);
  device::Result<void> send(std::string_view command);
  static device::Result<void> wait_for(device::Progress &progress, std::chrono::steady_clock::duration duration);
  device::Result<void> settle(device::Progress &progress);
  void abandon_reply();
  [[nodiscard]] static device::Result<void> stopped(device::Progress &progress);

  // The marker result actions (read.cpp): the run of frequency_counter, noise_marker and ndb_down.
  device::Result<device::Values> run_marker_action(device::Id const &action, device::Values const &arguments, device::Progress &progress);
  [[nodiscard]] static device::Result<MarkerState> parse_marker_save(std::string_view reply);
  void restore_marker_state(MarkerState const &found, bool continuous_before);
  device::Result<void> wait_marker_sweep(device::Progress &progress);
  device::Result<device::Values> read_marker_results(device::Id const &action, device::Progress &progress);

  // The reads and the mode switch (read.cpp).
  device::Result<void> read_settings();
  device::Result<void> read_nan_settings();
  device::Result<void> read_mode_values();
  device::Result<void> read_power();
  device::Result<std::string> read_mode();
  device::Result<void> read_transducer_state();
  device::Result<void> read_transducers();
  device::Result<void> read_gps();
  device::Result<void> read_gps_position();
  void apply_gps_state(FshGpsState const &state);
  device::Result<void> mode_switch(device::Progress &progress, std::string_view target);
  [[nodiscard]] device::Result<ReadPlan> plan_read(std::vector<device::Id> const &wanted) const;
  device::Result<bool> sync_mode(std::vector<device::Id> &wanted, ReadPlan &plan);
  device::Result<void> query_values(ReadPlan const &plan, bool full);

  // The schema and the values (schema.cpp).
  [[nodiscard]] std::string match_selection(std::string_view label) const;
  [[nodiscard]] std::vector<device::Choice> factor_choices(std::size_t slot) const;
  [[nodiscard]] bool holds_factor(std::size_t slot, std::string_view name) const;
  [[nodiscard]] std::vector<std::string_view> unit_names() const;
  [[nodiscard]] std::span<std::string_view const> readable_ids() const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_nan(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_transducer(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_gps(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_window(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_minor(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_spectrum(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_state(device::Id const &id) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values shapes_now() const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] device::Schema build_schema() const;
  [[nodiscard]] device::Schema build_nan_schema() const;

  // The write (write.cpp): the validation, the window plan, the commands, their sending and their read-back.
  [[nodiscard]] std::string check_entry(device::Id const &id, device::Value const &value, bool write_selects = false, bool state_write = false,
                                        bool nan = false) const;
  [[nodiscard]] static std::string check_nan_entry(device::Id const &id, device::Value const &value);
  [[nodiscard]] std::string check_transducer_entry(device::Id const &id, device::Value const &value, bool write_selects) const;
  [[nodiscard]] std::string check_choice_entry(device::Id const &id, device::Value const &value, bool state_write) const;
  void validate_entries(device::Values const &changes, WriteState &state, bool state_write, bool nan) const;
  [[nodiscard]] WindowPlan plan_window(device::Values const &changes, WriteState const &state, bool nan) const;
  static void add_transducer_commands(device::Values const &changes, WriteState const &state, std::vector<WriteCommand> &commands);
  [[nodiscard]] std::vector<WriteCommand> plan_commands(device::Values const &changes, WriteState const &state, WindowPlan const &window,
                                                        bool nan) const;
  [[nodiscard]] std::vector<WriteCommand> plan_nan_commands(device::Values const &changes, WriteState const &state, WindowPlan const &window) const;
  [[nodiscard]] bool shapes_id(std::string_view id) const;
  device::Result<void> drop_pending_measurement(WriteState const &state);
  device::Result<bool> apply_mode_write(device::Progress &progress, std::string_view target);
  device::Result<void> send_commands(device::Values const &changes, std::vector<WriteCommand> const &commands, WriteState &state);
  device::Result<void> read_back_transducers(device::Values const &changes, WriteState const &state);
  void apply_continuous(device::Values const &changes, WriteState const &state);
  device::Result<void> reread_settings_after_write(device::WriteReport &report);
  void finalize_results(device::Values const &changes, WriteState &state, WindowPlan const &window) const;
  void report_write_changes(device::WriteReport &report, device::Values const &before, bool shapes_sent);

  // The acquire loops and the frames (acquire.cpp).
  device::Result<void> check_mode(device::Sink &sink);
  device::Result<void> poll_status(device::Sink &sink);
  void report_changes(device::Sink &sink, device::Values const &before);
  device::Result<void> start_measurement(device::Sink &sink);
  device::Result<bool> start_next_measurement(device::Sink &sink, bool mode_checked);
  device::Result<void> step_measurement(device::Sink &sink);
  device::Result<void> step_lost(device::Sink &sink);
  device::Result<void> process_reply(device::Sink &sink);
  device::Result<void> process_esr_reply(Pending &measurement, std::string const &reply_text);
  [[nodiscard]] static device::Result<void> fail_acquire(device::Error error, device::Sink &sink);
  void report_progress(device::Progress &progress);
  [[nodiscard]] double limit_s() const;
  device::Result<void> acquire_continuous(device::Sink &sink);
  std::optional<device::Result<void>> prepare_watch_pass(device::Sink &sink, bool &mode_checked);
  std::optional<device::Result<void>> wait_sweep_window(device::Sink &sink, double sweep_time_s);
  std::optional<device::Result<void>> wait_for_trigger(device::Sink &sink);
  device::Result<void> acquire_single(device::Sink &sink);
  std::optional<device::Result<void>> continuous_stop(device::Sink &sink);
  device::Result<void> poll_continuous(device::Sink &sink);
  device::Result<void> start_trace();
  device::Result<void> read_trace(device::Sink &sink);
  device::Result<void> hold_trace(device::Progress &progress);
  device::Result<std::optional<device::Frame>> finish_trace(std::function<std::optional<device::Result<void>>()> const &stop);
  [[nodiscard]] device::Frame frame_of_trace(TraceRead const &trace_read, std::vector<float> levels, WallTime when) const;

  // The network analyzer flow (acquire.cpp): the watch and the measurement with the mode's commands.
  device::Result<void> acquire_nan_continuous(device::Sink &sink);
  device::Result<void> acquire_nan_single(device::Sink &sink);
  device::Result<bool> start_next_nan_measurement(device::Sink &sink, bool mode_checked);
  device::Result<void> start_nan_measurement(device::Sink &sink);
  device::Result<void> ensure_tg_auto(device::Sink &sink);
  device::Result<void> poll_nan_continuous(device::Sink &sink);
  device::Result<void> poll_nan_status(device::Sink &sink);
  std::optional<device::Result<std::pair<std::string, std::string>>> ask_nan_trace_pair(device::Sink &sink);
  device::Result<void> finish_nan_measurement(device::Sink &sink, Pending &measurement, std::string const &reply_text);
  [[nodiscard]] static device::Result<device::Frame> nan_frame_of(NanTrace const &taken, std::vector<float> magnitudes, std::vector<float> phases,
                                                                  WallTime start, WallTime end);

  FshOptions options;
  transport::Stream *raw_stream; // the stream scpi owns, for the block reads; declared before scpi so it is set first
  transport::Scpi scpi;
  device::Progress *current = nullptr;
  device::Schema built_schema;
  std::string model;
  std::string firmware;
  std::string options_text;
  double max_frequency_hz = fsh20_max_frequency_hz;
  FshSettings settings;
  FshNanSettings nan_settings;                       // the plugin's copy of the network analyzer settings query
  std::string cal_status;                            // the reply of CAL:STAT? after the last measurement; empty until one ran
  std::vector<FshTransducerFile> transducer_catalog; // the `MMEM:CAT?` files
  std::array<TransducerState, 2> transducers;        // the plugin's copy of the two transducers
  std::string mode = "analyzer";
  bool mode_unreported = false; // a read synced the mode and left the change for the next acquire's mode check
  bool mode_check_done = false; // the mode check ran in this acquire call
  bool mode_changed = false;    // check_mode reported a mode change: the call runs the flow of the new mode
  bool spectrum_unread =
      false; // the open found the network analyzer mode: the transducers and the GPS state are read when the analyzer mode is first entered
  std::string power_source = "mains";
  std::optional<double> battery_percent;
  bool continuous = true;
  bool armed = false;
  std::uint64_t sequence = 1;
  SteadyTime last_status{};

  FshGpsState gps_state;       // the plugin's copy of the GPS state line
  FshGpsPosition gps_position; // and of the position line, reset while the receiver is off or not connected

  std::optional<Pending> pending;
  Await awaiting = Await::none;
  SteadyTime await_since{};
  std::optional<std::string> reply; // the reply of the awaited query once read, not yet used

  bool sweeping = false;                   // the INIT:CONT ON of this watch is in effect
  bool real32 = false;                     // the instrument is in FORM REAL,32
  SteadyTime sweep_started{};              // when the wait for the next frame began
  std::optional<TraceRead> trace;          // a trace read in progress
  std::optional<device::Frame> held_frame; // a frame finished by read, write or run
  FshFlags last_flags;                     // the flags of the last status poll
};

} // namespace rfbench::plugins::fsh

#endif
