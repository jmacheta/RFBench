// The FSH plugin of doc/plugins/fsh.md: SCPI over a TCP socket wrapped into the Device model. A continuous watch reads the FSH's
// newest trace (INIT:CONT ON, TRAC:DATA? in REAL,32, a format the watch holds across its frames); a single measurement is a
// started INIT whose end acquire polls with *ESR? in short slices, and a reply that is still outstanding when a call returns
// stays awaited and the next call reads it first (§2d).

#include "fsh_device.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <utility>

#include "rfbench/device/plugin.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::plugins::fsh {
namespace {

using namespace rfbench::device;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;
using wall_time = std::chrono::system_clock::time_point;

constexpr std::uint16_t default_port = 5555;
constexpr std::uint16_t usb_vendor_id = 0x0aad;
constexpr std::string_view usb_host = "172.16.10.10";
constexpr std::int64_t trace_points = 631;
constexpr auto slice = 50ms;               // the longest wait without a stop check (§4.1)
constexpr auto poll_interval = 20ms;       // between two *ESR? while a sweep runs (v1)
constexpr auto reply_limit = 5000ms;       // an awaited reply older than this is abandoned (§2d)
constexpr auto progress_interval = 200ms;  // between two progress reports (§2d)
constexpr auto late_reply_time = 300ms;    // an INST? reply to an abandoned poll arrives within it (v1)
constexpr auto connect_time = 3000ms;      // TcpSocket::connect (v1)
constexpr unsigned error_bits = 0x3CU;     // *ESR? query, device, execution and command error
constexpr double sweep_overhead_s = 0.3;   // added to every sweep of the estimate T (§2d)
constexpr std::string_view settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?";
constexpr std::string_view continuous_poll =
    "STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?"; // the status poll of §2d step 1, one round trip
constexpr double min_span_hz = 10;                                 // the smallest span the FSH accepts (§2c, bench 2026-12-11)
constexpr std::string_view transducer_dir = "\\Public\\Transducers"; // the factor directory of §2b step 6 (fsh.md §3)
constexpr std::array<std::string_view, 4> models{"FSH4", "FSH8", "FSH13", "FSH20"};
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> detectors{
    {{"APE", "auto_peak"}, {"POS", "peak"}, {"NEG", "neg_peak"}, {"SAMP", "sample"}, {"RMS", "rms"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> trace_modes{
    {{"WRIT", "clear_write"}, {"MAXH", "max_hold"}, {"MINH", "min_hold"}, {"AVER", "average"}}};
// The units of UNIT:POW as the manual spells them, with the symbol the instrument shows (fsh.md §3). Which of
// them the schema offers follows the axis unit (unit_names, fsh.md §3).
constexpr std::array<std::pair<std::string_view, std::string_view>, 9> units{
    {{"DBM", "dBm"}, {"DBUV", "dBµV"}, {"DBMV", "dBmV"}, {"V", "V"}, {"W", "W"},
     {"DUVM", "dBµV/m"}, {"DUAM", "dBµA/m"}, {"V_M", "V/m"}, {"W_M2", "W/m²"}}};

std::string_view trim(std::string_view text) {
  auto const space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!text.empty() && space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

// A string reply without its surrounding quotes and whitespace: `""` for no factor selected, `"label"` for one (fsh.md §3).
std::string_view unquote(std::string_view text) {
  text = trim(text);
  if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
    text = text.substr(1, text.size() - 2);
  }
  return trim(text);
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  for (std::size_t start = 0;;) {
    auto const end = text.find(separator, start);
    parts.push_back(trim(text.substr(start, end == std::string_view::npos ? end : end - start)));
    if (end == std::string_view::npos) {
      return parts;
    }
    start = end + 1;
  }
}

std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  if (text.starts_with('+')) {
    text.remove_prefix(1);
  }
  double value = 0;
  auto const [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

std::string lower(std::string_view text) {
  std::string out{text};
  std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::string format(char const *pattern, double value) {
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), pattern, value);
  return buffer;
}

Error invalid(std::string message) { return Error{Code::invalid_argument, "fsh: " + std::move(message), ""}; }
Error device_error(std::string message, Id id = {}) { return Error{Code::device_error, "fsh: " + std::move(message), std::move(id)}; }
std::unexpected<Error> cancelled(std::string what) {
  return std::unexpected{Error{Code::cancelled, "fsh: " + std::move(what), ""}};
}

std::optional<std::string_view> find_name(auto const &table, std::string_view key) {
  for (auto const &[name, id] : table) {
    if (name == key) {
      return id;
    }
  }
  return std::nullopt;
}

std::optional<std::string_view> find_scpi(auto const &table, std::string_view id) {
  for (auto const &[name, value] : table) {
    if (value == id) {
      return name;
    }
  }
  return std::nullopt;
}

// The symbol a unit name of the manual shows on the instrument (fsh.md §3); DBM for a name no table holds.
std::string_view unit_label(std::string_view scpi) {
  return find_name(units, scpi).value_or("dBm");
}

// A level in dBm as the selected unit shows it (fsh.md §3): the dB units by their offset at 50 Ω, V and W by the same
// conversion the sim uses, monotonic, so the ref_level range's limits map to limits. DBM and the field units stay dBm.
double from_dbm(double dbm, std::string_view scpi) {
  if (scpi == "DBUV") {
    return dbm + 106.99;
  }
  if (scpi == "DBMV") {
    return dbm + 46.99;
  }
  if (scpi == "V") {
    return std::pow(10.0, (dbm - 13.01) / 20.0);
  }
  if (scpi == "W") {
    return std::pow(10.0, (dbm - 30.0) / 10.0);
  }
  return dbm;
}

// The identity of an *IDN? reply when it is an FSH.
struct Identity {
  std::string model;
  std::string serial;
  std::string firmware;
};

std::optional<Identity> read_idn(std::string_view reply) {
  auto const parts = split(reply, ',');
  if (parts.size() != 4 || parts[0] != "Rohde&Schwarz" || std::ranges::find(models, parts[1]) == models.end()) {
    return std::nullopt;
  }
  return Identity{std::string{parts[1]}, std::string{parts[2]}, std::string{parts[3]}};
}

double top_frequency_hz(std::string_view model) {
  if (model == "FSH4") {
    return 3.6e9;
  }
  if (model == "FSH8") {
    return 8e9;
  }
  if (model == "FSH13") {
    return 13.6e9;
  }
  return 20e9;
}

std::string canonical_key(FshLocator const &locator) { return lower(locator.host) + ":" + std::to_string(locator.port); }

std::optional<double> real_of(Value const &value) {
  if (auto const *number = std::get_if<double>(&value)) {
    return *number;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value)) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

bool value_equals(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &a) -> bool {
        using T = std::decay_t<decltype(a)>;
        if constexpr (std::is_same_v<T, Table>) {
          auto const &b = std::get<Table>(right);
          return a.columns == b.columns && a.rows == b.rows;
        } else {
          return a == std::get<T>(right);
        }
      },
      left);
}

// Numbers are equal when |a - b| <= 1e-6 + 1e-9 |a| (§2c); other values by equality.
bool same_value(Value const &requested, Value const &read_back) {
  auto const a = real_of(requested);
  auto const b = real_of(read_back);
  if (a && b && requested.index() == read_back.index()) {
    return std::abs(*a - *b) <= 1e-6 + 1e-9 * std::abs(*a);
  }
  return value_equals(requested, read_back);
}

// The ids of the parameters, in schema order.
constexpr std::array<std::string_view, 32> readable{
    "mode",          "sweep.start",         "sweep.stop",       "sweep.center",     "sweep.span",    "sweep.points",
    "rbw",           "rbw.auto",            "vbw",              "vbw.auto",         "detector",      "trace[1].mode",
    "trace[1].average_count", "unit.power", "ref_level",        "ref_level.offset", "display.range", "attenuation",
    "attenuation.auto", "preamp",           "sweep_time",       "sweep_time.auto",  "continuous",
    "correction.transducer[1].state", "correction.transducer[1].select", "correction.transducer[1].unit",
    "correction.transducer[2].state", "correction.transducer[2].select", "correction.transducer[2].unit",
    "options",       "power_source",        "battery_percent"};

bool is_spectrum_id(std::string_view id) {
  return id != "mode" && id != "continuous" && id != "options" && id != "power_source" && id != "battery_percent" &&
         id != "sweep.points" && !id.starts_with("correction.transducer");
}

// The bytes the buffer holds once the block the header names plus its `\n` has arrived: the `#`, the digit
// count the header gives, the count and the trailing `\n`; nullopt while the header is not readable yet or is
// no `#` with a digit count — a reply whose first two bytes are no header is reported by the parse.
std::optional<std::size_t> real32_block_size(std::string_view bytes) {
  if (bytes.size() < 2 || bytes[0] != '#' || bytes[1] < '0' || bytes[1] > '9') {
    return std::nullopt;
  }
  std::size_t const digits = static_cast<std::size_t>(bytes[1] - '0');
  if (bytes.size() < 2 + digits) {
    return std::nullopt;
  }
  std::size_t count = 0;
  for (std::size_t i = 2; i < 2 + digits; ++i) {
    if (bytes[i] < '0' || bytes[i] > '9') {
      return std::nullopt;
    }
    count = count * 10 + static_cast<std::size_t>(bytes[i] - '0');
  }
  return count + 3 + digits;
}

// One measurement started with INIT and not yet delivered (§2d).
struct Pending {
  steady_time start;
  wall_time wall_start;
  wall_time wall_end;
  std::uint64_t sequence = 1;
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::string unit; // the level symbol the trace comes in, captured at the start (§2d)
  Values provenance;
  double estimate_s = 0; // T
  bool lost = false;
  steady_time last_report;
  FshFlags flags;
};

// A trace read in progress in continuous mode (§2d): the query written, the bytes of its block read so far, and
// the window, sequence and provenance the frame carries.
struct TraceRead {
  steady_time query_time;
  std::string bytes;
  double center_hz = 0;
  double span_hz = 0;
  double sweep_time_s = 0;
  std::uint64_t sequence = 1;
  std::string unit; // the level symbol the trace comes in, captured at the query (§2d)
  Values provenance;
};

// The plugin's copy of one transducer (fsh.md §2c, §3): the selection, the state and the unit the last
// read holds. `select` is "" while no factor is selected, a file name the catalog holds or — when the
// device's label matches no catalog name — the label as the device answered it.
struct TransducerState {
  std::string select;
  bool state = false;
  std::optional<std::string> unit;
};

enum class Await { none, esr, flags, trace };

class FshDevice final : public Device {
public:
  FshDevice(std::unique_ptr<transport::Stream> stream, FshOptions options)
      : options_{options}, raw_{stream.get()},
        scpi_{std::move(stream), transport::ScpiDialect{"\n", "SYST:ERR?", transport::ScpiErrors::queue, 5000ms},
              [this] { return current_ != nullptr && current_->stop_requested() != StopReason::none; }} {}

  ~FshDevice() override {
    if (pending_) {
      std::ignore = scpi_.write("ABOR"); // leaves no running measurement behind; the reply of an awaited query is not read
    }
    if (real32_) {
      std::ignore = scpi_.write("FORM ASC"); // the instrument is left as the next open found it (§2d)
      real32_ = false;
    }
    if (sweeping_) {
      std::ignore = scpi_.write("INIT:CONT OFF"); // the instrument is left as the next open found it (§2d)
    }
  }

  [[nodiscard]] static Result<std::unique_ptr<Device>>
  open_device(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options);

  Schema schema() override { return schema_; }
  Result<Values> read(std::span<const Id> ids, Progress &progress) override;
  Result<WriteReport> write(Values const &changes, Progress &progress) override;
  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override;
  Result<void> acquire(Sink &sink) override;

private:
  // Makes the running call's Progress the one the Scpi abort callback asks.
  struct Current {
    Current(FshDevice &device, Progress &progress) : device_{device}, previous_{device.current_} { device.current_ = &progress; }
    ~Current() { device_.current_ = previous_; }
    Current(Current const &) = delete;
    Current &operator=(Current const &) = delete;
    FshDevice &device_;
    Progress *previous_;
  };

  static Error lift(transport::Error const &error) { return to_device_error(error); }
  Result<std::string> ask(std::string_view query);
  Result<void> send(std::string_view command);
  Result<void> read_settings();
  Result<void> read_power();
  Result<std::string> read_mode();
  Result<void> read_transducer_state();
  Result<void> read_transducers();
  Result<void> mode_switch(Progress &progress, bool generator_first);
  Result<void> wait_for(Progress &progress, std::chrono::steady_clock::duration duration);
  Result<void> settle(Progress &progress);
  void abandon_reply();
  [[nodiscard]] Result<void> stopped(Progress &progress) const;

  [[nodiscard]] std::string match_selection(std::string_view label) const;
  [[nodiscard]] std::vector<Choice> factor_choices(std::size_t c) const;
  [[nodiscard]] bool holds_factor(std::size_t c, std::string_view name) const;
  [[nodiscard]] std::vector<std::string_view> unit_names() const;
  [[nodiscard]] std::string check_entry(Id const &id, Value const &value, bool write_selects = false, bool state_write = false) const;
  [[nodiscard]] Value value_of(Id const &id) const;
  [[nodiscard]] Values snapshot() const;
  [[nodiscard]] Values provenance_now() const;
  [[nodiscard]] Schema build_schema() const;

  Result<void> check_mode(Sink &sink);
  Result<void> poll_status(Sink &sink);
  void report_changes(Sink &sink, Values const &before); // the values that differ from `before` go to changed (§6.1)
  Result<void> start_measurement(Sink &sink);
  Result<void> step_measurement(Sink &sink);
  Result<void> step_lost(Sink &sink);
  Result<void> process_reply(Sink &sink);
  Result<void> fail_acquire(Error error, Sink &sink);
  void report_progress(Progress &progress);
  [[nodiscard]] double limit_s() const;

  Result<void> acquire_continuous(Sink &sink);
  Result<void> acquire_single(Sink &sink);
  std::optional<Result<void>> continuous_stop(Sink &sink);
  Result<void> poll_continuous(Sink &sink);
  Result<void> start_trace();
  Result<void> read_trace(Sink &sink);
  Result<void> hold_trace(Progress &progress);
  Result<std::optional<Frame>> finish_trace(std::function<std::optional<Result<void>>()> const &stop);
  [[nodiscard]] Frame frame_of_trace(TraceRead const &t, std::vector<float> levels, wall_time when) const;

  FshOptions options_;
  transport::Stream *raw_; // the stream scpi_ owns, for the block reads of §2d; declared before scpi_ so it is set first
  transport::Scpi scpi_;
  Progress *current_ = nullptr;
  Schema schema_;
  std::string model_;
  std::string firmware_;
  std::string options_text_;
  double top_hz_ = 20e9;
  FshSettings s_;
  std::vector<FshTransducerFile> transducer_catalog_; // the `MMEM:CAT?` files of §2b step 6 (fsh.md §3)
  std::array<TransducerState, 2> transducers_;        // the plugin's copy of the two transducers (fsh.md §2c)
  std::string mode_ = "analyzer";
  std::string power_source_ = "mains";
  std::optional<double> battery_;
  bool continuous_ = true;
  bool armed_ = false;
  std::uint64_t sequence_ = 1;
  steady_time last_status_{};

  std::optional<Pending> pending_;
  Await awaiting_ = Await::none;
  steady_time await_since_{};
  std::optional<std::string> reply_; // the reply of the awaited query once read, not yet used

  bool sweeping_ = false;             // the INIT:CONT ON of this watch is in effect (§2d)
  bool real32_ = false;               // the instrument is in FORM REAL,32 (§2d: the watch holds the format)
  steady_time stamp_{};               // when the last stamping command went (§2d)
  std::optional<TraceRead> trace_;    // a trace read in progress (§2d)
  std::optional<Frame> held_;         // a frame finished by read, write or run (§2d)
  FshFlags last_flags_;               // the flags of the last status poll (§2d)
};

Result<std::string> FshDevice::ask(std::string_view query) {
  auto reply = scpi_.query(query);
  if (!reply) {
    return std::unexpected{lift(reply.error())};
  }
  return *std::move(reply);
}

Result<void> FshDevice::send(std::string_view command) {
  if (auto const sent = scpi_.command(command); !sent) {
    return std::unexpected{lift(sent.error())};
  }
  return {};
}

Result<void> FshDevice::stopped(Progress &progress) const {
  if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
    return cancelled("the call was ended");
  }
  return {};
}

// Waits in slices of at most 50 ms, checking for a stop between them (§2b).
Result<void> FshDevice::wait_for(Progress &progress, std::chrono::steady_clock::duration duration) {
  auto const end = std::chrono::steady_clock::now() + duration;
  for (;;) {
    if (auto const ok = stopped(progress); !ok) {
      return ok;
    }
    auto const left = end - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) {
      return {};
    }
    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(left, slice));
  }
}

