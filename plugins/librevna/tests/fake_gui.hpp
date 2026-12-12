#ifndef RFBENCH_LIBREVNA_TEST_FAKE_GUI_HPP
#define RFBENCH_LIBREVNA_TEST_FAKE_GUI_HPP

// A scripted LibreVNA-GUI for the unit tests: the replies are scripted from doc/plugins/librevna.md, not recorded. The fake keeps the state
// of a GUI (mode, settings, traces, the sweep's progress), logs every command it receives, and flags a command that is on the never-send
// list or is not one the document lists.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_device.hpp"
#include "rfbench/transport/process.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::librevna_test {

using namespace std::chrono_literals;

inline std::string number_text(double value) { return std::format("{:g}", value); }

// The state and the behavior of the GUI; FakeStream is its byte stream.
class FakeGui {
public:
  // identity and USB
  std::string idn = "LibreVNA,LibreVNA-GUI,Not connected,1.6.5";
  std::string list = "209D30805532";
  std::string connected = "Not connected";
  std::string mode = "VNA"; // empty: no mode is active and DEV:MODE? prints nothing
  bool single_vna = false;
  bool single_sa = false;
  std::string sweep = "FREQUENCY";
  std::string sweep_type = "LIN";
  // limits
  double min_frequency = 0;
  double max_frequency = 6e9;
  double min_power = -40;
  double max_power = 0;
  double min_rbw = 13;
  double max_rbw = 111500;
  double min_ifbw = 10;
  double max_ifbw = 50000;
  double max_points = 4501;
  // network analyzer
  std::vector<std::pair<std::string, std::string>> vna_traces{{"S11", "S11"}, {"S12", "S12"}, {"S21", "S21"}, {"S22", "S22"}};
  double vna_start = 1e6;
  double vna_stop = 6e9;
  double points = 501;
  double ifbw = 1000;
  double vna_average = 1;
  double stimulus = -40;
  std::string calibration = "None";
  // analyzer
  std::vector<std::pair<std::string, std::string>> sa_traces{{"PORT1", "PORT1"}, {"PORT2", "PORT2"}};
  double sa_start = 1e6;
  double sa_stop = 6e9;
  double rbw = 10000;
  std::string window = "HANN";
  std::string detector = "+PEAK";
  std::string trace_type = "OVERWRITE";
  double sa_average = 1;
  bool tracking = false;
  double tracking_level = -30;
  double tracking_offset = 0;
  double tracking_port = 1;
  // generator
  double gen_frequency = 1e9;
  double gen_level = -40;
  double gen_port = 0;
  // status
  bool pll_unlocked = false;
  bool level_error = false;
  bool adc_overload = false;
  bool running = false; // a sweep runs (the GUI starts every mode running)
  // the sweep: FIN? answers FALSE this many times after RUN, then TRUE; a stalled sweep never finishes
  int polls_per_sweep = 2;
  bool stalled = false;
  int lost_runs = 0; // the GUI loses this many RUNs: the sweep does not start, FREQ? stays 0
  bool lost = false;
  // faults
  std::set<std::string> refused;  // commands that set the command error bit and change nothing
  std::set<std::string> silent;   // queries that print nothing and set the command error bit
  bool refuse_connect = false;    // DEV:CONN leaves the GUI not connected
  std::atomic<bool> end_of_stream{false}; // the stream is closed from here on
  std::string trace_reply;    // the reply to every trace data query, when set
  bool end_on_run = false;        // the stream is closed when a sweep starts
  bool unplug_on_run = false;     // the LibreVNA disappears when a sweep starts

  // what the plugin sent
  [[nodiscard]] std::vector<std::string> commands() const {
    std::scoped_lock const lock{mutex};
    return log;
  }
  [[nodiscard]] std::size_t command_count() const {
    std::scoped_lock const lock{mutex};
    return log.size();
  }
  [[nodiscard]] std::vector<std::string> commands_from(std::size_t first) const {
    std::scoped_lock const lock{mutex};
    return {log.begin() + static_cast<std::ptrdiff_t>(first), log.end()};
  }
  [[nodiscard]] std::size_t checks() const { return error_queries.load(); }
  [[nodiscard]] std::vector<std::string> unlisted() const {
    std::scoped_lock const lock{mutex};
    return unlisted_commands;
  }
  [[nodiscard]] int runs() const { return run_count.load(); }
  // Lets a sweep that would take long end at the next poll.
  void finish_soon() {
    std::scoped_lock const lock{mutex};
    polls_left = std::min(polls_left, 1);
  }

  void receive(std::string_view data) {
    while (!data.empty()) {
      auto const end = data.find('\n');
      handle(std::string{data.substr(0, end)});
      data = end == std::string_view::npos ? std::string_view{} : data.substr(end + 1);
    }
  }

