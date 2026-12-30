#ifndef RFBENCH_FSH_TESTS_FAKE_FSH_HPP
#define RFBENCH_FSH_TESTS_FAKE_FSH_HPP

#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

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
// The flags, the two display values, the unit, the three GPS state values and the trigger, slope, impedance and reference
// settings.
inline constexpr char const *status_poll_text =
    "STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;"
    ":TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?\n";
inline constexpr char const *nan_settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?\n";
// The two flags and the eleven settings fields.
inline constexpr char const *nan_status_poll_text = "STAT:QUES?;:STAT:QUES:POW?;:FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:"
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
  bool continuous = true; // INIT:CONT; a continuous sweep never ends, so *ESR? stays 0
  std::deque<std::string> trace1_script; // what TRAC:DATA? TRACE1 gives before the default reply, with newlines
  std::string tg_auto = "1";             // what SOUR:TG:AUTO? answers: the generator tracks
  bool tg_auto_no_reply = false;         // SOUR:TG:AUTO? goes unanswered, as the spectrum mode leaves it
  bool tg_auto_rederives_window = false; // SOUR:TG:AUTO ON and the window writes move the window, as on the device
  bool refuse_window_writes = false;     // the FREQ:STAR/FREQ:STOP writes change nothing the fake holds
  double nan_start_hz = 950e6;           // the window the settings query answers
  double nan_stop_hz = 1.05e9;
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

} // namespace rfbench::fsh_test

#endif
