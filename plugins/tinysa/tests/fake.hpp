#ifndef RFBENCH_TINYSA_TESTS_FAKE_HPP
#define RFBENCH_TINYSA_TESTS_FAKE_HPP

// A tinySA Ultra that keeps what it is told and answers from it.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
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

class FakeTinySa final : public transport::Stream {
public:
  explicit FakeTinySa(std::shared_ptr<std::vector<std::string>> log = std::make_shared<std::vector<std::string>>()) : commands{std::move(log)} {}

  transport::Result<void> write(std::string_view data) override {
    std::string command{data};
    while(!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    commands->push_back(command);
    pending += command + "\r\n" + answer(command) + "ch> ";
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto const end = pending.find(delimiter);
    if(end == std::string::npos) {
      std::this_thread::sleep_for(timeout);
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the fake holds no answer"});
    }
    std::string out = pending.substr(0, end + delimiter.size());
    pending.erase(0, end + delimiter.size());
    return out;
  }
  [[nodiscard]] std::string_view waiting() const override { return pending; }
  void discard_input() override { pending.clear(); }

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
    return line(number(start) + " " + number(stop) + " 450");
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
    if(generator) { // the ZS407's low output; the device keeps both edges inside it
      start = std::clamp(start, 1e5, 9e8);
      stop = std::clamp(stop, 1e5, 9e8);
    }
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
      return line("tinySA4_v1.4-347");
    }
    if(name == "info") {
      return line("tinySA ULTRA+ ZS407");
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
        return line(number(sweep_time) + "s");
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
      generator = second == "output";
      generator_window = {10e6, 10e6};
      return "";
    }
    if(name == "level" && first.empty()) {
      return line("usage: level -115..-19");
    }
    if(name == "modulation") {
      if(first.empty()) {
        return line("usage: modulation off|am|fm|freq|depth|deviation|burst|period|ontime|count|trigger|ctcss [value]");
      }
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
      return std::string(std::size_t{480} * 320 * 2, '\0');
    }
    for(std::string_view const taken : {"freq", "level", "output", "caloutput", "levelchange", "measure", "waitscan", "resume", "lna", "lna2", "agc",
                                        "avoid", "ultra", "spur", "repeat", "direct", "trigger"}) {
      if(name == taken) {
        return "";
      }
    }
    return line("?");
  }

  std::shared_ptr<std::vector<std::string>> commands;
  std::string pending;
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