Result<void> FshDevice::read_settings() {
  auto const reply = ask(settings_query);
  if (!reply) {
    return std::unexpected{reply.error()};
  }
  auto const parsed = parse_fsh_settings(*reply);
  if (!parsed) {
    return std::unexpected{parsed.error()};
  }
  s_ = *parsed;
  return {};
}

Result<void> FshDevice::read_power() {
  auto const source = ask("SYST:POW:SOUR?");
  if (!source) {
    return std::unexpected{source.error()};
  }
  if (*source == "ADAP") {
    power_source_ = "mains";
  } else if (*source == "BATT") {
    power_source_ = "battery";
  } else {
    return std::unexpected{device_error("SYST:POW:SOUR? answers '" + *source + "'")};
  }
  auto const state = ask("SYST:POW:STAT?");
  if (!state) {
    return std::unexpected{state.error()};
  }
  auto const charge = parse_fsh_charge(*state);
  if (!charge) {
    return std::unexpected{charge.error()};
  }
  battery_ = *charge;
  return {};
}

Result<std::string> FshDevice::read_mode() { return ask("INST?"); }

// The state half of the transducer read (§2b step 6): the two selections, then the state and unit of the
// selected factors in one line. The state queries go only for a selected transducer: they get no reply
// while no factor is selected and hang the connection (fsh.md §3).
Result<void> FshDevice::read_transducer_state() {
  std::size_t selected = 0;
  for (std::size_t c = 0; c < 2; ++c) {
    auto const sel = ask(c == 0 ? "CORR:TRAN1:SEL?" : "CORR:TRAN2:SEL?");
    if (!sel) {
      return std::unexpected{sel.error()};
    }
    auto &t = transducers_[c];
    t.select = match_selection(unquote(*sel));
    t.state = !t.select.empty();
    t.unit.reset();
    if (t.state) {
      ++selected;
    }
  }
  if (selected == 0) {
    return {};
  }
  std::string line;
  for (std::size_t c = 0; c < 2; ++c) {
    if (!transducers_[c].state) {
      continue;
    }
    // The `;:` separator as in the settings query: the FSH drops a query that follows a bare `;` (fsh.md §3).
    if (!line.empty()) {
      line += ";:";
    }
    line += std::string{c == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"} + ";:" +
            (c == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?");
  }
  auto const reply = ask(line);
  if (!reply) {
    return std::unexpected{reply.error()};
  }
  auto const values = split(*reply, ';');
  if (values.size() != 2 * selected) {
    return std::unexpected{device_error("the transducer state reply has " + std::to_string(values.size()) +
                                        " values, not " + std::to_string(2 * selected) + ": '" + *reply + "'")};
  }
  std::size_t i = 0;
  for (std::size_t c = 0; c < 2; ++c) {
    if (!transducers_[c].state) {
      continue;
    }
    auto const on = parse_number(values[i++]);
    if (!on || (*on != 0 && *on != 1)) {
      return std::unexpected{device_error("the transducer state reply holds '" + std::string{values[i - 1]} + "', no 0 or 1")};
    }
    transducers_[c].state = *on != 0;
    auto const unit = trim(values[i++]);
    if (unit.empty()) {
      return std::unexpected{device_error("the transducer state reply holds no unit: '" + *reply + "'")};
    }
    transducers_[c].unit = std::string{unit};
  }
  return {};
}

// The transducer read of §2b step 6: the catalog (`MMEM:CDIR?`, `MMEM:CDIR`, `MMEM:CAT?`, `MMEM:CDIR`
// back, in the same round trip as the catalog query), then the state.
Result<void> FshDevice::read_transducers() {
  auto const dir = ask("MMEM:CDIR?");
  if (!dir) {
    return std::unexpected{dir.error()};
  }
  std::string const original{unquote(*dir)};
  if (auto const sent = send("MMEM:CDIR '" + std::string{transducer_dir} + "'"); !sent) {
    return std::unexpected{sent.error()};
  }
  auto const catalog = ask("MMEM:CAT?");
  if (!catalog) {
    return std::unexpected{catalog.error()};
  }
  auto const parsed = parse_fsh_transducer_catalog(*catalog);
  if (!parsed) {
    return std::unexpected{parsed.error()};
  }
  transducer_catalog_ = std::move(*parsed);
  if (auto const back = send("MMEM:CDIR '" + original + "'"); !back) {
    return std::unexpected{back.error()};
  }
  return read_transducer_state();
}

std::string mode_message(std::string_view reply) {
  return "the FSH is in the mode " + std::string{reply} + "; write mode analyzer to return";
}

// The mode switch of §2b: the FSH is deaf for 12-16 s after INST SAN, so INST? is repeated until it answers SAN.
Result<void> FshDevice::mode_switch(Progress &progress, bool generator_first) {
  if (generator_first) { // the generator runs at its kept level until it is lowered (§2b)
    if (auto const lowered = scpi_.command("SOUR:TG:POW -40"); !lowered && lowered.error().status != transport::Status::device) {
      return std::unexpected{lift(lowered.error())};
    }
  }
  auto const end = std::chrono::steady_clock::now() + options_.mode_switch_limit;
  progress.busy_until(end, "switching to the spectrum analyzer");
  auto const leave = [&](Error error) -> Result<void> {
    progress.not_busy();
    return std::unexpected{std::move(error)};
  };
  if (auto const sent = scpi_.write("INST SAN"); !sent) {
    return leave(lift(sent.error()));
  }
  for (;;) {
    if (auto const ok = stopped(progress); !ok) {
      return leave(ok.error());
    }
    auto const left = end - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) {
      return leave(Error{Code::timeout, "fsh: the FSH did not enter the mode SAN in time", ""});
    }
    if (auto const sent = scpi_.write("INST?"); !sent) {
      return leave(lift(sent.error()));
    }
    auto const reply = scpi_.read_reply(std::min<std::chrono::milliseconds>(1000ms, std::chrono::ceil<std::chrono::milliseconds>(left)));
    if (reply && *reply == "SAN") {
      break;
    }
    if (reply) { // the old mode still answers
      if (auto const ok = wait_for(progress, std::min<std::chrono::steady_clock::duration>(300ms, left)); !ok) {
        return leave(ok.error());
      }
    } else if (reply.error().status != transport::Status::timeout) {
      return leave(lift(reply.error()));
    }
  }
  if (auto const ok = wait_for(progress, late_reply_time); !ok) {
    return leave(ok.error());
  }
  if (auto const cleared = send("*CLS"); !cleared) {
    return leave(cleared.error());
  }
  progress.not_busy();
  mode_ = "analyzer";
  return {};
}

// What an abandoned awaited reply leaves of the measurement (§2d): *ESR? may still be running, so the measurement is
// lost and step_lost polls it to its end; once the flags or the trace were asked for, bit 0 is cleared and the next
// acquire starts a new measurement.
void FshDevice::abandon_reply() {
  if (std::exchange(awaiting_, Await::none) == Await::esr) {
    if (pending_) {
      pending_->lost = true;
    }
  } else {
    pending_.reset();
  }
}

// Reads the reply of an awaited query and keeps it for acquire (§2c).
Result<void> FshDevice::settle(Progress &progress) {
  while (awaiting_ != Await::none && !reply_) {
    if (auto const ok = stopped(progress); !ok) {
      return ok;
    }
    auto const reply = scpi_.read_reply(slice);
    if (reply) {
      reply_ = *reply;
    } else if (reply.error().status == transport::Status::timeout) {
      if (std::chrono::steady_clock::now() - await_since_ >= reply_limit) {
        abandon_reply();
        return std::unexpected{Error{Code::timeout, "fsh: no reply within 5 s", ""}};
      }
    } else {
      return std::unexpected{lift(reply.error())};
    }
  }
  return {};
}

// The selection a `SEL?` reply names: the file name when the label is one of the catalog's names, else
// the label as the device answered it (fsh.md §3).
std::string FshDevice::match_selection(std::string_view label) const {
  for (auto const &f : transducer_catalog_) {
    if (f.name == label) {
      return f.name + "." + f.extension;
    }
  }
  return std::string{label};
}

// The choices of one transducer's `.select`: the catalog files of its list, `pritrd` for [1], `sectrd`
// for [2]; the id is the file name, the label the name without the extension (fsh.md §3, §4).
std::vector<Choice> FshDevice::factor_choices(std::size_t c) const {
  std::string_view const extension = c == 0 ? "pritrd" : "sectrd";
  std::vector<Choice> out;
  for (auto const &f : transducer_catalog_) {
    if (f.extension == extension) {
      out.push_back(Choice{f.name + "." + f.extension, f.name, ""});
    }
  }
  return out;
}

bool FshDevice::holds_factor(std::size_t c, std::string_view name) const {
  std::string_view const extension = c == 0 ? "pritrd" : "sectrd";
  for (auto const &f : transducer_catalog_) {
    if (f.extension == extension && f.name + "." + f.extension == name) {
      return true;
    }
  }
  return false;
}

// The units the instrument accepts with the axis in its current unit (fsh.md §3, bench 2026-12-11): the
// five without a field-strength transducer, the dBµV/m family with a dBµV/m axis, dBµA/m alone with a
// dBµA/m axis.
std::vector<std::string_view> FshDevice::unit_names() const {
  if (s_.unit == "DUAM") {
    return {"DUAM"};
  }
  if (s_.unit == "DUVM" || s_.unit == "V_M" || s_.unit == "W_M2") {
    return {"DUVM", "V_M", "W_M2"};
  }
  return {"DBM", "DBUV", "DBMV", "V", "W"};
}

Value FshDevice::value_of(Id const &id) const {
  if (id == "mode") {
    return Value{mode_};
  }
  if (id == "sweep.start") {
    return Value{s_.center_hz - s_.span_hz / 2};
  }
  if (id == "sweep.stop") {
    return Value{s_.center_hz + s_.span_hz / 2};
  }
  if (id == "sweep.center") {
    return Value{s_.center_hz};
  }
  if (id == "sweep.span") {
    return Value{s_.span_hz};
  }
  if (id == "sweep.points") {
    return Value{trace_points};
  }
  if (id == "rbw") {
    return Value{s_.rbw_hz};
  }
  if (id == "rbw.auto") {
    return Value{s_.rbw_auto};
  }
  if (id == "vbw") {
    return Value{s_.vbw_hz};
  }
  if (id == "vbw.auto") {
    return Value{s_.vbw_auto};
  }
  if (id == "detector") {
    return Value{std::string{find_name(detectors, s_.detector).value_or("")}};
  }
  if (id == "trace[1].mode") {
    return Value{std::string{find_name(trace_modes, s_.trace_mode).value_or("")}};
  }
  if (id == "trace[1].average_count") {
    return Value{s_.sweep_count};
  }
  if (id == "unit.power") {
    return Value{s_.unit};
  }
  if (id == "ref_level") {
    return Value{s_.ref_level};
  }
  if (id == "ref_level.offset") {
    return Value{s_.ref_level_offset_db};
  }
  if (id == "display.range") {
    return Value{s_.display_range_db};
  }
  if (id == "attenuation") {
    return Value{s_.attenuation_db};
  }
  if (id == "attenuation.auto") {
    return Value{s_.attenuation_auto};
  }
  if (id == "preamp") {
    return Value{s_.preamp};
  }
  if (id == "sweep_time") {
    return Value{s_.sweep_time_s};
  }
  if (id == "sweep_time.auto") {
    return Value{s_.sweep_time_auto};
  }
  if (id == "continuous") {
    return Value{continuous_};
  }
  if (id == "correction.transducer[1].state" || id == "correction.transducer[2].state") {
    auto const c = id == "correction.transducer[1].state" ? std::size_t{0} : std::size_t{1};
    return Value{transducers_[c].state};
  }
  if (id == "correction.transducer[1].select" || id == "correction.transducer[2].select") {
    auto const c = id == "correction.transducer[1].select" ? std::size_t{0} : std::size_t{1};
    auto const &select = transducers_[c].select;
    return select.empty() ? Value{} : Value{select};
  }
  if (id == "correction.transducer[1].unit" || id == "correction.transducer[2].unit") {
    auto const c = id == "correction.transducer[1].unit" ? std::size_t{0} : std::size_t{1};
    auto const &unit = transducers_[c].unit;
    return unit ? Value{*unit} : Value{};
  }
  if (id == "options") {
    return Value{options_text_};
  }
  if (id == "power_source") {
    return Value{power_source_};
  }
  if (id == "battery_percent") {
    return battery_ ? Value{*battery_} : Value{};
  }
  return Value{};
}

Values FshDevice::snapshot() const {
  Values out;
  for (auto const id : readable) {
    out.emplace_back(Id{id}, value_of(Id{id}));
  }
  return out;
}

Values FshDevice::provenance_now() const {
  Values out;
  for (Parameter const &p : schema_.parameters) {
    if (p.shapes_data && p.access != Access::write) {
      out.emplace_back(p.id, value_of(p.id));
    }
  }
  return out;
}

Parameter real_parameter(Id id, std::string label, std::string description, std::string unit, std::string tag, bool shapes) {
  Parameter p;
  p.id = std::move(id);
  p.label = std::move(label);
  p.description = std::move(description);
  p.type = Type::real;
  p.unit = std::move(unit);
  p.tag = std::move(tag);
  p.shapes_data = shapes;
  return p;
}

Parameter flag_parameter(Id id, std::string label, std::string description, std::string tag, bool shapes, std::string auto_of = {}) {
  Parameter p = real_parameter(std::move(id), std::move(label), std::move(description), "", std::move(tag), shapes);
  p.type = Type::boolean;
  p.auto_of = std::move(auto_of);
  return p;
}

Parameter choice_parameter(Id id, std::string label, std::string description, std::string tag, std::vector<Choice> choices) {
  Parameter p = real_parameter(std::move(id), std::move(label), std::move(description), "", std::move(tag), true);
  p.type = Type::choice;
  p.choices = std::move(choices);
  return p;
}

Schema FshDevice::build_schema() const {
  Schema schema;
  schema.device_label = "R&S " + model_ + " (" + firmware_ + ")";
  auto &out = schema.parameters;

  auto mode = choice_parameter("mode", "Mode", "the instrument mode; only the analyzer mode can be entered.", "device.mode",
                               {Choice{"analyzer", "Spectrum analyzer", ""}, Choice{"network_analyzer", "Network analyzer", ""},
                                Choice{"other", "Other", ""}});
  out.push_back(std::move(mode));

  auto window = [&](Id id, char const *label, char const *description, char const *tag, double low) {
    auto p = real_parameter(std::move(id), label, description, "Hz", tag, true);
    p.ranges = {Range{low, top_hz_, 0}};
    out.push_back(std::move(p));
  };
  window("sweep.start", "Start", "the low edge of the sweep window.", "spectrum.start", 0);
  window("sweep.stop", "Stop", "the high edge of the sweep window.", "spectrum.stop", 0);
  window("sweep.center", "Center", "the middle of the window; the span stays.", "spectrum.center", 9e3);
  auto span = real_parameter("sweep.span", "Span", "the width of the window; the center stays; 0 is zero span.", "Hz", "spectrum.span", true);
  span.ranges = {Range{0, 0, 0}, Range{10, top_hz_, 0}};
  out.push_back(std::move(span));

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per trace; the FSH always sweeps 631.";
  points.type = Type::integer;
  points.allowed = {static_cast<double>(trace_points)};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  out.push_back(std::move(points));

  auto rbw = real_parameter("rbw", "RBW", "the resolution bandwidth; the FSH rounds other values.", "Hz", "spectrum.rbw", true);
  rbw.allowed = {1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 200e3, 300e3, 1e6, 3e6, 5e6};
  out.push_back(std::move(rbw));
  out.push_back(flag_parameter("rbw.auto", "RBW auto", "the FSH picks the RBW from the span.", "", true, "rbw"));
  auto vbw = real_parameter("vbw", "VBW", "the video bandwidth; the FSH rounds other values.", "Hz", "spectrum.vbw", true);
  vbw.allowed = {1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6};
  out.push_back(std::move(vbw));
  out.push_back(flag_parameter("vbw.auto", "VBW auto", "the FSH couples the VBW to the RBW.", "", true, "vbw"));

  out.push_back(choice_parameter("detector", "Detector", "the detector; the trace mode may couple it.", "spectrum.detector",
                                 {Choice{"auto_peak", "Auto peak", "peak"}, Choice{"peak", "Positive peak", "peak"},
                                  Choice{"neg_peak", "Negative peak", "neg_peak"}, Choice{"sample", "Sample", "sample"},
                                  Choice{"rms", "RMS", "rms"}}));
  out.push_back(choice_parameter("trace[1].mode", "Trace mode", "what the trace does over the sweeps.", "spectrum.trace_mode",
                                 {Choice{"clear_write", "Clear/write", "clear_write"}, Choice{"max_hold", "Max hold", "max_hold"},
                                  Choice{"min_hold", "Min hold", "min_hold"}, Choice{"average", "Average", "average"}}));
  auto count = real_parameter("trace[1].average_count", "Sweep count", "the sweeps one measurement runs for the hold and average modes.", "",
                              "spectrum.average_count", true);
  count.type = Type::integer;
  count.ranges = {Range{1, 999, 1}};
  out.push_back(std::move(count));

  std::vector<Choice> unit_choices;
  for (auto const name : unit_names()) { // the choices follow the axis unit, and with it the transducer state (fsh.md §3)
    unit_choices.push_back(Choice{std::string{name}, std::string{unit_label(name)}, std::string{unit_label(name)}});
  }
  out.push_back(choice_parameter("unit.power", "Unit", "the unit of the level axis; the reference level and the frames follow it.",
                                 "spectrum.level_unit", std::move(unit_choices)));
  auto level = real_parameter("ref_level", "Reference level", "the top of the display; with automatic attenuation it sets the attenuation.",
                              std::string{unit_label(s_.unit)}, "spectrum.ref_level", true);
  if (s_.unit != "DUVM" && s_.unit != "V_M" && s_.unit != "W_M2" && s_.unit != "DUAM") {
    // The range follows the unit, like the value (fsh.md §4); the field units have none: their conversion to
    // dBm depends on the factor the device holds (fsh.md §3).
    level.ranges = {Range{from_dbm(-120, s_.unit), from_dbm(30, s_.unit), 0}};
  }
  out.push_back(std::move(level));
  auto offset = real_parameter("ref_level.offset", "Level offset", "a gain or loss in front of the input that the levels include.", "dB", "", true);
  offset.ranges = {Range{-200, 200, 0}};
  out.push_back(std::move(offset));
  auto display_range =
      real_parameter("display.range", "Display range", "the level span from the reference level down.", "dB", "spectrum.display_range",
                     false);
  display_range.ranges = {Range{1, 150, 0}};
  out.push_back(std::move(display_range));
  auto attenuation = real_parameter("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{0, 40, 5}};
  out.push_back(std::move(attenuation));
  out.push_back(flag_parameter("attenuation.auto", "Attenuation auto", "the FSH picks the attenuation from the reference level.", "", true,
                               "attenuation"));
  out.push_back(flag_parameter("preamp", "Preamp", "the preamplifier at the input.", "spectrum.preamp", true));
  auto sweep_time = real_parameter("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{0, 1000, 0}};
  out.push_back(std::move(sweep_time));
  out.push_back(flag_parameter("sweep_time.auto", "Sweep time auto", "the FSH picks the sweep time.", "", true, "sweep_time"));
  out.push_back(flag_parameter("continuous", "Continuous", "measures while watched; off: only when armed.", "spectrum.continuous", false));

  for (std::size_t c = 0; c < 2; ++c) { // the two transducers of fsh.md §4, in schema order state, select, unit
    auto const number = std::to_string(c + 1);
    auto const which = std::string{c == 0 ? "Primary" : "Secondary"};
    out.push_back(flag_parameter("correction.transducer[" + number + "].state", which + " on",
                                 "the " + std::string{c == 0 ? "primary" : "secondary"} + " transducer factor is applied.",
                                 "correction.transducer", true));
    out.push_back(choice_parameter("correction.transducer[" + number + "].select", which + " factor",
                                   "the factor the FSH applies; the choices are the FSH's catalog (fsh.md §3).",
                                   "correction.transducer", factor_choices(c)));
    auto unit = real_parameter("correction.transducer[" + number + "].unit", which + " unit",
                               "the unit of the selected factor; nothing while no factor is selected.", "",
                               "correction.transducer", true);
    unit.type = Type::text;
    unit.access = Access::read;
    out.push_back(std::move(unit));
  }

  Parameter options;
  options.id = "options";
  options.label = "Options";
  options.description = "the options the FSH reports.";
  options.type = Type::text;
  options.access = Access::read;
  out.push_back(std::move(options));
  auto source = choice_parameter("power_source", "Power source", "where the FSH gets its power.", "", {Choice{"mains", "Mains", ""}, Choice{"battery", "Battery", ""}});
  source.access = Access::read;
  source.shapes_data = false;
  out.push_back(std::move(source));
  auto charge = real_parameter("battery_percent", "Battery", "the battery charge; no value without a battery.", "%", "", false);
  charge.access = Access::read;
  charge.ranges = {Range{0, 100, 0}};
  out.push_back(std::move(charge));

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one measurement; its frame comes from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));
  return schema;
}

Result<Values> FshDevice::read(std::span<const Id> ids, Progress &progress) {
  Current current{*this, progress};
  if (trace_) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (auto const ok = settle(progress); !ok) {
    return std::unexpected{ok.error()};
  }
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if (wanted.empty()) {
    for (auto const id : readable) {
      wanted.emplace_back(id);
    }
  }
  bool need_settings = false;
  bool need_mode = false;
  bool need_power = false;
  bool need_transducers = false;
  for (Id const &id : wanted) {
    if (std::ranges::find(readable, id) == readable.end()) {
      return std::unexpected{Error{Code::invalid_argument, "fsh: not a readable parameter", id}};
    }
    need_settings = need_settings || is_spectrum_id(id);
    need_mode = need_mode || id == "mode";
    need_power = need_power || id == "power_source" || id == "battery_percent";
    need_transducers = need_transducers || id.starts_with("correction.transducer");
  }
  Values const before = provenance_now();
  if (need_mode) {
    auto const reply = read_mode();
    if (!reply) {
      return std::unexpected{reply.error()};
    }
    if (*reply != "SAN") {
      return std::unexpected{device_error(mode_message(*reply), "mode")};
    }
    mode_ = "analyzer";
  }
  if (need_settings) {
    if (auto const ok = read_settings(); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (need_power) {
    if (auto const ok = read_power(); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (need_transducers) {
    // The read of every id re-reads the catalog and the state; a targeted read queries the state against
    // the catalog the open or the last refresh read (§2c).
    if (auto const ok = ids.empty() ? read_transducers() : read_transducer_state(); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (!std::ranges::equal(before, provenance_now(), [](auto const &a, auto const &b) { return value_equals(a.second, b.second); })) {
    ++sequence_; // a shaping value changed on the device (§6.1)
  }
  Values out;
  for (Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// What is wrong with a requested value, "" when nothing (fsh.md §2c). `write_selects` and `state_write` describe
// the rest of the write: a `.state` entry whose factor the same write selects first, and a `unit.power` entry whose
// transducer the write switches — the axis may move, so its unit goes against the manual's list.
std::string FshDevice::check_entry(Id const &id, Value const &value, bool write_selects, bool state_write) const {
  static std::set<std::string_view> const reals{"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "rbw", "vbw",
                                                "ref_level", "ref_level.offset", "display.range", "attenuation", "sweep_time"};
  static std::set<std::string_view> const flags{"rbw.auto", "vbw.auto", "attenuation.auto", "preamp", "sweep_time.auto", "continuous"};
  if (id == "options" || id == "power_source" || id == "battery_percent") {
    return id + " is read-only";
  }
  if (id.starts_with("correction.transducer")) {
    auto const c = id.starts_with("correction.transducer[1]") ? std::size_t{0} : std::size_t{1};
    if (id.ends_with(".unit")) {
      return id + " is read-only";
    }
    if (id.ends_with(".state")) {
      if (!std::holds_alternative<bool>(value)) {
        return id + ": true or false is expected";
      }
      // The plugin sends no transducer command while no factor is selected: the instrument answers the
      // state queries with an execution error there and hangs the connection (fsh.md §3).
      return transducers_[c].select.empty() && !write_selects ? id + ": no factor is selected; select one first" : "";
    }
    auto const *text = std::get_if<std::string>(&value);
    if (text == nullptr) {
      return id + ": a factor name is expected";
    }
    return holds_factor(c, *text) ? "" : id + ": not a factor the FSH holds";
  }
  if (reals.contains(id)) {
    auto const number = real_of(value);
    if (!number) {
      return id + ": a number is expected";
    }
    return std::isfinite(*number) ? "" : id + ": the number is not finite";
  }
  if (flags.contains(id)) {
    return std::holds_alternative<bool>(value) ? "" : id + ": true or false is expected";
  }
  if (id == "sweep.points") {
    auto const *whole = std::get_if<std::int64_t>(&value);
    if (whole == nullptr) {
      return id + ": a whole number is expected";
    }
    return *whole == trace_points ? "" : id + ": the FSH sweeps 631 points";
  }
  if (id == "trace[1].average_count") {
    return std::holds_alternative<std::int64_t>(value) ? "" : id + ": a whole number is expected";
  }
  auto const *text = std::get_if<std::string>(&value);
  if (id == "mode") {
    if (text == nullptr || (*text != "analyzer" && *text != "network_analyzer" && *text != "other")) {
      return id + ": analyzer, network_analyzer or other is expected";
    }
    return *text == "analyzer" ? "" : id + ": only the analyzer mode can be entered (P7a)";
  }
  if (id == "detector") {
    return text != nullptr && find_scpi(detectors, *text) ? "" : id + ": not one of the detectors";
  }
  if (id == "trace[1].mode") {
    return text != nullptr && find_scpi(trace_modes, *text) ? "" : id + ": not one of the trace modes";
  }
  if (id == "unit.power") {
    if (state_write) {
      // The write switches a transducer and the axis may move to its unit, so the manual's whole list goes
      // and the instrument refuses what its final state does not accept (§2c, fsh.md §3).
      return text != nullptr && find_name(units, *text) ? "" : id + ": not one of the units";
    }
    auto const allowed = unit_names();
    return text != nullptr && std::ranges::find(allowed, *text) != allowed.end() ? "" : id + ": not one of the units";
  }
  return id + ": no such parameter";
}

Result<WriteReport> FshDevice::write(Values const &changes, Progress &progress) {
  Current current{*this, progress};
  if (trace_) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (auto const ok = settle(progress); !ok) {
    return std::unexpected{ok.error()};
  }
  WriteReport report;
  auto &results = report.results;
  bool const state_write = std::ranges::any_of(changes, [](auto const &entry) {
    return entry.first.starts_with("correction.transducer") && entry.first.ends_with(".state");
  });
  std::map<std::string, std::size_t> valid; // id -> index of the entries the plugin accepts
  std::vector<std::size_t> deferred;        // the transducer .state entries: validated after the selections (§2c)
  for (std::size_t i = 0; i < changes.size(); ++i) {
    auto const &[id, value] = changes[i];
    if (id.starts_with("correction.transducer") && id.ends_with(".state")) {
      deferred.push_back(i);
      results.push_back(WriteResult{id, Outcome::applied, Value{}, ""}); // the placeholder; the pass below sets it
      continue;
    }
    auto const problem = check_entry(id, value, false, state_write);
    results.push_back(WriteResult{id, problem.empty() ? Outcome::applied : Outcome::rejected, Value{}, problem});
    if (problem.empty()) {
      valid[id] = i;
    }
  }
  for (std::size_t i : deferred) {
    auto const &[id, value] = changes[i];
    auto const select_id =
        "correction.transducer[" + std::to_string(id.starts_with("correction.transducer[1]") ? 1 : 2) + "].select";
    auto const problem = check_entry(id, value, valid.contains(select_id));
    results[i] = WriteResult{id, problem.empty() ? Outcome::applied : Outcome::rejected, Value{}, problem};
    if (problem.empty()) {
      valid[id] = i;
    }
  }
  auto const has = [&](char const *id) { return valid.contains(id); };
  auto const entry = [&](char const *id) -> Value const & { return changes[valid.at(id)].second; };
  auto const number = [&](char const *id) { return *real_of(entry(id)); };
  auto const flag = [&](char const *id) { return std::get<bool>(entry(id)); };
  auto const on_off = [&](char const *id) { return flag(id) ? "ON" : "OFF"; };

  // The window acts in request order on the center and span of the last settings query (§2c). An edge entry that
  // would leave the span negative collapses the window onto the written edge — 10 Hz the smallest span the FSH
  // accepts; a negative sweep.span rejects every window entry, there is no edge to keep.
  double center = s_.center_hz;
  double span = s_.span_hz;
  bool window_coerced = false;
  bool window_rejected = false;
  std::vector<std::size_t> window;
  for (std::size_t i = 0; i < changes.size(); ++i) {
    auto const &id = changes[i].first;
    if (!valid.contains(id) || valid[id] != i || !(id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span")) {
      continue;
    }
    window.push_back(i);
    double const wanted = *real_of(changes[i].second);
    double const start = center - span / 2;
    double const stop = center + span / 2;
    if (id == "sweep.start") {
      if (wanted > stop) { // the written edge wins, the other edge moves toward it (§2c)
        span = min_span_hz;
        center = wanted + min_span_hz / 2;
        window_coerced = true;
      } else {
        span = stop - wanted;
        center = (wanted + stop) / 2;
        window_coerced = false; // a later edge entry that lands as written ends the collapse
      }
    } else if (id == "sweep.stop") {
      if (wanted < start) {
        span = min_span_hz;
        center = wanted - min_span_hz / 2;
        window_coerced = true;
      } else {
        window_coerced = false; // a later edge entry that lands as written ends the collapse
        span = wanted - start;
        center = (start + wanted) / 2;
      }
    } else if (id == "sweep.center") {
      center = wanted;
    } else {
      if (wanted < 0) {
        window_rejected = true;
      }
      span = wanted;
    }
  }
  if (window_rejected) {
    for (std::size_t const i : window) {
      results[i] = WriteResult{changes[i].first, Outcome::rejected, Value{}, changes[i].first + ": the window must end above its start"};
      valid.erase(changes[i].first);
    }
  }

  // The commands in the order of §2c; each belongs to the entries that asked for it.
  struct Command {
    std::string text;
    std::vector<std::size_t> entries;
    int transducer = -1;    // 0 or 1: the command belongs to this transducer (§2c)
    bool is_select = false; // a SELect command rather than a state one
  };
  std::vector<Command> commands;
  auto const add = [&](std::string text, std::initializer_list<char const *> ids, int transducer = -1, bool is_select = false) {
    Command command{std::move(text), {}, transducer, is_select};
    for (auto const *id : ids) {
      if (has(id)) {
        command.entries.push_back(valid.at(id));
      }
    }
    if (!command.entries.empty()) {
      commands.push_back(std::move(command));
    }
  };
  // The transducers of §2c position (2): SELect before the state whatever the request order, and both
  // before unit.power — a field-strength factor moved the axis when it is switched on (§3).
  if (has("correction.transducer[1].select")) {
    add("CORR:TRAN1:SEL '" + std::get<std::string>(entry("correction.transducer[1].select")) + "'",
        {"correction.transducer[1].select"}, 0, true);
  }
  if (has("correction.transducer[1].state")) {
    add(std::string{"CORR:TRAN1 "} + on_off("correction.transducer[1].state"), {"correction.transducer[1].state"}, 0);
  }
  if (has("correction.transducer[2].select")) {
    add("CORR:TRAN2:SEL '" + std::get<std::string>(entry("correction.transducer[2].select")) + "'",
        {"correction.transducer[2].select"}, 1, true);
  }
  if (has("correction.transducer[2].state")) {
    add(std::string{"CORR:TRAN2 "} + on_off("correction.transducer[2].state"), {"correction.transducer[2].state"}, 1);
  }
  if (has("unit.power")) {
    add("UNIT:POW " + std::get<std::string>(entry("unit.power")), {"unit.power"});
  }
  if (!window_rejected && !window.empty()) {
    add("FREQ:SPAN " + format("%.3f", span), {"sweep.start", "sweep.stop", "sweep.span"});
    add("FREQ:CENT " + format("%.3f", center), {"sweep.start", "sweep.stop", "sweep.center"});
  }
  if (has("rbw.auto")) {
    add(std::string{"BAND:AUTO "} + on_off("rbw.auto"), {"rbw.auto"});
  }
  if (has("rbw")) {
    add("BAND " + format("%.0f", number("rbw")), {"rbw"});
  }
  if (has("vbw.auto")) {
    add(std::string{"BAND:VID:AUTO "} + on_off("vbw.auto"), {"vbw.auto"});
  }
  if (has("vbw")) {
    add("BAND:VID " + format("%.0f", number("vbw")), {"vbw"});
  }
  if (has("trace[1].mode")) {
    add("DISP:TRAC:MODE " + std::string{*find_scpi(trace_modes, std::get<std::string>(entry("trace[1].mode")))}, {"trace[1].mode"});
  }
  if (has("trace[1].average_count")) {
    add("SWE:COUN " + std::to_string(std::get<std::int64_t>(entry("trace[1].average_count"))), {"trace[1].average_count"});
  }
  if (has("detector")) {
    add("DET " + std::string{*find_scpi(detectors, std::get<std::string>(entry("detector")))}, {"detector"});
  }
  if (has("attenuation.auto") && flag("attenuation.auto")) {
    add("INP:ATT:AUTO ON", {"attenuation.auto"});
  }
  if (has("ref_level.offset")) {
    add("DISP:TRAC:Y:RLEV:OFFS " + format("%g", number("ref_level.offset")), {"ref_level.offset"});
  }
  if (has("ref_level")) {
    add("DISP:TRAC:Y:RLEV " + format("%g", number("ref_level")), {"ref_level"});
  }
  if (has("display.range")) {
    add("DISP:TRAC:Y " + format("%g", number("display.range")), {"display.range"});
  }
  if (has("attenuation.auto") && !flag("attenuation.auto")) {
    add("INP:ATT:AUTO OFF", {"attenuation.auto"});
  }
  if (has("attenuation")) {
    add("INP:ATT " + format("%g", number("attenuation")), {"attenuation"});
  }
  if (has("preamp")) {
    add(std::string{"INP:GAIN:STAT "} + on_off("preamp"), {"preamp"});
  }
  if (has("sweep_time.auto")) {
    add(std::string{"SWE:TIME:AUTO "} + on_off("sweep_time.auto"), {"sweep_time.auto"});
  }
  if (has("sweep_time")) {
    add("SWE:TIME " + format("%g", number("sweep_time")), {"sweep_time"});
  }

  Values const before = snapshot();
  bool sent = false;
  bool shapes_sent = false;
  // The schema's shapes_data flag tells which ids move the sequence or drop a measurement (§2c); the display range
  // and continuous shape no data.
  auto const is_shapes = [this](std::string_view id) {
    auto const parameter = std::ranges::find(schema_.parameters, id, &Parameter::id);
    return parameter != schema_.parameters.end() && parameter->shapes_data;
  };
  bool const shapes_entry = std::ranges::any_of(valid, [this, &is_shapes](auto const &item) { return is_shapes(item.first); });
  if (pending_ && shapes_entry) { // the write drops the measurement (§4.2)
    if (auto const aborted = send("ABOR"); !aborted) {
      return std::unexpected{aborted.error()};
    }
    if (auto const cleared = send("*CLS"); !cleared) {
      return std::unexpected{cleared.error()};
    }
    pending_.reset();
    awaiting_ = Await::none;
    reply_.reset();
  }
  if (has("mode")) {
    auto const reply = read_mode();
    if (!reply) {
      return std::unexpected{reply.error()};
    }
    if (*reply != "SAN") {
      if (auto const switched = mode_switch(progress, true); !switched) {
        return std::unexpected{switched.error()};
      }
      sent = shapes_sent = true;
    } else {
      mode_ = "analyzer";
    }
  }
  std::array<bool, 2> sel_sent{false, false};   // the SEL commands the FSH accepted (§2c)
  std::array<bool, 2> state_sent{false, false}; // the state commands it accepted
  for (Command const &command : commands) {
    auto const done = scpi_.command(command.text);
    sent = true;
    // The sequence rises for a command of a shapes_data parameter only; the display range command shapes no data (§2c).
    shapes_sent = shapes_sent || std::ranges::any_of(
                                     command.entries,
                                     [this, &changes, &is_shapes](std::size_t i) { return is_shapes(changes[i].first); });
    if (!done) {
      if (done.error().status != transport::Status::device) {
        return std::unexpected{lift(done.error())};
      }
      for (std::size_t const i : command.entries) {
        results[i] = WriteResult{changes[i].first, Outcome::rejected, Value{}, lift(done.error()).message};
      }
    } else if (command.transducer >= 0) {
      if (command.is_select) {
        sel_sent[static_cast<std::size_t>(command.transducer)] = true;
      } else {
        state_sent[static_cast<std::size_t>(command.transducer)] = true;
      }
    }
  }
  // The read-back of §2c: the written file names of the accepted SEL commands, then STAT? after a .state
  // entry and STAT? plus UNIT? after a .select entry, in one line (safe: a factor is selected then).
  if (sel_sent[0]) {
    transducers_[0].select = std::get<std::string>(entry("correction.transducer[1].select"));
  }
  if (sel_sent[1]) {
    transducers_[1].select = std::get<std::string>(entry("correction.transducer[2].select"));
  }
  std::string line;
  std::vector<std::size_t> read_back;
  for (std::size_t c = 0; c < 2; ++c) {
    if (!sel_sent[c] && !state_sent[c]) {
      continue;
    }
    read_back.push_back(c);
    if (!line.empty()) {
      line += ";:"; // the separator of the settings query: a bare `;` drops the query that follows (fsh.md §3)
    }
    line += std::string{c == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"};
    if (sel_sent[c]) {
      line += ";:" + std::string{c == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?"};
    }
  }
  if (!line.empty()) {
    auto const reply = ask(line);
    if (!reply) {
      return std::unexpected{reply.error()};
    }
    auto const values = split(*reply, ';');
    std::size_t expected = 0;
    for (std::size_t c : read_back) {
      expected += sel_sent[c] ? std::size_t{2} : std::size_t{1};
    }
    if (values.size() != expected) {
      return std::unexpected{device_error("the transducer read-back reply has " + std::to_string(values.size()) +
                                          " values, not " + std::to_string(expected) + ": '" + *reply + "'")};
    }
    std::size_t i = 0;
    for (std::size_t c : read_back) {
      auto const on = parse_number(values[i]);
      if (!on || (*on != 0 && *on != 1)) {
        return std::unexpected{device_error("the transducer read-back holds '" + std::string{values[i]} + "', no 0 or 1")};
      }
      transducers_[c].state = *on != 0;
      ++i;
      if (sel_sent[c]) {
        auto const unit = trim(values[i]);
        if (unit.empty()) {
          return std::unexpected{device_error("the transducer read-back holds no unit: '" + *reply + "'")};
        }
        transducers_[c].unit = std::string{unit};
        ++i;
      }
    }
  }
  if (has("continuous")) {
    continuous_ = flag("continuous");
    if (!continuous_ && sweeping_) {
      std::ignore = scpi_.write("INIT:CONT OFF"); // unchecked, no read-back (§2c)
      sweeping_ = false;
    }
  }
  std::string const unit_before = s_.unit;
  if (sent) {
    if (auto const ok = read_settings(); !ok) {
      return std::unexpected{ok.error()};
    }
    if (s_.unit != unit_before) {
      schema_ = build_schema(); // a unit change is a schema change: the ref_level unit string follows (fsh.md §2c)
      report.schema_changed = true;
    }
    if (sweeping_) {
      stamp_ = std::chrono::steady_clock::now(); // the first frame after this write waits one sweep time + 100 ms (§2d)
    }
  }
  for (std::size_t i = 0; i < changes.size(); ++i) {
    if (results[i].outcome == Outcome::rejected) {
      continue;
    }
    results[i].value = value_of(changes[i].first);
    if (window_coerced && std::ranges::find(window, i) != window.end()) {
      // The entries of a coerced window write report the window the FSH holds, whatever the read-back equality
      // would say (§2c).
      results[i].outcome = Outcome::coerced;
    } else if (!same_value(changes[i].second, results[i].value)) {
      results[i].outcome = Outcome::coerced;
    }
  }
  bool shapes_changed = shapes_sent;
  auto const after = snapshot();
  for (std::size_t i = 0; i < after.size(); ++i) {
    if (!value_equals(before[i].second, after[i].second)) {
      report.changed.push_back(after[i]);
      shapes_changed = shapes_changed || is_shapes(after[i].first);
    }
  }
  if (shapes_changed) {
    ++sequence_;
    held_.reset(); // a write that changes a shapes_data value drops the held frame (§2c)
  }
  report.settings_sequence = sequence_;
  return report;
}

Result<Values> FshDevice::run(Id const &action, Values const &, Progress &progress) {
  Current current{*this, progress};
  if (trace_) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok) {
      return std::unexpected{ok.error()};
    }
  }
  if (auto const ok = settle(progress); !ok) {
    return std::unexpected{ok.error()};
  }
  if (action != "single_sweep") {
    return std::unexpected{Error{Code::invalid_argument, "fsh: no such action", action}};
  }
  armed_ = true;
  return Values{};
}

double FshDevice::limit_s() const {
  return std::max(std::chrono::duration<double>(options_.sweep_limit_floor).count(), 2 * (pending_ ? pending_->estimate_s : 0));
}

void FshDevice::report_progress(Progress &progress) {
  auto const now = std::chrono::steady_clock::now();
  if (now - pending_->last_report >= progress_interval) {
    pending_->last_report = now;
    auto const elapsed = std::chrono::duration<double>(now - pending_->start).count();
    progress.report(std::min(0.99, elapsed / pending_->estimate_s), "sweep");
  }
}

Result<void> FshDevice::check_mode(Sink &sink) {
  auto const reply = read_mode();
  if (!reply) {
    return std::unexpected{reply.error()};
  }
  if (*reply == "SAN") {
    if (mode_ != "analyzer") {
      mode_ = "analyzer";
      ++sequence_;
      sink.changed({{Id{"mode"}, Value{mode_}}}, sequence_);
    }
    return {};
  }
  mode_ = *reply == "NAN" ? "network_analyzer" : "other";
  ++sequence_;
  sink.changed({{Id{"mode"}, Value{mode_}}}, sequence_);
  return std::unexpected{device_error(mode_message(*reply), "mode")};
}

void FshDevice::report_changes(Sink &sink, Values const &before) {
  Values changed;
  bool shapes = false;
  auto const after = snapshot();
  for (std::size_t i = 0; i < after.size(); ++i) {
    if (!value_equals(before[i].second, after[i].second)) {
      changed.push_back(after[i]);
      auto const parameter = std::ranges::find(schema_.parameters, after[i].first, &Parameter::id);
      shapes = shapes || (parameter != schema_.parameters.end() && parameter->shapes_data);
    }
  }
  if (!changed.empty()) {
    if (shapes) {
      ++sequence_; // a shapes_data value changed on the device (§6.1)
    }
    sink.changed(std::move(changed), sequence_);
  }
}

Result<void> FshDevice::poll_status(Sink &sink) {
  Values const before = snapshot();
  std::string const unit = s_.unit;
  if (auto const ok = read_settings(); !ok) {
    return ok;
  }
  if (auto const ok = read_power(); !ok) {
    return ok;
  }
  last_status_ = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (s_.unit != unit) {
    schema_ = build_schema(); // the schema's ref_level unit follows the selection
    sink.schema_changed();    // a unit change on the front panel is a schema change too (device model §4.3)
  }
  return {};
}

Result<void> FshDevice::start_measurement(Sink &sink) {
  if (real32_) {
    std::ignore = scpi_.write("FORM ASC"); // the single measurement reads the trace in ASCII (§2d)
    real32_ = false;
  }
  if (auto const sent = scpi_.write("*CLS;:INIT;*OPC"); !sent) {
    return std::unexpected{lift(sent.error())};
  }
  Pending p;
  p.start = std::chrono::steady_clock::now();
  p.wall_start = std::chrono::system_clock::now();
  p.sequence = sequence_;
  p.center_hz = s_.center_hz;
  p.span_hz = s_.span_hz;
  p.sweep_time_s = s_.sweep_time_s;
  p.unit = std::string{unit_label(s_.unit)};
  p.provenance = provenance_now();
  p.estimate_s = static_cast<double>(std::max<std::int64_t>(1, s_.sweep_count)) * (s_.sweep_time_s + sweep_overhead_s);
  p.last_report = p.start;
  armed_ = false;
  pending_ = std::move(p);
  awaiting_ = Await::none;
  reply_.reset();
  sink.report(0, "sweep");
  return {};
}

Result<void> FshDevice::fail_acquire(Error error, Sink &sink) {
  if (error.code == Code::cancelled) {
    if (auto const stop = sink.stop_requested(); stop == StopReason::pause || stop == StopReason::idle) {
      return {}; // an abort of a wait for a pause or idle ends the call without an error
    }
  }
  return std::unexpected{std::move(error)};
}

Result<void> FshDevice::process_reply(Sink &sink) {
  std::string const reply = *std::exchange(reply_, std::nullopt);
  auto const kind = std::exchange(awaiting_, Await::none);
  Pending &p = *pending_;
  if (kind == Await::esr) {
    unsigned bits = 0;
    auto const text = trim(reply);
    if (std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
      pending_.reset();
      return std::unexpected{device_error("*ESR? answers '" + reply + "'")};
    }
    if ((bits & error_bits) != 0) {
      pending_.reset();
      auto const queue = scpi_.check_errors();
      return std::unexpected{device_error("the FSH reports an error during the measurement (event status " + reply + ")" +
                                          (queue ? "" : ": " + queue.error().message))};
    }
    if ((bits & 1U) != 0) {
      p.wall_end = std::chrono::system_clock::now();
      if (auto const sent = scpi_.write("STAT:QUES?;:STAT:QUES:POW?"); !sent) {
        return std::unexpected{lift(sent.error())};
      }
      awaiting_ = Await::flags;
      await_since_ = std::chrono::steady_clock::now();
    } else {
      std::this_thread::sleep_for(poll_interval);
    }
    return {};
  }
  if (kind == Await::flags) {
    auto const flags = fsh_flags(reply);
    if (!flags) {
      pending_.reset();
      return std::unexpected{flags.error()};
    }
    p.flags = *flags;
    if (auto const sent = scpi_.write("TRAC:DATA? TRACE1"); !sent) {
      return std::unexpected{lift(sent.error())};
    }
    awaiting_ = Await::trace;
    await_since_ = std::chrono::steady_clock::now();
    return {};
  }
  auto levels = parse_fsh_trace(reply);
  if (!levels) {
    pending_.reset();
    return std::unexpected{levels.error()};
  }
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = p.sequence;
  frame.time_start = p.wall_start;
  frame.time = p.wall_end;
  if (p.span_hz == 0) { // zero span: the axis is time (§2d)
    frame.x = Axis{Grid{0, p.sweep_time_s, static_cast<std::uint32_t>(trace_points)}, "s"};
  } else {
    frame.x = Axis{Grid{p.center_hz - p.span_hz / 2, p.center_hz + p.span_hz / 2, static_cast<std::uint32_t>(trace_points)}, "Hz"};
  }
  frame.channels.push_back(Channel{Id{"trace[1]"}, p.unit, std::move(*levels)});
  frame.provenance = std::move(p.provenance);
  frame.uncalibrated = p.flags.uncalibrated;
  frame.overload = p.flags.overload;
  pending_.reset();
  sink.frame(std::move(frame));
  return {};
}

// A measurement that outlived its limit: *ESR? is polled until the FSH has finished it, the trace is not read (§2d step 6).
Result<void> FshDevice::step_lost(Sink &sink) {
  auto const reply = scpi_.query("*ESR?");
  if (!reply) {
    return std::unexpected{lift(reply.error())};
  }
  unsigned bits = 0;
  auto const text = trim(*reply);
  if (std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
    pending_.reset();
    return std::unexpected{device_error("*ESR? answers '" + *reply + "'")};
  }
  if ((bits & error_bits) != 0) {
    pending_.reset();
    auto const queue = scpi_.check_errors();
    return std::unexpected{device_error("the FSH reports an error (event status " + *reply + ")" + (queue ? "" : ": " + queue.error().message))};
  }
  if ((bits & 1U) != 0) {
    pending_.reset();
    return {};
  }
  report_progress(sink);
  std::this_thread::sleep_for(poll_interval);
  return {};
}

Result<void> FshDevice::step_measurement(Sink &sink) {
  report_progress(sink);
  if (pending_->lost) {
    return step_lost(sink);
  }
  if (awaiting_ == Await::none) {
    if (auto const sent = scpi_.write("*ESR?"); !sent) {
      return std::unexpected{lift(sent.error())};
    }
    awaiting_ = Await::esr;
    await_since_ = std::chrono::steady_clock::now();
    reply_.reset();
  }
  if (!reply_) {
    auto const got = scpi_.read_reply(slice);
    if (got) {
      reply_ = *got;
    } else if (got.error().status != transport::Status::timeout) {
      return std::unexpected{lift(got.error())};
    } else if (std::chrono::steady_clock::now() - await_since_ >= reply_limit) {
      abandon_reply();
      return std::unexpected{Error{Code::timeout, "fsh: no reply within 5 s", ""}};
    }
  }
  if (std::chrono::duration<double>(std::chrono::steady_clock::now() - pending_->start).count() > limit_s()) {
    pending_->lost = true; // the measurement is not aborted (§4.5)
    awaiting_ = Await::none;
    reply_.reset();
    return std::unexpected{Error{Code::timeout, "fsh: the measurement did not end in time", ""}};
  }
  return reply_ ? process_reply(sink) : Result<void>{};
}

Result<void> FshDevice::acquire(Sink &sink) {
  Current current{*this, sink};
  if (held_) { // a frame finished by read, write or run is delivered before the call's own work (§2d)
    sink.frame(*held_);
    held_.reset();
  }
  return continuous_ ? acquire_continuous(sink) : acquire_single(sink);
}

// The stop of §2d in the continuous mode: close ends the call with cancelled; idle turns the sweep off and ends
// with Ok; a pause leaves the sweep running and ends with Ok. Nothing while no stop holds.
std::optional<Result<void>> FshDevice::continuous_stop(Sink &sink) {
  auto const stop = sink.stop_requested();
  if (stop == StopReason::none) {
    return std::nullopt;
  }
  if (stop == StopReason::close) {
    return cancelled("acquire was ended by close");
  }
  if (stop == StopReason::idle) {
    if (real32_) {
      std::ignore = scpi_.write("FORM ASC"); // the watch is over; the instrument does not stay in REAL,32 (§2d)
      real32_ = false;
    }
    if (sweeping_) {
      std::ignore = scpi_.write("INIT:CONT OFF"); // the watch is over; the instrument is left as the next open found it (§2d)
      sweeping_ = false;
    }
  }
  return Result<void>{};
}

// The continuous mode of §2d: the FSH sweeps with INIT:CONT ON and every pass reads its newest trace.
Result<void> FshDevice::acquire_continuous(Sink &sink) {
  bool mode_checked = false;
  if (trace_) { // the call begins with a pending trace read: it is finished first, the mode check follows (§2d)
    if (auto const ok = read_trace(sink); !ok) {
      return fail_acquire(ok.error(), sink);
    }
  } else {
    if (auto const ok = check_mode(sink); !ok) {
      return fail_acquire(ok.error(), sink);
    }
    mode_checked = true;
  }
  for (;;) {
    if (auto const stop = continuous_stop(sink); stop) {
      return *stop;
    }
    if (!mode_checked) {
      mode_checked = true;
      if (auto const ok = check_mode(sink); !ok) {
        return fail_acquire(ok.error(), sink);
      }
    }
    if (std::chrono::steady_clock::now() - last_status_ >= options_.status_interval) {
      if (auto const ok = poll_continuous(sink); !ok) {
        return fail_acquire(ok.error(), sink);
      }
    }
    if (!sweeping_) {
      if (auto const sent = scpi_.write("INIT:CONT ON"); !sent) {
        return fail_acquire(lift(sent.error()), sink);
      }
      sweeping_ = true;
      stamp_ = std::chrono::steady_clock::now();
    }
    auto const wait_s = s_.sweep_time_s + 0.1;
    auto last_report = stamp_;
    for (;;) {
      if (auto const stop = continuous_stop(sink); stop) {
        return *stop;
      }
      auto const now = std::chrono::steady_clock::now();
      auto const elapsed = std::chrono::duration<double>(now - stamp_).count();
      if (elapsed >= wait_s) {
        break;
      }
      if (now - last_report >= progress_interval) {
        last_report = now;
        sink.report(std::min(0.99, elapsed / wait_s), "sweep");
      }
      auto const left = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double, std::milli>{(wait_s - elapsed) * 1000.0});
      std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(left, slice));
    }
    if (auto const started = start_trace(); !started) {
      return fail_acquire(started.error(), sink);
    }
    if (auto const ok = read_trace(sink); !ok) {
      return fail_acquire(ok.error(), sink);
    }
  }
}

// The single measurement of §2d: one INIT at a time, its end polled with *ESR?.
Result<void> FshDevice::acquire_single(Sink &sink) {
  bool mode_checked = false;
  for (;;) {
    if (auto const stop = sink.stop_requested(); stop != StopReason::none) {
      return stop == StopReason::close ? cancelled("acquire was ended by close") : Result<void>{};
    }
    if (!pending_) {
      bool const status_due = std::chrono::steady_clock::now() - last_status_ >= options_.status_interval;
      if (!mode_checked || status_due) {
        Result<void> ok = mode_checked ? Result<void>{} : check_mode(sink);
        mode_checked = true;
        if (ok && status_due) {
          ok = poll_status(sink);
        }
        if (!ok) {
          return fail_acquire(ok.error(), sink);
        }
      }
      if (!continuous_ && !armed_) {
        return {};
      }
      if (auto const started = start_measurement(sink); !started) {
        return fail_acquire(started.error(), sink);
      }
      continue;
    }
    if (auto const stepped = step_measurement(sink); !stepped) {
      return fail_acquire(stepped.error(), sink);
    }
  }
}

// The status poll of the continuous mode (§2d step 1): the flags, the reference level, the display range and the unit in
// one round trip, so a front-panel change reaches the plot and the schema; no settings or power query.
Result<void> FshDevice::poll_continuous(Sink &sink) {
  Values const before = snapshot();
  std::string const unit = s_.unit;
  auto const reply = scpi_.query(continuous_poll);
  if (!reply) {
    return std::unexpected{lift(reply.error())};
  }
  auto const poll = parse_fsh_poll(*reply);
  if (!poll) {
    return std::unexpected{poll.error()};
  }
  last_flags_ = poll->flags;
  s_.ref_level = poll->ref_level;
  s_.display_range_db = poll->display_range_db;
  s_.unit = poll->unit;
  last_status_ = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (s_.unit != unit) {
    schema_ = build_schema(); // the schema's ref_level unit follows the selection
    sink.schema_changed();    // a unit change on the front panel is a schema change too (device model §4.3)
  }
  return {};
}

// Writes the trace query of §2d step 4 and captures what its frame carries. The watch holds FORM REAL,32 across its
// frames (§2d): the format is written when the instrument is not already in it, the query on its own every frame.
Result<void> FshDevice::start_trace() {
  if (!real32_) {
    if (auto const sent = scpi_.write("FORM REAL,32"); !sent) {
      return std::unexpected{lift(sent.error())};
    }
    real32_ = true;
  }
  if (auto const sent = scpi_.write("TRAC:DATA? TRACE1"); !sent) {
    return std::unexpected{lift(sent.error())};
  }
  TraceRead t;
  t.query_time = std::chrono::steady_clock::now();
  t.center_hz = s_.center_hz;
  t.span_hz = s_.span_hz;
  t.sweep_time_s = s_.sweep_time_s;
  t.sequence = sequence_;
  t.unit = std::string{unit_label(s_.unit)};
  t.provenance = provenance_now();
  trace_ = std::move(t);
  return {};
}

// The frame of a finished trace read (§2d step 5).
Frame FshDevice::frame_of_trace(TraceRead const &t, std::vector<float> levels, wall_time when) const {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = t.sequence;
  frame.time_start = when;
  frame.time = when;
  if (t.span_hz == 0) { // zero span: the axis is time (§2d)
    frame.x = Axis{Grid{0, t.sweep_time_s, static_cast<std::uint32_t>(trace_points)}, "s"};
  } else {
    frame.x = Axis{Grid{t.center_hz - t.span_hz / 2, t.center_hz + t.span_hz / 2, static_cast<std::uint32_t>(trace_points)}, "Hz"};
  }
  frame.channels.push_back(Channel{Id{"trace[1]"}, t.unit, std::move(levels)});
  frame.provenance = t.provenance;
  frame.uncalibrated = last_flags_.uncalibrated;
  frame.overload = last_flags_.overload;
  return frame;
}

// Finishes the pending trace read (§2d step 4): reads the block and returns its frame, or nothing when stop() ends the
// read without an error. The empty block `#10\n` and any other complete block that is no 631-point trace are asked again
// within the reply limit; a reply invalid until the limit is a device error, and an abandoned read leaves ASC (§2d).
Result<std::optional<Frame>> FshDevice::finish_trace(std::function<std::optional<Result<void>>()> const &stop) {
  auto const give_up = [this](Error error) -> Result<std::optional<Frame>> {
    raw_->discard_input();
    trace_.reset();
    std::ignore = scpi_.write("FORM ASC"); // the instrument does not stay in REAL,32 (§2d)
    real32_ = false;
    return std::unexpected{std::move(error)};
  };
  for (;;) {
    if (auto const ended = stop(); ended) {
      if (!*ended) {
        return std::unexpected{ended->error()};
      }
      return std::nullopt;
    }
    bool complete = false;
    if (auto const needed = real32_block_size(trace_->bytes); needed) {
      complete = trace_->bytes.size() >= *needed; // the block the header names plus its `\n` has arrived
    } else if (trace_->bytes.size() >= 2 &&
               (trace_->bytes[0] != '#' || trace_->bytes[1] < '0' || trace_->bytes[1] > '9')) {
      complete = true; // no block header at all: the parse reports it
    }
    auto const late = std::chrono::steady_clock::now() - trace_->query_time >= reply_limit;
    if (complete) {
      auto levels = parse_fsh_real32_trace(trace_->bytes);
      if (!levels) {
        // The empty block `#10` or a short block: the trace is not ready yet; ask again within the limit (§2d step 4).
        bool const not_ready = trace_->bytes.starts_with('#') && trace_->bytes.size() < 2531;
        if (!not_ready) {
          return give_up(levels.error());
        }
        if (late) {
          return give_up(Error{Code::timeout, "fsh: no trace within 5 s", ""});
        }
        trace_->bytes.clear();
        if (auto const sent = scpi_.write("TRAC:DATA? TRACE1"); !sent) { // the watch holds REAL,32 (§2d)
          return std::unexpected{lift(sent.error())};
        }
        continue;
      }
      auto frame = frame_of_trace(*trace_, std::move(*levels), std::chrono::system_clock::now());
      trace_.reset();
      return frame; // the instrument stays in REAL,32 for the next frame (§2d)
    }
    auto const chunk = raw_->read_until("\n", slice);
    if (chunk) {
      trace_->bytes += *chunk;
    } else if (chunk.error().status != transport::Status::timeout) {
      return std::unexpected{lift(chunk.error())};
    } else if (late) {
      return give_up(Error{Code::timeout, "fsh: no reply within 5 s", ""});
    }
  }
}

// Finishes the pending trace read in acquire: the frame goes through sink (§2d step 4).
Result<void> FshDevice::read_trace(Sink &sink) {
  auto frame = finish_trace([&] { return continuous_stop(sink); });
  if (!frame) {
    return std::unexpected{frame.error()};
  }
  if (*frame) {
    sink.frame(std::move(**frame));
  }
  return {};
}

// Finishes the pending trace read in read, write or run: the frame goes to held_ for the next acquire (§2d).
Result<void> FshDevice::hold_trace(Progress &progress) {
  auto frame = finish_trace([&]() -> std::optional<Result<void>> {
    if (auto ok = stopped(progress); !ok) {
      return ok;
    }
    return std::nullopt;
  });
  if (!frame) {
    return std::unexpected{frame.error()};
  }
  if (*frame) {
    held_ = std::move(**frame);
  }
  return {};
}

Result<std::unique_ptr<Device>>
FshDevice::open_device(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if (host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::make_unique<FshDevice>(std::move(stream), options);
  Current current{*device, progress};
  auto const idn = device->ask("*IDN?");
  if (!idn) {
    return std::unexpected{idn.error()};
  }
  auto const identity = read_idn(*idn);
  if (!identity) {
    return std::unexpected{Error{Code::unsupported,
                                  "fsh: this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '" + *idn + "' to *IDN?", ""}};
  }
  device->model_ = identity->model;
  device->firmware_ = identity->firmware;
  device->top_hz_ = top_frequency_hz(identity->model);
  auto const opt = device->ask("*OPT?");
  if (!opt) {
    return std::unexpected{opt.error()};
  }
  device->options_text_ = *opt;
  if (auto const cleared = device->scpi_.write("*CLS"); !cleared) {
    return std::unexpected{lift(cleared.error())};
  }
  auto const mode = device->read_mode();
  if (!mode) {
    return std::unexpected{mode.error()};
  }
  if (*mode != "SAN") {
    if (auto const switched = device->mode_switch(progress, true); !switched) {
      return std::unexpected{switched.error()};
    }
  }
  for (auto const *command : {"INIT:CONT OFF", "FORM ASC", "FREQ:MODE SWE", "TRIG:SOUR IMM"}) { // no UNIT:POW: the open reads the unit (§2b)
    if (auto const sent = device->send(command); !sent) {
      return std::unexpected{sent.error()};
    }
  }
  if (auto const ok = device->read_settings(); !ok) {
    return std::unexpected{ok.error()};
  }
  if (auto const ok = device->read_power(); !ok) {
    return std::unexpected{ok.error()};
  }
  if (auto const ok = device->read_transducers(); !ok) { // §2b step 6: the catalog, the selections, the states
    return std::unexpected{ok.error()};
  }
  device->schema_ = device->build_schema();
  device->last_status_ = std::chrono::steady_clock::now();
  host.log(Level::info, "fsh: opened " + device->schema_.device_label);
  return device;
}

} // namespace

Result<FshLocator> parse_fsh_locator(std::string_view locator) {
  auto const colon = locator.find(':');
  auto const host = locator.substr(0, colon);
  if (host.empty()) {
    return std::unexpected{invalid("the address has no host")};
  }
  FshLocator out{std::string{host}, default_port};
  if (colon == std::string_view::npos) {
    return out;
  }
  auto const port = locator.substr(colon + 1);
  if (port.contains(':')) {
    return std::unexpected{invalid("the address has a second ':' after the port")};
  }
  unsigned value = 0;
  auto const [end, ec] = std::from_chars(port.data(), port.data() + port.size(), value);
  if (port.empty() || ec != std::errc{} || end != port.data() + port.size() || value < 1 || value > 65535) {
    return std::unexpected{invalid("the port '" + std::string{port} + "' is not a number from 1 to 65535")};
  }
  out.port = static_cast<std::uint16_t>(value);
  return out;
}

bool is_fsh_idn(std::string_view reply) { return read_idn(reply).has_value(); }

Result<FshSettings> parse_fsh_settings(std::string_view reply) {
  auto const bad = [&](std::string why) { return std::unexpected{device_error(why + ": '" + std::string{reply} + "'")}; };
  auto const parts = split(reply, ';');
  if (parts.size() != 22) {
    return bad("the settings reply has " + std::to_string(parts.size()) + " fields, not 22");
  }
  std::array<double, 21> n{};
  for (std::size_t const i : {0U, 1U, 2U, 3U, 4U, 5U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 18U, 20U}) {
    auto const value = parse_number(parts[i]);
    if (!value) {
      return bad("field " + std::to_string(i + 1) + " of the settings reply is no number");
    }
    n[i] = *value;
  }
  auto const in = [&](std::size_t i, std::initializer_list<std::string_view> names) {
    return std::ranges::find(names, parts[i]) != names.end();
  };
  if (!find_name(detectors, parts[6])) {
    return bad("field 7 of the settings reply is no detector");
  }
  if (!find_name(trace_modes, parts[7])) {
    return bad("field 8 of the settings reply is no trace mode");
  }
  if (!in(16, {"IMM", "EXT"}) || !in(17, {"POS", "NEG"}) || !in(19, {"INT", "EXT"})) {
    return bad("field 17, 18 or 20 of the settings reply is not a known name");
  }
  if (!find_name(units, parts[21])) {
    return bad("field 22 of the settings reply is no unit of the manual's list");
  }
  FshSettings s;
  s.center_hz = n[0];
  s.span_hz = n[1];
  s.rbw_hz = n[2];
  s.rbw_auto = n[3] != 0;
  s.vbw_hz = n[4];
  s.vbw_auto = n[5] != 0;
  s.detector = std::string{parts[6]};
  s.trace_mode = std::string{parts[7]};
  s.sweep_count = std::llround(n[8]);
  s.ref_level = n[9];
  s.ref_level_offset_db = n[10];
  s.display_range_db = n[20];
  s.attenuation_db = n[11];
  s.attenuation_auto = n[12] != 0;
  s.preamp = n[13] != 0;
  s.sweep_time_s = n[14];
  s.sweep_time_auto = n[15] != 0;
  s.trigger_source = std::string{parts[16]};
  s.trigger_slope = std::string{parts[17]};
  s.impedance_ohm = n[18];
  s.reference = std::string{parts[19]};
  s.unit = std::string{parts[21]};
  return s;
}

// The flags of two questionable-status numbers (§2d); the status poll and the single measurement share it.
FshFlags flags_of(double questionable_number, double power_number) {
  auto const questionable = static_cast<std::uint32_t>(questionable_number);
  auto const power = static_cast<std::uint32_t>(power_number);
  return FshFlags{(questionable & ((1U << 10U) | (1U << 4U))) != 0, (power & (1U << 2U)) != 0};
}

Result<FshPoll> parse_fsh_poll(std::string_view reply) {
  auto const parts = split(reply, ';');
  if (parts.size() != 5) {
    return std::unexpected{device_error("the status poll reply has " + std::to_string(parts.size()) +
                                        " fields, not 5: '" + std::string{reply} + "'")};
  }
  std::array<double, 4> n{};
  for (std::size_t i = 0; i < 4; ++i) {
    auto const value = parse_number(parts[i]);
    if (!value || (i < 2 && *value < 0)) {
      return std::unexpected{device_error("the status poll reply is not four numbers and a unit: '" + std::string{reply} + "'")};
    }
    n[i] = *value;
  }
  if (!find_name(units, parts[4])) {
    return std::unexpected{device_error("the status poll reply's field 5 is no unit: '" + std::string{reply} + "'")};
  }
  return FshPoll{flags_of(n[0], n[1]), n[2], n[3], std::string{parts[4]}};
}

Result<FshFlags> fsh_flags(std::string_view reply) {
  auto const parts = split(reply, ';');
  std::array<double, 2> n{};
  if (parts.size() != 2) {
    return std::unexpected{device_error("the status reply is not two numbers: '" + std::string{reply} + "'")};
  }
  for (std::size_t i = 0; i < 2; ++i) {
    auto const value = parse_number(parts[i]);
    if (!value || *value < 0) {
      return std::unexpected{device_error("the status reply is not two numbers: '" + std::string{reply} + "'")};
    }
    n[i] = *value;
  }
  return flags_of(n[0], n[1]);
}

Result<std::vector<float>> parse_fsh_trace(std::string_view reply) {
  std::vector<float> levels;
  levels.reserve(trace_points);
  for (auto const part : split(reply, ',')) {
    auto const value = parse_number(part);
    if (!value) {
      return std::unexpected{device_error("the trace holds '" + std::string{part} + "', no number")};
    }
    levels.push_back(static_cast<float>(*value));
  }
  if (levels.size() != static_cast<std::size_t>(trace_points)) {
    return std::unexpected{device_error("the trace has " + std::to_string(levels.size()) + " values, not 631")};
  }
  return levels;
}

Result<std::vector<float>> parse_fsh_real32_trace(std::string_view reply) {
  auto const bad = [&](std::string why) {
    return std::unexpected{device_error(why + ": the REAL,32 trace reply is no IEEE block #4 of 2524 bytes")};
  };
  if (reply.size() != 2531) {
    return bad("the reply has " + std::to_string(reply.size()) + " bytes, not 2531");
  }
  if (!reply.starts_with("#4")) {
    return bad("the reply does not start with #4");
  }
  std::size_t count = 0;
  for (std::size_t i = 2; i < 6; ++i) {
    if (reply[i] < '0' || reply[i] > '9') {
      return bad("the reply's header holds no four digits");
    }
    count = count * 10 + static_cast<std::size_t>(reply[i] - '0');
  }
  if (count != 2524) {
    return bad("the header names " + std::to_string(count) + " bytes, not 2524");
  }
  std::vector<float> levels;
  levels.reserve(trace_points);
  for (std::size_t i = 6; i + 4 <= 2531; i += 4) {
    auto const bits = static_cast<std::uint32_t>(static_cast<unsigned char>(reply[i])) |
                      (static_cast<std::uint32_t>(static_cast<unsigned char>(reply[i + 1])) << 8) |
                      (static_cast<std::uint32_t>(static_cast<unsigned char>(reply[i + 2])) << 16) |
                      (static_cast<std::uint32_t>(static_cast<unsigned char>(reply[i + 3])) << 24);
    levels.push_back(std::bit_cast<float>(bits));
  }
  return levels;
}

Result<std::optional<double>> parse_fsh_charge(std::string_view reply) {
  auto const value = parse_number(reply);
  if (!value) {
    return std::unexpected{device_error("SYST:POW:STAT? answers '" + std::string{reply} + "'")};
  }
  if (*value > 9.9e37) {
    return std::optional<double>{};
  }
  if (*value < 0 || *value > 100) {
    return std::unexpected{device_error("SYST:POW:STAT? answers " + std::string{reply} + ", outside 0-100")};
  }
  return std::optional<double>{*value};
}

Result<std::vector<FshTransducerFile>> parse_fsh_transducer_catalog(std::string_view reply) {
  auto const bad = [&](std::string why) { return std::unexpected{device_error(why + ": '" + std::string{reply} + "'")}; };
  auto const parts = split(reply, ',');
  if (parts.size() < 2) {
    return bad("the catalog reply has " + std::to_string(parts.size()) + " fields, not the two disk numbers and the files");
  }
  if ((parts.size() - 2) % 9 != 0) {
    return bad("the catalog reply holds " + std::to_string(parts.size() - 2) + " fields after the disk numbers, not a multiple of nine");
  }
  std::vector<FshTransducerFile> files;
  for (std::size_t i = 2; i < parts.size(); i += 9) {
    if (!parse_number(parts[i + 2])) {
      return bad("the file '" + std::string{parts[i]} + "' holds '" + std::string{parts[i + 2]} + "', no size");
    }
    files.push_back(FshTransducerFile{std::string{parts[i]}, std::string{parts[i + 1]}});
  }
  return files;
}

Result<std::unique_ptr<Device>>
open_fsh(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options) {
  return FshDevice::open_device(std::move(stream), host, progress, options);
}

std::string_view FshDriver::name() const { return "fsh"; }

std::vector<Found> FshDriver::discover(DiscoveryContext const &context) {
  auto const left = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now()); };
  auto const locator_of = [](std::string_view address) -> std::optional<FshLocator> {
    auto const parsed = parse_address(address);
    if (!parsed || parsed->plugin != "fsh") {
      return std::nullopt;
    }
    auto const locator = parse_fsh_locator(parsed->locator);
    return locator ? std::optional<FshLocator>{*locator} : std::nullopt;
  };
  std::set<std::string> open;
  for (auto const &address : context.open) {
    if (auto const locator = locator_of(address)) {
      open.insert(canonical_key(*locator));
    }
  }
  std::set<std::string> seen;
  std::set<std::string> listed;
  std::vector<Found> found;
  for (auto const &address : context.configured) {
    auto const locator = locator_of(address);
    if (!locator || !seen.insert(canonical_key(*locator)).second) {
      continue;
    }
    if (open.contains(canonical_key(*locator))) {
      listed.insert(canonical_key(*locator));
      found.push_back(Found{address, "R&S FSH", "", true});
      continue;
    }
    if (left() <= 0ms) {
      continue;
    }
    auto socket = transport::TcpSocket::connect(locator->host, locator->port, std::min<std::chrono::milliseconds>(connect_time, left()));
    if (!socket || !socket->write("*IDN?\n")) {
      continue;
    }
    auto const reply = socket->read_until("\n", std::max<std::chrono::milliseconds>(0ms, std::min<std::chrono::milliseconds>(2000ms, left())));
    if (!reply) {
      continue;
    }
    if (auto const identity = read_idn(trim(*reply))) {
      listed.insert(canonical_key(*locator));
      found.push_back(Found{address, "R&S " + identity->model, identity->serial, false});
    }
  }
  for (transport::UsbDevice const &usb : context.usb) {
    if (usb.vendor_id != usb_vendor_id || std::ranges::find(models, usb.product) == models.end()) {
      continue;
    }
    FshLocator const locator{std::string{usb_host}, default_port};
    if (listed.contains(canonical_key(locator))) {
      continue;
    }
    found.push_back(Found{"fsh:" + std::string{usb_host}, "R&S " + usb.product + " on USB", "", open.contains(canonical_key(locator))});
  }
  return found;
}

Result<std::unique_ptr<Device>> FshDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if (!parsed) {
    return std::unexpected{parsed.error()};
  }
  if (parsed->plugin != "fsh") {
    return std::unexpected{invalid("the address '" + std::string{address} + "' is not an fsh address")};
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected{invalid("unknown option " + key)};
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }
  auto const locator = parse_fsh_locator(parsed->locator);
  if (!locator) {
    return std::unexpected{locator.error()};
  }
  auto socket = transport::TcpSocket::connect(locator->host, locator->port, connect_time);
  if (!socket) {
    return std::unexpected{to_device_error(socket.error())};
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(std::move(*socket));
  if (record_path) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if (!recorded) {
      return std::unexpected{to_device_error(recorded.error())};
    }
    stream = std::move(*recorded);
  }
  return open_fsh(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::fsh
