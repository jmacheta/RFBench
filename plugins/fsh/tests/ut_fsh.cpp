// The recordings come from the hardware tests; the only edits are the scripted ones. Discovery runs against a loopback server.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "spy.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/test_support/lossy_stream.hpp"
#include "rfbench/test_support/posix.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;

constexpr char const *bench_idn = "Rohde&Schwarz,FSH20,120655/030,V3.50";
constexpr char const *keysight_idn = "Keysight Technologies,N9320B,CN0000,A.01";

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_FSH_DATA} / (std::string{name} + ".jsonl"); }

bool value_equals(Value const &left, Value const &right) {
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

Value const *find(Values const &values, std::string_view id) {
  for(auto const &[name, value] : values) {
    if(name == id) {
      return &value;
    }
  }
  return nullptr;
}

using rfbench::fsh_spy::Entry;
using rfbench::fsh_spy::SpyLog;
using rfbench::fsh_spy::SpyStream;

// Stops by a rule on the spy's log, after a number of frames, or at a time.
class TestSink final : public Sink {
public:
  explicit TestSink(std::shared_ptr<SpyLog> log) : log{std::move(log)} {}

  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    report_fractions.push_back(fraction);
    report_notes.emplace_back(note);
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++busy_calls;
    busy_note_log.emplace_back(note);
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    std::scoped_lock const lock{mutex};
    stop_check_times.push_back(std::chrono::steady_clock::now());
    if(close_at.has_value() && std::chrono::steady_clock::now() >= *close_at) {
      return StopReason::close;
    }
    if(rule.has_value() && log->count_writes(rule->command, rule->since, rule->first) >= rule->k) {
      return rule->reason;
    }
    if(idle_after != 0 && received_frames.size() >= idle_after) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    received_changes.emplace_back(std::move(values), sequence);
  }
  void schema_changed() override {
    std::scoped_lock const lock{mutex};
    ++schema_change_count;
  }

  // At the first stop check after the k-th write of `command` since the last write of `since`.
  void stop_after(std::string command, int count, StopReason reason, std::string since = {}) {
    std::scoped_lock const lock{mutex};
    rule = Rule{.command = std::move(command), .k = count, .reason = reason, .since = std::move(since), .first = log->size()};
  }
  void clear_rule() {
    std::scoped_lock const lock{mutex};
    rule.reset();
  }
  void idle_after_frames(std::size_t count) {
    std::scoped_lock const lock{mutex};
    idle_after = count;
  }
  // The wait for a trigger is bounded only by the user.
  void close_in(std::chrono::milliseconds delay) {
    std::scoped_lock const lock{mutex};
    close_at = std::chrono::steady_clock::now() + delay;
  }

  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return report_fractions;
  }
  [[nodiscard]] std::vector<std::string> notes() const {
    std::scoped_lock const lock{mutex};
    return report_notes;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> changed() const {
    std::scoped_lock const lock{mutex};
    return received_changes;
  }
  [[nodiscard]] std::size_t schema_changes() const {
    std::scoped_lock const lock{mutex};
    return schema_change_count;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::scoped_lock const lock{mutex};
    return busy_calls;
  }
  [[nodiscard]] std::vector<std::string> busy_notes() const {
    std::scoped_lock const lock{mutex};
    return busy_note_log;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<SteadyTime> stop_times() const {
    std::scoped_lock const lock{mutex};
    return stop_check_times;
  }
  void forget_stop_times() {
    std::scoped_lock const lock{mutex};
    stop_check_times.clear();
  }

private:
  struct Rule {
    std::string command;
    int k;
    StopReason reason;
    std::string since;
    std::size_t first; // the log index the rule was set at: earlier writes do not count
  };
  std::shared_ptr<SpyLog> log;
  mutable std::mutex mutex;
  mutable std::vector<SteadyTime> stop_check_times;
  std::optional<Rule> rule;
  std::optional<SteadyTime> close_at;
  std::size_t idle_after = 0;
  std::vector<Frame> received_frames;
  std::vector<double> report_fractions;
  std::vector<std::string> report_notes;
  std::vector<std::pair<Values, std::uint64_t>> received_changes;
  std::size_t schema_change_count = 0;
  std::size_t busy_calls = 0;
  std::size_t not_busy_calls = 0;
  std::vector<std::string> busy_note_log;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// Tells a plugin which level it keeps.
class LoggingHost final : public Host {
public:
  explicit LoggingHost(Level kept) : kept_level{kept} {}

  void log([[maybe_unused]] Level level, std::string message) override {
    std::scoped_lock const lock{mutex};
    logged_lines.push_back(std::move(message));
  }
  [[nodiscard]] Level log_level() const override { return kept_level; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }

  [[nodiscard]] std::vector<std::string> lines() const {
    std::scoped_lock const lock{mutex};
    return logged_lines;
  }

private:
  Level kept_level;
  mutable std::mutex mutex;
  std::vector<std::string> logged_lines;
};

std::vector<std::string> open_logging(char const *name, Level kept) {
  auto replayed = transport::replay(recording(name));
  EXPECT_TRUE(replayed.has_value());
  if(!replayed.has_value()) {
    return {};
  }
  LoggingHost host{kept};
  auto const log = std::make_shared<SpyLog>();
  TestSink sink{log};
  FshOptions options;
  options.status_interval = 1h; // the hardware tests' value, so that open does not poll the status
  auto device = open_fsh(std::move(*replayed), host, sink, options);
  EXPECT_TRUE(device.has_value());
  return host.lines();
}

bool is_traffic(std::string const &line) { return line.starts_with("> ") || line.starts_with("< "); }

double longest_gap_ms(std::vector<SteadyTime> const &times) {
  double longest = 0;
  for(std::size_t const index : std::views::iota(std::size_t{1}, times.size())) {
    longest = std::max(longest, std::chrono::duration<double, std::milli>(times[index] - times[index - 1]).count());
  }
  return longest;
}

double seconds_since(SteadyTime start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

// As the FSH answers, in decimal degrees.
constexpr double dms(double degrees, double minutes, double seconds) { return degrees + (minutes / 60.0) + (seconds / 3600.0); }

// Of 631 levels, in the frame's unit.
double trace_median(Frame const &frame) {
  auto levels = std::get<std::vector<float>>(frame.channels[0].data);
  std::ranges::sort(levels);
  return static_cast<double>(levels[levels.size() / 2]);
}

// The recording behind a spy, and the device opened on it.
class Session {
public:
  explicit Session(char const *name, FshOptions options = default_options()) : spy_log{std::make_shared<SpyLog>()}, test_sink{spy_log} {
    auto replayed = transport::replay(recording(name));
    if(!replayed.has_value()) {
      open_message = replayed.error().message;
      return;
    }
    open_on(std::move(*replayed), options);
  }
  // A session on a stream the test scripts (FakeFsh) instead of a recording.
  explicit Session(std::unique_ptr<transport::Stream> stream, FshOptions options = default_options())
      : spy_log{std::make_shared<SpyLog>()}, test_sink{spy_log} {
    open_on(std::move(stream), options);
  }

  static FshOptions default_options() {
    FshOptions options;
    options.status_interval = 1h; // the hardware tests' value
    // A replayed reply comes at once: the waits only pace what the recording does not hold.
    options.reply_limit = 500ms;
    options.poll_interval = 0ms;
    options.mode_reply_wait = 1ms;
    return options;
  }

  [[nodiscard]] bool ok() const { return opened_device != nullptr; }
  [[nodiscard]] std::string const &message() const { return open_message; }
  [[nodiscard]] std::optional<Code> const &code() const { return open_code; }
  Device &device() { return *opened_device; }
  std::unique_ptr<Device> take() { return std::move(opened_device); }
  SpyLog &log() { return *spy_log; }
  std::shared_ptr<SpyLog> log_ptr() { return spy_log; }
  TestSink &sink() { return test_sink; }
  // On the same log, for one acquire call.
  [[nodiscard]] TestSink fresh_sink() const { return TestSink{spy_log}; }

  WriteReport write(Values const &changes) {
    auto report = opened_device->write(changes, test_sink);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? *report : WriteReport{};
  }
  Values read(std::vector<Id> const &ids = {}) {
    auto values = opened_device->read(ids, test_sink);
    EXPECT_TRUE(values.has_value()) << (values.has_value() ? "" : values.error().message);
    return values.has_value() ? *values : Values{};
  }

private:
  void open_on(std::unique_ptr<transport::Stream> stream, FshOptions const &options) {
    auto opened = open_fsh(std::make_unique<SpyStream>(std::move(stream), spy_log), host, test_sink, options);
    if(!opened.has_value()) {
      open_code = opened.error().code;
      open_message = opened.error().message;
      return;
    }
    opened_device = std::move(*opened);
  }

  QuietHost host;
  std::shared_ptr<SpyLog> spy_log;
  TestSink test_sink;
  std::unique_ptr<Device> opened_device;
  std::string open_message;
  std::optional<Code> open_code;
};

// As hw_fsh.cpp makes it.
Values standard_write() {
  return {{Id{"sweep.center"}, Value{433.92e6}},
          {Id{"sweep.span"}, Value{2e6}},
          {Id{"rbw.auto"}, Value{false}},
          {Id{"rbw"}, Value{30e3}},
          {Id{"vbw.auto"}, Value{true}},
          {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
          {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
          {Id{"ref_level"}, Value{-30.0}},
          {Id{"attenuation.auto"}, Value{false}},
          {Id{"attenuation"}, Value{10.0}},
          {Id{"preamp"}, Value{false}},
          {Id{"sweep_time.auto"}, Value{true}}};
}

// As hw_fsh.cpp makes it: the tracking generator at -20 dBm.
Values standard_nan_write() {
  return {{Id{"sweep.start"}, Value{950e6}},
          {Id{"sweep.stop"}, Value{1.05e9}},
          {Id{"if_bandwidth"}, Value{10e3}},
          {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
          {Id{"generator.level"}, Value{-20.0}}};
}

constexpr char const *settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?\n";

// The open, every read and every poll send it.
constexpr char const *gps_state_query_text = "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?\n";
// Sent only while the receiver is on and connected.
constexpr char const *gps_position_query_text =
    "SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?\n";
// The flags, the two display values, the unit, the three GPS state values and the trigger, slope, impedance and reference
// settings.
constexpr char const *status_poll_text =
    "STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;"
    ":TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?\n";
constexpr char const *nan_settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?\n";
// The two flags and the eleven settings fields.
constexpr char const *nan_status_poll_text = "STAT:QUES?;:STAT:QUES:POW?;:FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:"
                                             "TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?\n";

// `"key":"…"`, its JSON escapes undone.
std::string recorded_field(std::string const &line, std::string const &key) {
  auto const begin = line.find("\"" + key + "\":\"");
  std::string out;
  if(begin == std::string::npos) {
    return out;
  }
  for(std::size_t at = begin + key.size() + 4; at < line.size() && line[at] != '"'; ++at) {
    if(line[at] != '\\') {
      out += line[at];
      continue;
    }
    ++at;
    out += line[at] == 'n' ? '\n' : line[at]; // the recordings hold only the escapes n, quote and backslash
  }
  return out;
}

// By command, without its newline.
std::map<std::string, std::string> recorded_answers(std::initializer_list<char const *> names) {
  std::map<std::string, std::string> answers;
  for(char const *name : names) {
    std::ifstream input{recording(name)};
    std::optional<std::string> command;
    for(std::string line; std::getline(input, line);) {
      auto const direction = recorded_field(line, "dir");
      if(direction == "tx") {
        command = recorded_field(line, "data");
        command->pop_back();
      } else if(direction == "rx" && command.has_value()) {
        answers.try_emplace(*command, recorded_field(line, "data"));
        command.reset();
      }
    }
  }
  return answers;
}

constexpr char const *marker_save_query_text_for_fake =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?";

struct FakeState {
  std::string mode = "SAN";
  std::map<std::string, std::string> answers; // by command, with the newline
  bool real32 = false;
  std::deque<std::string> trace1_script; // what TRAC:DATA? TRACE1 gives before the default reply, with newlines
  std::string tg_auto = "1";             // what SOUR:TG:AUTO? answers: the generator tracks
  bool tg_auto_no_reply = false;         // SOUR:TG:AUTO? goes unanswered, as the spectrum mode leaves it
  bool tg_auto_rederives_window = false; // SOUR:TG:AUTO ON and the window writes move the window, as on the device
  bool refuse_window_writes = false;     // the FREQ:STAR/FREQ:STOP writes change nothing the fake holds
  double nan_start_hz = 950e6;           // the window the settings query answers
  double nan_stop_hz = 1.05e9;
};

// As the ASCII trace answers.
std::string ascii_trace(std::string const &value) {
  std::string out;
  for(int point = 0; point < 631; ++point) {
    out += (point == 0 ? "" : ",") + value;
  }
  return out + "\n";
}

// 631 values of 1.0.
std::string real32_block() {
  std::string out = "#42524";
  for(int point = 0; point < 631; ++point) {
    out += std::string{"\x00\x00\x80\x3F", 4};
  }
  return out + "\n";
}

// Follows INST and FORM, answers the recorded session's queries, the traces and the error queue, and takes the other commands
// without a reply. The tests change what it holds through the shared state.
class FakeFsh final : public transport::Stream {
public:
  explicit FakeFsh(std::shared_ptr<FakeState> state) : state{std::move(state)} {}

  transport::Result<void> write(std::string_view data) override {
    std::string const line{data.substr(0, data.size() - 1)};
    if(line.starts_with("INST ")) {
      state->mode = line.substr(5);
    } else if(line == "*RST") {
      state->mode = "SAN";
    } else if(line == "INST?") {
      replies.push_back(state->mode + "\n");
    } else if(line.starts_with("FORM ")) {
      state->real32 = line == "FORM REAL,32";
    } else if(line == "SYST:ERR?") {
      replies.emplace_back("0,\"No error\"\n");
    } else if(line == "TRAC:DATA? TRACE1") {
      if(!state->trace1_script.empty()) {
        replies.push_back(state->trace1_script.front());
        state->trace1_script.pop_front();
      } else {
        replies.push_back(state->real32 ? real32_block() : ascii_trace("-10"));
      }
    } else if(line == "TRAC:DATA? TRACE2") {
      replies.push_back(ascii_trace("0"));
    } else if(line == "SOUR:TG:AUTO?") {
      if(!state->tg_auto_no_reply) {
        replies.push_back(state->tg_auto + "\n");
      }
    } else if(line == "SOUR:TG:AUTO ON") {
      state->tg_auto = "1";
      if(state->tg_auto_rederives_window) {
        // The window the device re-derives to on the write.
        state->nan_start_hz = 949990700.0;
        state->nan_stop_hz = 1050009000.0;
        refresh_nan_window();
      }
    } else if(state->tg_auto_rederives_window && line.starts_with("FREQ:STAR ")) {
      if(!state->refuse_window_writes) {
        state->nan_start_hz = std::stod(line.substr(10));
        refresh_nan_window();
      }
    } else if(state->tg_auto_rederives_window && line.starts_with("FREQ:STOP ")) {
      if(!state->refuse_window_writes) {
        state->nan_stop_hz = std::stod(line.substr(10));
        refresh_nan_window();
      }
    } else if(line == "FREQ:STAR?") {
      replies.push_back(std::to_string(state->nan_start_hz) + "\n");
    } else if(line == "FREQ:STOP?") {
      replies.push_back(std::to_string(state->nan_stop_hz) + "\n");
    } else if(auto const found = state->answers.find(line); found != state->answers.end()) {
      replies.push_back(found->second);
    }
    return {};
  }

  // So that a read-back sees what the writes left.
  void refresh_nan_window() {
    std::string const fields = std::to_string((state->nan_start_hz + state->nan_stop_hz) / 2) + ";" +
                               std::to_string(state->nan_stop_hz - state->nan_start_hz) + ";10000.000000;0.010000;1;1;WRIT;S12;-20.000000;0;1\n";
    state->answers[std::string{nan_settings_query_text}.substr(0, std::string_view{nan_settings_query_text}.size() - 1)] = fields;
    state->answers[std::string{nan_status_poll_text}.substr(0, std::string_view{nan_status_poll_text}.size() - 1)] = "0;0;" + fields;
  }
  transport::Result<std::string> read_until(std::string_view /*delimiter*/, std::chrono::milliseconds timeout) override {
    if(replies.empty()) {
      std::this_thread::sleep_for(timeout);
      return std::unexpected{transport::Error{.status = transport::Status::timeout, .message = "fake: no reply"}};
    }
    auto reply = std::move(replies.front());
    replies.pop_front();
    return reply;
  }
  void discard_input() override { replies.clear(); }

private:
  std::shared_ptr<FakeState> state;
  std::deque<std::string> replies;
};

// The network analyzer mode answers a 1 GHz center with a 100 MHz span, the transmission selection and a short sweep.
std::shared_ptr<FakeState> fake_state(char const *mode = "SAN") {
  auto state = std::make_shared<FakeState>();
  state->mode = mode;
  state->answers = recorded_answers({"AFshOpens"});
  for(auto const *query : {nan_settings_query_text, nan_status_poll_text}) {
    std::string key{query};
    key.pop_back();
    state->answers[key] = std::string{query == nan_status_poll_text ? "0;0;" : ""} +
                          "1000000000.000000;100000000.000000;10000.000000;0.010000;1;1;WRIT;S12;-20.000000;0;1\n";
  }
  state->answers["*ESR?"] = "1\n";
  state->answers["STAT:QUES?;:STAT:QUES:POW?"] = "0;0\n";
  state->answers["CAL:STAT?"] = "NORM\n";
  return state;
}

// In schema order; the hardware test reads them in one targeted read.
std::vector<Id> transducer_ids() {
  return {Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"}, Id{"correction.transducer[1].unit"},
          Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}};
}

Parameter const &parameter_of(Schema const &schema, std::string_view id) {
  for(Parameter const &parameter : schema.parameters) {
    if(parameter.id == id) {
      return parameter;
    }
  }
  ADD_FAILURE() << "the schema holds no " << id;
  static Parameter const fallback{};
  return fallback;
}

class Loopback {
public:
  explicit Loopback(std::string reply) : reply{std::move(reply)} {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) the socket API takes sockaddr*; casting the sockaddr_in* is the C idiom, a byte buffer would be worse
    auto *sock_addr = reinterpret_cast<sockaddr *>(&address);
    EXPECT_EQ(::bind(listener, sock_addr, sizeof(address)), 0);
    socklen_t size = sizeof(address);
    ::getsockname(listener, sock_addr, &size);
    bound_port = ntohs(address.sin_port);
    EXPECT_EQ(::listen(listener, 8), 0);
    acceptor = std::thread{[this] { accept_loop(); }};
  }
  ~Loopback() {
    stop_requested.store(true);
    acceptor.join();
    for(auto &handler : handlers) {
      handler.join();
    }
    rfbench::test_support::close_socket(listener);
  }
  Loopback(Loopback const &) = delete;
  Loopback &operator=(Loopback const &) = delete;
  Loopback(Loopback &&) = delete;
  Loopback &operator=(Loopback &&) = delete;

  [[nodiscard]] std::uint16_t port() const { return bound_port; }
  [[nodiscard]] int connections() const { return connection_count.load(); }
  [[nodiscard]] std::vector<std::string> received() const {
    std::scoped_lock const lock{mutex};
    return received_lines;
  }

private:
  void accept_loop() const {
    while(!stop_requested.load()) {
      pollfd wanted{.fd = listener, .events = POLLIN, .revents = 0};
      if(poll(&wanted, 1, 20) > 0) {
        auto const client_fd = ::accept(listener, nullptr, nullptr);
        if(client_fd >= 0) {
          ++connection_count;
          handlers.emplace_back([this, client_fd] { serve(client_fd); });
        }
      }
    }
  }
  void serve(rfbench::test_support::socket_t client_fd) const {
    std::string pending;
    while(!stop_requested.load()) {
      pollfd wanted{.fd = client_fd, .events = POLLIN, .revents = 0};
      if(poll(&wanted, 1, 20) <= 0) {
        continue;
      }
      std::array<char, 256> buffer{};
      auto const got = ::recv(client_fd, buffer.data(), static_cast<int>(buffer.size()), 0);
      if(got <= 0) {
        break;
      }
      pending.append(buffer.data(), static_cast<std::size_t>(got));
      for(auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
        std::string const line = pending.substr(0, end);
        pending.erase(0, end + 1);
        {
          std::scoped_lock const lock{mutex};
          received_lines.push_back(line);
        }
        if(line == "*IDN?" && !reply.empty()) {
          (void)rfbench::test_support::send_text(client_fd, reply + "\n");
        }
      }
    }
    rfbench::test_support::close_socket(client_fd);
  }

  std::string reply;
  rfbench::test_support::socket_t listener = ::socket(AF_INET, SOCK_STREAM, 0);
  std::uint16_t bound_port = 0;
  std::atomic<bool> stop_requested{false};
  mutable std::atomic<int> connection_count{0};
  mutable std::mutex mutex;
  mutable std::vector<std::string> received_lines;
  std::thread acceptor;
  mutable std::vector<std::thread> handlers;
};

DiscoveryContext context_with(std::vector<std::string> configured, std::chrono::milliseconds time = 30s) {
  DiscoveryContext context;
  context.configured = std::move(configured);
  context.deadline = std::chrono::steady_clock::now() + time;
  return context;
}

TEST(Fsh, TheFshModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_FSH);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "fsh");
  EXPECT_TRUE((*library)->driver().discover(DiscoveryContext{}).empty()); // an empty context touches no network
}

TEST(Fsh, AnFshAddressIsParsedOrRejected) {
  auto const plain = parse_fsh_locator("h");
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->host, "h");
  EXPECT_EQ(plain->port, 5555);
  auto const with_port = parse_fsh_locator("h:6000");
  ASSERT_TRUE(with_port.has_value());
  EXPECT_EQ(with_port->port, 6000);
  for(auto const *bad : {"", "h:", "h:x", "h:0", "h:65536", "a:b:c", "fsh:h?speed=2"}) {
    auto const parsed = parse_fsh_locator(bad);
    ASSERT_FALSE(parsed.has_value()) << bad;
    EXPECT_EQ(parsed.error().code, Code::invalid_argument) << bad;
  }
  EXPECT_EQ(parse_fsh_locator("h:65535")->port, 65535);
}

TEST(Fsh, AnIdnReplyIsAnFshOnlyForTheFourModels) {
  EXPECT_TRUE(is_fsh_idn(bench_idn));
  for(auto const *model : {"FSH4", "FSH8", "FSH13"}) {
    EXPECT_TRUE(is_fsh_idn(std::string{"Rohde&Schwarz,"} + model + ",1,V1")) << model;
  }
  EXPECT_FALSE(is_fsh_idn(keysight_idn));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH20,1"));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH5,1,V1"));
}