  // Reads one reply line; false when there is none.
  bool take(std::string const &delimiter, std::string &reply) {
    std::scoped_lock const lock{mutex};
    auto const end = pending_reply.find(delimiter);
    if (end == std::string::npos) {
      return false;
    }
    reply = pending_reply.substr(0, end + delimiter.size());
    pending_reply.erase(0, end + delimiter.size());
    return true;
  }
  void clear_input() {
    std::scoped_lock const lock{mutex};
    pending_reply.clear();
  }

private:
  void reply(std::string_view text) { pending_reply += std::string{text} + "\n"; }
  void fail() { event_status |= 32U; }

  static std::pair<std::string, std::string> split(std::string const &line) {
    auto const space = line.find(' ');
    return {line.substr(0, space), space == std::string::npos ? std::string{} : line.substr(space + 1)};
  }

  std::vector<std::pair<std::string, std::string>> &traces_of(std::string_view prefix) { return prefix == "VNA" ? vna_traces : sa_traces; }

  void handle(std::string const &line) {
    std::scoped_lock const lock{mutex};
    auto const [name, argument] = split(line);
    if (name == "*ESR?") {
      ++error_queries;
      reply(std::to_string(event_status));
      event_status = 0;
      return;
    }
    log.push_back(line);
    if (plugins::librevna::is_never_sent(line)) {
      unlisted_commands.push_back(line);
    }
    bool const query = name.ends_with('?');
    if (query && silent.contains(name)) {
      fail();
      return;
    }
    if (!query && refused.contains(name)) {
      fail();
      return;
    }
    if (!(query ? answer(name, argument) : apply(name, argument))) {
      fail();
      unlisted_commands.push_back(line);
    }
  }

  // The commands without a reply; false: the GUI does not know it.
  bool apply(std::string const &name, std::string const &argument) {
    double const value = std::atof(argument.c_str()); // NOLINT(cert-err34-c): the fake takes what the plugin formats
    auto const clamp_to = [](double wanted, double low, double high) { return std::clamp(wanted, low, high); };
    if (name == "*CLS") {
      event_status = 0;
    } else if (name == "DEV:CONN") {
      connected = refuse_connect ? "Not connected" : argument;
    } else if (name == "DEV:DISC") {
      connected = "Not connected";
    } else if (name == "DEV:MODE") {
      mode = argument;
    } else if (name == "VNA:ACQ:SINGLE" || name == "SA:ACQ:SINGLE") {
      (name.starts_with("VNA") ? single_vna : single_sa) = argument == "TRUE";
    } else if (name == "VNA:ACQ:RUN" || name == "SA:ACQ:RUN") {
      running = true;
      lost = lost_runs > 0;
      lost_runs -= lost ? 1 : 0;
      finished = false;
      polls_left = polls_per_sweep;
      ++run_count;
      end_of_stream = end_of_stream || end_on_run;
      connected = unplug_on_run ? "Not connected" : connected;
    } else if (name == "VNA:ACQ:STOP" || name == "SA:ACQ:STOP") {
      running = false;
      lost = false;
    } else if (name == "VNA:SWEEP") {
      sweep = argument;
    } else if (name == "VNA:SWEEPTYPE") {
      sweep_type = argument;
    } else if (name == "VNA:FREQ:START") {
      vna_start = clamp_to(value, min_frequency, max_frequency);
      vna_stop = std::max(vna_stop, vna_start);
    } else if (name == "VNA:FREQ:STOP") {
      vna_stop = clamp_to(value, min_frequency, max_frequency);
      vna_start = std::min(vna_start, vna_stop);
    } else if (name == "SA:FREQ:START") {
      sa_start = clamp_to(value, min_frequency, max_frequency);
      sa_stop = std::max(sa_stop, sa_start);
    } else if (name == "SA:FREQ:STOP") {
      sa_stop = clamp_to(value, min_frequency, max_frequency);
      sa_start = std::min(sa_start, sa_stop);
    } else if (name == "VNA:ACQ:POINTS") {
      points = clamp_to(value, 2, max_points);
    } else if (name == "VNA:ACQ:IFBW") {
      ifbw = clamp_to(value, min_ifbw, max_ifbw);
    } else if (name == "VNA:ACQ:AVG") {
      vna_average = value;
    } else if (name == "VNA:STIM:LVL") {
      stimulus = clamp_to(value, min_power, max_power);
    } else if (name == "SA:ACQ:RBW") {
      rbw = clamp_to(value, min_rbw, max_rbw);
    } else if (name == "SA:ACQ:WIND") {
      window = argument;
    } else if (name == "SA:ACQ:DET") {
      detector = argument;
    } else if (name == "SA:ACQ:AVG") {
      sa_average = value;
    } else {
      return apply_traces_and_outputs(name, argument, value);
    }
    return true;
  }

