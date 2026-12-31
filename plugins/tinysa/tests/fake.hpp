#ifndef RFBENCH_TINYSA_TESTS_FAKE_HPP
#define RFBENCH_TINYSA_TESTS_FAKE_HPP

// A tinySA, Ultra or Basic, that keeps what it is told and answers from it. As the device does, it forgets its settings with a
// change of the mode, raises a sweep time the span and RBW need and prints a scan only after a while.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::tinysa_fake {

namespace transport = rfbench::transport;

/** Commands that change what the device keeps for good, block it or start a stream without an end. */
inline bool is_never_send(std::string_view command) {
  std::istringstream words{std::string{command}};
  std::vector<std::string> tokens;
  for(std::string word; words >> word;) {
    tokens.push_back(word);
  }
  if(tokens.empty()) {
    return false;
  }
  static constexpr std::array<std::string_view, 14> whole = {"saveconfig", "clearconfig", "vbat_offset", "freq_corr", "deviceid",
                                                             "usart_cfg",  "if1",         "reset",       "selftest",  "test",
                                                             "touchcal",   "touchtest",   "sd_delete",   "wait"};
  auto const &name = tokens.front();
  if(std::ranges::find(whole, name) != whole.end()) {
    return true;
  }
  if(name == "scanraw") { // only this form ends
    auto const number = [](std::string const &word) { return word.find_first_not_of("0123456789") == std::string::npos; };
    return tokens.size() != 4 || !std::ranges::all_of(tokens.begin() + 1, tokens.end(), number);
  }
  if(name == "repeat") {
    return tokens.size() == 1; // sets 1
  }
  return tokens.size() > 1 && (name == "if" || name == "correction" || name == "leveloffset"); // never with values
}

class FakeTinySa final : public transport::Stream {
public:
  explicit FakeTinySa(std::shared_ptr<std::vector<std::string>> log = std::make_shared<std::vector<std::string>>(), bool basic_model = false)
      : commands{std::move(log)}, basic{basic_model} {}

  /** Whether the generator sends. */
  [[nodiscard]] bool emitting() const { return output; }