std::vector<std::string> ids_of(std::vector<FshTransducerFile> const &files, std::string_view extension) {
  std::vector<std::string> out;
  for(auto const &file : files) {
    if(file.extension == extension) {
      out.push_back(file.name + "." + std::string{file.extension});
    }
  }
  return out;
}

// Converting them would overflow the register.
TEST(Fsh, AStatusNumberOutsideTheRegisterRangeIsADeviceError) {
  for(std::string_view const reply : {"22222222222;2", "3;9999999999", "8888848888;4", "3;33333333333"}) {
    auto const flags = fsh_flags(reply);
    ASSERT_FALSE(flags.has_value()) << reply;
    EXPECT_EQ(flags.error().code, Code::device_error) << reply;
  }
}

TEST(Fsh, FshRepliesOfAnotherShapeAreDeviceErrors) {
  std::string const example =
      "1000000000.000000;10000000.000000;100000.000000;0;1000.000000;0;RMS;WRIT;1;-40;0.000000;10.000000;0;0;0.250000;1;IMM;NEG;50."
      "000000;INT;100.000000;DBM;0.000000;10.000000;LOG;50.000000;1000000.000000";
  auto const good = parse_fsh_settings(example);
  ASSERT_TRUE(good.has_value());
  EXPECT_DOUBLE_EQ(good->center_hz, 1e9);
  EXPECT_EQ(good->detector, "RMS");
  EXPECT_TRUE(good->sweep_time_auto);
  EXPECT_DOUBLE_EQ(good->display_range_db, 100); // field 21
  EXPECT_EQ(good->unit, "DBM");                  // field 22
  EXPECT_DOUBLE_EQ(good->freq_offset_hz, 0);     // field 23
  EXPECT_DOUBLE_EQ(good->ref_position_pct, 10);  // field 24
  EXPECT_EQ(good->y_scale, "LOG");               // field 25
  EXPECT_DOUBLE_EQ(good->trigger_level_pct, 50); // field 26
  EXPECT_DOUBLE_EQ(good->center_step_hz, 1e6);   // field 27
  // The fields are numbered 1–27.
  auto const with_field = [](std::string const &reply, std::size_t field, std::string const &text) {
    std::string out;
    std::size_t start = 0;
    for(std::size_t current = 1;; ++current) {
      auto const end = reply.find(';', start);
      out += current == field ? text : reply.substr(start, end == std::string::npos ? end : end - start);
      if(end == std::string::npos) {
        break;
      }
      out += ';';
      start = end + 1;
    }
    return out;
  };
  std::vector<std::string> const bad_replies{
      example.substr(0, example.rfind(';')), // 26 fields: the center step joined away
      with_field(example, 1, "x"),           // no number in field 1
      with_field(example, 7, "XYZ"),         // no detector in field 7
      with_field(example, 17, "XYZ"),        // no trigger source in field 17
      with_field(example, 21, "x"),          // no number in field 21
      with_field(example, 22, "XYZ"),        // no unit in field 22
      with_field(example, 23, "x"),          // no number in field 23
      with_field(example, 24, "x"),          // no number in field 24
      with_field(example, 25, "XYZ"),        // no Y scale in field 25
      with_field(example, 26, "x"),          // no number in field 26
      with_field(example, 27, "x"),          // no number in field 27
  };
  for(auto const &reply : bad_replies) {
    auto const parsed = parse_fsh_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  auto const parsed_video = parse_fsh_settings(with_field(example, 17, "VID"));
  ASSERT_TRUE(parsed_video.has_value());
  EXPECT_EQ(parsed_video->trigger_source, "VID");
  std::string short_trace;
  for(int i = 0; i < 630; ++i) {
    short_trace += (i == 0 ? "-90.5" : ",-90.5");
  }
  auto const trace = parse_fsh_trace(short_trace);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().code, Code::device_error);
  EXPECT_TRUE(parse_fsh_trace(short_trace + ",-90.5").has_value());
  auto const charge = parse_fsh_charge("150");
  ASSERT_FALSE(charge.has_value());
  EXPECT_EQ(charge.error().code, Code::device_error);
  auto const no_battery = parse_fsh_charge("99.1e+36");
  ASSERT_TRUE(no_battery.has_value());
  EXPECT_FALSE(no_battery.value().has_value()); // no battery
  auto const running_charge = parse_fsh_charge("57.5");
  ASSERT_TRUE(running_charge.has_value());
  EXPECT_DOUBLE_EQ(*running_charge.value(), 57.5);
  auto const both = fsh_flags("1024;4");
  ASSERT_TRUE(both.has_value());
  EXPECT_TRUE(both->uncalibrated);
  EXPECT_TRUE(both->overload);
  auto const temperature = fsh_flags("16;0");
  EXPECT_TRUE(temperature->uncalibrated);
  EXPECT_FALSE(temperature->overload);
  auto const none = fsh_flags("0;0");
  EXPECT_FALSE(none->uncalibrated);
  EXPECT_FALSE(none->overload);
  EXPECT_FALSE(fsh_flags("1").has_value());
  auto const poll = parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;IMM;POS;50.000000;INT");
  ASSERT_TRUE(poll.has_value());
  EXPECT_TRUE(poll->flags.uncalibrated);
  EXPECT_TRUE(poll->flags.overload);
  EXPECT_DOUBLE_EQ(poll->ref_level, -30);
  EXPECT_DOUBLE_EQ(poll->display_range_db, 100);
  EXPECT_EQ(poll->unit, "DBUV");
  EXPECT_TRUE(poll->gps_receiver);
  EXPECT_FALSE(poll->gps_connected);
  EXPECT_DOUBLE_EQ(poll->gps_correction, 1);
  EXPECT_EQ(poll->trigger_source, "IMM");
  EXPECT_EQ(poll->trigger_slope, "POS");
  EXPECT_DOUBLE_EQ(poll->impedance_ohm, 50);
  EXPECT_EQ(poll->reference, "INT");
  auto const video = parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;VID;NEG;75.000000;EXT");
  ASSERT_TRUE(video.has_value());
  EXPECT_EQ(video->trigger_source, "VID");
  EXPECT_EQ(video->trigger_slope, "NEG");
  EXPECT_DOUBLE_EQ(video->impedance_ohm, 75);
  EXPECT_EQ(video->reference, "EXT");
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;IMM;POS;50.000000").has_value());     // eleven fields
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100").has_value());                                  // four fields
  EXPECT_FALSE(parse_fsh_poll("1024;4;x;100;DBUV;1;0;1;IMM;POS;50.000000;INT").has_value());   // no number in field 3
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;XYZ;1;0;1;IMM;POS;50.000000;INT").has_value());  // no unit in field 5
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;2;0;1;IMM;POS;50.000000;INT").has_value()); // the receiver state is not 0 or 1
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;2;1;IMM;POS;50.000000;INT").has_value()); // the connection is not 0 or 1
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;x;IMM;POS;50.000000;INT").has_value()); // no number in the correction
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;XYZ;POS;50.000000;INT").has_value()); // no name in the trigger source
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;IMM;XYZ;50.000000;INT").has_value()); // no name in the slope
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;IMM;POS;x;INT").has_value());         // no number in the impedance
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;DBUV;1;0;1;IMM;POS;50.000000;XYZ").has_value()); // no name in the reference
  auto const state = parse_fsh_gps_state("0;0;1");
  ASSERT_TRUE(state.has_value());
  EXPECT_FALSE(state->receiver);
  EXPECT_FALSE(state->connected);
  EXPECT_DOUBLE_EQ(state->correction, 1);
  EXPECT_FALSE(parse_fsh_gps_state("0;0").has_value());   // two fields
  EXPECT_FALSE(parse_fsh_gps_state("x;0;1").has_value()); // no number in the receiver state
  EXPECT_FALSE(parse_fsh_gps_state("0;0;x").has_value()); // no number in the correction
  EXPECT_FALSE(parse_fsh_gps_state("2;0;1").has_value()); // the receiver state is not 0 or 1
  EXPECT_FALSE(parse_fsh_gps_state("0;2;1").has_value()); // the connection is not 0 or 1
  auto const position = parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;LOW");
  ASSERT_TRUE(position.has_value());
  EXPECT_TRUE(position->valid);
  EXPECT_EQ(position->fix, "low");
  EXPECT_DOUBLE_EQ(*position->latitude, dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(*position->longitude, dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(*position->altitude, 554.1);
  EXPECT_EQ(*position->satellites, 8);
  auto const no_fix = parse_fsh_gps_position("0;0,0,0.000;0,0,0.000;0.0;0;INS");
  ASSERT_TRUE(no_fix.has_value());
  EXPECT_FALSE(no_fix->valid);
  EXPECT_EQ(no_fix->fix, "none");
  EXPECT_FALSE(no_fix->latitude.has_value());
  EXPECT_FALSE(no_fix->satellites.has_value());
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8").has_value());      // five fields
  EXPECT_FALSE(parse_fsh_gps_position("2;48,7,40.0;11,36,46.2;554.1;8;LOW").has_value());  // the validity is not 0 or 1
  EXPECT_FALSE(parse_fsh_gps_position("1;48.0,7.0;11,36,46.2;554.1;8;LOW").has_value());   // no seconds in the latitude
  EXPECT_FALSE(parse_fsh_gps_position("1;x,7,40.0;11,36,46.2;554.1;8;LOW").has_value());   // no number in the degrees
  EXPECT_FALSE(parse_fsh_gps_position("1;48,x,40.0;11,36,46.2;554.1;8;LOW").has_value());  // no number in the minutes
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;x;8;LOW").has_value());      // no number in the altitude
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;x;LOW").has_value());  // no number in the satellites
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;XYZ").has_value());  // a quality that matches none
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;LOWX").has_value()); // a quality that matches none
  EXPECT_TRUE(parse_fsh_gps_position("1;-48,7,40.0;11,36,46.2;554.1;8;MED").has_value());  // the sign and a shorter quality
  std::string real32 = "#42524";
  real32.append(2524, static_cast<char>(0xC2));
  real32 += '\n';
  ASSERT_EQ(real32.size(), 2531U);
  auto const real32_ok = parse_fsh_real32_trace(real32);
  ASSERT_TRUE(real32_ok.has_value());
  EXPECT_EQ(real32_ok->size(), 631U);
  std::string another_header = real32;
  another_header[1] = '3';
  auto const bad_header = parse_fsh_real32_trace(another_header);
  ASSERT_FALSE(bad_header.has_value());
  EXPECT_EQ(bad_header.error().code, Code::device_error);
  std::string wrong_count = real32;
  wrong_count.replace(2, 4, "2525");
  auto const bad_count = parse_fsh_real32_trace(wrong_count);
  ASSERT_FALSE(bad_count.has_value());
  EXPECT_EQ(bad_count.error().code, Code::device_error);
  auto const bad_length = parse_fsh_real32_trace(real32.substr(0, 2530));
  ASSERT_FALSE(bad_length.has_value());
  EXPECT_EQ(bad_length.error().code, Code::device_error);
  // The FSH's own reply: two disk numbers, then 9 fields per file; one name holds a space.
  std::string const bench_catalog_reply = "8269824,7643136,BBHA9120,pritrd,8421,2023,07,25,13,14,48,"
                                          "HA-Z350 700-4000,pritrd,7069,2023,07,25,13,14,48,"
                                          "FSH-Z38,sectrd,214,2023,07,25,13,14,48,"
                                          "RFEX_Dummy,isotrd,251,2023,07,25,13,14,48";
  auto const catalog = parse_fsh_transducer_catalog(bench_catalog_reply);
  ASSERT_TRUE(catalog.has_value());
  EXPECT_EQ(catalog->size(), 4U);
  EXPECT_EQ((*catalog)[1].name, "HA-Z350 700-4000");
  EXPECT_EQ((*catalog)[1].extension, "pritrd");
  EXPECT_EQ((*catalog)[3].extension, "isotrd");
  for(auto const &bad : {std::string{"8269824"}, std::string{"1,2,3,pritrd,4,2023,07,25,13,14"}, std::string{"1,2,pritrd,4,x,2023,07,25,13,14"}}) {
    auto const parsed = parse_fsh_transducer_catalog(bad);
    ASSERT_FALSE(parsed.has_value()) << bad;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  std::string const nan_example = "1550000000.000000;2900000000.000000;10000.000000;0.363000;1;1;WRIT;S22;-40.000000;0;0";
  auto const nan_good = parse_fsh_nan_settings(nan_example);
  ASSERT_TRUE(nan_good.has_value());
  EXPECT_DOUBLE_EQ(nan_good->center_hz, 1.55e9);
  EXPECT_DOUBLE_EQ(nan_good->span_hz, 2.9e9);
  EXPECT_DOUBLE_EQ(nan_good->if_bandwidth_hz, 10e3);
  EXPECT_DOUBLE_EQ(nan_good->sweep_time_s, 0.363);
  EXPECT_TRUE(nan_good->sweep_time_auto);
  EXPECT_EQ(nan_good->sweep_count, 1);
  EXPECT_EQ(nan_good->trace_mode, "WRIT");
  EXPECT_EQ(nan_good->s_parameter, "S22");
  EXPECT_DOUBLE_EQ(nan_good->tg_level_dbm, -40);
  EXPECT_FALSE(nan_good->user_calibration);
  EXPECT_FALSE(nan_good->continuous);
  std::vector<std::string> const nan_bad{
      nan_example + ";0",                // twelve fields
      with_field(nan_example, 1, "x"),   // no number in field 1
      with_field(nan_example, 3, "x"),   // no number in field 3
      with_field(nan_example, 9, "x"),   // no number in field 9
      with_field(nan_example, 11, "x"),  // no number in field 11
      with_field(nan_example, 7, "XYZ"), // no trace mode in field 7
      with_field(nan_example, 8, "S33"), // no S-parameter in field 8
      with_field(nan_example, 10, "2"),  // the user calibration is not 0 or 1
      with_field(nan_example, 11, "2"),  // the continuous sweep is not 0 or 1
  };
  for(auto const &reply : nan_bad) {
    auto const parsed = parse_fsh_nan_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  auto const nan_poll = parse_fsh_nan_poll("1024;4;" + nan_example);
  ASSERT_TRUE(nan_poll.has_value());
  EXPECT_TRUE(nan_poll->flags.uncalibrated);
  EXPECT_TRUE(nan_poll->flags.overload);
  EXPECT_EQ(nan_poll->settings.s_parameter, "S22");
  EXPECT_DOUBLE_EQ(nan_poll->settings.tg_level_dbm, -40);
  EXPECT_FALSE(parse_fsh_nan_poll("1024;4;" + nan_example.substr(0, nan_example.rfind(';'))).has_value()); // twelve fields
  EXPECT_FALSE(parse_fsh_nan_poll("x;4;" + nan_example).has_value());                                      // no number in the first status field
  EXPECT_FALSE(parse_fsh_nan_poll("1024;4294967296;" + nan_example).has_value());                          // the flag is outside the register range
}

TEST(Fsh, AnFshAtAConfiguredAddressIsDiscovered) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(server.port())}));
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "fsh:127.0.0.1:" + std::to_string(server.port()));
  EXPECT_EQ(found[0].label, "R&S FSH20");
  EXPECT_EQ(found[0].serial, "120655/030");
  EXPECT_FALSE(found[0].in_use);
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.received(), std::vector<std::string>{"*IDN?"});

  Loopback const second{bench_idn};
  auto const port_text = std::to_string(second.port());
  auto const twice = driver.discover(context_with({"fsh:LOCALHOST:" + port_text, "fsh:localhost:" + port_text}));
  ASSERT_EQ(twice.size(), 1U);
  EXPECT_EQ(twice[0].address, "fsh:LOCALHOST:" + port_text); // the first spelling
  EXPECT_EQ(second.connections(), 1);
}

TEST(Fsh, AConfiguredAddressThatIsNoFshOrSilentIsNotListed) {
  FshDriver driver;
  Loopback const keysight{keysight_idn};
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(keysight.port())})).empty());

  std::uint16_t closed_port = 0; // a port nobody listens on
  {
    Loopback const temporary{""};
    closed_port = temporary.port();
  }
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(closed_port)})).empty());

  Loopback const silent{""};
  auto const start = std::chrono::steady_clock::now();
  auto const context = context_with({"fsh:127.0.0.1:" + std::to_string(silent.port())}, 1000ms);
  EXPECT_TRUE(driver.discover(context).empty());
  EXPECT_LE(std::chrono::steady_clock::now(), context.deadline + rfbench::test_support::latency(200ms));
  EXPECT_GE(seconds_since(start), 0.9);
}

