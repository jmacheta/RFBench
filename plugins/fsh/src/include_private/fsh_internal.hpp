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
#include <format>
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
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/text.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::fsh {

using device::parse_number;
using device::split;
using device::trim;

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

constexpr std::uint16_t default_port = 5555;
// In schema order.
constexpr std::size_t transducer_count = 2;
// the FSH always sweeps 631
constexpr std::int64_t trace_points = 631;
// The longest wait without a stop check.
constexpr auto slice = std::chrono::milliseconds(50);
// The estimate adds 0.3 s to every sweep, and the progress never reaches 1 before the frame; the error bits are *ESR? query,
// device, execution and command error.
constexpr auto progress_interval = std::chrono::milliseconds(200);
constexpr unsigned error_bits = 0x3CU;
constexpr double sweep_overhead_s = 0.3;
constexpr double max_progress_fraction = 0.99;
struct Model {
  std::string_view name;
  double top_hz;
};
constexpr std::array<Model, 4> models{{{"FSH4", 3.6e9}, {"FSH8", 8e9}, {"FSH13", 13.6e9}, {"FSH20", 20e9}}};
// As the manual spells them, with the id the schema shows.
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> detectors{
    {{"APE", "auto_peak"}, {"POS", "peak"}, {"NEG", "neg_peak"}, {"SAMP", "sample"}, {"RMS", "rms"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> trace_modes{
    {{"WRIT", "clear_write"}, {"MAXH", "max_hold"}, {"MINH", "min_hold"}, {"AVER", "average"}}};
// The FSH refuses VID outside zero span with -221.
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> trigger_sources{
    {{"IMM", "free_run"}, {"EXT", "external"}, {"INT", "internal"}, {"VID", "video"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> trigger_slopes{{{"POS", "rising"}, {"NEG", "falling"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> reference_sources{{{"INT", "internal"}, {"EXT", "external"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> display_scales{{{"LOG", "log"}, {"LIN", "linear"}}};
// Field 8 of the settings query also answers S11 and S21 on an instrument whose port allows them.
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> nan_selects{{{"S12", "transmission"}, {"S22", "reflection"}}};
// With the symbol the instrument shows; the schema offers them by the axis unit (unit_names).
constexpr std::array<std::pair<std::string_view, std::string_view>, 9> units{{{"DBM", "dBm"},
                                                                              {"DBUV", "dBµV"},
                                                                              {"DBMV", "dBmV"},
                                                                              {"V", "V"},
                                                                              {"W", "W"},
                                                                              {"DUVM", "dBµV/m"},
                                                                              {"DUAM", "dBµA/m"},
                                                                              {"V_M", "V/m"},
                                                                              {"W_M2", "W/m²"}}};
inline constexpr std::string_view settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?";
inline constexpr std::string_view gps_state_query = "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?"; // one round trip
// The poll holds the two status numbers before the eleven fields. Every query in them answers in `NAN`.
inline constexpr std::string_view nan_settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?";
inline constexpr std::string_view nan_status_poll = "STAT:QUES?;:STAT:QUES:POW?;:FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;"
                                                    ":DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?";

// One the FSH may never see: the external input or the video trigger.
inline bool waits_for_trigger(std::string_view scpi) { return scpi == "EXT" || scpi == "VID"; }

// every message starts with "fsh: "
inline device::Error invalid(std::string message) {
  return device::Error{.code = device::Code::invalid_argument, .message = "fsh: " + std::move(message), .id = ""};
}
inline device::Error device_error(std::string message, device::Id id = {}) {
  return device::Error{.code = device::Code::device_error, .message = "fsh: " + std::move(message), .id = std::move(id)};
}
inline std::unexpected<device::Error> cancelled(std::string what) {
  return std::unexpected{device::Error{.code = device::Code::cancelled, .message = "fsh: " + std::move(what), .id = ""}};
}

/** An empty or short reply is a trace register not filled yet, for about a second after INIT:CONT ON or a settings change. */
inline bool nan_trace_complete(std::string_view reply) {
  return !trim(reply).empty() && split(reply, ',').size() == static_cast<std::size_t>(trace_points);
}

template <class Table> std::optional<std::string_view> find_name(Table const &table, std::string_view key) {
  for(auto const &[name, id] : table) {
    if(name == key) {
      return id;
    }
  }
  return std::nullopt;
}

template <class Table> std::optional<std::string_view> find_scpi(Table const &table, std::string_view id) {
  for(auto const &[name, value] : table) {
    if(value == id) {
      return name;
    }
  }
  return std::nullopt;
}

// DBM for a name no table holds.
inline std::string_view unit_label(std::string_view scpi) { return find_name(units, scpi).value_or("dBm"); }

// Numbers are equal when |a - b| <= 1e-6 + 1e-9 |a|.
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;

inline bool matches(device::Value const &requested, device::Value const &read_back) {
  auto const requested_number = device::as_number(requested);
  auto const read_back_number = device::as_number(read_back);
  if(requested_number.has_value() && read_back_number.has_value()) {
    return std::abs(*requested_number - *read_back_number) <= value_tolerance_abs + (value_tolerance_rel * std::abs(*requested_number));
  }
  return device::same_value(requested, read_back);
}

inline std::string mode_message(std::string_view reply) { return "the FSH is in the mode " + std::string{reply} + "; write mode analyzer to return"; }

// other: one the plugin does not drive.
enum class Mode : std::uint8_t { analyzer, network, other };

// The id of the `mode` parameter, and the reply of INST?.
inline std::string mode_id(Mode mode) {
  constexpr std::array<std::string_view, 3> ids{"analyzer", "network_analyzer", "other"};
  return std::string{ids.at(static_cast<std::size_t>(mode))};
}
inline std::string_view scpi_name(Mode mode) { return mode == Mode::network ? "NAN" : "SAN"; }

// nullopt for a third mode.
inline std::optional<Mode> mode_of(std::string_view reply) {
  if(reply == "SAN") {
    return Mode::analyzer;
  }
  if(reply == "NAN") {
    return Mode::network;
  }
  return std::nullopt;
}

// `S12` is the channel `s12`.
inline std::string nan_channel_id(std::string_view scpi) {
  std::string out{scpi};
  std::ranges::transform(out, out.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return out;
}

// A manual's name matches case-insensitively as a prefix of at least three letters, as the GPS quality does.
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

struct Identity {
  std::string model;
  std::string serial;
  std::string firmware;
};

inline std::optional<Identity> read_idn(std::string_view reply) {
  auto const parts = split(reply, ',');
  if(parts.size() != 4 || parts[0] != "Rohde&Schwarz" || std::ranges::find(models, parts[1], &Model::name) == models.end()) {
    return std::nullopt;
  }
  return Identity{.model = std::string{parts[1]}, .serial = std::string{parts[2]}, .firmware = std::string{parts[3]}};
}

// The window, sweep time, sequence, unit and provenance of a sweep, as when it was started or asked for.
struct Taken {
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::uint64_t sequence = 1;
  std::string unit; // the level symbol; the S-parameters have none
  device::Values provenance;
};

// The x axis of its trace: the window, the time in zero span.
inline device::Axis axis_of(Taken const &taken) {
  constexpr auto count = static_cast<std::uint32_t>(trace_points);
  if(taken.span_hz == 0) {
    return device::Axis{.points = device::Grid{.start = 0, .stop = taken.sweep_time_s, .count = count}, .unit = "s"};
  }
  return device::Axis{.points = device::Grid{.start = taken.center_hz - (taken.span_hz / 2), .stop = taken.center_hz + (taken.span_hz / 2), .count = count},
                      .unit = "Hz"};
}

// Started with INIT and not yet delivered.
struct Pending {
  SteadyTime start;
  WallTime wall_start;
  WallTime wall_end;
  Taken taken;
  double estimate_s = 0;
  bool waiting = false; // the wait for a signal trigger is bounded only by the user
  bool lost = false;
  SteadyTime last_report;
  FshFlags flags;
  std::vector<float> magnitudes; // the TRACE1 reply, waiting for TRACE2
  Mode mode = Mode::analyzer;    // at the start: replies and frame follow it, not the live copy
  std::string channel;           // captured at the start
};

struct TraceRead {
  SteadyTime query_time;
  std::string bytes;
  Taken taken; // at the query
};

// `select` is "" while no factor is selected, a catalog file name, or the device's label when that matches none.
struct TransducerState {
  std::string select;
  bool state = false;
  std::optional<std::string> unit;
};

// Saved before a marker result action changes anything, and put back after it.
struct MarkerState {
  bool marker = false;
  bool counter = false;
  bool noise = false;
  bool ndb = false;
  double ndb_distance_db = 0;
  std::optional<double> position_hz; // read only while the marker is on
};

// What a part of acquire says to its caller: carry on, end the call, or run the flow of the mode the instrument is in now.
enum class Step : std::uint8_t { go_on, done, other_mode };

// cal and phase are the network analyzer's.
enum class Await : std::uint8_t { none, esr, flags, cal, trace, phase };

// As at the query, with the flags of the last poll.
struct NanTrace {
  Taken taken;
  FshFlags flags;
  std::string channel;
};

// coerced: an edge collapsed onto the written one; rejected: a negative sweep.span.
struct WindowPlan {
  double center = 0;
  double span = 0;
  bool coerced = false;
  bool rejected = false;
  std::vector<std::size_t> entries; // the indices of the window entries the write accepted
};

// What the write asks for after a command went.
enum class ReadBack : std::uint8_t { settings, transducer, gps };

struct WriteCommand {
  std::string text;
  std::vector<std::size_t> entries;
  ReadBack read_back = ReadBack::settings;
  std::size_t slot = 0;   // of a transducer command
  bool is_select = false; // a SELect command rather than a state one
};

struct WriteState {
  std::vector<device::WriteResult> results;      // one per requested change, in request order
  std::map<std::string, std::size_t> valid;      // id -> index of the entries the plugin accepts
  std::array<bool, 2> select_sent{false, false}; // the SEL commands the FSH accepted
  std::array<bool, 2> state_sent{false, false};  // the state commands it accepted
  bool sent = false;
  bool shapes_sent = false; // a command of a shapes_data parameter went
  bool gps_sent = false;    // the accepted receiver switch command went
};

// The two settings flags belong to the two modes and never hold at once.
struct ReadPlan {
  bool settings = false;
  bool nan_settings = false;
  bool mode = false;
  bool power = false;
  bool transducers = false;
  bool gps = false;
};

// Every method runs on the runner's one thread.
class FshDevice final : public device::Device {
public:
  FshDevice(std::unique_ptr<transport::Stream> stream, FshOptions options)
      : options{options}, raw_stream{stream.get()},
        scpi{std::move(stream), transport::ScpiDialect{.errors = transport::ScpiErrors::queue, .timeout = options.reply_limit},
             // A pause or idle waits for the reply in flight: an aborted query's late reply would become the next one's.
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
      std::ignore = scpi.write("FORM ASC");
      real32 = false;
    }
    if(sweeping || held_still) {
      std::ignore = set_continuous(true); // the front panel's normal state
    }
  }
  FshDevice(FshDevice const &) = delete;
  FshDevice &operator=(FshDevice const &) = delete;
  FshDevice(FshDevice &&) = delete;
  FshDevice &operator=(FshDevice &&) = delete;

  /** Fails when the device is not one this plugin drives. */
  [[nodiscard]] static device::Result<std::unique_ptr<device::Device>> open_device(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                                   device::Progress &progress, FshOptions options);

  device::Schema schema() override { return schema_of(mode); }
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

  [[nodiscard]] device::Error late(std::string_view what) const {
    auto const seconds = std::chrono::duration<double>(options.reply_limit).count();
    return device::Error{.code = device::Code::timeout, .message = std::format("fsh: no {} within {:g} s", what, seconds), .id = ""};
  }

  /** INIT:CONT, unchecked. */
  transport::Result<void> set_continuous(bool on) {
    held_still = !on;
    return scpi.write(on ? "INIT:CONT ON" : "INIT:CONT OFF");
  }

  // scpi.cpp
  device::Result<std::string> ask(std::string_view query);
  device::Result<void> send(std::string_view command);
  static device::Result<void> wait_for(device::Progress &progress, std::chrono::steady_clock::duration duration);
  device::Result<void> settle(device::Progress &progress);
  void abandon_reply();
  [[nodiscard]] static device::Result<void> stopped(device::Progress &progress);

  // read.cpp, markers.cpp
  device::Result<device::Values> run_marker_action(device::Id const &action, device::Values const &arguments, device::Progress &progress);
  [[nodiscard]] static device::Result<MarkerState> parse_marker_save(std::string_view reply);
  void restore_marker_state(MarkerState const &found, bool continuous_before);
  device::Result<void> wait_marker_sweep(device::Progress &progress);
  device::Result<device::Values> read_marker_results(device::Id const &action, device::Progress &progress);

  // read.cpp
  device::Result<void> read_settings();
  device::Result<void> read_nan_settings();
  device::Result<void> read_mode_values();
  device::Result<void> read_power();
  device::Result<std::string> read_mode();
  device::Result<void> read_transducer_state();
  // Per slot: not asked, the state, or the state and the unit.
  using TransducerQueries = std::array<std::optional<bool>, transducer_count>;
  device::Result<void> query_transducers(TransducerQueries const &with_unit);
  device::Result<void> read_transducers();
  device::Result<void> read_gps();
  device::Result<void> read_gps_position();
  void apply_gps_state(FshGpsState const &state);
  device::Result<void> mode_switch(device::Progress &progress, std::string_view target);
  device::Result<void> enter_mode(device::Progress &progress, std::string const &command, std::string_view target, std::string_view note);
  [[nodiscard]] device::Result<device::Values> preset(device::Progress &progress);
  [[nodiscard]] device::Result<ReadPlan> plan_read(std::vector<device::Id> const &wanted) const;
  device::Result<bool> sync_mode(std::vector<device::Id> &wanted, ReadPlan &plan);
  device::Result<void> query_values(ReadPlan const &plan, bool full);

  // schema.cpp
  [[nodiscard]] std::string match_selection(std::string_view label, std::size_t slot) const RFBENCH_PRE(slot < transducer_count);
  [[nodiscard]] std::vector<device::Choice> factor_choices(std::size_t slot) const RFBENCH_PRE(slot < 2);
  [[nodiscard]] std::vector<std::string_view> unit_names() const;
  [[nodiscard]] std::vector<device::Id> readable_ids() const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_nan(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_transducer(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_gps(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_window(device::Id const &id) const RFBENCH_PRE(device::is_window_id(id));
  [[nodiscard]] device::Value value_of_minor(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_spectrum(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_state(device::Id const &id) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values shapes_now() const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] device::Schema schema_of(Mode of) const;
  [[nodiscard]] device::Schema analyzer_schema() const;
  [[nodiscard]] device::Schema nan_schema() const;

  // write.cpp, commands.cpp
  [[nodiscard]] std::string check_entry(device::Schema const &target, device::Schema const &other, Mode of, device::Id const &id,
                                        device::Value const &value, bool write_selects, bool state_write) const;
  void validate_entries(device::Values const &changes, WriteState &state, bool state_write, Mode of) const;
  [[nodiscard]] WindowPlan plan_window(device::Values const &changes, WriteState const &state, Mode of) const;
  static void add_transducer_commands(device::Values const &changes, WriteState const &state, std::vector<WriteCommand> &commands);
  [[nodiscard]] std::vector<WriteCommand> plan_commands(device::Values const &changes, WriteState const &state, WindowPlan const &window,
                                                        Mode of) const;
  void add_nan_window_commands(WriteState const &state, WindowPlan const &window, std::vector<WriteCommand> &commands) const;
  [[nodiscard]] bool shapes_id(std::string_view id) const;
  device::Result<void> drop_pending_measurement(WriteState const &state);
  device::Result<bool> apply_mode_write(device::Progress &progress, std::string_view target);
  device::Result<void> send_commands(device::Values const &changes, std::vector<WriteCommand> const &commands, WriteState &state);
  device::Result<void> read_back_transducers(device::Values const &changes, WriteState const &state);
  void apply_continuous(device::Values const &changes, WriteState const &state);
  device::Result<void> reread_settings_after_write();
  void finalize_results(device::Values const &changes, WriteState &state, WindowPlan const &window) const;
  void report_write_changes(device::WriteReport &report, device::Values const &before, bool shapes_sent);

  // acquire.cpp, trace_read.cpp
  device::Result<Step> check_mode(device::Sink &sink);
  device::Result<void> poll_status(device::Sink &sink);
  void report_changes(device::Sink &sink, device::Values const &before);
  device::Result<void> start_measurement(device::Sink &sink);
  device::Result<Step> start_next_measurement(device::Sink &sink, bool mode_checked);
  device::Result<void> step_measurement(device::Sink &sink);
  device::Result<void> step_lost(device::Sink &sink);
  device::Result<void> process_reply(device::Sink &sink);
  device::Result<bool> operation_ended(std::string const &reply_text);
  device::Result<void> process_esr_reply(Pending &measurement, std::string const &reply_text);
  void report_progress(device::Progress &progress);
  static void report_sweep(device::Progress &progress, bool waiting, double elapsed_s, double estimate_s);
  [[nodiscard]] double limit_of(double estimate_s) const;
  [[nodiscard]] double limit_s() const;
  device::Result<Step> acquire_continuous(device::Sink &sink, bool &mode_checked);
  device::Result<Step> begin_watch(device::Sink &sink, bool &mode_checked);
  device::Result<Step> prepare_watch_pass(device::Sink &sink, bool &mode_checked);
  device::Result<Step> wait_sweep_window(device::Sink &sink, double sweep_time_s);
  device::Result<Step> wait_for_trigger(device::Sink &sink);
  device::Result<Step> acquire_single(device::Sink &sink, bool &mode_checked);
  device::Result<Step> continuous_stop(device::Sink &sink);
  device::Result<void> poll_continuous(device::Sink &sink);
  device::Result<void> read_poll();
  device::Result<void> read_nan_poll();
  void tell_changes(device::Sink &sink);
  device::Result<void> start_trace();
  device::Result<void> read_trace(device::Sink &sink);
  device::Result<void> hold_trace(device::Progress &progress);
  device::Result<std::optional<device::Frame>> finish_trace(std::function<device::Result<Step>()> const &stop);
  [[nodiscard]] device::Frame frame_of_trace(TraceRead const &trace_read, std::vector<float> levels, WallTime when) const;

  // nan_acquire.cpp
  device::Result<void> set_up_nan(device::Sink &sink);
  device::Result<Step> read_nan_frame(device::Sink &sink);
  device::Result<void> ensure_tg_auto(device::Sink &sink);
  device::Result<std::optional<std::pair<std::string, std::string>>> ask_nan_trace_pair(device::Sink &sink);
  device::Result<void> finish_nan_measurement(device::Sink &sink, Pending &measurement, std::string const &reply_text);
  [[nodiscard]] static device::Result<device::Frame> nan_frame_of(NanTrace const &taken, std::vector<float> magnitudes, std::vector<float> phases,
                                                                  WallTime start, WallTime end);

  FshOptions options;
  transport::Stream *raw_stream; // the stream scpi owns, for the block reads; declared before scpi so it is set first
  transport::Scpi scpi;
  device::Progress *current = nullptr;
  device::Schema told_schema;
  std::string model;
  std::string firmware;
  std::string options_text;
  double max_frequency_hz = models.back().top_hz;
  FshSettings settings;
  FshNanSettings nan_settings;
  std::string cal_status; // the reply of CAL:STAT? after the last measurement; empty until one ran
  std::vector<FshTransducerFile> transducer_catalog;
  std::array<TransducerState, 2> transducers;
  Mode mode = Mode::analyzer;
  bool mode_unreported = false; // a read synced the mode and left the change for the next acquire's mode check
  bool spectrum_unread = false; // opened in the network analyzer mode: transducers and GPS are read when the analyzer mode is first entered
  std::string power_source = "mains";
  std::optional<double> battery_percent;
  bool continuous = true;
  bool armed = false;
  std::uint64_t sequence = 1;
  SteadyTime last_status{};

  FshGpsState gps_state;
  FshGpsPosition gps_position; // reset while the receiver is off or not connected

  std::optional<Pending> pending;
  Await awaiting = Await::none;
  SteadyTime await_since{};
  std::optional<std::string> reply; // the reply of the awaited query once read, not yet used

  bool sweeping = false;      // the INIT:CONT ON of this watch is in effect
  bool held_still = false;    // INIT:CONT OFF of this plugin is in effect
  bool real32 = false;        // the instrument is in FORM REAL,32
  SteadyTime sweep_started{}; // when the wait for the next frame began
  std::optional<TraceRead> trace;
  std::optional<device::Frame> held_frame; // a frame finished by read, write or run
  FshFlags last_flags;                     // of the last status poll
};

} // namespace rfbench::plugins::fsh

#endif
