#ifndef RFBENCH_FAKE_NANOVNA_HPP
#define RFBENCH_FAKE_NANOVNA_HPP

// The two dialects as the firmware sources describe them; no device was recorded.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::fake_nanovna {

/** S11 and S21 of the device under test, over the frequency alone, so that a test can check every point. */
inline std::array<std::complex<double>, 2> truth(double frequency_hz) {
  double const part = frequency_hz / 4e9;
  return {std::complex<double>{0.5 - part, part / 2}, std::complex<double>{part, -0.25}};
}

struct Common {
  std::vector<std::string> sent; // the commands, without the line end
  bool deaf = false;
  bool gone = false;
};

class FakeStream : public transport::Stream {
public:
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(common().gone) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "gone"});
    }
    auto const found = output.find(delimiter);
    if(found == std::string::npos) {
      std::this_thread::sleep_for(std::min(timeout, std::chrono::milliseconds(5)));
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "nothing came"});
    }
    std::string reply = output.substr(0, found + delimiter.size());
    output.erase(0, reply.size());
    return reply;
  }
  [[nodiscard]] std::string_view waiting() const override { return output; }
  void discard_input() override { output.clear(); }

protected:
  virtual Common &common() = 0;
  std::string output;
};

// The state outlives the device, which owns the stream.
struct ShellState : Common {
  std::map<std::string, std::string> settings{{"bandwidth", "7"}, {"power", "255"}, {"edelay", "0"}, {"s21offset", "0"}, {"cal", "on"}};
  std::string sweep = "50000 900000000 101";
  std::string version = "1.2.52";
  std::string bandwidth_reply; // instead of the usual one
  bool paused = false;
  bool old_firmware = false; // knows version, sweep, scan and cal alone
  bool scan_fails = false;
  int scans_to_failure = 0; // that many scans on, one fails
  bool empty_slot = false;
  std::string unanswered; // a command of this name gets no reply
  std::size_t longest_line = 0;
};

class ShellStream final : public FakeStream {
public:
  explicit ShellStream(std::shared_ptr<ShellState> state) : state{std::move(state)} {}

  transport::Result<void> write(std::string_view data) override {
    if(state->gone) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "gone"});
    }
    for(char const byte : data) {
      if(byte != '\r') {
        typed += byte;
        continue;
      }
      state->sent.push_back(typed);
      state->longest_line = std::max(state->longest_line, typed.size());
      if(!state->deaf && (state->unanswered.empty() || !typed.starts_with(state->unanswered))) {
        output += typed + "\r\n" + answer(typed) + "ch> ";
      }
      typed.clear();
    }
    return {};
  }

private:
  Common &common() override { return *state; }

  std::string answer(std::string const &command) {
    std::vector<std::string> words;
    for(auto const word : std::views::split(command, ' ')) {
      words.emplace_back(word.begin(), word.end());
    }
    std::string const name = words.empty() ? std::string{} : words.front();
    if(name.empty()) {
      return "";
    }
    if(name == "version") {
      return state->version + "\r\n";
    }
    if(name == "sweep") {
      if(words.size() == 1) {
        return state->sweep + "\r\n";
      }
      state->sweep = command.substr(name.size() + 1);
      return "";
    }
    if(name == "scan") {
      return scan(words);
    }
    if(name == "resume") {
      state->paused = false;
      return "";
    }
    if(name == "cal") {
      if(words.size() == 1) {
        return std::string{"load open short thru "} + (state->settings["cal"] == "on" ? "cal'ed " : "") + "\r\n";
      }
      state->settings["cal"] = words[1];
      return "";
    }
    if(state->old_firmware) {
      return name + "?\r\n";
    }
    if(name == "recall") {
      state->sweep = "1000000 2000000 51";
      state->settings["cal"] = "off";
      return state->empty_slot ? "Err, default load\r\n" : "";
    }
    if(name == "bandwidth") {
      if(!state->bandwidth_reply.empty()) {
        return state->bandwidth_reply;
      }
      if(words.size() == 3) {
        state->settings[name] = std::to_string(std::clamp(8000 / std::max(1, std::stoi(words[1])), 1, 512) - 1);
      }
      return std::format("bandwidth {} ({}Hz)\r\n", state->settings[name], 8000 / (std::stoi(state->settings[name]) + 1));
    }
    if(name == "vbat") {
      return "4157 mV\r\n";
    }
    if(!state->settings.contains(name)) {
      return name + "?\r\n";
    }
    if(words.size() == 2) {
      state->settings[name] = words[1];
      return "";
    }
    return name == "power" ? "usage: power {0-3}|{255 - auto}\r\npower: " + state->settings[name] + "\r\n" : state->settings[name] + "\r\n";
  }

  std::string scan(std::vector<std::string> const &words) {
    double const start = std::stod(words.at(1));
    double const stop = std::stod(words.at(2));
    int const points = std::stoi(words.at(3));
    bool const fails = state->scan_fails || (state->scans_to_failure > 0 && --state->scans_to_failure == 0);
    if(fails || start > stop || start < 1) {
      return "frequency range is invalid\r\n";
    }
    if(words.size() != 5 || words.at(4) != "6") { // the mask of the two measured values, without the frequency
      return "usage: scan {start(Hz)} {stop(Hz)} [points] [outmask]\r\n";
    }
    if(points < 2 || points > 101) {
      return "sweep points exceeds range 101\r\n";
    }
    state->paused = true;
    state->sweep = std::format("{} {} {}", words[1], words[2], words[3]);
    std::string reply;
    for(int index = 0; index < points; ++index) {
      auto const [s11, s21] = truth(std::lerp(start, stop, static_cast<double>(index) / (points - 1)));
      reply += std::format("{:.9f} {:.9f} {:.9f} {:.9f} \r\n", s11.real(), s11.imag(), s21.real(), s21.imag());
    }
    return reply;
  }

  std::shared_ptr<ShellState> state;
  std::string typed;
};