TEST(Fsh, AnOpenFshIsListedInUseWithoutConnecting) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const address = "fsh:127.0.0.1:" + std::to_string(server.port());
  auto context = context_with({address});
  context.open = {address};
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_TRUE(found[0].in_use);
  EXPECT_EQ(found[0].label, "R&S FSH");
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, DiscoveryTouchesNoOtherPluginsAddress) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(context_with({"tinysa:/dev/x", "sim:analyzer", "tinysa:127.0.0.1:" + std::to_string(server.port())}));
  EXPECT_TRUE(found.empty());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, AnFshOnUsbIsListedWithoutConnecting) {
  FshDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 1s;
  context.usb = {
      transport::UsbDevice{.vendor_id = 0x0aad, .product_id = 0x0001, .serial = "", .product = "FSH20", .manufacturer = "Rohde & Schwarz"}};
  auto found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "fsh:172.16.10.10");
  EXPECT_EQ(found[0].label, "R&S FSH20 on USB");
  EXPECT_FALSE(found[0].in_use);
  context.open = {"fsh:172.16.10.10"};
  EXPECT_TRUE(driver.discover(context).at(0).in_use);
  context.open.clear();
  context.usb = {transport::UsbDevice{.vendor_id = 0x0483, .product_id = 0x0001, .serial = "", .product = "FSH20", .manufacturer = ""},
                 transport::UsbDevice{.vendor_id = 0x0aad, .product_id = 0x0001, .serial = "", .product = "FSH5", .manufacturer = ""}};
  EXPECT_TRUE(driver.discover(context).empty());
}

TEST(Fsh, AnotherInstrumentFailsOpen) {
  Loopback const server{keysight_idn};
  FshDriver driver;
  QuietHost host;
  TestSink sink{std::make_shared<SpyLog>()};
  auto const opened = driver.open("fsh:127.0.0.1:" + std::to_string(server.port()), host, sink);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::unsupported);
  EXPECT_NE(opened.error().message.find(std::string{"this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '"} + keysight_idn + "' to *IDN?"),
            std::string::npos)
      << opened.error().message;
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.received(), std::vector<std::string>{"*IDN?"});
}

TEST(FshTrace, ATraceHostSeesEveryExchange) {
  auto const lines = open_logging("AFshOpens", Level::trace);
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("> "); }));
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("< "); }));
}

TEST(FshTrace, AHostBelowTraceSeesNoExchange) {
  auto const lines = open_logging("AFshOpens", Level::debug);
  EXPECT_FALSE(std::ranges::any_of(lines, &is_traffic)) << "the plugin built a trace line it need not";
}

TEST(Fsh, AnFshOpens) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  EXPECT_EQ(session.device().schema().device_label, "R&S FSH20 (V3.50)");
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const values = session.read();
  EXPECT_EQ(std::get<std::string>(*find(values, "options")), "K40,K42,K43,K15,K16");
  EXPECT_EQ(std::get<std::string>(*find(values, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(*find(values, "continuous")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "battery_percent"))); // mains
  EXPECT_EQ(std::get<std::string>(*find(values, "power_source")), "mains");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.access != Access::write) {
      EXPECT_NE(find(values, parameter.id), nullptr) << "read({}) lacks " << parameter.id;
    }
  }
  EXPECT_EQ(session.write({{Id{"continuous"}, Value{false}}}).settings_sequence, 1U); // the sequence after open
}

// `*CLS` goes because a stale error-queue entry of another program would fail the first checked command.
TEST(Fsh, AnFshOpenSendsNoResetCommand) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0); // without the error queries that follow every checked command
  std::vector<std::string> const head{"*IDN?\n",
                                      "*OPT?\n",
                                      "*CLS\n",
                                      "INST?\n",
                                      settings_query_text,
                                      "SYST:POW:SOUR?\n",
                                      "SYST:POW:STAT?\n",
                                      "MMEM:CDIR?\n",
                                      "MMEM:CDIR '\\Public\\Transducers'\n",
                                      "MMEM:CAT?\n",
                                      "MMEM:CDIR '\\Public'\n",
                                      "CORR:TRAN1:SEL?\n",
                                      "CORR:TRAN2:SEL?\n",
                                      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                      gps_state_query_text};
  ASSERT_GE(sent.size(), head.size());
  EXPECT_TRUE(std::equal(head.begin(), head.end(), sent.begin()));
}

TEST(Fsh, AnFshCloseOfAnIdleDeviceWritesNothing) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_entries = session.log().size();
  auto device = session.take();
  device.reset(); // the close of an idle device
  EXPECT_EQ(session.log().size(), open_entries) << "the close wrote something";
}

TEST(Fsh, AnFshOpenedInNetworkModeStaysInIt) {
  auto state = fake_state("NAN");
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0);
  EXPECT_EQ(std::ranges::count_if(sent, [](auto const &line) { return line.starts_with("INST "); }), 0) << "the open sent a mode command";
  std::vector<std::string> const head{"*IDN?\n", "*OPT?\n", "*CLS\n", "INST?\n", nan_settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n"};
  EXPECT_EQ(sent, head);
  EXPECT_EQ(state->mode, "NAN");
  EXPECT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  EXPECT_EQ(session.sink().busy_count(), 0U);
  auto const mode = session.read({Id{"mode"}});
  EXPECT_EQ(std::get<std::string>(mode.at(0).second), "network_analyzer");
  // The transducers and the GPS state: the network analyzer mode does not answer them.
  auto const mark = session.log().size();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const back = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(back, std::string{"MMEM:CAT?\n"}), back.end());
  EXPECT_NE(std::ranges::find(back, std::string{gps_state_query_text}), back.end());
  EXPECT_FALSE(session.device().schema().parameters.empty());
}

TEST(Fsh, AnFshInAThirdModeFailsOpenAndIsNotSwitched) {
  auto state = fake_state("REC");
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_FALSE(session.ok());
  EXPECT_EQ(session.code(), Code::device_error);
  EXPECT_NE(session.message().find("the FSH is in the mode REC"), std::string::npos) << session.message();
  EXPECT_EQ(state->mode, "REC");
  EXPECT_EQ(session.log().count_writes("INST SAN\n", ""), 0);
}

TEST(Fsh, AnFshThatLeavesForAThirdModeIsReportedOnce) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->mode = "REC";
  auto first = session.fresh_sink();
  EXPECT_FALSE(session.device().acquire(first).has_value());
  EXPECT_EQ(first.changed().size(), 1U);
  auto second = session.fresh_sink();
  EXPECT_FALSE(session.device().acquire(second).has_value());
  EXPECT_TRUE(second.changed().empty()) << "the retry reports the same mode again";
}

TEST(Fsh, AnFshWhoseTransducerCatalogFailsGoesBackToItsDirectory) {
  auto state = fake_state();
  state->answers["MMEM:CAT?"] = "no catalog\n";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_FALSE(session.ok());
  auto const sent = session.log().writes_from(0);
  auto const asked = std::ranges::find(sent, std::string{"MMEM:CAT?\n"});
  ASSERT_NE(asked, sent.end());
  EXPECT_NE(std::find(asked, sent.end(), std::string{"MMEM:CDIR '\\Public'\n"}), sent.end());
}

