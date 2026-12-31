#ifndef RFBENCH_ESR_TESTS_FAKE_ESR_HPP
#define RFBENCH_ESR_TESTS_FAKE_ESR_HPP

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "rfbench/transport/stream.hpp"

// An ESR7 as its user manual describes it: no real one was at hand.

namespace rfbench::esr_fake {

using Clock = std::chrono::steady_clock;

/** The instrument; it outlives the stream, so a test can look at it. */
class Instrument {
public:
  std::map<std::string, std::string> receiver = {
      {"FREQ:CENT", "1000000"},  {"BAND", "9000"},          {"BAND:AUTO", "1"},       {"BAND:TYPE", "PULS"},
      {"SWE:TIME", "0.001"},     {"INP:ATT", "10"},         {"INP:ATT:AUTO", "1"},    {"INP:GAIN:STAT", "0"},
      {"INP:GAIN:AUTO", "0"},    {"INP:TYPE", "INPUT1"},    {"DEM", "OFF"},           {"FREQ:MODE", "SCAN"},
      {"SWE:SPAC", "LIN"},       {"CALC:PSE:METH", "PEAK"}, {"CALC:PSE:SUBR", "50"},  {"CALC:PSE:SUBR:PCO", "1"},
      {"CALC:MARK:PEXC", "6"},   {"CALC:PSE:MARG", "6"},    {"FME:TIME", "0.001"},    {"FME:AUTO", "1"},
      {"CALC:UNIT:POW", "DBUV"}, {"DISP:TRAC:Y:BOTT", "0"}, {"DET:REC", "AVER"},      {"SCAN:RANG:COUN", "0"},
      {"INIT2:CONT", "1"},       {"FREQ:STAR", "150000"},   {"FREQ:STOP", "30000000"}};
  std::map<std::string, std::string> analyzer = {
      {"FREQ:CENT", "3500000000"}, {"FREQ:SPAN", "7000000000"}, {"FREQ:STAR", "0"},          {"FREQ:STOP", "7000000000"},
      {"SWE:POIN", "691"},         {"BAND", "3000000"},         {"BAND:AUTO", "1"},          {"BAND:TYPE", "NORM"},
      {"BAND:VID", "3000000"},     {"BAND:VID:AUTO", "1"},      {"DISP:TRAC:Y:RLEV", "-10"}, {"DISP:TRAC:Y:RLEV:OFFS", "0"},
      {"INP:ATT", "10"},           {"INP:ATT:AUTO", "1"},       {"INP:GAIN:STAT", "0"},      {"INP:TYPE", "INPUT1"},
      {"INP:PRES:STAT", "1"},      {"SWE:TIME", "0.0025"},      {"SWE:TIME:AUTO", "1"},      {"SWE:TYPE", "AUTO"},
      {"TRIG:SOUR", "IMM"},        {"TRIG:SLOP", "POS"},        {"TRIG:LEV:VID", "50"},      {"TRIG:LEV", "1.4"},
      {"TRIG:LEV:IFP", "-20"},     {"CALC:UNIT:POW", "DBM"},    {"INIT:CONT", "1"}};
  std::set<std::string> lacks;   // queries it refuses, as an instrument without an option does
  std::set<std::string> refuses; // commands
  std::string mode = "REC";
  std::string identity = "Rohde&Schwarz,ESR-7,101234/007,2.28";
  std::string options = "B50,K53";
  std::chrono::milliseconds measurement{5};
  std::optional<std::size_t> points; // of a scan, instead of those of its ranges
  std::vector<std::string> sent;     // every line
  std::vector<std::string> errors;
  std::vector<double> peak_list; // Hz
  std::vector<double> final_list;
  bool answers_x = true;
  std::string block_header;         // instead of that of a trace
  int silent_reads = 0;             // before the next reply comes
  std::string questionable = "256"; // uncalibrated
  std::string power_status = "4";   // IF overload
  std::function<void(std::string_view command)> on_command = [](std::string_view) {};
  std::function<double(int, std::size_t)> level = [](int trace, std::size_t point) { return (1000.0 * trace) + static_cast<double>(point); };

  Instrument() {
    for(auto *const table : {&receiver, &analyzer}) {
      table->insert({{"INP:COUP", "AC"}, {"INP:IMP", "50"}, {"ROSC:SOUR", "INT"}, {"SYST:DISP:UPD", "1"}, {"DISP:TRAC:Y", "100"}, {"SWE:COUN", "0"}});
      for(auto const trace : std::views::iota(1, 7)) {
        table->insert({{std::format("DISP:TRAC{}", trace), trace == 1 ? "1" : "0"},
                       {std::format("DISP:TRAC{}:MODE", trace), "WRIT"},
                       {std::format("DET{}", trace), "POS"}});
      }
    }
    receiver["SYST:SPE:VOL"] = "0.5";
    for(auto const trace : std::views::iota(1, 7)) {
      receiver[std::format("DET{}:FME", trace)] = "QPE";
    }
    for(auto const range : std::views::iota(1, 11)) {
      for(auto const &[command, value] : std::map<std::string, std::string>{{"STAR", "150000"},
                                                                            {"STOP", "30000000"},
                                                                            {"STEP", "4000"},
                                                                            {"BAND:RES", "9000"},
                                                                            {"TIME", "0.001"},
                                                                            {"INP:ATT", "10"},
                                                                            {"INP:ATT:AUTO", "0"},
                                                                            {"INP:GAIN", "0"},
                                                                            {"INP:GAIN:AUTO", "0"},
                                                                            {"INP:TYPE", "INPUT1"}}) {
        receiver[std::format("SCAN{}:{}", range, command)] = value;
      }
    }
  }