struct RegisterState : Common { // `sent` holds "read f2", "write 26=2", "fifo 16", "indicate" and "nop"
  std::map<std::uint8_t, std::uint64_t> registers{{0xf0, 2}, {0xf2, 4}, {0xf3, 1}, {0xf4, 3}};
  std::int64_t begin_at = 0;    // the first record after the sweep was set
  std::int64_t lose_after = -1; // a record lost, once
  bool stuck = false;           // every record is that of point 1
  std::int64_t given = 0;
};

class RegisterStream final : public FakeStream {
public:
  explicit RegisterStream(std::shared_ptr<RegisterState> state) : state{std::move(state)} {}

  transport::Result<void> write(std::string_view data) override {
    if(state->gone) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "gone"});
    }
    pending.insert(pending.end(), data.begin(), data.end());
    while(!pending.empty() && take()) {
    }
    return {};
  }

private:
  Common &common() override { return *state; }

  bool take() {
    auto const opcode = static_cast<std::uint8_t>(pending.front());
    std::size_t const size = opcode >= 0x20 ? 2 + (std::size_t{1} << (opcode - 0x20U)) : opcode == 0x18 ? 3 : opcode >= 0x10 ? 2 : 1;
    if(pending.size() < size) {
      return false;
    }
    std::vector<std::uint8_t> const command{pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(size)};
    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(size));
    if(opcode == 0) {
      state->sent.emplace_back("nop");
    } else if(opcode == 0x0d) {
      state->sent.emplace_back("indicate");
      output += state->deaf ? "" : "2";
    } else if(opcode == 0x10) {
      state->sent.push_back(std::format("read {:02x}", command[1]));
      output += state->deaf ? std::string{} : std::string(1, static_cast<char>(state->registers[command[1]]));
    } else if(opcode == 0x18) {
      state->sent.push_back(std::format("fifo {}", command[2]));
      for(int count = 0; count < command[2] && !state->deaf; ++count) {
        output += record();
      }
    } else {
      std::uint64_t value = 0;
      for(std::size_t place = 2; place < size; ++place) {
        value |= std::uint64_t{command[place]} << (8 * (place - 2));
      }
      state->registers[command[1]] = value;
      state->sent.push_back(std::format("write {:02x}={}", command[1], value));
      if(command[1] < 0x26) {
        position = state->begin_at;
      }
    }
    return true;
  }

  std::string record() {
    auto const each = static_cast<std::int64_t>(state->registers[0x22]);
    auto const points = static_cast<std::int64_t>(state->registers[0x20]);
    position += state->given++ == state->lose_after ? 1 : 0;
    std::int64_t const index = state->stuck ? 1 : (position / each) % points;
    std::int64_t const nth = position % each;
    ++position;
    auto const [s11, s21] =
        truth(static_cast<double>(state->registers[0x00]) + (static_cast<double>(state->registers[0x10]) * static_cast<double>(index)));
    std::complex<double> const reference{3e8, 4e8};
    // The measurements of one point scatter around the truth, so that only their mean is right.
    double const scatter = each == 1 ? 0 : 0.1 * (static_cast<double>(nth) - (static_cast<double>(each - 1) / 2));
    std::string out;
    for(auto const value : {reference, (s11 + scatter) * reference, (s21 + scatter) * reference}) {
      for(double const part : {value.real(), value.imag()}) {
        auto const word = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(part)));
        for(unsigned place = 0; place < 4; ++place) {
          out += static_cast<char>((word >> (8 * place)) & 0xffU);
        }
      }
    }
    out += static_cast<char>(index & 0xff);
    out += static_cast<char>(index >> 8);
    return out + std::string(6, '2'); // reserved bytes, here the mark that ends a read
  }

  std::shared_ptr<RegisterState> state;
  std::deque<char> pending;
  std::int64_t position = 0;
};

} // namespace rfbench::fake_nanovna

#endif