// The queries are scripted, the rest is recorded.
TEST(Fsh, AnFshMarkerActionPutsAMarkerThatWasOnBackWhereItStood) {
  auto state = fake_state();
  std::string const save{marker_save_query_text_for_fake};
  state->answers[save] = "1;0;0;0;3\n";
  state->answers["CALC:MARK1:X?"] = "100500000\n";
  state->answers["CALC:MARK1:FUNC:NOIS:RES?"] = "-120\n";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto sink = session.fresh_sink();
  auto const mark = session.log().size();
  auto const done = session.device().run("noise_marker", {{Id{"frequency"}, Value{session.read({Id{"sweep.center"}}).at(0).second}}}, sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const writes = session.log().writes_from(mark);
  auto const restored = std::ranges::find(writes, std::string{"CALC:MARK1 ON\n"});
  auto const placed = std::ranges::find(writes, std::string{"CALC:MARK1:X 100500000.000\n"});
  EXPECT_NE(restored, writes.end());
  EXPECT_NE(placed, writes.end()) << "the marker stayed at the action's frequency";
}

struct Step {
  char const *what;
  std::vector<std::pair<Outcome, Value>> results;
  std::vector<std::string> changed;
  Values changes; // filled in from the writes below
};

std::vector<Step> read_back_steps() {
  auto const real = [](char const *id, double value) { return Values{{Id{id}, Value{value}}}; };
  auto const flag = [](char const *id, bool value) { return Values{{Id{id}, Value{value}}}; };
  auto const text = [](char const *id, char const *value) { return Values{{Id{id}, Value{std::string{value}}}}; };
  std::vector<Values> changes{real("sweep.center", 433.5e6),
                              real("sweep.span", 4e6),
                              real("sweep.start", 433e6),
                              real("sweep.stop", 435e6),
                              real("rbw", 30e3),
                              real("rbw", 4e3),
                              flag("rbw.auto", true),
                              real("rbw", 100e3),
                              flag("rbw.auto", false),
                              real("vbw", 10e3),
                              flag("vbw.auto", true),
                              flag("vbw.auto", false),
                              real("ref_level", -30),
                              real("ref_level.offset", 3),
                              real("ref_level.offset", 0),
                              real("attenuation", 10),
                              real("attenuation", 7),
                              flag("attenuation.auto", true),
                              real("attenuation", 10),
                              flag("attenuation.auto", false),
                              flag("preamp", true),
                              real("attenuation", 40),
                              flag("preamp", false),
                              real("sweep_time", 0.0001),
                              real("sweep_time", 0.001),
                              real("sweep_time", 0.01),
                              real("sweep_time", 0.5),
                              flag("sweep_time.auto", true)};
  for(char const *detector : {"auto_peak", "peak", "neg_peak", "sample", "rms"}) {
    changes.push_back(text("detector", detector));
  }
  for(char const *mode : {"clear_write", "max_hold", "min_hold", "average"}) {
    changes.push_back(text("detector", "neg_peak"));
    changes.push_back(text("trace[1].mode", mode));
  }
  changes.push_back(Values{{Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  changes.push_back(flag("continuous", false));
  changes.push_back(flag("continuous", true));
  changes.push_back(text("mode", "analyzer"));
  changes.push_back(Values{{Id{"sweep.center"}, Value{433.92e6}}, {Id{"sweep.span"}, Value{30e9}}});
  // What, results, changed ids: from the hardware log of the recorded run.
  std::vector<Step> steps{
      {"center", {{Outcome::applied, Value{433500000.0}}}, {"sweep.center", "sweep.start", "sweep.stop"}, {}},
      {"span", {{Outcome::applied, Value{4e+06}}}, {"sweep.start", "sweep.stop", "sweep.span", "sweep_time"}, {}},
      {"start", {{Outcome::applied, Value{4.33e+08}}}, {"sweep.center", "sweep.start", "sweep.span", "sweep_time"}, {}},
      {"stop", {{Outcome::applied, Value{4.35e+08}}}, {"sweep.center", "sweep.stop", "sweep.span"}, {}},
      {"rbw 30 kHz", {{Outcome::applied, Value{30000.0}}}, {}, {}},
      {"rbw 4 kHz", {{Outcome::coerced, Value{3000.0}}}, {"rbw", "vbw", "sweep_time"}, {}},
      {"rbw.auto true", {{Outcome::applied, Value{true}}}, {"rbw", "rbw.auto", "vbw", "sweep_time"}, {}},
      {"rbw 100 kHz with rbw.auto on", {{Outcome::applied, Value{1e+05}}}, {"rbw", "rbw.auto", "vbw"}, {}},
      {"rbw.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"vbw 10 kHz", {{Outcome::applied, Value{10000.0}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto true", {{Outcome::applied, Value{true}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto false", {{Outcome::applied, Value{false}}}, {"vbw.auto"}, {}},
      {"ref_level -30", {{Outcome::applied, Value{-30.0}}}, {}, {}},
      {"offset 3", {{Outcome::applied, Value{3.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"offset 0", {{Outcome::applied, Value{0.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"attenuation 10", {{Outcome::applied, Value{10.0}}}, {}, {}},
      {"attenuation 7", {{Outcome::coerced, Value{5.0}}}, {"attenuation", "max_input_level"}, {}},
      {"attenuation.auto true", {{Outcome::applied, Value{true}}}, {"attenuation", "attenuation.auto"}, {}},
      {"attenuation 10 with auto on", {{Outcome::applied, Value{10.0}}}, {"attenuation", "attenuation.auto", "max_input_level"}, {}},
      {"attenuation.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"preamp true", {{Outcome::applied, Value{true}}}, {"preamp"}, {}},
      {"attenuation 40 with preamp", {{Outcome::applied, Value{40.0}}}, {"attenuation"}, {}},
      {"preamp false", {{Outcome::applied, Value{false}}}, {"preamp"}, {}},
      {"sweep_time 0.0001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.01", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.5", {{Outcome::applied, Value{0.5}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"sweep_time.auto true", {{Outcome::applied, Value{true}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"auto_peak", {{Outcome::applied, Value{std::string{"auto_peak"}}}}, {"detector"}, {}},
      {"peak", {{Outcome::applied, Value{std::string{"peak"}}}}, {"detector"}, {}},
      {"neg_peak", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"sample", {{Outcome::applied, Value{std::string{"sample"}}}}, {"detector"}, {}},
      {"rms", {{Outcome::applied, Value{std::string{"rms"}}}}, {"detector"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"clear_write", {{Outcome::applied, Value{std::string{"clear_write"}}}}, {}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"max_hold", {{Outcome::applied, Value{std::string{"max_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"min_hold", {{Outcome::applied, Value{std::string{"min_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"average", {{Outcome::applied, Value{std::string{"average"}}}}, {"trace[1].mode"}, {}},
      {"count 4", {{Outcome::applied, Value{std::int64_t{4}}}}, {"trace[1].average_count"}, {}},
      {"continuous false", {{Outcome::applied, Value{false}}}, {"continuous"}, {}},
      {"continuous true", {{Outcome::applied, Value{true}}}, {"continuous"}, {}},
      {"mode analyzer", {{Outcome::applied, Value{std::string{"analyzer"}}}}, {}, {}},
      {"center 433.92 MHz, span 30 GHz",
       {{Outcome::applied, Value{433920000.0}}, {Outcome::rejected, Value{}}},
       {"sweep.center", "sweep.start", "sweep.stop"},
       {}},
  };
  EXPECT_EQ(changes.size(), steps.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, std::min(steps.size(), changes.size()))) {
    steps[index].changes = changes[index];
  }
  return steps;
}

// Each step's report and the sequence before it.
struct ReadBack {
  std::vector<WriteReport> reports;
  std::vector<std::uint64_t> before;
  std::vector<Step> steps;
};

ReadBack replay_read_back() {
  Session session{"AFshReadsBackEverySetting"};
  ReadBack out;
  if(!session.ok()) {
    ADD_FAILURE() << session.message();
    return out;
  }
  auto last = session.write(standard_write());
  out.steps = read_back_steps();
  for(Step const &step : out.steps) {
    out.before.push_back(last.settings_sequence);
    last = session.write(step.changes);
    out.reports.push_back(last);
  }
  return out;
}

// +30 dBm from 10 dB attenuation up and +20 dBm below; the recorded writes cross the threshold both ways.
TEST(Fsh, AnFshMaximumInputFollowsTheAttenuation) {
  auto const run = replay_read_back();
  ASSERT_EQ(run.reports.size(), run.steps.size());
  std::vector<double> seen;
  for(std::size_t const index : std::views::iota(std::size_t{0}, run.steps.size())) {
    if(auto const *value = find(run.reports[index].changed, "max_input_level"); value != nullptr) {
      seen.push_back(std::get<double>(*value));
    }
  }
  EXPECT_EQ(seen, (std::vector<double>{20.0, 30.0}));
}

TEST(Fsh, AnFshWritesAndReadsBackEverySetting) {
  auto const run = replay_read_back();
  ASSERT_EQ(run.reports.size(), run.steps.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, run.steps.size())) {
    auto const &step = run.steps[index];
    auto const &report = run.reports[index];
    ASSERT_EQ(report.results.size(), step.results.size()) << step.what;
    for(std::size_t const result_index : std::views::iota(std::size_t{0}, step.results.size())) {
      EXPECT_EQ(report.results[result_index].id, step.changes[result_index].first) << step.what;
      EXPECT_EQ(report.results[result_index].outcome, step.results[result_index].first) << step.what;
      if(step.results[result_index].first != Outcome::rejected) {
        EXPECT_TRUE(value_equals(report.results[result_index].value, step.results[result_index].second))
            << step.what << ": " << report.results[result_index].id;
      }
    }
    std::vector<std::string> changed;
    for(auto const &[id, value] : report.changed) {
      changed.push_back(id);
    }
    EXPECT_EQ(changed, step.changed) << step.what;
    bool const shaping = std::ranges::any_of(step.changes, [](auto const &entry) {
      return entry.first != "continuous" && entry.first != "mode"; // the display values shape no data
    });
    EXPECT_EQ(report.settings_sequence, run.before[index] + (shaping ? 1 : 0)) << step.what << ": the sequence rises by one per write with a command";
  }
}

TEST(Fsh, AnFshSpanBeyondTheModelIsReportedAsTheFshAnswers) {
  auto const run = replay_read_back();
  ASSERT_FALSE(run.reports.empty());
  auto const &report = run.reports.back();
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].id, "sweep.center");
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(report.results[1].id, "sweep.span");
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected); // the FSH refuses 30 GHz and does not clamp it
  EXPECT_NE(report.results[1].message.find("'FREQ:SPAN 30000000000.000': the instrument reports -222,\"Data out of range;Span[0] out of range.\""),
            std::string::npos)
      << report.results[1].message;
}

TEST(Fsh, AnFshWriteAppliesEntriesInTheDocumentedOrder) {
  Session session{"AFshWritesEverySettingInOneWrite"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read({Id{"unit.power"}}); // the hardware test reads the unit before the write
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM");
  Values const changes{{Id{"continuous"}, Value{true}},
                       {Id{"sweep_time.auto"}, Value{true}},
                       {Id{"preamp"}, Value{false}},
                       {Id{"attenuation"}, Value{10.0}},
                       {Id{"attenuation.auto"}, Value{false}},
                       {Id{"ref_level"}, Value{-30.0}},
                       {Id{"ref_level.offset"}, Value{0.0}},
                       {Id{"detector"}, Value{std::string{"rms"}}},
                       {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
                       {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
                       {Id{"vbw"}, Value{10e3}},
                       {Id{"vbw.auto"}, Value{false}},
                       {Id{"rbw"}, Value{30e3}},
                       {Id{"rbw.auto"}, Value{false}},
                       {Id{"sweep.span"}, Value{2e6}},
                       {Id{"sweep.center"}, Value{433.92e6}},
                       {Id{"unit.power"}, Value{std::string{"DBUV"}}},
                       {Id{"mode"}, Value{std::string{"analyzer"}}}};
  auto const first = session.log().size();
  auto const report = session.write(changes);
  std::vector<std::string> const expected{"INST?\n",
                                          "UNIT:POW DBUV\n", // the unit goes before the window and the level
                                          "FREQ:MODE SWE\n", // the window write puts the instrument in the mode it needs
                                          "FREQ:SPAN 2000000.000\n",
                                          "FREQ:CENT 433920000.000\n",
                                          "BAND:AUTO OFF\n",
                                          "BAND 30000\n",
                                          "BAND:VID:AUTO OFF\n",
                                          "BAND:VID 10000\n",
                                          "DISP:TRAC:MODE WRIT\n",
                                          "SWE:COUN 1\n",
                                          "DET RMS\n",
                                          "DISP:TRAC:Y:RLEV:OFFS 0\n",
                                          "DISP:TRAC:Y:RLEV -30\n",
                                          "INP:ATT:AUTO OFF\n",
                                          "INP:ATT 10\n",
                                          "INP:GAIN:STAT OFF\n",
                                          "SWE:TIME:AUTO ON\n",
                                          settings_query_text};
  EXPECT_EQ(session.log().writes_from(first), expected);
  ASSERT_EQ(report.results.size(), changes.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, changes.size())) {
    EXPECT_EQ(report.results[index].id, changes[index].first);
    EXPECT_NE(report.results[index].outcome, Outcome::rejected) << report.results[index].message;
  }
}

TEST(Fsh, AnFshWriteThePluginRefusesSendsNothing) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  // Only the analyzer and the network analyzer modes can be entered.
  Values const changes{{Id{"mode"}, Value{std::string{"other"}}},
                       {Id{"options"}, Value{std::string{"x"}}},
                       {Id{"foo"}, Value{1.0}},
                       {Id{"rbw"}, Value{std::string{"x"}}},
                       {Id{"unit.power"}, Value{std::string{"DUVM"}}}, // a field unit is not one of the choices
                       {Id{"trigger.source"}, Value{std::string{"xyz"}}},
                       {Id{"gps.correction"}, Value{1.0}}, // a read-only value
                       {Id{"correction.transducer[1].select"}, Value{std::string{"NOPE.pritrd"}}}};
  auto const report = session.write(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_FALSE(result.message.empty()) << result.id;
  }
  EXPECT_NE(report.results[0].message.find("only the analyzer and the network analyzer modes can be entered"), std::string::npos);
  EXPECT_NE(report.results.back().message.find("not one of the choices"), std::string::npos) << report.results.back().message;
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_EQ(report.results[2].message, "unknown parameter");
  EXPECT_TRUE(same_value(report.results[1].value, Value{std::string{"K40,K42,K43,K15,K16"}})) << "a rejected entry carries the value held";
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
  EXPECT_TRUE(report.changed.empty());
  EXPECT_EQ(report.settings_sequence, 1U);
}

TEST(Fsh, AnFshCoercesThePointsToTheOnesItSweeps) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  auto const report = session.write({{Id{"sweep.points"}, Value{std::int64_t{101}}}, {Id{"max_input_level"}, Value{10.0}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_TRUE(same_value(report.results[0].value, Value{std::int64_t{631}}));
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
}

TEST(Fsh, AnFshRefusesTheNetworkAnalyzerIdsInTheAnalyzerMode) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  Values const changes{{Id{"if_bandwidth"}, Value{10000.0}},
                       {Id{"generator.level"}, Value{-20.0}},
                       {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
                       {Id{"calibration.active"}, Value{std::string{"factory"}}}};
  auto const report = session.write(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("the analyzer mode does not offer it"), std::string::npos) << result.message;
  }
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
  EXPECT_TRUE(report.changed.empty());
  EXPECT_EQ(report.settings_sequence, 1U);
}

TEST(Fsh, AnFshWritesAndReadsBackTheDisplayRange) {
  Session session{"AFshWritesAndReadsBackTheDisplayRange"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"display.range"}});
  ASSERT_TRUE(find(before, "display.range") != nullptr);
  double const range0 = std::get<double>(*find(before, "display.range"));
  auto const first = session.log().size();
  auto const report = session.write({{Id{"display.range"}, Value{50.0}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0);
  EXPECT_EQ(report.settings_sequence, 1U); // the display range shapes no data
  EXPECT_EQ(session.log().writes_from(first), (std::vector<std::string>{"DISP:TRAC:Y 50\n", settings_query_text}));
  ASSERT_EQ(report.changed.size(), 1U);
  EXPECT_EQ(report.changed[0].first, Id{"display.range"});
  EXPECT_DOUBLE_EQ(std::get<double>(report.changed[0].second), 50.0);
  auto const after = session.read({Id{"display.range"}}); // the hardware test reads it back before restoring
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "display.range")), 50.0);
  auto const restore = session.write({{Id{"display.range"}, Value{range0}}});
  ASSERT_EQ(restore.results.size(), 1U);
  EXPECT_EQ(restore.results[0].outcome, Outcome::applied) << restore.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(restore.results[0].value), range0);
  auto const back = session.read({Id{"display.range"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "display.range")), range0);
}

// The replay proves that the open writes no unit: every write must equal the next recorded line.
TEST(Fsh, AnFshReadsTheLevelUnitAtOpen) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write()); // the hardware test's call order: open, standard write, the read
  auto const values = session.read({Id{"unit.power"}});
  ASSERT_TRUE(find(values, "unit.power") != nullptr);
  EXPECT_EQ(std::get<std::string>(*find(values, "unit.power")), "DBM");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBm") << "the schema's ref_level unit is the selected one";
    }
    if(parameter.tag == "spectrum.level_unit") {
      EXPECT_EQ(parameter.choices.size(), 5U);
      EXPECT_EQ(parameter.choices[1].tag_value, "dBµV");
    }
  }
}

// In the hardware test's order.
TEST(Fsh, AnFshWritesTheLevelUnitAndTheSchemaChanges) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const found = session.read({Id{"unit.power"}});
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM"); // the unit the session found

  auto const frame_median = [](Frame const &frame) {
    EXPECT_EQ(frame.channels.size(), 1U);
    auto levels = std::get<std::vector<float>>(frame.channels[0].data);
    std::ranges::sort(levels);
    return static_cast<double>(levels[315]);
  };
  auto watch = [&]() -> Frame {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    auto frames = sink.frames();
    if(frames.size() != 1U) {
      ADD_FAILURE() << "the watch delivered " << frames.size() << " frames, not 1";
      return Frame{};
    }
    return frames[0];
  };

  auto const dbm_report = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the unit it holds
  ASSERT_EQ(dbm_report.results.size(), 1U);
  EXPECT_EQ(dbm_report.results[0].outcome, Outcome::applied) << dbm_report.results[0].message;
  EXPECT_FALSE(dbm_report.schema_changed) << "a write to the unit the instrument holds changes no schema";
  EXPECT_EQ(dbm_report.settings_sequence, 3U) << "the write sent a command for a shapes_data parameter: open 1, the standard write 2, this 3";
  auto const dbm_frame = watch();
  ASSERT_EQ(dbm_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbm_frame.channels[0].unit, "dBm");
  double const dbm_median = frame_median(dbm_frame);

  auto const report = session.write({{Id{"unit.power"}, Value{std::string{"DBUV"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::string>(report.results[0].value), "DBUV");
  EXPECT_TRUE(report.schema_changed) << "a unit write is a schema change";
  EXPECT_NE(find(report.changed, "unit.power"), nullptr);
  ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "ref_level")), 76.99); // −30 dBm + 106.99
  EXPECT_EQ(report.settings_sequence, 4U) << "the DBUV write is the fourth shaping command";
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBµV");
      ASSERT_EQ(parameter.ranges.size(), 1U);
      EXPECT_NEAR(parameter.ranges[0].min, -13.01, 1e-9); // the range follows the unit: −120 dBm + 106.99
      EXPECT_NEAR(parameter.ranges[0].max, 136.99, 1e-9); // 30 dBm + 106.99
    }
  }

  auto const dbuv_frame = watch();
  ASSERT_EQ(dbuv_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbuv_frame.channels[0].unit, "dBµV");
  EXPECT_EQ(std::get<std::string>(*find(dbuv_frame.provenance, "unit.power")), "DBUV");
  EXPECT_EQ(dbuv_frame.settings_sequence, report.settings_sequence);
  EXPECT_NEAR(frame_median(dbuv_frame), dbm_median + 106.99, 3.0) << "the trace comes in the selected unit";

  // The DBMV write only keeps the replay in the recording's order. In V the limits are the linear conversion of the −120 and
  // 30 dBm ends.
  auto const dbmv_report = session.write({{Id{"unit.power"}, Value{std::string{"DBMV"}}}});
  ASSERT_EQ(dbmv_report.results.size(), 1U);
  EXPECT_EQ(dbmv_report.results[0].outcome, Outcome::applied) << dbmv_report.results[0].message;
  auto const dbmv_frame = watch();
  ASSERT_EQ(dbmv_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbmv_frame.channels[0].unit, "dBmV");

  auto const v_report = session.write({{Id{"unit.power"}, Value{std::string{"V"}}}});
  ASSERT_EQ(v_report.results.size(), 1U);
  EXPECT_EQ(v_report.results[0].outcome, Outcome::applied) << v_report.results[0].message;
  auto const v_frame = watch();
  ASSERT_EQ(v_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(v_frame.channels[0].unit, "V");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "V");
      ASSERT_EQ(parameter.ranges.size(), 1U);
      EXPECT_NEAR(parameter.ranges[0].min, 2.2361452e-7, 1e-10); // 10^((−120 − 13.01)/20) V at 50 Ω
      EXPECT_NEAR(parameter.ranges[0].max, 7.071312, 1e-6);      // 10^((30 − 13.01)/20) V
    }
  }
}

// The refresh's own re-read of the catalog is AnFshFullReadReReadsTheTransducerCatalog.
TEST(Fsh, AnFshTransducerCatalogIsReadAtOpen) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<std::string> const open_head{"*IDN?\n",
                                           "*OPT?\n",
                                           "*CLS\n",
                                           "INST?\n",
                                           settings_query_text,
                                           "SYST:POW:SOUR?\n",
                                           "SYST:POW:STAT?\n",
                                           "MMEM:CDIR?\n",
                                           "MMEM:CDIR '\\Public\\Transducers'\n",
                                           "MMEM:CAT?\n",
                                           "MMEM:CDIR '\\Public'\n",
                                           "CORR:TRAN1:SEL?\n",
                                           "CORR:TRAN2:SEL?\n",
                                           "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                           gps_state_query_text};
  auto const sent = session.log().writes_from(0);
  ASSERT_GE(sent.size(), open_head.size());
  EXPECT_TRUE(std::equal(open_head.begin(), open_head.end(), sent.begin())) << "the open sent its reads out of order";
  // 83 pritrd, 4 sectrd, 5 isotrd, from the recording's MMEM:CAT? reply.
  std::string const catalog_reply = [&] {
    auto const &entries = session.log().entries();
    for(std::size_t const index : std::views::iota(std::size_t{1}, entries.size())) {
      if(!entries[index].write && entries[index - 1].write && entries[index - 1].data == "MMEM:CAT?\n") {
        return entries[index].data;
      }
    }
    ADD_FAILURE() << "the open never read the catalog";
    return std::string{};
  }();
  auto const parsed_catalog = parse_fsh_transducer_catalog(catalog_reply);
  ASSERT_TRUE(parsed_catalog.has_value());
  auto const primaries = ids_of(parsed_catalog.value(), "pritrd");
  auto const secondaries = ids_of(parsed_catalog.value(), "sectrd");
  auto const check = [&](std::string_view number, std::vector<std::string> const &expected) {
    auto const choices = parameter_of(session.device().schema(), "correction.transducer[" + std::string{number} + "].select").choices;
    ASSERT_EQ(choices.size(), expected.size());
    EXPECT_NE(std::ranges::find(choices, expected[0], &Choice::id), choices.end()) << expected[0] << " is not a choice";
    EXPECT_EQ(std::ranges::find(choices, std::string{"FSH-Z38.sectrd"}, &Choice::id) == choices.end(), number == "1")
        << "the lists mix the extensions";
    for(auto const &choice : choices) {
      EXPECT_EQ(choice.id, choice.label + "." + (number == "1" ? "pritrd" : "sectrd")) << "the label is not the file name";
      EXPECT_TRUE(choice.id.ends_with("pritrd") == (number == "1")) << "the list holds the other extension: " << choice.id;
      EXPECT_TRUE(choice.id != "RFEX_Dummy.isotrd") << "the list holds an isotrd: " << choice.id;
    }
  };
  check("1", primaries);
  check("2", secondaries);
  auto const mark = session.log().size();
  auto const targeted = session.read(transducer_ids()); // the state queries only, no new catalog
  auto const targeted_sent = session.log().writes_from(mark);
  std::vector<std::string> const targeted_expected{"CORR:TRAN1:SEL?\n", "CORR:TRAN2:SEL?\n",
                                                   "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n"};
  EXPECT_EQ(targeted_sent, targeted_expected);
  EXPECT_TRUE(std::ranges::none_of(targeted_sent, [](std::string const &written) { return written.starts_with("MMEM"); }));
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(targeted, id), nullptr) << "the targeted read lacks " << id;
  }
}

// The recording drops HE200A-500-3000 from the refresh's MMEM:CAT? reply: the selection is matched against the catalog that
// read got.
TEST(Fsh, AnFshFullReadReReadsTheTransducerCatalog) {
  Session session{"AFshOpens.catalogchange"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  std::vector<std::string> const expected{"INST?\n",
                                          settings_query_text,
                                          "SYST:POW:SOUR?\n",
                                          "SYST:POW:STAT?\n",
                                          "MMEM:CDIR?\n",
                                          "MMEM:CDIR '\\Public\\Transducers'\n",
                                          "MMEM:CAT?\n",
                                          "MMEM:CDIR '\\Public'\n",
                                          "CORR:TRAN1:SEL?\n",
                                          "CORR:TRAN2:SEL?\n",
                                          "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                          gps_state_query_text};
  EXPECT_EQ(session.log().writes_from(mark), expected);
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(values, id), nullptr) << "the full read lacks " << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[1].select")), "HE200A-500-3000")
      << "the selection was matched against the catalog the open read, not the one the refresh read";
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[2].select")), "FSH-Z38.sectrd");
}

TEST(Fsh, AnFshOpensWithNothingSelectedSendsNoStateQueries) {
  Session session{"AFshOpens.notransducers"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  for(auto const &written : session.log().writes_from(0)) {
    EXPECT_TRUE(written.find("CORR:TRAN1:STAT") == std::string::npos && written.find("CORR:TRAN2:STAT") == std::string::npos &&
                written.find("CORR:TRAN1:UNIT") == std::string::npos && written.find("CORR:TRAN2:UNIT") == std::string::npos)
        << "a state query went out while nothing is selected: " << written;
  }
  auto const values = session.read();
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[1].state")));
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[2].state")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].unit")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].unit")));
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"correction.transducer[1].state"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected) << report.results[0].message;
  EXPECT_NE(report.results[0].message.find("no factor is selected"), std::string::npos) << report.results[0].message;
  EXPECT_EQ(session.log().size(), mark) << "the rejected write sent or read something";
}

// In the hardware test's order.
TEST(Fsh, AFshSelectsATransducerFactorAndSwitchesItOn) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read(transducer_ids());
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[1].state"))) << "the found factors are selected but off";
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[2].state"))) << "the found factors are selected but off";
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].unit")), "DB");
  session.write(standard_write());
  auto const level = session.read({Id{"ref_level"}, Id{"unit.power"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(level, "ref_level")), -30.0);
  EXPECT_EQ(std::get<std::string>(*find(level, "unit.power")), "DBM");

  // The written file name reads back, and the schema does not change: the axis stands.
  auto const select_mark = session.log().size();
  auto const sel_report = session.write({{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(sel_report.results.size(), 1U);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(std::get<std::string>(sel_report.results[0].value), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(sel_report.schema_changed);
  std::vector<std::string> const select_expected{"CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n", "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n",
                                                 settings_query_text};
  EXPECT_EQ(session.log().writes_from(select_mark), select_expected);

  // The reverse of the plugin's command order: SEL before ON before UNIT:POW DUVM.
  auto const combo_mark = session.log().size();
  auto const combo = session.write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                                    {Id{"correction.transducer[1].state"}, Value{true}},
                                    {Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(combo.results.size(), 3U);
  for(auto const &result : combo.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(combo.changed, "ref_level")), 107.5);
  EXPECT_EQ(std::get<std::string>(*find(combo.changed, "unit.power")), "DUVM");
  auto const combo_sent = session.log().writes_from(combo_mark);
  ASSERT_GE(combo_sent.size(), 5U);
  EXPECT_EQ(combo_sent[0], "CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n");
  EXPECT_EQ(combo_sent[1], "CORR:TRAN1 ON\n");
  EXPECT_EQ(combo_sent[2], "UNIT:POW DUVM\n");
  EXPECT_EQ(combo_sent[3], "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n");
  EXPECT_EQ(combo_sent[4], settings_query_text);
  auto const unit_after = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_after, "unit.power")), "DUVM") << "the factor moved the axis";
  auto const unit_choices = parameter_of(session.device().schema(), "unit.power").choices;
  ASSERT_EQ(unit_choices.size(), 3U);
  EXPECT_EQ(unit_choices[0].id, "DUVM");
  EXPECT_EQ(unit_choices[1].id, "V_M");
  EXPECT_EQ(unit_choices[2].id, "W_M2");
  auto const level_parameter = parameter_of(session.device().schema(), "ref_level");
  EXPECT_EQ(level_parameter.unit, "dBµV/m");
  EXPECT_TRUE(level_parameter.ranges.empty()) << "the field units have no range";

  // The channel's unit is dBµV/m and the provenance carries the six transducer ids.
  auto frame_sink = session.fresh_sink();
  frame_sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(frame_sink).has_value());
  auto const frames = frame_sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].channels[0].unit, "dBµV/m");
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(frames[0].provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  auto const off_mark = session.log().size();
  auto const off = session.write({{Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(off.results.size(), 1U);
  EXPECT_EQ(off.results[0].outcome, Outcome::applied) << off.results[0].message;
  EXPECT_TRUE(off.schema_changed) << "turning the factor off reverts the axis to DBM — the instrument drops the correction";
  std::vector<std::string> const off_expected{"CORR:TRAN1 OFF\n", "CORR:TRAN1:STAT?\n", settings_query_text};
  EXPECT_EQ(session.log().writes_from(off_mark), off_expected);
  auto const five_choices = parameter_of(session.device().schema(), "unit.power").choices;
  EXPECT_EQ(five_choices.size(), 5U);
  EXPECT_EQ(std::get<std::string>(*find(off.changed, "unit.power")), "DBM");
  auto const unit_back = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_back, "unit.power")), "DBM") << "the factor off restores the axis";

  // The secondary FSH-Z38; the axis stays.
  auto const second_select = session.write({{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}}});
  ASSERT_EQ(second_select.results.size(), 1U);
  EXPECT_EQ(second_select.results[0].outcome, Outcome::applied) << second_select.results[0].message;
  EXPECT_EQ(std::get<std::string>(second_select.results[0].value), "FSH-Z38.sectrd");
  auto const second_on = session.write({{Id{"correction.transducer[2].state"}, Value{true}}});
  ASSERT_EQ(second_on.results.size(), 1U);
  EXPECT_EQ(second_on.results[0].outcome, Outcome::applied) << second_on.results[0].message;
  auto const unit_mid = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_mid, "unit.power")), "DBM") << "a dB secondary leaves the axis";
  auto const second_off = session.write({{Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(second_off.results.size(), 1U);
  EXPECT_EQ(second_off.results[0].outcome, Outcome::applied) << second_off.results[0].message;

  // As the session found them; the selection only when it is a catalog id.
  auto const restore1 = session.write(
      {{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}, {Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(restore1.results.size(), 2U);
  for(auto const &result : restore1.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const restore2 = session.write(
      {{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}}, {Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(restore2.results.size(), 2U);
  for(auto const &result : restore2.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const restore3 = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}, {Id{"ref_level"}, Value{-30.0}}});
  ASSERT_EQ(restore3.results.size(), 2U);
  for(auto const &result : restore3.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  // The two selections and states plus the axis (the settings query).
  std::vector<Id> restore_watch = transducer_ids();
  restore_watch.emplace_back("unit.power");
  restore_watch.emplace_back("ref_level");
  auto const restored = session.read(restore_watch);
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[1].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[2].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].unit")), "DB");
  EXPECT_EQ(std::get<std::string>(*find(restored, "unit.power")), "DBM");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "ref_level")), -30.0);
}

// 10 Hz is the smallest span the FSH accepts.
TEST(Fsh, AnFshWindowWithStartAboveStopIsCoerced) {
  Session session{"AFshCoercesAWindowWithStartAboveStop"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_TRUE(find(before, "sweep.start") != nullptr && find(before, "sweep.stop") != nullptr);
  double const start0 = std::get<double>(*find(before, "sweep.start"));
  double const stop0 = std::get<double>(*find(before, "sweep.stop"));

  auto const first = session.log().size();
  auto const above = session.write({{Id{"sweep.start"}, Value{stop0 + 10e6}}});
  ASSERT_EQ(above.results.size(), 1U);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6); // the read-back start of the collapsed window
  auto const sent = session.log().writes_from(first);
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent[0], "FREQ:MODE SWE\n");    // the window write puts the instrument in the mode it needs
  EXPECT_EQ(sent[1], "FREQ:SPAN 10.000\n"); // onto the written edge, span 10 Hz
  EXPECT_TRUE(sent[2].starts_with("FREQ:CENT "));
  EXPECT_EQ(sent[3], settings_query_text);
  auto const collapsed = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const second_mark = session.log().size();
  auto const below = session.write({{Id{"sweep.stop"}, Value{start0}}});
  ASSERT_EQ(below.results.size(), 1U);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const sent2 = session.log().writes_from(second_mark);
  ASSERT_EQ(sent2.size(), 4U);
  EXPECT_EQ(sent2[1], "FREQ:SPAN 10.000\n");
  auto const low = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.stop")), start0);

  // A negative span rejects every window entry and sends no window command.
  auto const third_mark = session.log().size();
  auto const negative = session.write({{Id{"sweep.span"}, Value{-5e6}}});
  ASSERT_EQ(negative.results.size(), 1U);
  EXPECT_EQ(negative.results[0].outcome, Outcome::rejected);
  EXPECT_NE(negative.results[0].message.find("the window must end above its start"), std::string::npos);
  EXPECT_EQ(session.log().size(), third_mark) << "the rejected write sent something";

  auto const restore = session.write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}});
  ASSERT_EQ(restore.results.size(), 2U);
  for(auto const &result : restore.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.stop")), stop0);
}

