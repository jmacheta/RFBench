#ifndef RFBENCH_SIGLENT_TESTS_FAKE_SIGLENT_HPP
#define RFBENCH_SIGLENT_TESTS_FAKE_SIGLENT_HPP

#include <algorithm>
#include <chrono>
#include <cmath>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/transport/stream.hpp"

// An SVA1032X as the programming guide PG0703P describes it: no real one was at hand.

namespace rfbench::siglent_fake {

using Clock = std::chrono::steady_clock;

/** The instrument; it outlives the stream, so a test can look at it. */
class Instrument {
public:
  std::map<std::string, std::string> analyzer = {{"FREQ:CENT", "1600000000"},
                                                 {"FREQ:SPAN", "3200000000"},
                                                 {"FREQ:STAR", "0"},
                                                 {"FREQ:STOP", "3200000000"},
                                                 {"BWID", "1000000"},
                                                 {"BWID:AUTO", "1"},
                                                 {"BWID:VID", "1000000"},
                                                 {"BWID:VID:AUTO", "1"},
                                                 {"FILT:TYPE", "GAUSS"},
                                                 {"AVER:TYPE", "LOGPower"},
                                                 {"UNIT:POW", "DBM"},
                                                 {"DISP:WIND:TRAC:Y:RLEV", "0.00"},
                                                 {"POW:ATT", "20"},
                                                 {"DISP:WIND:TRAC:Y:SCAL:RLEV:OFFS", "0"},
                                                 {"POW:ATT:AUTO", "1"},
                                                 {"POW:GAIN", "0"},
                                                 {"CORR:IMP", "OHM50"},
                                                 {"CORR:CSET:ALL", "0"},
                                                 {"SWE:TIME", "0.312416"},
                                                 {"SWE:TIME:AUTO", "1"},
                                                 {"SWE:MODE", "SWEep"},
                                                 {"SWE:SPE", "NORMal"},
                                                 {"SWE:COUN", "1"},
                                                 {"QPD:DWEL:TIME", "0.05"},
                                                 {"TRIG:SOUR", "IMMediate"},
                                                 {"TRIG:VID:LEV", "0"},
                                                 {"TRIG:RFB:SLOP", "POS"},
                                                 {"OUTP", "0"},
                                                 {"SOUR:POW", "0"},
                                                 {"SOUR:CORR:OFFS", "0"},
                                                 {"DEM", "OFF"},
                                                 {"DEM:EPH", "0"},
                                                 {"DEM:VOL", "6"},
                                                 {"DEM:TIME", "0.005"},
                                                 {"INIT:CONT", "1"},
                                                 {"FORM", "ASCii"}};
  std::map<std::string, std::string> network = {{"FREQ:CENT", "1600050000"}, {"FREQ:SPAN", "3199900000"}, {"FREQ:STAR", "100000"},
                                                {"FREQ:STOP", "3200000000"}, {"SWE:POIN", "201"},         {"BWID", "10000"},
                                                {"AVER:STAT", "0"},          {"AVER:COUN", "100"},        {"CORR:COLL:METH:TYPE", "\" SOLT1\""},
                                                {"CALC:PAR:COUN", "1"},      {"INIT:CONT", "1"},          {"FORM", "ASCii"}};
  /** Of the network analyzer's traces: parameter and format. */
  std::map<int, std::pair<std::string, std::string>> shown = {{1, {"S11", "SMIT"}}, {2, {"S11", "MLOG"}}};
  std::set<std::string> lacks;       // queries it leaves without a reply
  std::set<std::string> refuses;     // commands
  std::set<std::string> fails_once;  // lines that set the error bit, once
  std::set<std::string> silent_once; // lines that get lost, once
  std::set<std::string> late_once;   // lines whose reply comes only behind the next line, once
  std::chrono::milliseconds identity_takes{0};
  std::string mode = "SA";
  std::string greeting;
  std::string identity = "Siglent Technologies,SVA1032X,SVA1XEAX0R0001,3.2.2.6.3R1";
  std::chrono::milliseconds sweep{5};
  std::chrono::milliseconds abort_takes{0};
  std::size_t points = 751; // of a spectrum
  std::vector<std::string> sent;
  int slow_replies = 0; // that many come only after two reads
  std::function<double(int, std::size_t)> level = [](int trace, std::size_t point) { return (-10.0 * trace) - static_cast<double>(point); };