  std::map<std::string, std::string> &table() { return mode == "REC" ? receiver : analyzer; }

  /** What one line brings back, its line end included; empty when no query in it is answered. */
  std::string take(std::string_view line) {
    sent.emplace_back(line);
    std::vector<std::string> replies;
    for(auto const part : std::views::split(line, std::string_view{";"})) {
      std::string_view command{part.begin(), part.end()};
      if(command.starts_with(':')) {
        command.remove_prefix(1);
      }
      on_command(command);
      if(auto reply = one(std::string{command}); reply.has_value()) {
        replies.push_back(*std::move(reply));
      }
    }
    std::string all;
    for(auto const &reply : replies) {
      all += (all.empty() ? "" : ";") + reply;
    }
    return replies.empty() ? "" : all + "\n";
  }

  [[nodiscard]] std::size_t count_of(std::string_view line) const { return static_cast<std::size_t>(std::ranges::count(sent, line)); }

private:
  std::optional<Clock::time_point> ends;
  bool complete = false;
  bool binary = false;
  unsigned events = 0; // the error bits of *ESR?

  void refuse(std::string_view why) {
    errors.push_back(std::format("-113,\"{}\"", why));
    events |= 0x10U;
  }

  /** A continuous measurement never ends. */
  [[nodiscard]] bool continuous() { return table()[mode == "REC" ? "INIT2:CONT" : "INIT:CONT"] == "1"; }

  std::optional<std::string> query(std::string const &name) {
    if(name == "*IDN") {
      return identity;
    }
    if(name == "*OPT") {
      return options;
    }
    if(name == "*OPC") {
      return "1";
    }
    if(name == "*ESR") {
      if(ends.has_value() && Clock::now() >= *ends && !continuous()) {
        ends.reset();
        complete = true;
      }
      return std::to_string((std::exchange(complete, false) ? 1U : 0U) | std::exchange(events, 0U));
    }
    if(name == "SYST:ERR") {
      if(errors.empty()) {
        return "0,\"No error\"";
      }
      auto const first = errors.front();
      errors.erase(errors.begin());
      return first;
    }
    if(name == "INST") {
      return mode;
    }
    if(name == "STAT:QUES" || name == "STAT:QUES:POW") {
      return name == "STAT:QUES" ? questionable : power_status;
    }
    auto const found = table().find(name);
    if(found == table().end() || lacks.contains(name)) {
      refuse("Undefined header;" + name);
      return std::nullopt;
    }
    return found->second;
  }

  [[nodiscard]] std::vector<double> axis() const {
    std::vector<double> all;
    if(mode != "REC") {
      return std::vector<double>(static_cast<std::size_t>(std::stoi(analyzer.at("SWE:POIN"))), 0.0);
    }
    int const ranges = std::stoi(receiver.at("SCAN:RANG:COUN"));
    for(auto const range : std::views::iota(1, ranges + 1)) {
      auto const cell = [&](char const *name) { return std::stod(receiver.at(std::format("SCAN{}:{}", range, name))); };
      for(double at = cell("STAR"); at <= cell("STOP"); at += cell("STEP")) {
        all.push_back(at);
      }
    }
    if(ranges == 0 || points.has_value()) {
      std::size_t const count = points.value_or(1001);
      double const start = std::stod(receiver.at("FREQ:STAR"));
      double const step = (std::stod(receiver.at("FREQ:STOP")) - start) / static_cast<double>(count - 1);
      all.clear();
      for(auto const point : std::views::iota(std::size_t{0}, count)) {
        all.push_back(start + (static_cast<double>(point) * step));
      }
    }
    return all;
  }

  std::optional<std::string> data(std::string const &what) {
    std::vector<double> numbers;
    auto const at_end = [&what] { return what.back() - '0'; };
    if(what.starts_with("TRACE")) {
      for(auto const point : std::views::iota(std::size_t{0}, axis().size())) {
        numbers.push_back(level(at_end(), point));
      }
    } else if(what == "SINGLE") {
      for(auto const point : std::views::iota(0, static_cast<int>(std::ranges::count(receiver.at("DET:REC"), ',')) + 1)) {
        numbers.push_back(60.0 - point);
      }
    } else {
      auto const &list = what.starts_with("PLIST") ? peak_list : final_list;
      if(list.empty()) {
        refuse("No data");
        return std::nullopt;
      }
      for(double const frequency : list) {
        numbers.append_range(std::vector<double>{frequency, 50.0 + at_end(), 0.0});
      }
    }
    if(!binary) {
      return text_of(numbers);
    }
    std::string bytes(numbers.size() * 4, '\0');
    for(auto const index : std::views::iota(std::size_t{0}, numbers.size())) {
      auto const number = static_cast<float>(numbers[index]);
      std::memcpy(bytes.data() + (index * 4), &number, 4);
    }
    if(!block_header.empty()) {
      return block_header + bytes;
    }
    std::string const size = std::to_string(bytes.size());
    return std::format("#{}{}", size.size(), size) + bytes;
  }