  bool apply_traces_and_outputs(std::string const &name, std::string const &argument, double value) {
    auto const [trace_name, trace_parameter] = split(argument);
    if (name == "VNA:TRAC:DEL") {
      std::erase_if(vna_traces, [&](auto const &trace) { return trace.first == argument; });
    } else if (name == "VNA:TRAC:NEW") {
      vna_traces.emplace_back(argument, "S11");
    } else if (name == "VNA:TRAC:PARAM") {
      auto const found = std::ranges::find(vna_traces, trace_name, &std::pair<std::string, std::string>::first);
      if (found == vna_traces.end()) {
        return false;
      }
      found->second = trace_parameter;
    } else if (name == "SA:TRAC:TYPE") {
      trace_type = trace_parameter;
    } else if (name == "SA:TRACK:EN") {
      tracking = argument == "TRUE";
    } else if (name == "SA:TRACK:LVL") {
      tracking_level = std::clamp(value, min_power, max_power);
    } else if (name == "SA:TRACK:OFF") {
      tracking_offset = value;
    } else if (name == "SA:TRACK:PORT") {
      tracking_port = value;
    } else if (name == "GEN:FREQ") {
      gen_frequency = value;
    } else if (name == "GEN:LVL") {
      gen_level = std::clamp(value, min_power, max_power);
    } else if (name == "GEN:PORT") {
      gen_port = value;
    } else {
      return false;
    }
    return true;
  }

  // The queries; false: the GUI does not know it.
  bool answer(std::string const &name, std::string const &argument) {
    auto const flag = [](bool value) { return std::string{value ? "TRUE" : "FALSE"}; };
    if (name == "*IDN?") {
      reply(idn);
    } else if (name == "DEV:CONN?") {
      reply(connected);
    } else if (name == "DEV:LIST?") {
      reply(list);
    } else if (name == "DEV:MODE?") {
      if (mode.empty()) {
        fail();
      } else {
        reply(mode);
      }
    } else if (name == "DEV:INF:FWREV?") {
      reply("1.6.5");
    } else if (name == "DEV:INF:HWREV?") {
      reply("1 Rev.B");
    } else if (name.starts_with("DEV:INF:LIM:")) {
      return answer_limit(name);
    } else if (name.starts_with("DEV:STA:")) {
      reply(flag(name == "DEV:STA:UNLO?" ? pll_unlocked : name == "DEV:STA:UNLEV?" ? level_error : adc_overload));
    } else if (name == "VNA:ACQ:SINGLE?") {
      reply(flag(single_vna));
    } else if (name == "SA:ACQ:SINGLE?") {
      reply(flag(single_sa));
    } else if (name == "VNA:SWEEP?") {
      reply(sweep);
    } else if (name == "VNA:SWEEPTYPE?") {
      reply(sweep_type);
    } else if (name.ends_with(":ACQ:RUN?")) {
      reply(flag(running));
    } else if (name.ends_with(":ACQ:FIN?")) {
      answer_finished();
    } else if (name.ends_with(":ACQ:FREQ?")) {
      reply(lost ? "0" : number_text(stalled ? vna_start : vna_start + ((vna_stop - vna_start) * (1.0 - (static_cast<double>(polls_left) / polls_per_sweep)))));
    } else if (name.ends_with(":ACQ:AVGLEV?")) {
      reply("0");
    } else if (name.ends_with(":TRAC:LIST?") || name.ends_with(":TRAC:PARAM?") || name.ends_with(":TRAC:DATA?") || name == "SA:TRAC:TYPE?") {
      return answer_traces(name, argument);
    } else {
      return answer_settings(name);
    }
    return true;
  }

  bool answer_limit(std::string const &name) {
    for (auto const &[query, value] : {std::pair{"MINF", min_frequency}, {"MAXF", max_frequency}, {"MINPOW", min_power}, {"MAXPOW", max_power},
                                       {"MINRBW", min_rbw}, {"MAXRBW", max_rbw}, {"MINIFBW", min_ifbw}, {"MAXIFBW", max_ifbw}, {"MAXP", max_points}}) {
      if (name == std::string{"DEV:INF:LIM:"} + query + "?") {
        reply(number_text(value));
        return true;
      }
    }
    return false;
  }

  void answer_finished() {
    if (running && !stalled && !lost && polls_left > 0) {
      --polls_left;
    }
    if (running && !stalled && !lost && polls_left == 0) {
      finished = true;
      running = false;
    }
    reply(finished ? "TRUE" : "FALSE");
  }