// The poll reads the flags, the display values and the unit in one round trip.
TEST(Fsh, AnFshContinuousStatusPollReportsADisplayChange) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms; // the hardware test's value
  Session session{"AFshContinuousStatusPollSeesADisplayChange", options};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  ASSERT_TRUE(find(before, "ref_level") != nullptr && find(before, "display.range") != nullptr && find(before, "unit.power") != nullptr);
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble

  std::this_thread::sleep_for(400ms); // the poll is due at the first watch
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty()) << "the first poll reads the values the session found";
  EXPECT_EQ(first.schema_changes(), 0U);
  auto const frames = first.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const sequence = frames[0].settings_sequence;

  // The hardware session changed DISP:TRAC:Y:RLEV to -40, DISP:TRAC:Y to 80 and UNIT:POW to DBUV on a second connection.
  std::this_thread::sleep_for(400ms);
  auto middle = session.fresh_sink();
  middle.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(middle).has_value());
  auto const changed = middle.changed();
  ASSERT_EQ(changed.size(), 1U) << "the poll that reads the change reports it once";
  EXPECT_EQ(changed[0].second, sequence + 1) << "unit.power is shapes_data: the sequence rises first";
  ASSERT_TRUE(find(changed[0].first, "ref_level") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "display.range") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "unit.power") != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "display.range")), 80.0);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(middle.schema_changes(), 1U) << "the unit change is a schema change";
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBµV");
    }
  }
  auto const middle_frames = middle.frames();
  ASSERT_EQ(middle_frames.size(), 1U);
  EXPECT_EQ(middle_frames[0].settings_sequence, sequence + 1);
  EXPECT_EQ(middle_frames[0].channels[0].unit, "dBµV") << "the frame after the poll carries the new unit";

  std::this_thread::sleep_for(400ms);
  auto third = session.fresh_sink();
  third.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(third).has_value());
  EXPECT_TRUE(third.changed().empty()) << "the next poll, unchanged, reports nothing";
  ASSERT_EQ(third.frames().size(), 1U);
}

// With the receiver off no position query goes.
TEST(Fsh, AnFshOpenWithTheReceiverOffSendsNoPositionQuery) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  ASSERT_FALSE(open_sent.empty());
  EXPECT_EQ(open_sent.back(), gps_state_query_text) << "the open's writes end with the GPS state line";
  EXPECT_TRUE(std::ranges::none_of(open_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "the open sent a position query while the receiver is off";
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<bool>(*find(values, "gps.receiver")), false);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "gps.correction")), 1.0); // the state line's third field
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.satellites")));
  auto const read_sent = session.log().writes_from(mark);
  EXPECT_EQ(read_sent.back(), gps_state_query_text) << "the read ends with the GPS state line";
  EXPECT_TRUE(std::ranges::none_of(read_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "the read sent a position query while the receiver is off";
}

TEST(Fsh, AnFshOpenWithTheReceiverOnAndNoConnectionSendsNoPositionQuery) {
  Session session{"AFshOpens.gpson"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  EXPECT_EQ(open_sent.back(), gps_state_query_text);
  EXPECT_TRUE(std::ranges::none_of(open_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }));
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<bool>(*find(values, "gps.receiver")), true);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "gps.correction")), 1.0); // the state line's third field
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.satellites")));
  auto const read_sent = session.log().writes_from(mark);
  EXPECT_EQ(read_sent.back(), gps_state_query_text);
  EXPECT_TRUE(std::ranges::none_of(read_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }));
}

// Scripted: the bench has no GPS receiver.
TEST(Fsh, AnFshOpenWithTheReceiverOnAndConnectedReadsThePosition) {
  Session session{"AFshOpens.gpsfix"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  ASSERT_GE(open_sent.size(), 2U);
  EXPECT_EQ(open_sent[open_sent.size() - 2], gps_state_query_text);
  EXPECT_EQ(open_sent.back(), gps_position_query_text);
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(values, "position.satellites")), 8);
  auto const read_sent = session.log().writes_from(mark);
  ASSERT_GE(read_sent.size(), 2U);
  EXPECT_EQ(read_sent[read_sent.size() - 2], gps_state_query_text);
  EXPECT_EQ(read_sent.back(), gps_position_query_text) << "the read of every id sends both lines again";
}

TEST(Fsh, AnFshPollSendsNoPositionQueryWhileTheReceiverIsOff) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms;
  Session session{"AFshContinuousStatusPollSeesADisplayChange", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble
  std::this_thread::sleep_for(400ms);
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  std::this_thread::sleep_for(400ms);
  auto middle = session.fresh_sink();
  middle.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(middle).has_value());
  auto const sent = session.log().writes_from(0);
  EXPECT_TRUE(std::ranges::find(sent, std::string{status_poll_text}) != sent.end()) << "the polls write the twelve-value line";
  EXPECT_TRUE(std::ranges::none_of(sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "a poll sent a position query while the receiver is off";
  for(auto const &[values, sequence] : middle.changed()) {
    for(auto const &[id, value] : values) {
      EXPECT_FALSE(id.starts_with("position.")) << "the poll holds a position id";
      EXPECT_NE(id, "gps.receiver") << "the poll holds a gps id";
    }
  }
}

// Every poll writes the twelve-value line and then the position line.
TEST(Fsh, AnFshPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms;
  Session session{"AFshContinuousStatusPollSeesADisplayChange.gpspoll", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble
  std::this_thread::sleep_for(400ms);
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const sent = session.log().writes_from(mark);
  ASSERT_GE(sent.size(), 3U);
  EXPECT_EQ(sent[1], status_poll_text) << "the poll writes the twelve-value line";
  EXPECT_EQ(sent[2], gps_position_query_text) << "the poll writes the position line after it";
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "gps.receiver")));
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(changed[0].first, "position.satellites")), 8);
  auto const frames = first.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(changed[0].second, frames[0].settings_sequence) << "the sequence stands";
}

TEST(Fsh, AnFshSingleMeasurementPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.singlegpsfix", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto const mark = session.log().size();
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{"INST?\n", settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n",
                                                                       gps_state_query_text, gps_position_query_text}));
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "gps.receiver")));
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(changed[0].first, "position.satellites")), 8);
  EXPECT_EQ(changed[0].second, 1U) << "the sequence stands";
}

// The poll's position reply is `VAL?` `0`.
TEST(Fsh, AnFshReadResetsThePositionCopyWhenTheFixIsLost) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.gpsfix.lostfix", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const held = session.read();
  EXPECT_EQ(std::get<std::string>(*find(held, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(held, "position.satellites")), 8);
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.satellites")));
}

// The write sends the `SYST:POS:GPS` command, the state line read-back and no settings query.
TEST(Fsh, AnFshWritesTheReceiverSwitchAndReadsItBack) {
  Session session{"AFshSwitchesTheGpsReceiverAndReadsBackItsState"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const gps_ids{Id{"gps.receiver"},       Id{"gps.correction"},    Id{"position.fix"},       Id{"position.latitude"},
                                Id{"position.longitude"}, Id{"position.altitude"}, Id{"position.satellites"}};
  auto const found = session.read(gps_ids);
  auto const receiver = std::get<bool>(*find(found, "gps.receiver"));
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"gps.receiver"}, Value{!receiver}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<bool>(report.results[0].value), !receiver);
  EXPECT_EQ(std::get<bool>(*find(report.changed, "gps.receiver")), !receiver);
  EXPECT_EQ(report.settings_sequence, 1U) << "the switch raises no sequence";
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(sent, (std::vector<std::string>{std::string{"SYST:POS:GPS "} + (receiver ? "OFF" : "ON") + "\n", gps_state_query_text}))
      << "the write sends the command and the state line read-back, no settings query";
  auto const back_mark = session.log().size();
  auto const back = session.write({{Id{"gps.receiver"}, Value{receiver}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_EQ(std::get<bool>(back.results[0].value), receiver);
  EXPECT_EQ(back.settings_sequence, 1U) << "the switch raises no sequence";
  auto const back_sent = session.log().writes_from(back_mark);
  EXPECT_EQ(back_sent, (std::vector<std::string>{std::string{"SYST:POS:GPS "} + (receiver ? "ON" : "OFF") + "\n", gps_state_query_text}));
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 0) << "no measurement is dropped";
}

TEST(Fsh, AnFshFrameProvenanceCarriesThePositionWithAValidFix) {
  Session session{"AFshSweepsOnce.gpsfix"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(provenance, "position.satellites")), 8);
}

// `position.fix` is `none`, the coordinates and the satellites carry no value.
TEST(Fsh, AnFshFrameProvenanceCarriesNoPositionValuesWithoutAValidFix) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.satellites")));
}

// The request is in the reverse of the plugin's command order. All four shape data.
TEST(Fsh, AnFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference) {
  Session session{"AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  auto const found = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(found, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(found, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(found, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(found, "clock.source")), "internal");
  auto const first = session.log().size();
  auto const report = session.write({{Id{"clock.source"}, Value{std::string{"external"}}},
                                     {Id{"trigger.slope"}, Value{std::string{"falling"}}},
                                     {Id{"trigger.source"}, Value{std::string{"external"}}},
                                     {Id{"input_impedance"}, Value{75.0}}});
  ASSERT_EQ(report.results.size(), 4U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(session.log().writes_from(first),
            (std::vector<std::string>{"INP:IMP 75\n", "TRIG:SOUR EXT\n", "TRIG:SLOP NEG\n", "ROSC:SOUR EXT\n", settings_query_text}));
  for(char const *id : {"trigger.source", "trigger.slope", "input_impedance", "clock.source"}) {
    EXPECT_NE(find(report.changed, id), nullptr) << "changed holds " << id;
  }
  EXPECT_EQ(report.settings_sequence, 2U); // the four shape data
  auto const second = session.log().size();
  auto const back = session.write({{Id{"trigger.source"}, Value{std::string{"free_run"}}},
                                   {Id{"trigger.slope"}, Value{std::string{"rising"}}},
                                   {Id{"input_impedance"}, Value{50.0}},
                                   {Id{"clock.source"}, Value{std::string{"internal"}}}});
  ASSERT_EQ(back.results.size(), 4U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(session.log().writes_from(second),
            (std::vector<std::string>{"INP:IMP 50\n", "TRIG:SOUR IMM\n", "TRIG:SLOP POS\n", "ROSC:SOUR INT\n", settings_query_text}));
  EXPECT_EQ(back.settings_sequence, 3U);
  auto const read_back = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(read_back, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "clock.source")), "internal");
}

// The trigger never comes: the mode check and INIT:CONT ON are the only writes.
TEST(Fsh, AnFshContinuousWatchWaitsForAnExternalTriggerAndDeliversNoFrame) {
  Session session{"AFshWaitsForAnExternalTriggerAndIsCancelled"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  session.read(wanted);
  auto const external = session.write({{Id{"trigger.source"}, Value{std::string{"external"}}}});
  ASSERT_EQ(external.results.size(), 1U);
  EXPECT_EQ(external.results[0].outcome, Outcome::applied) << external.results[0].message;
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.close_in(300ms);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  auto const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_LT(took, 0.5) << "the wait ends with the user's close";
  EXPECT_TRUE(sink.frames().empty()) << "the watch delivers no frame while it waits";
  auto const notes = sink.notes();
  EXPECT_TRUE(std::ranges::find(notes, std::string{"waiting for trigger"}) != notes.end()) << "the progress says it waits for a trigger";
  auto const reports = sink.reports();
  ASSERT_FALSE(reports.empty());
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return std::isnan(fraction); })) << "the wait is reported with no fraction";
  EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{"INST?\n", "INIT:CONT ON\n"})) << "the watch wrote no query while it waits";
  session.write({{Id{"continuous"}, Value{false}}}); // the instrument leaves the watch's sweep state
}

// TRIG:SOUR EXT is one of its unchecked writes; the recording's polls are the only queries while the FSH waits.
TEST(Fsh, AnFshSingleMeasurementRunsUnderTheUsersTriggerSource) {
  FshOptions options = Session::default_options();
  options.poll_interval = FshOptions{}.poll_interval; // the wait is reported by time
  Session session{"AFshWaitsForAnExternalTriggerAndIsCancelled", options};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  session.read(wanted);
  session.write({{Id{"trigger.source"}, Value{std::string{"external"}}}});
  // The recording's watch comes first, so that the replay stays in step.
  auto watch = session.fresh_sink();
  watch.close_in(300ms);
  auto const watch_done = session.device().acquire(watch);
  ASSERT_FALSE(watch_done.has_value());
  EXPECT_EQ(watch_done.error().code, Code::cancelled);
  session.write({{Id{"continuous"}, Value{false}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 18, StopReason::close, "*CLS;:INIT;*OPC\n"); // the recording holds 18 polls before its cancel
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  auto const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_LT(took, std::chrono::duration<double>(rfbench::test_support::latency(1s)).count()) << "the polls run at their 20 ms slice";
  EXPECT_TRUE(sink.frames().empty()) << "the measurement delivers no frame while it waits";
  auto const notes = sink.notes();
  EXPECT_TRUE(std::ranges::find(notes, std::string{"waiting for trigger"}) != notes.end()) << "the progress says it waits for a trigger";
  std::vector<std::string> expected{"INST?\n", "INIT:CONT OFF\n", "TRIG:SOUR EXT\n", "*CLS;:INIT;*OPC\n"};
  expected.insert(expected.end(), 18, "*ESR?\n");
  EXPECT_EQ(session.log().writes_from(mark), expected) << "only the *ESR? polls the waiting measurement wrote";
  auto const during = session.read(wanted); // the connection answers while the FSH waits
  EXPECT_EQ(std::get<std::string>(*find(during, "trigger.source")), "external");
  auto const back_mark = session.log().size();
  auto const back = session.write({{Id{"trigger.source"}, Value{std::string{"free_run"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_EQ(session.log().writes_from(back_mark), (std::vector<std::string>{"ABOR\n", "*CLS\n", "TRIG:SOUR IMM\n", settings_query_text}));
  auto const restored = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(restored, "trigger.source")), "free_run");
}

// The five marker values in one round trip, and the four result queries.
constexpr char const *marker_save_query_text =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?\n";

// In the hardware test's order.
TEST(Fsh, AnFshWritesAndReadsBackTheMinorSettings) {
  Session session{"AFshWritesAndReadsBackTheMinorSettings"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"freq.offset"}, Id{"sweep.center_step"}, Id{"display.ref_position"}, Id{"display.scale"}, Id{"trigger.level"}};
  auto const found = session.read(wanted);
  double const offset0 = std::get<double>(*find(found, "freq.offset"));
  double const step0 = std::get<double>(*find(found, "sweep.center_step"));
  double const position0 = std::get<double>(*find(found, "display.ref_position"));
  std::string const scale0 = std::get<std::string>(*find(found, "display.scale"));
  double const level0 = std::get<double>(*find(found, "trigger.level"));

  auto const standard = session.write(standard_write());
  EXPECT_EQ(standard.results.size(), 12U);
  std::uint64_t const sequence0 = standard.settings_sequence;

  // Only the two shapes_data writes raise the sequence.
  auto const offset_mark = session.log().size();
  auto const offset_report = session.write({{Id{"freq.offset"}, Value{1000.0}}});
  ASSERT_EQ(offset_report.results.size(), 1U);
  EXPECT_EQ(offset_report.results[0].outcome, Outcome::applied) << offset_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(offset_report.results[0].value), 1000.0);
  EXPECT_NE(find(offset_report.changed, "freq.offset"), nullptr);
  EXPECT_EQ(offset_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(offset_mark), (std::vector<std::string>{"FREQ:OFFS 1000.000\n", settings_query_text}));
  // The window replies carry the offset while it is set.
  auto const window = session.read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(window, "sweep.center")), 433.92e6 + 1000.0);

  auto const step_mark = session.log().size();
  auto const step_report = session.write({{Id{"sweep.center_step"}, Value{250000.0}}});
  ASSERT_EQ(step_report.results.size(), 1U);
  EXPECT_EQ(step_report.results[0].outcome, Outcome::applied) << step_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(step_report.results[0].value), 250000.0);
  EXPECT_NE(find(step_report.changed, "sweep.center_step"), nullptr);
  EXPECT_EQ(step_report.settings_sequence, sequence0 + 1) << "the center step shapes no data";
  EXPECT_EQ(session.log().writes_from(step_mark), (std::vector<std::string>{"FREQ:CENT:STEP 250000.000\n", settings_query_text}));

  auto const position_mark = session.log().size();
  auto const position_report = session.write({{Id{"display.ref_position"}, Value{5.0}}});
  ASSERT_EQ(position_report.results.size(), 1U);
  EXPECT_EQ(position_report.results[0].outcome, Outcome::applied) << position_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(position_report.results[0].value), 5.0);
  EXPECT_NE(find(position_report.changed, "display.ref_position"), nullptr);
  EXPECT_EQ(position_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(position_mark), (std::vector<std::string>{"DISP:TRAC:Y:RPOS 5\n", settings_query_text}));

  auto const scale_mark = session.log().size();
  auto const scale_report = session.write({{Id{"display.scale"}, Value{std::string{"linear"}}}});
  ASSERT_EQ(scale_report.results.size(), 1U);
  EXPECT_EQ(scale_report.results[0].outcome, Outcome::applied) << scale_report.results[0].message;
  EXPECT_EQ(std::get<std::string>(scale_report.results[0].value), "linear");
  EXPECT_NE(find(scale_report.changed, "display.scale"), nullptr);
  EXPECT_EQ(scale_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(scale_mark), (std::vector<std::string>{"DISP:TRAC:Y:SPAC LIN\n", settings_query_text}));

  auto const level_mark = session.log().size();
  auto const level_report = session.write({{Id{"trigger.level"}, Value{30.0}}});
  ASSERT_EQ(level_report.results.size(), 1U);
  EXPECT_EQ(level_report.results[0].outcome, Outcome::applied) << level_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level_report.results[0].value), 30.0);
  EXPECT_NE(find(level_report.changed, "trigger.level"), nullptr);
  EXPECT_EQ(level_report.settings_sequence, sequence0 + 2) << "the trigger level is shapes_data";
  EXPECT_EQ(session.log().writes_from(level_mark), (std::vector<std::string>{"TRIG:LEV:VID 30\n", settings_query_text}));

  // In the reverse of the plugin's command order: the commands still go in that order.
  auto const combined_mark = session.log().size();
  auto const combined = session.write({{Id{"trigger.level"}, Value{40.0}},
                                       {Id{"display.ref_position"}, Value{6.0}},
                                       {Id{"display.scale"}, Value{std::string{"log"}}},
                                       {Id{"sweep.center_step"}, Value{500000.0}},
                                       {Id{"freq.offset"}, Value{2000.0}}});
  ASSERT_EQ(combined.results.size(), 5U);
  for(auto const &result : combined.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(combined.settings_sequence, level_report.settings_sequence + 1);
  EXPECT_EQ(session.log().writes_from(combined_mark),
            (std::vector<std::string>{"FREQ:OFFS 2000.000\n", "FREQ:CENT:STEP 500000.000\n", "DISP:TRAC:Y:SPAC LOG\n", "DISP:TRAC:Y:RPOS 6\n",
                                      "TRIG:LEV:VID 40\n", settings_query_text}));

  // Rejected with the recorded queue messages, the values kept.
  for(auto const &[id, value, command] : {std::tuple{Id{"freq.offset"}, Value{200e9}, "FREQ:OFFS 200000000000.000\n"},
                                          {Id{"trigger.level"}, Value{150.0}, "TRIG:LEV:VID 150\n"},
                                          {Id{"sweep.center_step"}, Value{0.5}, "FREQ:CENT:STEP 0.500\n"},
                                          {Id{"display.ref_position"}, Value{11.0}, "DISP:TRAC:Y:RPOS 11\n"}}) {
    auto const mark = session.log().size();
    auto const report = session.write({{id, value}});
    ASSERT_EQ(report.results.size(), 1U) << id;
    EXPECT_EQ(report.results[0].outcome, Outcome::rejected) << id << ": " << report.results[0].message;
    EXPECT_NE(report.results[0].message.find("Data out of range"), std::string::npos) << id << ": " << report.results[0].message;
    EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{command, settings_query_text})) << id;
  }
  auto const kept = session.read(wanted);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "freq.offset")), 2000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "sweep.center_step")), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "display.ref_position")), 6.0);
  EXPECT_EQ(std::get<std::string>(*find(kept, "display.scale")), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "trigger.level")), 40.0);

  auto const back = session.write({{Id{"freq.offset"}, Value{offset0}},
                                   {Id{"sweep.center_step"}, Value{step0}},
                                   {Id{"display.ref_position"}, Value{position0}},
                                   {Id{"display.scale"}, Value{scale0}},
                                   {Id{"trigger.level"}, Value{level0}}});
  ASSERT_EQ(back.results.size(), 5U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = session.read(wanted);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "freq.offset")), offset0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "sweep.center_step")), step0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "display.ref_position")), position0);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "display.scale")), scale0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "trigger.level")), level0);
}