  static std::string text_of(std::vector<double> const &numbers) {
    std::string text;
    for(double const number : numbers) {
      text += std::format("{}{}", text.empty() ? "" : ",", number);
    }
    return text;
  }

  std::optional<std::string> one(std::string const &command) {
    if(command.starts_with("TRAC? ")) {
      return data(command.substr(6));
    }
    if(command.starts_with("TRAC:X? ")) {
      if(answers_x) {
        return text_of(axis());
      }
      refuse("Undefined header");
      return std::nullopt;
    }
    if(command.ends_with('?')) {
      return query(command.substr(0, command.size() - 1));
    }
    auto const blank = command.find(' ');
    set(command.substr(0, blank), blank == std::string::npos ? "" : command.substr(blank + 1));
    return std::nullopt;
  }

  void set(std::string const &name, std::string value) {
    if(name == "*CLS") {
      errors.clear();
      events = 0;
      complete = false;
    } else if(name == "INIT" || name == "INIT2" || name == "INIT2:FME") {
      ends = Clock::now() + measurement;
      complete = false;
      if(name == "INIT2:FME") {
        final_list = peak_list;
      }
    } else if(name == "*OPC") {
    } else if(name == "ABOR") {
      ends.reset();
    } else if(name == "*RST") {
      mode = "REC";
      receiver["SCAN:RANG:COUN"] = "0";
    } else if(name == "INST") {
      mode = value;
    } else if(name == "FORM") {
      binary = value.starts_with("REAL");
    } else if(name == "CALC:PSE") {
      peak_list = {1e6, 5e6};
    } else if(name == "CALC:PSE:CLE") {
      peak_list.clear();
    } else if(name == "CALC:PSE:ADD") {
      peak_list.push_back(std::stod(value));
    } else {
      store(name, std::move(value));
    }
  }

  void store(std::string const &name, std::string value) {
    auto const found = table().find(name);
    if(found == table().end() || lacks.contains(name)) {
      refuse("Undefined header;" + name);
      return;
    }
    if(refuses.contains(name)) {
      refuse("Settings conflict");
      return;
    }
    if(name == "CALC:PSE:METH") {
      receiver["CALC:PSE:SUBR"] = value == "PEAK" ? "50" : "10";
    }
    if(value == "ON" || value == "OFF") {
      value = value == "ON" ? "1" : "0";
    }
    found->second = value;
    auto const automatic = table().find(name + ":AUTO");
    if(automatic != table().end()) {
      automatic->second = "0";
    }
    if(mode != "REC" && name.starts_with("FREQ:")) {
      couple(name);
    }
  }

  void couple(std::string const &name) {
    auto const number = [this](char const *key) { return std::stod(analyzer.at(key)); };
    auto const put = [this](char const *key, double wanted) { analyzer[key] = std::format("{}", wanted); };
    if(name == "FREQ:STAR" || name == "FREQ:STOP") {
      if(number("FREQ:STAR") > number("FREQ:STOP")) {
        put(name == "FREQ:STAR" ? "FREQ:STOP" : "FREQ:STAR", number(name.c_str()));
      }
      put("FREQ:SPAN", number("FREQ:STOP") - number("FREQ:STAR"));
      put("FREQ:CENT", (number("FREQ:STOP") + number("FREQ:STAR")) / 2);
      return;
    }
    double const highest = 7e9;
    double const center = number("FREQ:CENT");
    put("FREQ:SPAN", std::min({number("FREQ:SPAN"), 2 * center, 2 * (highest - center)}));
    put("FREQ:STAR", center - (number("FREQ:SPAN") / 2));
    put("FREQ:STOP", center + (number("FREQ:SPAN") / 2));
  }
};

class Stream final : public transport::Stream {
public:
  explicit Stream(std::shared_ptr<Instrument> instrument) : instrument{std::move(instrument)} {}

  transport::Result<void> write(std::string_view data) override {
    for(auto const line : std::views::split(data, '\n')) {
      if(!line.empty()) {
        input += instrument->take(std::string_view{line.begin(), line.end()});
      }
    }
    return {};
  }

  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto const end = input.find(delimiter);
    if(end == std::string::npos || instrument->silent_reads > 0) {
      instrument->silent_reads -= instrument->silent_reads > 0 ? 1 : 0;
      std::this_thread::sleep_for(timeout);
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "nothing to read"});
    }
    std::string reply = input.substr(0, end + delimiter.size());
    input.erase(0, reply.size());
    return reply;
  }

  void discard_input() override { input.clear(); }

private:
  std::shared_ptr<Instrument> instrument;
  std::string input;
};

} // namespace rfbench::esr_fake

#endif