  bool answer_traces(std::string const &name, std::string const &argument) {
    auto const prefix = name.substr(0, name.find(':'));
    auto &traces = traces_of(prefix);
    if (name.ends_with(":TRAC:LIST?")) {
      std::string joined;
      for (auto const &[trace_name, parameter] : traces) {
        joined += (joined.empty() ? "" : ",") + trace_name;
      }
      reply(joined);
    } else if (name == "SA:TRAC:TYPE?") {
      reply(trace_type);
    } else if (name.ends_with(":TRAC:PARAM?")) {
      auto const found = std::ranges::find(traces, argument, &std::pair<std::string, std::string>::first);
      if (found == traces.end()) {
        return false;
      }
      reply(found->second);
    } else {
      reply(trace_reply.empty() ? trace_data(prefix == "VNA", argument) : trace_reply);
    }
    return true;
  }

  // The points of a sweep over the window the GUI holds: complex values for the network analyzer, levels for the analyzer.
  [[nodiscard]] std::string trace_data(bool vna, std::string const &trace) const {
    double const start = vna ? vna_start : sa_start;
    double const stop = vna ? vna_stop : sa_stop;
    int const count = vna ? static_cast<int>(points) : 1001;
    std::string text;
    for (int index = 0; index < count; ++index) {
      double const frequency = std::round(start + ((stop - start) * index / std::max(count - 1, 1)));
      if (!text.empty()) {
        text += ",";
      }
      text += vna ? "[" + number_text(frequency) + "," + number_text(0.1 * (index % 5)) + "," + number_text(-0.01 * static_cast<double>(trace.size())) + "]"
                  : "[" + number_text(frequency) + "," + number_text(-100.0 - (0.01 * index)) + "]";
    }
    return text;
  }

  bool answer_settings(std::string const &name) {
    for (auto const &[query, text] : std::vector<std::pair<std::string, std::string>>{
             {"VNA:FREQ:START?", number_text(vna_start)}, {"VNA:FREQ:STOP?", number_text(vna_stop)}, {"VNA:ACQ:POINTS?", number_text(points)},
             {"VNA:ACQ:IFBW?", number_text(ifbw)}, {"VNA:ACQ:AVG?", number_text(vna_average)}, {"VNA:STIM:LVL?", number_text(stimulus)},
             {"VNA:CAL:ACTIVE?", calibration}, {"SA:FREQ:START?", number_text(sa_start)}, {"SA:FREQ:STOP?", number_text(sa_stop)},
             {"SA:ACQ:RBW?", number_text(rbw)}, {"SA:ACQ:WIND?", window}, {"SA:ACQ:DET?", detector}, {"SA:ACQ:AVG?", number_text(sa_average)},
             {"SA:TRACK:EN?", tracking ? "TRUE" : "FALSE"}, {"SA:TRACK:LVL?", number_text(tracking_level)},
             {"SA:TRACK:OFF?", number_text(tracking_offset)}, {"SA:TRACK:PORT?", number_text(tracking_port)}, {"GEN:FREQ?", number_text(gen_frequency)},
             {"GEN:LVL?", number_text(gen_level)}, {"GEN:PORT?", number_text(gen_port)}}) {
      if (name == query) {
        reply(text);
        return true;
      }
    }
    return false;
  }

  mutable std::mutex mutex;
  std::vector<std::string> log;
  std::vector<std::string> unlisted_commands;
  std::string pending_reply;
  unsigned event_status = 0;
  std::atomic<std::size_t> error_queries{0};
  std::atomic<int> run_count{0};
  int polls_left = 0;
  bool finished = false;
};

class FakeStream final : public transport::Stream {
public:
  explicit FakeStream(std::shared_ptr<FakeGui> gui) : gui{std::move(gui)} {}

  transport::Result<void> write(std::string_view data) override {
    if (gui->end_of_stream) {
      return std::unexpected{transport::Error{.status = transport::Status::disconnected, .message = "the GUI ended"}};
    }
    gui->receive(data);
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    std::string reply;
    if (gui->take(std::string{delimiter}, reply)) {
      return reply;
    }
    if (gui->end_of_stream) {
      return std::unexpected{transport::Error{.status = transport::Status::disconnected, .message = "the GUI ended"}};
    }
    std::this_thread::sleep_for(std::min(timeout, 2ms));
    return std::unexpected{transport::Error{.status = transport::Status::timeout, .message = "no reply"}};
  }
  void discard_input() override { gui->clear_input(); }

private:
  std::shared_ptr<FakeGui> gui;
};

} // namespace rfbench::librevna_test

#endif