// An unknown action, a missing or no finite `frequency`, a missing `db`, and zero span.
TEST(Fsh, AnFshMarkerActionRefusesWhatItCannotRun) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const unknown = session.device().run("peak_search", {}, session.sink());
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
  EXPECT_EQ(unknown.error().id, "peak_search");
  auto const missing = session.device().run("noise_marker", {}, session.sink());
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, Code::invalid_argument);
  EXPECT_NE(missing.error().message.find("frequency"), std::string::npos) << missing.error().message;
  auto const not_finite =
      session.device().run("frequency_counter", {{Id{"frequency"}, Value{std::numeric_limits<double>::quiet_NaN()}}}, session.sink());
  ASSERT_FALSE(not_finite.has_value());
  EXPECT_EQ(not_finite.error().code, Code::invalid_argument);
  EXPECT_NE(not_finite.error().message.find("frequency"), std::string::npos) << not_finite.error().message;
  auto const missing_db = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_FALSE(missing_db.has_value());
  EXPECT_EQ(missing_db.error().code, Code::invalid_argument);
  EXPECT_NE(missing_db.error().message.find("db"), std::string::npos) << missing_db.error().message;
  EXPECT_EQ(session.log().writes_from(mark), std::vector<std::string>{}) << "the refused runs sent nothing";
  // The recording's session runs to its span-0 write.
  session.write(standard_write());
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  auto const ndb = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}, {Id{"db"}, Value{6.0}}}, session.sink());
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  session.write({{Id{"sweep.span"}, Value{0.0}}});
  auto const refused_mark = session.log().size();
  auto const refused = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::invalid_argument);
  EXPECT_NE(refused.error().message.find("the marker actions need a frequency window"), std::string::npos) << refused.error().message;
  EXPECT_EQ(session.log().writes_from(refused_mark), std::vector<std::string>{}) << "the refusal sent nothing";
  session.write({{Id{"sweep.span"}, Value{2e6}}});
}

// In the hardware test's order.
TEST(Fsh, AnFshRunsTheFrequencyCounterAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const mark = session.log().size();
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  ASSERT_NE(find(*counter, "frequency"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*counter, "frequency")) || std::holds_alternative<double>(*find(*counter, "frequency")));
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 12U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:COUN ON\n");
  EXPECT_EQ(writes[4], "INIT:CONT OFF\n") << "the continuous copy was true";
  EXPECT_EQ(writes[5], "*CLS;:INIT;*OPC\n");
  auto const count_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:COUN:FREQ?\n"}) - writes.begin());
  EXPECT_GT(count_at, 6U) << "the polls run before the count query";
  for(std::size_t const index : std::views::iota(std::size_t{6}, count_at)) {
    EXPECT_EQ(writes[index], "*ESR?\n") << "only the polls between the INIT and the count query";
  }
  // The N dB distance goes before its state, as at the switch-on.
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(writes[writes.size() - 2], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  std::vector<std::string> const restore{"CALC:MARK1 OFF\n", "CALC:MARK1:COUN OFF\n", "CALC:MARK1:FUNC:NOIS OFF\n", "CALC:MARK1:FUNC:NDBD 3\n",
                                         "CALC:MARK1:FUNC:NDBD:STAT OFF\n"};
  for(std::size_t const offset : std::views::iota(std::size_t{0}, restore.size())) {
    EXPECT_EQ(writes[writes.size() - 6 + offset], restore[offset]) << "the restore writes";
  }
  // The recording's answers pin how many go.
  EXPECT_GE(session.log().count_writes("CALC:MARK1:COUN:FREQ?\n", "", mark), 1);
}

// The density is in the level unit per Hz.
TEST(Fsh, AnFshRunsTheNoiseMarkerAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto const mark = session.log().size();
  auto noise_sink = session.fresh_sink();
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, noise_sink);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  ASSERT_NE(find(*noise, "noise"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*noise, "noise")) || std::holds_alternative<double>(*find(*noise, "noise")));
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 11U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:FUNC:NOIS ON\n");
  EXPECT_EQ(writes[4], "INIT:CONT OFF\n");
  EXPECT_EQ(writes[5], "*CLS;:INIT;*OPC\n");
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(session.log().count_writes("CALC:MARK1:FUNC:NOIS:RES?\n", "", mark), 1) << "one result query";
  auto const schema = session.device().schema();
  auto const result_unit = std::ranges::find_if(schema.actions, [](auto const &action) { return action.id == "noise_marker"; });
  ASSERT_NE(result_unit, schema.actions.end());
  ASSERT_EQ(result_unit->results.size(), 1U);
  EXPECT_EQ(result_unit->results[0].unit, "") << "the density's unit is the level unit per Hz";
}

// The two crossings come from FREQ? and the bandwidth from RES?; a sentinel is no value.
TEST(Fsh, AnFshRunsTheNdbDownAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto noise_sink = session.fresh_sink();
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, noise_sink);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  auto const mark = session.log().size();
  auto ndb_sink = session.fresh_sink();
  auto const ndb = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}, {Id{"db"}, Value{6.0}}}, ndb_sink);
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  for(char const *id : {"left_frequency", "right_frequency", "bandwidth"}) {
    ASSERT_NE(find(*ndb, id), nullptr) << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*ndb, id)) || std::holds_alternative<double>(*find(*ndb, id))) << id;
  }
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 12U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:FUNC:NDBD 6\n") << "the distance write alone leaves the state at 0";
  EXPECT_EQ(writes[4], "CALC:MARK1:FUNC:NDBD:STAT ON\n");
  EXPECT_EQ(writes[5], "INIT:CONT OFF\n");
  EXPECT_EQ(writes[6], "*CLS;:INIT;*OPC\n");
  auto const freq_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:FUNC:NDBD:FREQ?\n"}) - writes.begin());
  auto const res_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:FUNC:NDBD:RES?\n"}) - writes.begin());
  EXPECT_GT(freq_at, 7U) << "the polls run before the result queries";
  EXPECT_EQ(res_at, freq_at + 1) << "the bandwidth query follows the crossings";
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(writes[writes.size() - 2], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  EXPECT_EQ(writes[writes.size() - 3], "CALC:MARK1:FUNC:NDBD 3\n") << "the found distance goes back before the state";
}

// At the first stop check after the action's first *ESR?.
TEST(Fsh, AnFshMarkerActionCancelledDuringItsSweepAbortsAndRestores) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 1, StopReason::cancel, "*CLS;:INIT;*OPC\n");
  auto const mark = session.log().size();
  auto const begin = std::chrono::steady_clock::now();
  auto const cancelled = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, sink);
  auto const took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
  ASSERT_FALSE(cancelled.has_value());
  EXPECT_EQ(cancelled.error().code, Code::cancelled);
  EXPECT_LT(took, 5.0) << "the call ends with the cancel, not with the sweep's limit";
  auto const writes = session.log().writes_from(mark);
  ASSERT_FALSE(writes.empty());
  auto const abort_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"ABOR\n"}) - writes.begin());
  ASSERT_LT(abort_at, writes.size()) << "the ABOR ends the sweep";
  EXPECT_EQ(writes.size() - abort_at, 7U) << "after the ABOR the restore writes alone, no result query";
  EXPECT_EQ(writes[abort_at], "ABOR\n");
  EXPECT_EQ(writes[abort_at + 1], "CALC:MARK1 OFF\n");
  EXPECT_EQ(writes[abort_at + 2], "CALC:MARK1:COUN OFF\n");
  EXPECT_EQ(writes[abort_at + 3], "CALC:MARK1:FUNC:NOIS OFF\n");
  EXPECT_EQ(writes[abort_at + 4], "CALC:MARK1:FUNC:NDBD 3\n");
  EXPECT_EQ(writes[abort_at + 5], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  EXPECT_EQ(writes[abort_at + 6], "INIT:CONT ON\n") << "the restore ends with the sweep state";
  EXPECT_EQ(session.log().count_writes("ABOR\n", "", mark), 1);
  auto device = session.take();
  device.reset(); // no pending measurement, no REAL,32, no sweep state of its own
  EXPECT_EQ(session.log().count_writes("ABOR\n", "", mark), 1);
}

TEST(Fsh, AnFshFrameProvenanceCarriesTheTriggerAndImpedanceAndReference) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(provenance, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(provenance, "clock.source")), "internal");
}

// The 75 Ω setting corrects the levels: the medians differ by more than 1 dB.
TEST(Fsh, AnFshWritesTheImpedanceAndTheLevelsFollow) {
  Session session{"AFshWritesTheImpedanceAndTheLevelsFollow"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const found = session.read({Id{"input_impedance"}});
  double const impedance0 = std::get<double>(*find(found, "input_impedance"));
  EXPECT_DOUBLE_EQ(impedance0, 50.0);
  session.write({{Id{"input_impedance"}, Value{50.0}}}); // the impedance the assertions need
  auto const measure = [&] {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    return sink.frames();
  };
  auto const frames50 = measure();
  ASSERT_EQ(frames50.size(), 1U);
  auto const report = session.write({{Id{"input_impedance"}, Value{75.0}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  auto const frames75 = measure();
  ASSERT_EQ(frames75.size(), 1U);
  EXPECT_GT(std::abs(trace_median(frames75[0]) - trace_median(frames50[0])), 1.0) << "the 75 ohm setting corrects the levels";
  auto const &provenance = frames75[0].provenance;
  ASSERT_NE(find(provenance, "input_impedance"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 75.0);
  session.write({{Id{"input_impedance"}, Value{impedance0}}});
  auto const back = session.read({Id{"input_impedance"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "input_impedance")), impedance0);
}

TEST(Fsh, AnFshContinuousSweepBecomesAFrame) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const first = session.log().size();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const sent = session.log().writes_from(first);
  ASSERT_GE(sent.size(), 6U);
  EXPECT_EQ(sent[0], "INST?\n");
  EXPECT_EQ(sent[1], "INIT:CONT ON\n");
  EXPECT_EQ(sent[2], "FORM REAL,32\n"); // written once per watch, not per frame
  // The trace is asked for again while the device's is not ready: the recorded session held empty or short blocks first.
  EXPECT_TRUE(std::all_of(sent.begin() + 3, sent.end() - 2, [](auto const &written) { return written == "TRAC:DATA? TRACE1\n"; }));
  EXPECT_EQ(sent[sent.size() - 2], "FORM ASC\n"); // the idle leaves the instrument in ASC
  EXPECT_EQ(sent.back(), "INIT:CONT ON\n");       // the front panel's normal state
  EXPECT_EQ(session.log().count_writes("*ESR?\n", ""), 0);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 0);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float level) { return std::isfinite(level); }));
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_EQ(grid.count, 631U);
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      EXPECT_NE(find(frame.provenance, parameter.id), nullptr) << "provenance lacks " << parameter.id;
    }
  }
  EXPECT_LE(frame.time_start, frame.time);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
  EXPECT_FALSE(frame.device_sweep_count.has_value());
}

TEST(Fsh, AnFshCloseDuringAContinuousWatchLeavesTheInstrumentSweeping) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::close); // while the first trace read is in progress
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_TRUE(sink.frames().empty()) << "the pending read is left as it is";
  auto device = session.take();
  device.reset(); // the destructor writes FORM ASC and INIT:CONT ON, the end of its watch
  auto const entries = session.log().entries();
  ASSERT_GE(entries.size(), 2U);
  EXPECT_TRUE(entries[entries.size() - 2].write);
  EXPECT_EQ(entries[entries.size() - 2].data, "FORM ASC\n");
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "INIT:CONT ON\n");
}

TEST(Fsh, AnFshSweepInZeroSpanAndWithAnAverage) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm = [&] {
    auto sink = session.fresh_sink();
    ASSERT_TRUE(session.device().run("single_sweep", {}, sink).has_value());
  };
  arm();
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const first_frames = first.frames();
  ASSERT_EQ(first_frames.size(), 1U);
  EXPECT_EQ(first_frames[0].x.unit, "s");
  auto const &grid = std::get<Grid>(first_frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1);
  EXPECT_EQ(grid.count, 631U);
  EXPECT_EQ(std::get<std::vector<float>>(first_frames[0].channels[0].data).size(), 631U);

  session.write({{Id{"sweep.span"}, Value{2e6}},
                 {Id{"sweep_time.auto"}, Value{true}},
                 {Id{"trace[1].mode"}, Value{std::string{"average"}}},
                 {Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  arm();
  auto second = session.fresh_sink();
  second.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(second).has_value());
  auto const second_frames = second.frames();
  ASSERT_EQ(second_frames.size(), 1U);
  EXPECT_EQ(second_frames[0].x.unit, "Hz");
  EXPECT_EQ(std::get<std::string>(*find(second_frames[0].provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(second_frames[0].provenance, "trace[1].average_count")), 4);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 2) << "one INIT per frame, also for the average of 4 sweeps";
  EXPECT_EQ(session.log().count_writes("INIT:CONT OFF\n", ""), 2) << "the single measurement sets the sweep state it needs";
  EXPECT_EQ(session.log().count_writes("TRIG:SOUR IMM\n", ""), 2) << "and the trigger source it needs";
}

// Each phase runs on the state the earlier ones left. `continuous` is false and every measurement is armed with
// `single_sweep`, a call that sends nothing.
struct TenSeconds {
  explicit TenSeconds(Session &borrowed) : session{borrowed} {}

  void start() {
    session.write(standard_write());
    session.write({{Id{"continuous"}, Value{false}}});
    last_sequence = session.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{10.0}}}).settings_sequence;
  }
  void arm() {
    auto sink = session.fresh_sink();
    EXPECT_TRUE(session.device().run("single_sweep", {}, sink).has_value());
  }
  std::unique_ptr<TestSink> phase1() {
    arm();
    auto sink = std::make_unique<TestSink>(session.log_ptr());
    sink->idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(*sink).has_value());
    return sink;
  }
  // Acquire returns after the count-th poll and leaves the measurement pending; count is the last poll the recording kept before
  // the hardware test's next call (32 in phase 2, 33 in phase 3), or an earlier one.
  void pause(int count) {
    arm();
    auto sink = session.fresh_sink();
    sink.stop_after("*ESR?\n", count, StopReason::pause, "*CLS;:INIT;*OPC\n");
    auto const done = session.device().acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
    EXPECT_TRUE(sink.frames().empty());
  }
  std::vector<Frame> frame() {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    return sink.frames();
  }
  // A read during the sweep, then its frame.
  void phase2() {
    pause(32);
    auto const values = session.read();
    EXPECT_EQ(values.size(), 49U); // every readable id of the mode
    EXPECT_EQ(frame().size(), 1U);
  }
  // A write of rbw during the sweep: its report and the next frames.
  std::pair<WriteReport, std::vector<Frame>> phase3() {
    pause(33);
    auto const before = session.log().size();
    auto report = session.write({{Id{"rbw"}, Value{10e3}}});
    aborts = session.log().writes_from(before);
    arm(); // the write aborted the measurement
    return {report, frame()};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members) the fixture borrows the session the test owns; a pointer member would only add a check that can never fail
  Session &session;
  std::uint64_t last_sequence = 0;
  std::vector<std::string> aborts;
};

TEST(Fsh, AnFshLongSweepReportsProgressAndNoBusy) {
  FshOptions options = Session::default_options();
  options.poll_interval = 2ms; // the progress is reported by time, so the sweep takes its time
  Session session{"AFshSweepOfTenSecondsReportsProgress", options};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  auto const sink = run.phase1();
  ASSERT_EQ(sink->frames().size(), 1U);
  auto const reports = sink->reports();
  ASSERT_GE(reports.size(), 2U);
  EXPECT_TRUE(std::ranges::is_sorted(reports));
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction >= 0 && fraction <= 0.99; }));
  EXPECT_EQ(sink->busy_count(), 0U);
}

TEST(Fsh, AnFshWriteDuringASweepAbortsItAndDropsTheFrame) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  auto const [report, frames] = run.phase3();
  std::vector<std::string> const expected_head{"ABOR\n", "*CLS\n", "BAND 10000\n"};
  ASSERT_GE(run.aborts.size(), 3U);
  EXPECT_TRUE(std::equal(expected_head.begin(), expected_head.end(), run.aborts.begin())) << "ABOR and *CLS come before BAND 10000";
  EXPECT_EQ(report.settings_sequence, run.last_sequence + 1);
  ASSERT_EQ(frames.size(), 1U) << "no frame of the aborted measurement";
  EXPECT_EQ(frames[0].settings_sequence, report.settings_sequence);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0].provenance, "rbw")), 10e3);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshWriteOfContinuousAndReadDuringASweepKeepIt) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  // phase 2: the read during the sweep neither aborts it nor starts another
  run.pause(32);
  auto const inits_before = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const first = session.log().size();
  auto const values = session.read();
  EXPECT_FALSE(values.empty());
  for(auto const &written : session.log().writes_from(first)) {
    EXPECT_NE(written, "ABOR\n");
  }
  EXPECT_EQ(run.frame().size(), 1U);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits_before) << "the paused measurement is finished without a second INIT";
  run.phase3();
  // phase 4: continuous off alone keeps the paused sweep
  run.pause(5);
  auto const aborts = session.log().count_writes("ABOR\n", "");
  auto const inits = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const report = session.write({{Id{"continuous"}, Value{false}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), aborts);
  EXPECT_EQ(run.frame().size(), 1U);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits) << "no second INIT for the paused measurement";
}

