#ifndef RFBENCH_FSH_TESTS_FAKE_FSH_HPP
#define RFBENCH_FSH_TESTS_FAKE_FSH_HPP

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::fsh_test {

inline std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_FSH_DATA} / (std::string{name} + ".jsonl"); }

inline constexpr char const *settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?\n";

// The open, every read and every poll send it.
inline constexpr char const *gps_state_query_text = "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?\n";
// Sent only while the receiver is on and connected.
inline constexpr char const *gps_position_query_text =
    "SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?\n";
// The flags, the settings and the GPS state.
inline std::string const status_poll_line = std::string{"STAT:QUES?;:STAT:QUES:POW?;:"} +
                                            std::string{settings_query_text, std::string_view{settings_query_text}.size() - 1} +
                                            ";:" + gps_state_query_text;
inline char const *const status_poll_text = status_poll_line.c_str();
inline constexpr char const *nan_settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?\n";
// The two flags and the eleven settings fields.
inline constexpr char const *nan_status_poll_text =
    "STAT:QUES?;:STAT:QUES:POW?;:FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:"
    "TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?\n";

// `"key":"…"`, its JSON escapes undone.
inline std::string recorded_field(std::string const &line, std::string const &key) {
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
inline std::map<std::string, std::string> recorded_answers(std::initializer_list<char const *> names) {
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

inline constexpr char const *marker_save_query_text_for_fake =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?";

struct FakeState {
  std::string mode = "SAN";
  std::map<std::string, std::string> answers; // by command, with the newline
  bool real32 = false;
  bool continuous = true;                // INIT:CONT; a continuous sweep never ends, so *ESR? stays 0
  std::deque<std::string> trace1_script; // what TRAC:DATA? TRACE1 gives before the default reply, with newlines
  std::string tg_auto = "1";             // what SOUR:TG:AUTO? answers: the generator tracks
  bool tg_auto_no_reply = false;         // SOUR:TG:AUTO? goes unanswered, as the spectrum mode leaves it
  bool tg_auto_rederives_window = false; // SOUR:TG:AUTO ON and the window writes move the window, as on the device
  bool refuse_window_writes = false;     // the FREQ:STAR/FREQ:STOP writes change nothing the fake holds
  double nan_start_hz = 950e6;           // the window the settings query answers
  double nan_stop_hz = 1.05e9;
  // Set by keep_settings: what each single query answers, by mode; the writes change it, a test turns it like a knob.
  std::map<std::string, std::map<std::string, std::string>> held;
  std::map<std::string, std::map<std::string, std::string>> preset;
  std::set<std::string> refuses;  // commands, by name
  std::deque<std::string> errors; // the error queue
  unsigned events = 0;            // the error bits of *ESR?
};

// As the ASCII trace answers.
inline std::string ascii_trace(std::string const &value) {
  std::string out;
  for(int point = 0; point < 631; ++point) {
    out += (point == 0 ? "" : ",") + value;
  }
  return out + "\n";
}

// 631 values of 1.0.
inline std::string real32_block() {
  std::string out = "#42524";
  for(int point = 0; point < 631; ++point) {
    out += std::string{"\x00\x00\x80\x3F", 4};
  }
  return out + "\n";
}

// The numbers the FSH refuses outside their limits (-222).
inline bool out_of_range(std::string const &name, std::string const &value) {
  static std::map<std::string, std::pair<double, double>> const limits{{"DISP:TRAC:Y:RLEV:OFFS", {-200, 200}},
                                                                       {"DISP:TRAC:Y", {1, 150}},
                                                                       {"DISP:TRAC:Y:RPOS", {0, 10}},
                                                                       {"INP:ATT", {0, 40}},
                                                                       {"SWE:COUN", {1, 999}},
                                                                       {"SWE:TIME", {0, 1000}},
                                                                       {"TRIG:LEV:VID", {0, 100}},
                                                                       {"FREQ:CENT:STEP", {1, 20e9}},
                                                                       {"FREQ:OFFS", {-100e9, 100e9}},
                                                                       {"SOUR:TG:POW", {-40, 0}},
                                                                       {"FREQ:SPAN", {0, 20e9}},
                                                                       {"INP:IMP", {50, 75}}};
  if(name == "FREQ:SPAN" && std::stod(value) > 0 && std::stod(value) < 10) {
    return true;
  }
  auto const found = limits.find(name);
  return found != limits.end() && (std::stod(value) < found->second.first || std::stod(value) > found->second.second);
}

// As the FSH holds a number: inside its limits, a bandwidth on its step.
inline std::string as_held(std::string const &name, std::string const &value) {
  static std::map<std::string, std::vector<double>> const steps{
      {"BAND", {1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 200e3, 300e3, 1e6, 3e6, 5e6}},
      {"BAND:VID", {1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6}}};
  static std::map<std::string, std::pair<double, double>> const limits{
      {"FREQ:CENT", {9e3, 20e9}}, {"FREQ:STAR", {0, 20e9}}, {"FREQ:STOP", {0, 20e9}}};
  if(auto const found = limits.find(name); found != limits.end()) {
    return std::to_string(std::clamp(std::stod(value), found->second.first, found->second.second));
  }
  if(auto const found = steps.find(name); found != steps.end()) {
    double const wanted = std::stod(value);
    return std::to_string(std::ranges::min(found->second, {}, [wanted](double step) { return std::abs(step - wanted); }));
  }
  return value;
}

// A level in another unit at 50 ohm, as the FSH converts its reference level with the unit.
inline double level_in(double level, std::string const &from, std::string const &to) {
  auto const dbm = [&]() {
    if(from == "DBUV" || from == "DBMV") {
      return level - (from == "DBUV" ? 106.99 : 46.99);
    }
    if(from == "V") {
      return (20 * std::log10(level)) + 13.01;
    }
    return from == "W" ? (10 * std::log10(level)) + 30 : level;
  }();
  if(to == "DBUV" || to == "DBMV") {
    return dbm + (to == "DBUV" ? 106.99 : 46.99);
  }
  if(to == "V") {
    return std::pow(10, (dbm - 13.01) / 20);
  }
  return to == "W" ? std::pow(10, (dbm - 30) / 10) : dbm;
}

// The parts of a compound line, without their leading colons.
inline std::vector<std::string> parts_of(std::string_view line) {
  std::vector<std::string> parts;
  for(auto const piece : std::views::split(line, ';')) {
    std::string_view part{piece.begin(), piece.end()};
    part.remove_prefix(part.starts_with(':') ? 1 : 0);
    parts.emplace_back(part);
  }
  return parts;
}

// Follows INST and FORM, answers the recorded session's queries, the traces and the error queue, and takes the other commands
// without a reply. The tests change what it holds through the shared state.
class FakeFsh final : public transport::Stream {
public:
  explicit FakeFsh(std::shared_ptr<FakeState> state) : state{std::move(state)} {}

  transport::Result<void> write(std::string_view data) override {
    std::string const line{data.substr(0, data.size() - 1)};
    if(line.starts_with("*CLS")) {
      state->errors.clear();
      state->events = 0;
    }
    if(auto const why = refusal(line); !why.empty()) {
      state->errors.emplace_back(why);
      state->events |= 0x10U;
      return {};
    }
    if(line == "*ESR?" && state->events != 0) {
      replies.push_back(std::to_string((state->continuous ? 0U : 1U) | std::exchange(state->events, 0U)) + "\n");
      return {};
    }
    if(line == "SYST:ERR?" && !state->errors.empty()) {
      replies.push_back(state->errors.front() + "\n");
      state->errors.pop_front();
      return {};
    }
    if(!state->held.empty() && keep(line)) {
      return {};
    }
    if(line.starts_with("INST ")) {
      state->mode = line.substr(5);
    } else if(line == "*RST") {
      state->mode = "SAN";
      state->real32 = false;
      state->continuous = true;
    } else if(line == "INST?") {
      replies.push_back(state->mode + "\n");
    } else if(line.starts_with("FORM ")) {
      state->real32 = line == "FORM REAL,32";
    } else if(line.starts_with("INIT:CONT ")) {
      state->continuous = line == "INIT:CONT ON";
    } else if(line == "*ESR?" && state->continuous) {
      replies.emplace_back("0\n");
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

  // The error of a command the documents say is refused, else nothing.
  [[nodiscard]] std::string refusal(std::string const &line) const {
    auto const blank = line.find(' ');
    if(blank == std::string::npos || line.find('?') != std::string::npos) {
      return "";
    }
    std::string const name = line.substr(0, blank);
    std::string const value = line.substr(blank + 1);
    if(state->refuses.contains(name)) {
      return "-221,\"Settings conflict\"";
    }
    if(out_of_range(name, value)) {
      return "-222,\"Data out of range\"";
    }
    if(name == "FREQ:STAR" && state->mode == "NAN" && std::stod(value) < 100e3) {
      return "-222,\"Data out of range\"";
    }
    if(name == "TRIG:SOUR" && value == "VID" && span_above_zero()) {
      return "-221,\"Settings conflict\"";
    }
    if(name == "UNIT:POW" && !std::ranges::contains(std::initializer_list<std::string_view>{"DBM", "DBUV", "DBMV", "V", "W"}, value) &&
       !transducer_selected()) {
      return "-221,\"Settings conflict\"";
    }
    return "";
  }

  [[nodiscard]] bool span_above_zero() const {
    auto const held = state->held.find(state->mode);
    if(held == state->held.end()) {
      return false;
    }
    auto const span = held->second.find("FREQ:SPAN");
    return span != held->second.end() && std::stod(span->second) > 0;
  }

  [[nodiscard]] bool transducer_selected() const {
    auto const held = state->held.find(state->mode);
    return held == state->held.end() || std::ranges::any_of(std::initializer_list<char const *>{"CORR:TRAN1:SEL", "CORR:TRAN2:SEL"},
                                                            [&](char const *name) {
                                                              auto const found = held->second.find(name);
                                                              return found != held->second.end() && found->second.size() > 2;
                                                            });
  }

  // A query line all of whose parts are held, or a write of a held value.
  bool keep(std::string const &line) {
    auto &held = state->held[state->mode];
    auto const parts = parts_of(line);
    if(line == "*RST") {
      state->held = state->preset;
      state->continuous = true;
      return false;
    }
    if(std::ranges::all_of(parts, [](std::string const &part) { return part.ends_with('?'); })) {
      std::string reply;
      for(auto const &part : parts) {
        auto const name = part.substr(0, part.size() - 1);
        auto const found = held.find(name);
        if(found == held.end() && name != "INIT:CONT") {
          return false;
        }
        std::string value = name == "INIT:CONT" ? (state->continuous ? "1" : "0") : found->second;
        value = name == "*ESR" && state->continuous ? "0" : value;
        reply += (reply.empty() ? "" : ";") + value;
      }
      replies.push_back(reply + "\n");
      return true;
    }
    auto const blank = line.find(' ');
    if(blank == std::string::npos || line.starts_with("INST ")) { // else the old mode's INST? answers the new one
      return false;
    }
    std::string name = line.substr(0, blank);
    std::string value = line.substr(blank + 1);
    if(value == "ON" || value == "OFF") {
      value = value == "ON" ? "1" : "0";
      name += name.starts_with("CORR:TRAN") ? ":STAT" : "";
    }
    std::ranges::replace(value, '\'', '"');
    if(name == "UNIT:POW") {
      auto &level = held["DISP:TRAC:Y:RLEV"];
      level = std::format("{}", level_in(std::stod(level), held[name], value));
    }
    if(auto const found = held.find(name); found != held.end()) {
      if(name == "DISP:TRAC:Y:RLEV") { // its limits are in dBm
        double const dbm = std::clamp(level_in(std::stod(value), held["UNIT:POW"], "DBM"), -120.0, 30.0);
        value = std::format("{}", level_in(dbm, "DBM", held["UNIT:POW"]));
      }
      found->second = as_held(name, value);
    }
    if(state->mode == "NAN" && (name == "FREQ:STAR" || name == "FREQ:STOP")) {
      double const start = name == "FREQ:STAR" ? std::stod(value) : std::stod(held["FREQ:CENT"]) - (std::stod(held["FREQ:SPAN"]) / 2);
      double const stop = name == "FREQ:STOP" ? std::stod(value) : std::stod(held["FREQ:CENT"]) + (std::stod(held["FREQ:SPAN"]) / 2);
      held["FREQ:CENT"] = std::to_string((start + stop) / 2);
      held["FREQ:SPAN"] = std::to_string(stop - start);
    }
    return false; // the branches of write() follow the mode, FORM and INIT:CONT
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
inline std::shared_ptr<FakeState> fake_state(char const *mode = "SAN") {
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

// From then on the fake holds what is written, starting with the state of the recorded open.
inline void keep_settings(FakeState &state) {
  auto const hold = [&state](std::string const &mode, std::string const &command, std::string reply) {
    reply.erase(std::ranges::find(reply, '\n'), reply.end());
    auto const names = parts_of(command);
    auto const values = parts_of(reply);
    if(command.ends_with('?') && names.size() == values.size()) {
      for(std::size_t const index : std::views::iota(std::size_t{0}, names.size())) {
        state.held[mode].insert_or_assign(names[index].substr(0, names[index].size() - 1), values[index]);
      }
    }
  };
  for(auto const &[command, reply] : recorded_answers({"AFshOpens"})) {
    hold("SAN", command, reply);
  }
  std::string nan_query{nan_settings_query_text};
  nan_query.pop_back();
  hold("NAN", nan_query, "1000000000.000000;100000000.000000;10000.000000;0.010000;1;1;WRIT;S12;-20.000000;0;1\n");
  for(auto const *mode : {"SAN", "NAN"}) {
    for(auto const &[name, value] :
        std::map<std::string, std::string>{{"STAT:QUES", "0"}, {"STAT:QUES:POW", "0"}, {"*ESR", "1"}, {"CAL:STAT", "NORM"}}) {
      state.held[mode].insert_or_assign(name, value);
    }
  }
  state.preset = state.held;
}

} // namespace rfbench::fsh_test

#endif