  Instrument() {
    for(auto const trace : std::views::iota(1, 5)) {
      analyzer.insert({{std::format("TRAC{}:MODE", trace), trace == 1 ? "WRITe" : "BLANk"},
                       {std::format("DET:TRAC{}", trace), "POSitive"},
                       {std::format("AVER:TRAC{}:COUN", trace), "100"}});
    }
  }

  std::map<std::string, std::string> &table() { return mode == "VNA" ? network : analyzer; }
  std::string &of(std::string const &name) { return table().at(name); }
  [[nodiscard]] std::size_t count_of(std::string_view line) const { return static_cast<std::size_t>(std::ranges::count(sent, line)); }

  /** Takes one line; its reply waits until the sweep before it has ended. */
  void take(std::string const &line) {
    sent.push_back(line);
    output += std::exchange(held_back, {});
    if(line == "ABOR" && ends.has_value()) {
      ends = Clock::now() + abort_takes;
    }
    waiting.push_back(line);
    settle();
  }

  std::string replies() {
    settle();
    return std::exchange(output, {});
  }

private:
  std::vector<std::string> waiting; // behind an *OPC?
  std::string output;
  std::string held_back;
  std::optional<Clock::time_point> ends;
  Clock::time_point identity_ready{}; // the next *IDN? is answered from then on
  int errors = 0;
  int selected = 1;

  void settle() {
    while(!waiting.empty()) {
      std::string const line = waiting.front();
      if(line == "*OPC?" && ends.has_value() && Clock::now() < *ends) {
        return;
      }
      if(line == "*IDN?" && Clock::now() < identity_ready) {
        return;
      }
      waiting.erase(waiting.begin());
      if(line == "*IDN?") {
        identity_ready = Clock::now() + identity_takes;
      }
      if(silent_once.erase(line) > 0) {
        continue;
      }
      if(fails_once.erase(line) > 0) {
        std::ignore = refuse();
        continue;
      }
      if(auto const reply = one(line); reply.has_value()) {
        (late_once.erase(line) > 0 ? held_back : output) += *reply + "\n";
      }
    }
  }

  std::optional<std::string> refuse() {
    errors |= 0x20;
    return std::nullopt;
  }

  std::optional<std::string> one(std::string const &line) {
    if(line.starts_with("TRAC:DATA? ")) {
      return trace(line.back() - '0');
    }
    if(line.ends_with('?')) {
      return query(line.substr(0, line.size() - 1));
    }
    auto const blank = line.find(' ');
    set(line.substr(0, blank), blank == std::string::npos ? "" : line.substr(blank + 1));
    return std::nullopt;
  }

  std::optional<std::string> trace(int number) {
    std::string text;
    for(auto const point : std::views::iota(std::size_t{0}, points)) {
      text += std::format("{},", level(number, point));
    }
    return text;
  }

  std::optional<std::string> query(std::string const &name) {
    if(name == "*IDN") {
      return identity;
    }
    if(name == "*OPC") {
      return "1";
    }
    if(name == "*ESR") {
      return std::to_string(std::exchange(errors, 0));
    }
    if(name == "INST") {
      return mode;
    }
    if(lacks.contains(name)) {
      return refuse();
    }
    if(name == "SYST:OPT") {
      return "EMI,TG,VNA";
    }
    if(mode == "VNA") {
      if(name == "CALC:FORM") {
        return shown.at(selected).second;
      }
      if(name.starts_with("CALC:PAR") && name.ends_with(":DEF")) {
        return shown.at(name[8] - '0').first;
      }
      if(name == "CALC:DATA:FDAT") {
        return parameter_data();
      }
    }
    auto const found = table().find(name);
    return found == table().end() ? refuse() : std::optional{found->second};
  }

  /** Real and imaginary part only in the format that shows them. */
  std::optional<std::string> parameter_data() {
    auto const &[parameter, format] = shown.at(selected);
    std::string text;
    for(auto const point : std::views::iota(0, std::stoi(network.at("SWE:POIN")))) {
      text += format == "SCOM" ? std::format("{}{},{}", text.empty() ? "" : ",", parameter == "S11" ? 0.5 : 0.25, point) : "9,9,";
    }
    return text;
  }