TEST(Fsh, AnFshWithContinuousOffMeasuresOnlyWhenArmed) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  run.phase3();
  run.pause(5);
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_EQ(run.frame().size(), 1U);
  auto const first = session.log().size();
  auto idle = session.fresh_sink();
  EXPECT_TRUE(session.device().acquire(idle).has_value());
  EXPECT_TRUE(idle.frames().empty());
  EXPECT_EQ(session.log().writes_from(first), std::vector<std::string>{"INST?\n"}) << "a stopped analyzer only checks its mode";
  auto const armed = session.device().run("single_sweep", {}, session.sink());
  ASSERT_TRUE(armed.has_value());
  EXPECT_EQ(run.frame().size(), 1U);
  auto const unknown = session.device().run("nothing", {}, session.sink());
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

// A late reply must never become the next query's: the marker save query once read the INST? reply "SAN".
TEST(Fsh, AnFshPauseDuringAQueryReadsItsReply) {
  Session session{"AFshSweepsOnce.quiet"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto paused = session.fresh_sink();
  paused.stop_after("INST?\n", 1, StopReason::pause);
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().acquire(paused).has_value());
  auto const entries = session.log().entries();
  auto const asked = std::ranges::find_if(entries.begin() + static_cast<std::ptrdiff_t>(mark), entries.end(),
                                          [](Entry const &entry) { return entry.write && entry.data == "INST?\n"; });
  ASSERT_NE(asked, entries.end());
  ASSERT_NE(std::next(asked), entries.end()) << "the INST? reply is read before the call returns";
  EXPECT_FALSE(std::next(asked)->write);
  EXPECT_EQ(std::next(asked)->data, "SAN\n");
}

TEST(Fsh, AnFshPauseDuringASweepLeavesItPending) {
  Session session{"AFshSweepsOnce.quiet"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto paused = session.fresh_sink();
  paused.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(paused);
  // The call waited for the sweep (~120 ms at the recorded sweep time) before the query, and the pause ended it before the
  // block read.
  EXPECT_GE(seconds_since(begin), 0.1);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_TRUE(paused.frames().empty());
  auto const before = session.log().entries();
  ASSERT_FALSE(before.empty());
  EXPECT_TRUE(before.back().write);
  EXPECT_EQ(before.back().data, "TRAC:DATA? TRACE1\n");
  auto const mark = session.log().size();
  auto resumed = session.fresh_sink();
  resumed.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(resumed).has_value());
  auto const entries = session.log().entries();
  ASSERT_GT(entries.size(), mark);
  EXPECT_FALSE(entries[mark].write) << "the pending query is read, not re-written before its reply";
  EXPECT_EQ(resumed.frames().size(), 1U);
  // The watch's start and the idle end of the resumed call.
  EXPECT_EQ(session.log().count_writes("INIT:CONT ON\n", ""), 2);
  // 50 ms, one tick of Windows' 15.6 ms timer, and a loaded machine
  EXPECT_LE(longest_gap_ms(resumed.stop_times()), static_cast<double>(rfbench::test_support::latency(80ms).count()))
      << "stop checks are at most 50 ms apart";
}

TEST(Fsh, AnFshCloseDuringASweepReturnsAtOnceAndTheDestructorOnlyAborts) {
  Session session{"AFshCloseDuringASweepReturnsWithin200Ms"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{30.0}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 1, StopReason::close);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(50ms));
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  auto device = session.take();
  device.reset(); // the destructor writes ABOR and reads nothing
  auto const entries = session.log().entries();
  ASSERT_FALSE(entries.empty());
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "ABOR\n");
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshPollsStatusAtItsInterval) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.status", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto const first_mark = session.log().size();
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_EQ(session.log().writes_from(first_mark),
            (std::vector<std::string>{"INST?\n", settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n", gps_state_query_text}));
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(changed[0].second, 2U) << "a shaping change raises the sequence before it is reported";
  ASSERT_NE(find(changed[0].first, "ref_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), -20.0);
  ASSERT_NE(find(changed[0].first, "unit.power"), nullptr);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(first.schema_changes(), 1U) << "the unit change is a schema change";
  auto const second_mark = session.log().size();
  auto second = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(second).has_value());
  EXPECT_EQ(session.log().writes_from(second_mark), std::vector<std::string>{"INST?\n"});
  EXPECT_TRUE(second.changed().empty());
}

TEST(Fsh, AnUnchangedStatusReportsNothing) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty());
}

TEST(Fsh, AnFshSweepOlderThanItsLimitReturnsATimeoutWithoutAbort) {
  FshOptions options = Session::default_options();
  options.sweep_limit_floor = 0ms;
  options.reply_limit = FshOptions{}.reply_limit; // the sweep's own limit is the shorter one
  options.poll_interval = FshOptions{}.poll_interval;
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.late", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  double const two_t = 2 * (0.1 + 0.3);
  EXPECT_GE(took, two_t);
  EXPECT_LE(took, two_t + 0.11);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 0) << "a late sweep is not aborted";
}

TEST(Fsh, AnFshReplyLostAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  EXPECT_GE(took, 0.5); // the reply limit of the session's options
  EXPECT_LE(took, 0.7);
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  auto const second_attempt = session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  (void)second_attempt;
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "*ESR? bit 0 is cleared: nothing is left to poll";
}

// A write paused the acquire after the flags query and before its reply; then the device stops answering.
TEST(Fsh, AnFshSettleTimeoutAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto paused = session.fresh_sink();
  paused.stop_after("STAT:QUES?;:STAT:QUES:POW?\n", 1, StopReason::pause, "*CLS;:INIT;*OPC\n");
  ASSERT_TRUE(session.device().acquire(paused).has_value());
  EXPECT_TRUE(paused.frames().empty());
  auto const begin = std::chrono::steady_clock::now();
  auto const settled = session.device().read({}, session.sink());
  double const took = seconds_since(begin);
  ASSERT_FALSE(settled.has_value());
  EXPECT_EQ(settled.error().code, Code::timeout) << settled.error().message;
  EXPECT_GE(took, 0.5); // the reply limit of the session's options
  EXPECT_LE(took, 0.7);
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  auto const second_attempt = session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  (void)second_attempt;
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "the measurement ended with the flags reply; the next acquire starts a new one";
}

TEST(Fsh, TheProductWaitsFiveSecondsForAReply) {
  FshOptions const options;
  EXPECT_EQ(options.reply_limit, 5s);
  EXPECT_EQ(options.poll_interval, 20ms);
  EXPECT_EQ(options.mode_reply_wait, 1s);
}

// As nan_acquire.cpp spells it.
constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0F;

// `nth` counts from 1; without the newline, empty when there is none.
std::string reply_after_nth_write(SpyLog const &log, std::string const &command, int nth) {
  int seen = 0;
  std::vector<Entry> const entries = log.entries();
  for(std::size_t index = 0; index < entries.size(); ++index) {
    if(!entries[index].write || entries[index].data != command || ++seen != nth) {
      continue;
    }
    for(auto reply = index + 1; reply < entries.size(); ++reply) {
      if(!entries[reply].write) {
        auto data = entries[reply].data;
        if(!data.empty() && data.back() == '\n') {
          data.pop_back();
        }
        return data;
      }
    }
  }
  return {};
}

// The `INST?` check, `INST NAN`, the polls until the new mode answers, `*CLS` and the mode's settings query.
TEST(Fsh, AnFshModeSwitchEntersTheNetworkAnalyzer) {
  Session session{"AFshSwitchesToTheNetworkAnalyzerAndBack"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(report.settings_sequence, 2U) << "the switch raises the sequence by one, from its 1 at the open";
  auto const sent = session.log().writes_from(mark);
  ASSERT_EQ(sent.size(), 8U);
  EXPECT_EQ(sent[0], "INST?\n") << "the write asks the mode first";
  EXPECT_EQ(sent[1], "INST NAN\n");
  EXPECT_TRUE(std::all_of(sent.begin() + 2, sent.end() - 2, [](auto const &written) { return written == "INST?\n"; }))
      << "the polls run until the new mode answers";
  EXPECT_EQ(sent[sent.size() - 2], "*CLS\n");
  EXPECT_EQ(sent.back(), nan_settings_query_text) << "the write re-reads the new mode's settings";
  EXPECT_EQ(session.sink().busy_count(), 1U);
  EXPECT_EQ(session.sink().busy_notes(), (std::vector<std::string>{"switching to the network analyzer"}));
  EXPECT_GE(session.sink().not_busy_count(), 1U);
  auto const values = session.read({});
  for(char const *id : {"mode", "sweep.start", "sweep.stop", "sweep.points", "if_bandwidth", "s_parameters.select", "generator.level",
                        "calibration.active", "continuous", "options", "power_source", "battery_percent"}) {
    EXPECT_NE(find(values, id), nullptr) << "the read of every id holds no " << id;
  }
  for(char const *id : {"rbw", "ref_level", "unit.power", "detector", "trigger.source", "sweep.center", "sweep.span", "freq.offset",
                        "correction.transducer[1].select", "gps.receiver", "position.fix"}) {
    EXPECT_EQ(find(values, id), nullptr) << "the NAN schema carries no " << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values, "mode")), "network_analyzer");
  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
  auto const &schema = session.device().schema();
  EXPECT_NE(std::ranges::find(schema.parameters, Id{"rbw"}, &Parameter::id), schema.parameters.end()) << "the write back holds the spectrum schema";
  EXPECT_EQ(schema.streams.front().id, Id{"spectrum"});
}

// In the plugin's command order.
TEST(Fsh, AnFshNetworkAnalyzerSettingsWriteAndReadBack) {
  Session session{"AFshWritesAndReadsBackTheNetworkAnalyzerSettings"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  std::vector<Id> const nan_ids{Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"s_parameters.select"}, Id{"generator.level"}};
  auto const found = session.read(nan_ids);
  double const start0 = std::get<double>(*find(found, "sweep.start"));
  double const stop0 = std::get<double>(*find(found, "sweep.stop"));
  double const bandwidth0 = std::get<double>(*find(found, "if_bandwidth"));
  std::string const select0 = std::get<std::string>(*find(found, "s_parameters.select"));
  double const level0 = std::get<double>(*find(found, "generator.level"));
  auto const mark = session.log().size();
  auto const report = session.write(standard_nan_write());
  ASSERT_EQ(report.results.size(), 5U);
  for(auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(sent, (std::vector<std::string>{"SOUR:TG:POW -20\n", "FREQ:STAR 950000000\n", "FREQ:STOP 1050000000\n", "BAND 10000\n",
                                            "MEAS:FUNC:SEL S12\n", nan_settings_query_text}))
      << "the command order: the level first, the window in the valid order, the IF bandwidth, the selection, the read-back";
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"generator.level"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "generator.level")), -20.0);
  // The floor is 100 kHz.
  auto const refused = session.write({{Id{"sweep.start"}, Value{50e3}}});
  ASSERT_EQ(refused.results.size(), 1U);
  EXPECT_EQ(refused.results[0].outcome, Outcome::rejected);
  EXPECT_NE(refused.results[0].message.find("-222"), std::string::npos) << refused.results[0].message;
  // The level rounds to whole dB.
  auto const level = session.write({{Id{"generator.level"}, Value{-23.5}}});
  ASSERT_EQ(level.results.size(), 1U);
  EXPECT_EQ(level.results[0].outcome, Outcome::coerced) << level.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level.results[0].value), -24.0);
  // The schema's channels follow.
  auto const select = session.write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}});
  ASSERT_EQ(select.results.size(), 1U);
  EXPECT_NE(select.results[0].outcome, Outcome::rejected) << select.results[0].message;
  EXPECT_TRUE(select.schema_changed);
  EXPECT_EQ(session.device().schema().streams.front().channels, (std::vector<std::string>{"s22"}));
  EXPECT_EQ(std::get<std::string>(select.results[0].value), "reflection");
  session.write({{Id{"sweep.start"}, Value{start0}},
                 {Id{"sweep.stop"}, Value{stop0}},
                 {Id{"if_bandwidth"}, Value{bandwidth0}},
                 {Id{"s_parameters.select"}, Value{select0}},
                 {Id{"generator.level"}, Value{level0}}});
  auto const restored = session.read(nan_ids);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "sweep.stop")), stop0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "if_bandwidth")), bandwidth0);
  EXPECT_EQ(std::get<std::string>(*find(restored, "s_parameters.select")), select0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "generator.level")), level0);
  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
}

// With the mode's message, sending nothing.
TEST(Fsh, AnFshRefusesTheSpectrumIdsInTheNetworkAnalyzerMode) {
  Session session{"AFshWritesAndReadsBackTheNetworkAnalyzerSettings"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"rbw"}, Value{30e3}},
                                     {Id{"ref_level"}, Value{-30.0}},
                                     {Id{"unit.power"}, Value{std::string{"DBM"}}},
                                     {Id{"trigger.source"}, Value{std::string{"free_run"}}},
                                     {Id{"correction.transducer[1].state"}, Value{true}},
                                     {Id{"gps.receiver"}, Value{false}}});
  ASSERT_EQ(report.results.size(), 6U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("the network analyzer mode does not offer it"), std::string::npos) << result.message;
  }
  EXPECT_TRUE(report.changed.empty());
  EXPECT_FALSE(report.schema_changed);
  EXPECT_EQ(session.log().writes_from(mark).size(), 0U) << "nothing was sent for the refused entries";
  auto const action = session.device().run("noise_marker", {{Id{"frequency"}, Value{950e6}}}, session.sink());
  ASSERT_FALSE(action.has_value());
  EXPECT_EQ(action.error().code, Code::invalid_argument);
  EXPECT_NE(action.error().message.find("the device marker results need the analyzer mode"), std::string::npos) << action.error().message;
  EXPECT_EQ(session.log().writes_from(mark).size(), 0U) << "the refused action sent nothing";
}

// The recording holds no sentinel, since the bench's tracking generator tracks: this answers the first `TRAC:DATA? TRACE1`
// with one.
class SentinelStream final : public transport::Stream {
public:
  explicit SentinelStream(std::unique_ptr<transport::Stream> inner) : inner{std::move(inner)} {}

  transport::Result<void> write(std::string_view data) override {
    last_write = data;
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if(reply.has_value() && !fired && last_write == "TRAC:DATA? TRACE1\n") {
      fired = true;
      std::string sentinel;
      for(int index = 0; index < 631; ++index) {
        sentinel += index == 0 ? "" : ",";
        sentinel += "-3.402823466e+38";
      }
      sentinel += "\n";
      return sentinel;
    }
    return reply;
  }
  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<transport::Stream> inner;
  std::string last_write;
  bool fired = false;
};

// In the hardware test's order.
TEST(Fsh, AnFshDeliversANetworkAnalyzerFrame) {
  FshOptions options = Session::default_options();
  options.status_interval = 0ms; // the replay runs faster than the bench's sweeps, so every poll is due as the recording holds it
  Session session{"AFshDeliversANetworkAnalyzerFrame", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark1 = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink1 = session.fresh_sink();
  sink1.idle_after_frames(1);
  auto const done1 = session.device().acquire(sink1);
  ASSERT_TRUE(done1.has_value()) << done1.error().message;
  auto const sent1 = session.log().writes_from(mark1);
  ASSERT_GE(sent1.size(), 18U);
  EXPECT_EQ(sent1[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent1[1], nan_settings_query_text) << "the status poll when due: the settings query and the two power queries";
  EXPECT_EQ(sent1[2], "SYST:POW:SOUR?\n");
  EXPECT_EQ(sent1[3], "SYST:POW:STAT?\n");
  EXPECT_EQ(sent1[4], "FORM ASC\n") << "the setup the flow needs, written unchecked";
  EXPECT_EQ(sent1[5], "SOUR:TG:AUTO?\n") << "the query says whether the tracking generator tracks";
  EXPECT_EQ(sent1[6], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent1[7], "INIT:CONT OFF\n");
  EXPECT_EQ(sent1[8], "*CLS;:INIT;*OPC\n");
  EXPECT_TRUE(std::all_of(sent1.begin() + 9, sent1.end() - 4, [](auto const &written) { return written == "*ESR?\n"; }))
      << "the end is polled with *ESR?";
  EXPECT_EQ(sent1[sent1.size() - 4], "STAT:QUES?;:STAT:QUES:POW?\n") << "the flags line";
  EXPECT_EQ(sent1[sent1.size() - 3], "CAL:STAT?\n");
  EXPECT_EQ(sent1[sent1.size() - 2], "TRAC:DATA? TRACE1\n");
  EXPECT_EQ(sent1.back(), "TRAC:DATA? TRACE2\n");
  auto const frames1 = sink1.frames();
  ASSERT_EQ(frames1.size(), 1U);
  Frame const &frame = frames1[0];
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  EXPECT_EQ(frame.channels[0].unit, "");
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(data, [](std::complex<float> value) { return std::isfinite(value.real()) && std::isfinite(value.imag()); }));
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  EXPECT_EQ(grid.count, 631U);
  // The recorded magnitudes and phases.
  auto const magnitudes = parse_fsh_trace(reply_after_nth_write(session.log(), "TRAC:DATA? TRACE1\n", 1));
  auto const phases = parse_fsh_trace(reply_after_nth_write(session.log(), "TRAC:DATA? TRACE2\n", 1));
  ASSERT_TRUE(magnitudes.has_value()) << "the recorded TRACE1 reply";
  ASSERT_TRUE(phases.has_value()) << "the recorded TRACE2 reply";
  ASSERT_EQ(magnitudes->size(), 631U);
  ASSERT_EQ(phases->size(), 631U);
  for(std::size_t index = 0; index < data.size(); ++index) {
    EXPECT_EQ(data[index], std::polar<float>(std::pow(10.0F, (*magnitudes)[index] / 20.0F), (*phases)[index] * deg_to_rad)) << "point " << index;
  }
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      EXPECT_NE(find(frame.provenance, parameter.id), nullptr) << "provenance lacks " << parameter.id;
    }
  }
  EXPECT_FALSE(frame.uncalibrated) << "the recorded flags hold 0;0";
  EXPECT_FALSE(frame.overload);

  // The next frame's channel is s22.
  session.write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink2 = session.fresh_sink();
  sink2.idle_after_frames(1);
  auto const done2 = session.device().acquire(sink2);
  ASSERT_TRUE(done2.has_value()) << done2.error().message;
  auto const frames2 = sink2.frames();
  ASSERT_EQ(frames2.size(), 1U);
  EXPECT_EQ(frames2[0].stream, "s_parameters");
  EXPECT_EQ(frames2[0].channels[0].id, Id{"s22"});

  // The trace is asked for again while the device's register fills; the idle end leaves the instrument sweeping.
  session.write({{Id{"continuous"}, Value{true}}});
  auto const mark3 = session.log().size();
  auto sink3 = session.fresh_sink();
  sink3.idle_after_frames(1);
  auto const done3 = session.device().acquire(sink3);
  ASSERT_TRUE(done3.has_value()) << done3.error().message;
  auto const sent3 = session.log().writes_from(mark3);
  ASSERT_GE(sent3.size(), 14U);
  EXPECT_EQ(sent3[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent3[1], "FORM ASC\n");
  EXPECT_EQ(sent3[2], "SOUR:TG:AUTO?\n") << "the query says whether the tracking generator tracks";
  EXPECT_EQ(sent3[3], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent3[4], nan_status_poll_text) << "the 13-value poll, due at once";
  EXPECT_EQ(sent3[5], "INIT:CONT ON\n");
  EXPECT_GE(session.log().count_writes("TRAC:DATA? TRACE1\n", "", mark3), 2) << "the trace asked again while it fills";
  EXPECT_EQ(sent3[sent3.size() - 2], "TRAC:DATA? TRACE2\n");
  EXPECT_EQ(sent3.back(), "INIT:CONT ON\n") << "the idle end";
  auto const frames3 = sink3.frames();
  ASSERT_EQ(frames3.size(), 1U);
  EXPECT_EQ(frames3[0].stream, "s_parameters");
  EXPECT_EQ(frames3[0].channels[0].id, Id{"s22"});

  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;

  // |v| above 1e37: the tracking generator does not track.
  auto replayed = transport::replay(recording("AFshDeliversANetworkAnalyzerFrame"));
  ASSERT_TRUE(replayed.has_value());
  QuietHost host;
  auto log = std::make_shared<SpyLog>();
  TestSink sentinel_sink{log};
  auto opened = open_fsh(std::make_unique<SentinelStream>(std::move(*replayed)), host, sentinel_sink, options);
  ASSERT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
  auto device = std::move(*opened);
  auto const switched = device->write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, sentinel_sink);
  ASSERT_TRUE(switched.has_value()) << switched.error().message;
  auto const written = device->write(standard_nan_write(), sentinel_sink);
  ASSERT_TRUE(written.has_value()) << written.error().message;
  auto const stopped = device->write({{Id{"continuous"}, Value{false}}}, sentinel_sink);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  ASSERT_TRUE(device->run("single_sweep", {}, sentinel_sink).has_value());
  auto const done = device->acquire(sentinel_sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error) << done.error().message;
  EXPECT_NE(done.error().message.find("TRACE1"), std::string::npos) << done.error().message;
  EXPECT_NE(done.error().message.find("the no-value sentinel"), std::string::npos) << done.error().message;
}