  transport::Result<void> write(std::string_view data) override {
    std::string command{data};
    while(!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    if(is_never_send(command)) {
      std::fputs(("never send: " + command + "\n").c_str(), stderr);
      std::abort();
    }
    commands->push_back(command);
    busy_reads = command.starts_with("scanraw") ? scan_reads : 0;
    pending += command + "\r\n";
    echoed = pending.size();
    pending += answer(command) + "ch> ";
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(busy_reads > 0) {
      --busy_reads;
      std::this_thread::sleep_for(std::min(timeout, std::chrono::milliseconds{1}));
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the scan runs"});
    }
    auto const end = pending.find(delimiter);
    if(end == std::string::npos) {
      std::this_thread::sleep_for(timeout);
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the fake holds no answer"});
    }
    std::string out = pending.substr(0, end + delimiter.size());
    pending.erase(0, end + delimiter.size());
    return out;
  }
  [[nodiscard]] std::string_view waiting() const override { return std::string_view{pending}.substr(0, busy_reads > 0 ? echoed : pending.size()); }
  void discard_input() override {
    pending.clear();
    busy_reads = 0;
  }

private:
  static std::string line(std::string const &text) { return text + "\r\n"; }
  static std::string number(double value) {
    std::ostringstream out;
    out.precision(12);
    out << value;
    return out.str();
  }

  std::string window() const {
    auto const &[start, stop] = generator ? generator_window : analyzer_window;
    return line(number(start) + " " + number(stop) + (basic ? " 290" : " 450"));
  }

  void set_window(std::string const &edge, double value) {
    auto &[start, stop] = generator ? generator_window : analyzer_window;
    if(edge == "start") {
      start = value;
      stop = stop < start ? start : stop;
    } else if(edge == "stop") {
      stop = value;
      start = start > stop ? stop : start;
    } else {
      double const middle = (start + stop) / 2;
      start = middle - (value / 2);
      stop = middle + (value / 2);
    }
    // the low output or the input of the model; the device keeps both edges inside it
    double const low = generator || basic ? 1e5 : 0;
    double high = generator ? 9e8 : 7.3e9;
    high = basic ? 3.5e8 : high;
    start = std::clamp(start, low, high);
    stop = std::clamp(stop, low, high);
  }

  // What span and RBW need, no more than the longest the device takes.
  [[nodiscard]] double held_sweep_time() const {
    if(generator) {
      return sweep_time;
    }
    double const rbw_hz = rbw_khz * 1e3;
    return std::max(sweep_time, std::min((analyzer_window[1] - analyzer_window[0]) / (rbw_hz * rbw_hz), 60.0));
  }

  void set_mode(bool to_generator) {
    if(to_generator == generator) {
      return;
    }
    generator = to_generator;
    output = false;
    trigger = "auto";
    modulation = "off";
    generator_window = {10e6, 10e6};
    analyzer_window = {basic ? 1e5 : 0.0, basic ? 3.5e8 : 9e8};
    rbw_khz = basic ? 600 : 850;
    attenuation = 0;
    sweep_time = generator ? 2 : 0.192;
  }

  std::string answer(std::string const &command) {
    std::istringstream words{command};
    std::string name;
    std::string first;
    std::string second;
    words >> name >> first >> second;
    if(name.empty()) {
      return line("?");
    }
    if(name == "version") {
      return line(basic ? "tinySA_v1.4-193" : "tinySA4_v1.4-347");
    }
    if(name == "info") {
      return line(basic ? "tinySA v0.3" : "tinySA ULTRA+ ZS407");
    }
    if(name == "sweep") {
      if(!first.empty()) {
        set_window(first, std::stod(second));
        return "";
      }
      return window();
    }
    if(name == "rbw") {
      if(first.empty()) {
        return line(number(rbw_khz) + "kHz");
      }
      rbw_khz = first == "auto" ? 100 : std::stod(first);
      return "";
    }
    if(name == "attenuate") {
      if(first.empty()) {
        return line(number(attenuation));
      }
      attenuation = first == "auto" ? 30 : std::stod(first);
      return "";
    }
    if(name == "sweeptime") {
      if(first.empty()) {
        return line(number(held_sweep_time()) + "s");
      }
      sweep_time = std::stod(first);
      return "";
    }
    if(name == "trace") {
      if(first.empty()) {
        return line("1: dBm " + number(ref_level) + " " + number(scale) + " ");
      }
      (first == "reflevel" ? ref_level : scale) = std::stod(second);
      return "";
    }
    if(name == "ext_gain") {
      if(first.empty()) {
        return line(number(ext_gain));
      }
      ext_gain = std::stod(first);
      return "";
    }
    if(name == "calc") {
      if(second.empty()) {
        return line(calc);
      }
      calc = second;
      for(char &letter : calc) {
        letter = static_cast<char>(letter >= 'a' && letter <= 'z' ? letter - 'a' + 'A' : letter);
      }
      return "";
    }
    if(name == "mode") {
      set_mode(second == "output");
      return "";
    }
    if(name == "level" && first.empty()) {
      return line(basic ? "usage: level -76..-7" : "usage: level -115..-19");
    }
    if(name == "output") {
      output = first == "on";
      return "";
    }
    if(name == "trigger") {
      trigger = first;
      return "";
    }
    if(name == "modulation") {
      if(first.empty()) {
        return line(basic ? "usage: modulation off|am|nfm|wfm|freq [value]"
                          : "usage: modulation off|am|fm|freq|depth|deviation|burst|period|ontime|count|trigger|ctcss [value]");
      }
      modulation = first;
      if(first == "ctcss") {
        if(second.empty()) {
          return line(ctcss ? "on" : "off");
        }
        ctcss = second == "on";
      }
      return "";
    }
    if(name == "vbat") {
      return line("4275 mV");
    }
    if(name == "status") {
      return line("ready");
    }
    if(name == "channel") {
      return line("channel[1] : -71.0") + line("channel[2] : -20.0") + line("channel[3] : -72.0");
    }
    if(name == "scanraw") {
      std::size_t const points = std::stoul(words.str().substr(words.str().rfind(' ') + 1));
      std::string block = "{";
      for(std::size_t point = 0; point < points; ++point) {
        block += std::string{"x\x40\x12", 3}; // -28 dBm
      }
      return block + "}";
    }
    if(name == "capture") {
      return std::string(std::size_t{2} * (basic ? 320 * 240 : 480 * 320), '\0');
    }
    for(std::string_view const taken : {"freq", "level", "caloutput", "levelchange", "measure", "waitscan", "resume", "lna", "lna2", "agc", "avoid",
                                        "ultra", "spur", "repeat", "direct"}) {
      if(name == taken) {
        return "";
      }
    }
    return line("?");
  }

  static constexpr int scan_reads = 3; // how often a scan is asked for before it is there
  std::shared_ptr<std::vector<std::string>> commands;
  bool basic = false;
  std::string pending;
  std::size_t echoed = 0; // of `pending`: what a running scan has printed
  int busy_reads = 0;
  bool output = false;
  std::string trigger = "auto";
  std::string modulation = "off";
  std::array<double, 2> analyzer_window{88e6, 108e6};
  std::array<double, 2> generator_window{10e6, 10e6};
  bool generator = false;
  bool ctcss = false;
  double rbw_khz = 100;
  double attenuation = 30;
  double sweep_time = 0.192;
  double ref_level = -20;
  double scale = 10;
  double ext_gain = 0;
  std::string calc = "OFF";
};

} // namespace rfbench::tinysa_fake

#endif