  void set(std::string const &name, std::string value) {
    if(name == "*CLS") {
      errors = 0;
    } else if(name == "INIT") {
      ends = Clock::now() + sweep;
    } else if(name == "ABOR") {
      ends.reset();
    } else if(name == "*RST") {
      mode = "SA";
      analyzer["UNIT:POW"] = "DBM";
    } else if(name == "INST") {
      mode = value;
    } else if(name == "FREQ:TUNE:IMM") {
      set("FREQ:CENT", "1000000000");
    } else if(name == "CALC:FORM") {
      shown.at(selected).second = value;
    } else if(name.starts_with("CALC:PAR") && name.ends_with(":DEF")) {
      shown.at(name[8] - '0').first = value;
    } else if(name.starts_with("CALC:PAR") && name.ends_with(":SEL")) {
      int const wanted = name[8] - '0';
      if(wanted > std::stoi(network.at("CALC:PAR:COUN"))) {
        std::ignore = refuse();
      } else {
        selected = wanted;
      }
    } else {
      store(name, std::move(value));
    }
  }

  void store(std::string const &name, std::string value) {
    auto const found = table().find(name);
    if(found == table().end() || lacks.contains(name) || refuses.contains(name)) {
      std::ignore = refuse();
      return;
    }
    if(value == "ON" || value == "OFF") {
      value = value == "ON" ? "1" : (name == "DEM" ? "OFF" : "0");
    }
    if(name == "BWID" || name == "BWID:VID") {
      value = nearest(std::stod(value), name == "BWID" && of("FILT:TYPE") == "EMI");
    }
    found->second = value;
    if(name == "FILT:TYPE") {
      of("BWID") = nearest(std::stod(of("BWID")), value == "EMI");
    }
    if(auto const automatic = table().find(name + ":AUTO"); automatic != table().end()) {
      automatic->second = "0";
    }
    if(name.starts_with("FREQ:")) {
      couple(name);
    }
  }

  static std::string nearest(double wanted, bool emi) {
    std::vector<double> const widths =
        emi ? std::vector<double>{200, 9e3, 120e3, 1e6} : std::vector<double>{1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6};
    return std::format("{}", *std::ranges::min_element(widths, {}, [wanted](double width) { return std::abs(width - wanted); }));
  }

  void couple(std::string const &name) {
    auto const number = [this](char const *key) { return std::stod(table().at(key)); };
    auto const put = [this](char const *key, double wanted) { table()[key] = std::format("{}", wanted); };
    if(name == "FREQ:STAR" || name == "FREQ:STOP") {
      if(number("FREQ:STAR") > number("FREQ:STOP")) {
        put(name == "FREQ:STAR" ? "FREQ:STOP" : "FREQ:STAR", number(name.c_str()));
      }
      put("FREQ:SPAN", number("FREQ:STOP") - number("FREQ:STAR"));
      put("FREQ:CENT", (number("FREQ:STOP") + number("FREQ:STAR")) / 2);
      return;
    }
    double const lowest = mode == "VNA" ? 1e5 : 0;
    double const highest = 3.2e9;
    double const center = number("FREQ:CENT");
    put("FREQ:SPAN", std::min({number("FREQ:SPAN"), 2 * (center - lowest), 2 * (highest - center)}));
    put("FREQ:STAR", center - (number("FREQ:SPAN") / 2));
    put("FREQ:STOP", center + (number("FREQ:SPAN") / 2));
  }
};

class Stream final : public transport::Stream {
public:
  explicit Stream(std::shared_ptr<Instrument> instrument) : instrument{std::move(instrument)}, input{this->instrument->greeting} {}

  transport::Result<void> write(std::string_view data) override {
    for(auto const line : std::views::split(data, '\n')) {
      if(!line.empty()) {
        instrument->take(std::string{line.begin(), line.end()});
      }
    }
    return {};
  }

  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    input += instrument->replies();
    auto const end = input.find(delimiter);
    if(end == std::string::npos || instrument->slow_replies > 0) {
      instrument->slow_replies -= instrument->slow_replies > 0 ? 1 : 0;
      std::this_thread::sleep_for(std::min(timeout, std::chrono::milliseconds{1}));
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "nothing to read"});
    }
    std::string reply = input.substr(0, end + delimiter.size());
    input.erase(0, reply.size());
    return reply;
  }

  void discard_input() override {
    std::ignore = instrument->replies();
    input.clear();
  }

private:
  std::shared_ptr<Instrument> instrument;
  std::string input;
};

} // namespace rfbench::siglent_fake

#endif