// The trace register still fills after INIT:CONT ON.
TEST(Fsh, ANetworkAnalyzerWatchAsksAgainAfterAShortTraceReply) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  std::string short_trace;
  for(int i = 0; i < 212; ++i) {
    short_trace += (i == 0 ? "-90.5" : ",-90.5");
  }
  short_trace += "\n";
  state->trace1_script = {std::move(short_trace)}; // the partial fill; the next reply is the complete one
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].stream, "s_parameters");
  EXPECT_EQ(frames[0].channels[0].id, Id{"s12"});
  auto const &data = std::get<std::vector<std::complex<float>>>(frames[0].channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_EQ(session.log().count_writes("TRAC:DATA? TRACE1\n", "", mark), 2) << "the short reply was asked again";
  EXPECT_EQ(session.log().count_writes("TRAC:DATA? TRACE2\n", "", mark), 1);
}

// The auto write re-derives the window on every write, as on the device: the user's window goes back before the sweep.
TEST(Fsh, ANetworkAnalyzerMeasurementKeepsTheWrittenWindowWhenTheTrackingGeneratorWriteReDerivesIt) {
  auto state = fake_state();
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &grid = std::get<Grid>(frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  // The device holds the window the user set.
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_NE(find(after, "sweep.start"), nullptr);
  ASSERT_NE(find(after, "sweep.stop"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
  auto const sent = session.log().writes_from(mark);
  ASSERT_GE(sent.size(), 12U);
  EXPECT_EQ(sent[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent[1], "FORM ASC\n");
  EXPECT_EQ(sent[2], "SOUR:TG:AUTO?\n") << "the query says whether the generator tracks";
  EXPECT_EQ(sent[3], "FREQ:STAR?\n") << "the window the instrument holds is read before the write";
  EXPECT_EQ(sent[4], "FREQ:STOP?\n");
  EXPECT_EQ(sent[5], "SOUR:TG:AUTO ON\n") << "the generator does not track: the write runs";
  EXPECT_EQ(sent[6], "FREQ:STAR 950000000\n") << "the window the instrument held goes back";
  EXPECT_EQ(sent[7], "FREQ:STOP 1050000000\n");
  EXPECT_EQ(sent[8], nan_settings_query_text) << "the settings are read back before the sweep";
  EXPECT_EQ(sent[9], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent[10], "INIT:CONT OFF\n");
  EXPECT_EQ(sent[11], "*CLS;:INIT;*OPC\n");
}

// The write of SOUR:TG:AUTO ON would move the window.
TEST(Fsh, ANetworkAnalyzerMeasurementsSkipTheTrackingGeneratorWriteWhenItAlreadyTracks) {
  auto state = fake_state();
  state->tg_auto_rederives_window = true; // if a write ran, the window would move and the read below would show it
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  for(int measurement = 0; measurement < 2; ++measurement) {
    auto const mark = session.log().size();
    ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    auto const done = session.device().acquire(sink);
    ASSERT_TRUE(done.has_value()) << done.error().message;
    ASSERT_EQ(sink.frames().size(), 1U);
    EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO?\n", "", mark), 1) << "every measurement queries the generator";
    EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "the generator tracks: no write";
  }
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_NE(find(after, "sweep.start"), nullptr);
  ASSERT_NE(find(after, "sweep.stop"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
}

// The FSH does not take the window back: the measurement must not run under one it did not set.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheFSHDoesNotHoldTheWindowBack) {
  auto state = fake_state();
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  state->refuse_window_writes = true; // the restore writes change nothing the fake holds
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error);
  EXPECT_NE(done.error().message.find("did not hold the window back"), std::string::npos) << done.error().message;
  EXPECT_EQ(sink.frames().size(), 0U) << "no frame under a window the device did not hold";
}

// SOUR:TG:AUTO? goes unanswered in the spectrum mode.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorQueryGetsNoReply) {
  auto state = fake_state();
  state->tg_auto_no_reply = true;
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_NE(done.error().message.find("SOUR:TG:AUTO?"), std::string::npos) << done.error().message;
  EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "no write into a mode that does not answer";
  auto const sent = session.log().writes_from(mark);
  for(auto const &write : sent) {
    EXPECT_FALSE(write.starts_with("FREQ:STAR ") || write.starts_with("FREQ:STOP ")) << "no window write either: " << write;
  }
  EXPECT_EQ(sink.frames().size(), 0U);
}

// No write on a guess.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorAnswersNeitherZeroNorOne) {
  auto state = fake_state();
  state->tg_auto = "2";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error);
  EXPECT_NE(done.error().message.find("not 0 or 1"), std::string::npos) << done.error().message;
  EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "no write on an answer the manual does not know";
  EXPECT_EQ(sink.frames().size(), 0U);
}

// The front panel's auto off collapses the window's span to 0: there is nothing to restore, and the measurement runs under the
// window the auto write derives.
TEST(Fsh, ANetworkAnalyzerMeasurementSkipsTheRestoreWhenTheSpanReadsZeroAndReportsTheWindow) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  auto const continuous = session.write({{Id{"continuous"}, Value{false}}});
  // As the front panel leaves it: start == stop.
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  state->nan_start_hz = 1e9;
  state->nan_stop_hz = 1e9;
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &grid = std::get<Grid>(frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 949990700.0) << "the measurement runs under the window the auto write re-derived";
  EXPECT_DOUBLE_EQ(grid.stop, 1050009000.0);
  auto const sent = session.log().writes_from(mark);
  for(auto const &write : sent) {
    EXPECT_FALSE(write.starts_with("FREQ:STAR ") || write.starts_with("FREQ:STOP ")) << "the zero-span window restores nothing: " << write;
  }
  auto const changes = sink.changed();
  ASSERT_FALSE(changes.empty()) << "the read-back's window reaches the sink as changed";
  bool saw_start = false;
  for(auto const &[values, sequence] : changes) {
    EXPECT_GT(sequence, continuous.settings_sequence) << "the sequence rose for the window's change";
    for(auto const &[id, value] : values) {
      if(id == Id{"sweep.start"}) {
        saw_start = true;
        EXPECT_DOUBLE_EQ(std::get<double>(value), 949990700.0);
      }
    }
  }
  EXPECT_TRUE(saw_start) << "the changed report carries the window's new start";
}

TEST(Fsh, AModeCheckThatFindsTheNetworkAnalyzerRebuildsTheSchema) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  ASSERT_EQ(session.device().schema().streams.front().id, Id{"spectrum"});
  state->mode = "NAN"; // the front panel
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  EXPECT_GE(sink.schema_changes(), 1U);
  auto const &schema = session.device().schema();
  ASSERT_EQ(schema.streams.front().id, Id{"s_parameters"});
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"s12"}));
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = frames.front();
  EXPECT_EQ(frame.stream, "s_parameters");
  EXPECT_EQ(frame.channels.front().id, Id{"s12"});
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).start, 950e6);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).stop, 1.05e9);
  EXPECT_NE(find(frame.provenance, "s_parameters.select"), nullptr) << "the provenance follows the new mode's schema";
  EXPECT_EQ(find(frame.provenance, "rbw"), nullptr);
}

// The call asks INST? once, not again in the flow it hands over to.
TEST(Fsh, AModeCheckThatFindsTheAnalyzerRebuildsTheSchemaAndAsksOnce) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  ASSERT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  state->mode = "SAN"; // the front panel
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.stop_after("INST?\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  EXPECT_GE(sink.schema_changes(), 1U);
  auto const schema = session.device().schema();
  EXPECT_EQ(schema.streams.front().id, Id{"spectrum"});
  EXPECT_NE(std::ranges::find(schema.parameters, Id{"rbw"}, &Parameter::id), schema.parameters.end());
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(std::ranges::count(sent, std::string{"INST?\n"}), 1) << "INST? once per call";
}

TEST(Fsh, APresetKeepsTheModeAndReadsTheSettingsBack) {
  for(std::string const mode : {"SAN", "NAN"}) {
    auto state = fake_state(mode.c_str());
    Session session{std::make_unique<FakeFsh>(state)};
    ASSERT_TRUE(session.ok()) << session.message();
    auto const mark = session.log().size();
    auto const done = session.device().run("preset", {}, session.sink());
    ASSERT_TRUE(done.has_value()) << done.error().message;
    auto const sent = session.log().writes_from(mark);
    EXPECT_EQ(sent.front(), "*RST\n");
    EXPECT_EQ(std::ranges::count(sent, std::string{"INST NAN\n"}), mode == "NAN" ? 1 : 0);
    EXPECT_NE(std::ranges::find(sent, std::string{mode == "NAN" ? nan_settings_query_text : settings_query_text}), sent.end());
    EXPECT_EQ(state->mode, mode);
    EXPECT_EQ(session.device().schema().streams.front().id, Id{mode == "NAN" ? "s_parameters" : "spectrum"});
  }
}

// The device already answers NAN: no switch command, but the mode change is found.
TEST(Fsh, AWriteOfTheModeTheDeviceAlreadyHoldsReportsTheChange) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->mode = "NAN";
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(session.log().count_writes("INST NAN\n", "", mark), 0) << "the device is in the mode already";
  EXPECT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  ASSERT_NE(find(report.changed, "if_bandwidth"), nullptr) << "the report holds the network analyzer's values";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "sweep.start")), 950e6);
  EXPECT_EQ(std::get<std::string>(*find(report.changed, "mode")), "network_analyzer");
  EXPECT_EQ(std::get<std::string>(*find(session.read({Id{"mode"}}), "mode")), "network_analyzer");
}

// Planned from the target mode's settings: against the spectrum analyzer's 433.92 MHz the NAN start 950 MHz would be above
// the old stop and collapse the window.
TEST(Fsh, AWriteThatSwitchesTheModeAndEditsTheWindowPlansFromTheTargetMode) {
  auto state = fake_state();
  state->answers
      ["FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?"] =
      "1000000000.000000;200000000.000000;10000.000000;0.010000;1;1;WRIT;S12;-20.000000;0;1\n"; // 900 MHz to 1.1 GHz
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}, {Id{"sweep.start"}, Value{950e6}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_NE(report.results[1].outcome, Outcome::rejected) << report.results[1].message;
  auto const sent = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(sent, std::string{"FREQ:STAR 950000000\n"}), sent.end());
  EXPECT_EQ(std::ranges::count_if(sent, [](auto const &line) { return line.starts_with("FREQ:STOP"); }), 0)
      << "the stop stays the device's: no command that collapses the window";
}

// The format and the sweep state the plugin holds mirror what was last sent, so the second spectrum watch sends FORM REAL,32
// and INIT:CONT ON again.
TEST(Fsh, ASpectrumWatchAfterANetworkAnalyzerAcquireSetsItsFormatAgain) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto first = session.fresh_sink();
  first.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(state->real32) << "the spectrum watch holds FORM REAL,32 while paused";
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  auto second = session.fresh_sink();
  second.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(second).has_value());
  EXPECT_FALSE(state->real32) << "the network analyzer flow sent FORM ASC";
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const mark = session.log().size();
  auto third = session.fresh_sink();
  third.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(third).has_value());
  auto const sent = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(sent, std::string{"FORM REAL,32\n"}), sent.end()) << "the watch sets its format again";
  EXPECT_NE(std::ranges::find(sent, std::string{"INIT:CONT ON\n"}), sent.end()) << "the watch starts its sweep again";
  EXPECT_TRUE(state->real32);
}

// calibration.active shapes data, so the sequence rises.
TEST(Fsh, ACalibrationStateThatChangesAfterAMeasurementIsReported) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write({{Id{"continuous"}, Value{false}}});
  state->answers["CAL:STAT?"] = "APPR\n";
  auto arm = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm).has_value());
  auto sink = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  bool reported = false;
  for(auto const &[values, sequence] : sink.changed()) {
    if(auto const *value = find(values, "calibration.active"); value != nullptr) {
      reported = true;
      EXPECT_EQ(std::get<std::string>(*value), "approximated");
      EXPECT_GT(sequence, frames.front().settings_sequence) << "a shapes_data change raises the sequence";
    }
  }
  EXPECT_TRUE(reported);
  EXPECT_EQ(std::get<std::string>(*find(session.read({Id{"calibration.active"}}), "calibration.active")), "approximated");
}

TEST(Fsh, NoFshRecordingContainsAnUnlistedCommand) {
  std::vector<std::string> const exact{
      "*IDN?",
      "*OPT?",
      "*CLS",
      "INST?",
      "INST SAN",
      "INST NAN",
      "INIT:CONT OFF",
      "INIT:CONT ON",
      "FORM ASC",
      "FORM REAL,32",
      "FREQ:MODE SWE",
      "TRIG:SOUR IMM",
      "*CLS;:INIT;*OPC",
      "*ESR?",
      "STAT:QUES?;:STAT:QUES:POW?",
      "TRAC:DATA? TRACE1",
      "TRAC:DATA? TRACE2",
      "CAL:STAT?",
      "MEAS:FORM MPH",
      "SOUR:TG:AUTO?",
      "SOUR:TG:AUTO ON",
      "ABOR",
      "SYST:POW:SOUR?",
      "SYST:POW:STAT?",
      "SYST:ERR?",
      "MMEM:CDIR?",
      "MMEM:CAT?",
      "CORR:TRAN1:SEL?",
      "CORR:TRAN2:SEL?",
      "CORR:TRAN1:STAT?",
      "CORR:TRAN2:STAT?",
      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?",
      "CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
      "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?",
      "CALC:MARK1:COUN:FREQ?",
      "CALC:MARK1:FUNC:NOIS:RES?",
      "CALC:MARK1:FUNC:NDBD:FREQ?",
      "CALC:MARK1:FUNC:NDBD:RES?",
      std::string{status_poll_text, std::string_view{status_poll_text}.size() - 1},
      std::string{settings_query_text, std::string_view{settings_query_text}.size() - 1},
      std::string{gps_state_query_text, std::string_view{gps_state_query_text}.size() - 1},
      std::string{gps_position_query_text, std::string_view{gps_position_query_text}.size() - 1},
      std::string{nan_settings_query_text, std::string_view{nan_settings_query_text}.size() - 1},
      std::string{nan_status_poll_text, std::string_view{nan_status_poll_text}.size() - 1}};
  std::vector<std::string> const with_argument{"FREQ:SPAN ",
                                               "FREQ:CENT ",
                                               "FREQ:STAR ",
                                               "FREQ:STOP ",
                                               "FREQ:OFFS ",
                                               "FREQ:CENT:STEP ",
                                               "BAND ",
                                               "BAND:VID ",
                                               "BAND:AUTO ",
                                               "BAND:VID:AUTO ",
                                               "INP:ATT:AUTO ",
                                               "SWE:TIME:AUTO ",
                                               "INP:GAIN:STAT ",
                                               "DISP:TRAC:MODE ",
                                               "DET ",
                                               "DISP:TRAC:Y ",
                                               "DISP:TRAC:Y:RLEV ",
                                               "DISP:TRAC:Y:RLEV:OFFS ",
                                               "DISP:TRAC:Y:RPOS ",
                                               "DISP:TRAC:Y:SPAC ",
                                               "INP:ATT ",
                                               "SWE:TIME ",
                                               "SWE:COUN ",
                                               "UNIT:POW ",
                                               "MMEM:CDIR ",
                                               "CORR:TRAN1:SEL ",
                                               "CORR:TRAN2:SEL ",
                                               "CORR:TRAN1 ",
                                               "CORR:TRAN2 ",
                                               "SYST:POS:GPS ",
                                               "TRIG:SOUR ",
                                               "TRIG:LEV:VID ",
                                               "TRIG:SLOP ",
                                               "INP:IMP ",
                                               "ROSC:SOUR ",
                                               "CALC:MARK1 ",
                                               "CALC:MARK1:X ",
                                               "CALC:MARK1:COUN ",
                                               "CALC:MARK1:FUNC:NOIS ",
                                               "CALC:MARK1:FUNC:NDBD ",
                                               "CALC:MARK1:FUNC:NDBD:STAT ",
                                               "MEAS:FUNC:SEL ",
                                               "SOUR:TG:POW "};
  std::size_t files = 0;
  for(auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_FSH_DATA}) {
    if(entry.path().extension() != ".jsonl") {
      continue;
    }
    ++files;
    std::ifstream input{entry.path()};
    for(std::string line; std::getline(input, line);) {
      auto const mark = line.find(R"("dir":"tx")");
      if(mark == std::string::npos) {
        continue;
      }
      auto const begin = line.find(R"("data":")", mark) + 8;
      std::string command = line.substr(begin, line.rfind('"') - begin);
      ASSERT_TRUE(command.ends_with("\\n")) << entry.path() << ": " << line;
      command.resize(command.size() - 2);
      bool const known = std::ranges::find(exact, command) != exact.end() || std::ranges::any_of(with_argument, [&](auto const &prefix) {
                           return command.starts_with(prefix) && command.size() > prefix.size();
                         });
      EXPECT_TRUE(known) << entry.path().filename() << " sends '" << command << "'";
      // The tracking generator's commands are the exception to the never-send list.
      bool const tg_command = command.starts_with("SOUR:TG:POW ") || command.starts_with("SOUR:TG:AUTO ON") || command == "SOUR:TG:AUTO?";
      for(auto const *never : {"*RST", "SYST:PRES", "SYST:COMM"}) {
        EXPECT_FALSE(command.starts_with(never)) << "a forbidden command: " << command;
      }
      EXPECT_FALSE(command.starts_with("SOUR:") && !tg_command) << "a forbidden command: " << command;
      if(command.starts_with("INST ")) {
        EXPECT_TRUE(command == "INST SAN" || command == "INST NAN") << "a forbidden mode switch: " << command;
      }
    }
  }
  EXPECT_GE(files, 8U);
}

TEST(Fsh, ALostConnectionIsReportedWhereverItHappens) {
  rfbench::test_support::lose_the_connection_everywhere(
      recording("AFshSweepsOnce"),
      [](auto stream, auto &host, auto &progress) { return open_fsh(std::move(stream), host, progress, Session::default_options()); },
      [](auto &device, auto &sink) -> rfbench::device::Result<void> {
        auto const written = device.write(standard_write(), sink);
        return written.has_value() ? device.acquire(sink) : std::unexpected(written.error());
      });
}

} // namespace
