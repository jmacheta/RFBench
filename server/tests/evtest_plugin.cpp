// Raises the events and error paths the sim cannot. Built into the tests' directory, never where `rfb` loads plugins.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/plugin.hpp"

namespace {

using rfbench::device::Access;
using rfbench::device::Action;
using rfbench::device::Axis;
using rfbench::device::Channel;
using rfbench::device::Code;
using rfbench::device::Device;
using rfbench::device::DiscoveryContext;
using rfbench::device::Driver;
using rfbench::device::Error;
using rfbench::device::Found;
using rfbench::device::Frame;
using rfbench::device::Grid;
using rfbench::device::Host;
using rfbench::device::Id;
using rfbench::device::Level;
using rfbench::device::Outcome;
using rfbench::device::Parameter;
using rfbench::device::parse_address;
using rfbench::device::Progress;
using rfbench::device::Result;
using rfbench::device::Schema;
using rfbench::device::Sink;
using rfbench::device::StopReason;
using rfbench::device::Stream;
using rfbench::device::StreamKind;
using rfbench::device::Type;
using rfbench::device::Value;
using rfbench::device::Values;
using rfbench::device::WriteReport;
using rfbench::device::WriteResult;

// Past the lowered watchdog spans of the event tests, inside their wait limit.
constexpr auto slow_run = std::chrono::milliseconds(1000);

struct Listing {
  std::string_view locator;
  std::string_view label;
  std::string_view serial;
};

constexpr std::array<Listing, 6> listings = {
    Listing{.locator = "plain", .label = "Event test plain", .serial = "55030"},
    Listing{.locator = "dirty", .label = "Event test dirty", .serial = "a/b c:d"},
    Listing{.locator = "dup1", .label = "Event test dup one", .serial = "x/y"},
    Listing{.locator = "dup2", .label = "Event test dup two", .serial = "x-y"},
    Listing{.locator = "blank", .label = "Event test blank", .serial = ""},
    Listing{.locator = "drop", .label = "Event test drop", .serial = "7"},
};

class TestDevice final : public Device {
public:
  struct Options {
    bool reports_sweep = false;
    bool disconnects = false;     // acquire reports the device gone
    bool signals = false;         // acquire delivers the measurement signals
    bool loses_replies = false;   // a write switches the output on and answers with a timeout
    bool iq_without_rate = false; // an IQ stream and no sample rate
  };

  explicit TestDevice(Options options) : options(options) {}

  [[nodiscard]] Schema schema() override {
    Schema schema;
    schema.device_label = "Event test device";
    Parameter broken;
    broken.id = "broken";
    broken.label = "Broken";
    broken.description = "A read and a write that name it fail with a device error.";
    broken.type = Type::real;
    broken.access = Access::read_write;
    schema.parameters.push_back(std::move(broken));
    if(options.loses_replies) {
      Parameter generator;
      generator.id = "generator.output";
      generator.label = "Output";
      generator.type = Type::boolean;
      generator.access = Access::read_write;
      schema.parameters.push_back(std::move(generator));
    }
    Action slow;
    slow.id = "slow";
    slow.label = "Slow";
    slow.description = "Runs a second without a heartbeat, past the watchdog's expected end.";
    slow.long_running = true;
    slow.cancellable = true;
    schema.actions.push_back(std::move(slow));
    Action fail;
    fail.id = "fail";
    fail.label = "Fail";
    fail.description = "Fails with a device error.";
    schema.actions.push_back(std::move(fail));
    if(options.iq_without_rate) {
      schema.streams.push_back(Stream{.id = "rx", .label = "rx", .kind = StreamKind::iq, .channels = {"rx[1]"}, .group = "", .source = {}});
    }
    if(options.signals) {
      Parameter rbw;
      rbw.id = "rbw";
      rbw.label = "RBW";
      rbw.type = Type::real;
      rbw.tag = "spectrum.rbw";
      rbw.shapes_data = true;
      if(preset_ran) {
        rbw.default_value = Value{5.0};
      }
      schema.parameters.push_back(std::move(rbw));
      Action preset;
      preset.id = "start_over";
      preset.label = "Preset";
      preset.tag = "device.preset";
      schema.actions.push_back(std::move(preset));
      for(char const *id : {"tones", "burst", "am", "reflection"}) {
        Id const channel = std::string_view{id} == "reflection" ? "s11" : "c"; // S11 is what reads as a reflection
        schema.streams.push_back(Stream{.id = id, .label = id, .kind = StreamKind::trace, .channels = {channel}, .group = "", .source = {}});
      }
    }
    return schema;
  }

  Result<Values> read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) override {
    for(Id const &id : ids) {
      if(id == "broken") {
        return std::unexpected(Error{.code = Code::device_error, .message = "the device refused the read", .id = "broken"});
      }
    }
    if(options.loses_replies) {
      return Values{{"generator.output", Value{output}}};
    }
    return Values{};
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    if(options.loses_replies) { // the device takes the change and its reply never comes
      output = true;
      return std::unexpected(Error{.code = Code::timeout, .message = "no reply", .id = "generator.output"});
    }
    for(auto const &change : changes) {
      if(change.first == "broken") {
        return std::unexpected(Error{.code = Code::device_error, .message = "the device refused the write", .id = "broken"});
      }
    }
    WriteReport report;
    for(auto const &change : changes) {
      report.results.push_back(WriteResult{.id = change.first, .outcome = Outcome::applied, .value = change.second, .message = ""});
      report.changed.push_back(change);
    }
    report.settings_sequence = ++sequence;
    return report;
  }

  Result<Values> run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) override {
    if(action == "start_over") {
      preset_ran = true;
      return Values{};
    }
    if(action == "fail") {
      return std::unexpected(Error{.code = Code::device_error, .message = "the action failed", .id = "fail"});
    }
    auto const end = std::chrono::steady_clock::now() + slow_run;
    while(std::chrono::steady_clock::now() < end && progress.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return Values{};
  }

  Result<void> acquire(Sink &sink) override {
    if(options.signals) {
      emit_signals(sink, sequence);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      return {};
    }
    if(options.disconnects) {
      return std::unexpected(Error{.code = Code::disconnected, .message = "the device went away", .id = ""});
    }
    if(!options.reports_sweep) {
      return {}; // the runner calls acquire again a second later
    }
    while(sink.stop_requested() == StopReason::none) {
      sink.report(0.5, "sweeping");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return {};
  }

private:
  /**
   * Signals whose measurement results are known: two tones with their IM3 products, two bursts in a zero span, a 50 % AM at 5 Hz
   * and a reflection of magnitude 0.5.
   */
  static void emit_signals(Sink &sink, std::uint64_t sequence) {
    constexpr std::size_t count = 101;
    auto const emit = [&sink, sequence](char const *stream, std::string const &unit, double stop, std::string const &x_unit, auto data) {
      Frame frame;
      frame.stream = stream;
      frame.settings_sequence = sequence;
      frame.x = Axis{.points = Grid{.start = 0, .stop = stop, .count = count}, .unit = x_unit};
      frame.channels.push_back(Channel{.id = std::string_view{stream} == "reflection" ? "s11" : "c", .unit = unit, .data = std::move(data)});
      frame.provenance = {{"rbw", Value{10.0}}};
      sink.frame(std::move(frame));
    };
    std::vector<float> tones(count, -100.0F);
    tones[20] = -50.0F;
    tones[30] = -10.0F;
    tones[40] = -20.0F;
    tones[50] = -60.0F;
    std::vector<float> burst(count, -80.0F);
    std::vector<float> modulated(count);
    for(std::size_t index = 0; index < count; ++index) {
      if((index >= 10 && index < 20) || (index >= 50 && index < 60)) {
        burst[index] = -10.0F;
      }
      double const time = static_cast<double>(index) / 100.0;
      modulated[index] = static_cast<float>(20.0 * std::log10(1.0 + (0.5 * std::sin(2.0 * std::numbers::pi * 5.0 * time))));
    }
    emit("tones", "dBm", 1000.0, "Hz", std::move(tones));
    emit("burst", "dBm", 1.0, "s", std::move(burst));
    emit("am", "dBm", 1.0, "s", std::move(modulated));
    emit("reflection", "", 1000.0, "Hz", std::vector<std::complex<float>>(count, {0.5F, 0.0F}));
  }

  Options options;
  bool output = false;
  std::uint64_t sequence = 1;
  bool preset_ran = false;
};

/**
 * A swept analyzer with an attenuator (31 dB) or a gain (0-60 dB). Its floor follows them. A tone of its own at 500 MHz reads 25 dB
 * above the floor whatever comes in; the input, when it has a signal, one at 1.2345 GHz: -60 dBm, or -110 dBFS plus the gain.
 */
class SearchDevice final : public Device {
public:
  struct Options {
    bool attenuator = true;
    bool signal = true;
    bool images = false;   // one at 2 GHz while they are not rejected, and a line at 0 Hz
    bool hot = false;      // overloads from a gain of 30 dB
    bool no_stop = false;  // until written, it does not say where the sweep ends
    bool reversed = false; // until written, it says start above stop
  };

  explicit SearchDevice(Options options) : options(options) {
    values = {{"sweep.start", Value{1e9}},
              {"sweep.stop", Value{2e9}},
              {"continuous", Value{false}},
              {"ref_level", Value{0.0}},
              {"window", Value{"rectangle"}}};
    if(options.attenuator) {
      values.insert(values.end(), {{"attenuation", Value{0.0}}, {"attenuation.auto", options.images ? Value{} : Value{true}}});
    } else {
      values.emplace_back("gain", Value{30.0});
    }
    if(options.images) {
      values.emplace_back("signal_id", Value{false});
    }
    if(options.no_stop) {
      told = {{"sweep.stop", Value{}}};
    } else if(options.reversed) {
      told = {{"sweep.start", Value{2e9}}, {"sweep.stop", Value{1e9}}};
    }
  }

  [[nodiscard]] Schema schema() override {
    Schema schema;
    schema.device_label = "Event test analyzer";
    auto const add = [&](char const *id, Type type, char const *unit, char const *tag, double max) {
      Parameter parameter;
      parameter.id = parameter.label = id;
      parameter.type = type;
      parameter.unit = unit;
      parameter.tag = tag;
      parameter.shapes_data = true;
      if(type == Type::real) {
        parameter.ranges = {{.min = 0, .max = max, .step = 0}};
      }
      schema.parameters.push_back(std::move(parameter));
    };
    add("sweep.start", Type::real, "Hz", "spectrum.start", 3e9);
    add("sweep.stop", Type::real, "Hz", "spectrum.stop", 3e9);
    add("continuous", Type::boolean, "", "spectrum.continuous", 0);
    add("ref_level", Type::real, options.attenuator ? "dBm" : "dBFS", "spectrum.ref_level", 30);
    schema.parameters.back().ranges = {{.min = -200, .max = 30, .step = 0}};
    schema.parameters.back().shapes_data = options.attenuator;
    if(options.attenuator) {
      add("attenuation", Type::real, "dB", "spectrum.attenuation", 31);
      add("attenuation.auto", Type::boolean, "", "", 0);
      schema.parameters.back().auto_of = "attenuation";
      add("least_attenuation", Type::real, "dB", "", 31);
      schema.parameters.back().access = Access::read;
    } else {
      add("gain", Type::real, "dB", "iq.gain", 60);
    }
    add("window", Type::choice, "", "spectrum.window", 0);
    for(char const *id : {"rectangle", "flat_top"}) {
      schema.parameters.back().choices.push_back(rfbench::device::Choice{.id = id, .label = id, .tag_value = id});
    }
    if(options.images) {
      add("signal_id", Type::boolean, "", "spectrum.image_rejection", 0);
    }
    schema.streams.push_back(Stream{.id = "spectrum", .label = "", .kind = StreamKind::trace, .channels = {"trace[1]"}, .group = "", .source = {}});
    return schema;
  }

  Result<Values> read([[maybe_unused]] std::span<Id const> ids, [[maybe_unused]] Progress &progress) override {
    Values out = values;
    for(auto const &[id, value] : told) {
      std::ranges::find(out, id, &std::pair<Id, Value>::first)->second = value;
    }
    if(options.attenuator) {
      out.emplace_back("least_attenuation", Value{least_attenuation});
    }
    return out;
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    WriteReport report;
    for(auto const &[id, value] : changes) {
      std::ranges::find(values, id, &std::pair<Id, Value>::first)->second = value;
      std::erase_if(told, [&](auto const &one) { return one.first == id; });
      report.results.push_back(WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""});
      report.changed.emplace_back(id, value);
      if(id == "attenuation") {
        least_attenuation = std::min(least_attenuation, number("attenuation"));
      }
    }
    report.settings_sequence = ++sequence;
    return report;
  }

  Result<Values> run([[maybe_unused]] Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) override {
    return Values{};
  }

  Result<void> acquire(Sink &sink) override {
    while(sink.stop_requested() == StopReason::none) {
      sweep(sink);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return {};
  }

private:
  void sweep(Sink &sink) const {
    constexpr std::uint32_t count = 1001;
    double const start = number("sweep.start");
    double const step = (number("sweep.stop") - start) / (count - 1);
    double const set = options.attenuator ? number("attenuation") : number("gain");
    double const floor = options.attenuator ? set - 95 : -120 + (set / 2);
    std::vector<float> levels(count);
    auto const put = [&](double frequency, double level) {
      auto const point = static_cast<std::ptrdiff_t>(std::lround((frequency - start) / step));
      if(point >= 0 && point < std::ssize(levels)) {
        levels[static_cast<std::size_t>(point)] = static_cast<float>(level);
      }
    };
    for(std::size_t point = 0; point < levels.size(); ++point) {
      levels[point] = static_cast<float>(floor + static_cast<double>(point % 7));
    }
    if(options.images) {
      put(0, -20);
      put(start, number("sweep.stop") - start < 2e9 ? -30 : -200); // higher than the signal, at the edge of a narrow window
      if(!std::get<bool>(std::ranges::find(values, Id{"signal_id"}, &std::pair<Id, Value>::first)->second)) {
        put(2e9, -40);
      }
    }
    put(500e6, options.attenuator ? floor + 25 : -80);
    if(options.signal) {
      put(1.2345e9, std::max(floor, options.attenuator ? -60 : -110 + set));
    }
    Frame frame;
    frame.stream = "spectrum";
    frame.overload = options.hot && set >= 30;
    frame.settings_sequence = sequence;
    frame.x = Axis{.points = Grid{.start = start, .stop = start + (step * (count - 1)), .count = count}, .unit = "Hz"};
    frame.channels.push_back(Channel{.id = "trace[1]", .unit = options.attenuator ? "dBm" : "dBFS", .data = std::move(levels)});
    sink.frame(std::move(frame));
  }

  [[nodiscard]] double number(char const *id) const { return std::get<double>(std::ranges::find(values, id, &std::pair<Id, Value>::first)->second); }

  Options options;
  Values values;
  Values told; // read instead of `values`
  double least_attenuation = 31;
  std::uint64_t sequence = 1;
};

/** A generator that has whole MHz only. */
class CoarseGenerator final : public Device {
public:
  [[nodiscard]] Schema schema() override {
    Schema schema;
    schema.device_label = "Event test generator";
    for(auto const &[id, type, unit] : {std::tuple{"generator.frequency", Type::real, "Hz"}, std::tuple{"generator.level", Type::real, "dBm"},
                                        std::tuple{"generator.output", Type::boolean, ""}}) {
      Parameter parameter;
      parameter.id = parameter.label = parameter.tag = id;
      parameter.type = type;
      parameter.unit = unit;
      parameter.access = Access::read_write;
      schema.parameters.push_back(std::move(parameter));
    }
    return schema;
  }

  Result<Values> read([[maybe_unused]] std::span<Id const> ids, [[maybe_unused]] Progress &progress) override { return values; }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    WriteReport report;
    for(auto const &[id, value] : changes) {
      auto &held = std::ranges::find(values, id, &std::pair<Id, Value>::first)->second;
      held = id == "generator.frequency" ? Value{std::round(std::get<double>(value) / 1e6) * 1e6} : value;
      report.results.push_back(WriteResult{.id = id, .outcome = held == value ? Outcome::applied : Outcome::coerced, .value = held, .message = ""});
      report.changed.emplace_back(id, held);
    }
    report.settings_sequence = ++sequence;
    return report;
  }

  Result<Values> run([[maybe_unused]] Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) override {
    return Values{};
  }

  Result<void> acquire([[maybe_unused]] Sink &sink) override { return {}; }

private:
  Values values{{"generator.frequency", Value{1e8}}, {"generator.level", Value{-30.0}}, {"generator.output", Value{false}}};
  std::uint64_t sequence = 1;
};

Result<bool> option_flag(std::string const &key, std::string_view value) {
  if(value == "0") {
    return false;
  }
  if(value == "1") {
    return true;
  }
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "evtest: " + key + " must be 0 or 1", .id = ""});
}

class TestDriver final : public Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "evtest"; }

  [[nodiscard]] std::vector<Found> discover(DiscoveryContext const &context) override {
    std::vector<Found> found;
    for(auto const &listing : listings) {
      std::string const address = std::string{"evtest:"} + std::string{listing.locator};
      bool const in_use = std::ranges::any_of(context.open, [&](std::string const &open) { return open == address; });
      found.push_back(Found{.address = address, .label = std::string{listing.label}, .serial = std::string{listing.serial}, .in_use = in_use});
    }
    return found;
  }

  /**
   * The options `opening`, `log` and `progress` (0 or 1) switch the events it raises, `throw` makes the open throw, and the locator
   * `drop` makes acquire report the device gone.
   */
  [[nodiscard]] Result<std::unique_ptr<Device>> open(std::string_view address, Host &host, Progress &progress) override {
    auto const parsed = parse_address(address);
    if(!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    bool opening = false;
    bool logging = false;
    bool reports_sweep = false;
    for(auto const &[key, value] : parsed->options) {
      if(key == "throw") { // 1: an exception with a text, 2: one without, 3: with bytes that are no text
        if(value == "3") {
          throw std::runtime_error("the reply is 'x\xBC\x08'");
        }
        if(value == "1") {
          throw std::runtime_error("the plugin lost its library");
        }
        throw 2; // NOLINT(hicpp-exception-baseclass): what a plugin may do
      }
      bool *target = nullptr;
      if(key == "opening") {
        target = &opening;
      } else if(key == "log") {
        target = &logging;
      } else if(key == "progress") {
        target = &reports_sweep;
      }
      if(target == nullptr) {
        return std::unexpected(Error{.code = Code::invalid_argument, .message = "evtest: unknown option " + key, .id = ""});
      }
      auto const flag = option_flag(key, value);
      if(!flag.has_value()) {
        return std::unexpected(flag.error());
      }
      *target = *flag;
    }
    if(opening) {
      progress.report(0.25, "opening");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      progress.report(0.75, "almost open");
    }
    if(logging) {
      host.log(Level::trace, "the traffic stays in the server log");
      host.log(Level::warning, "the device warns while it opens");
    }
    if(parsed->locator == "generator") {
      return std::make_unique<CoarseGenerator>();
    }
    if(parsed->locator.starts_with("search")) { // search, search-gain, search-empty, search-gain-empty
      return std::make_unique<SearchDevice>(SearchDevice::Options{.attenuator = !parsed->locator.contains("gain"),
                                                                  .signal = !parsed->locator.contains("empty"),
                                                                  .images = parsed->locator.contains("images"),
                                                                  .hot = parsed->locator.contains("hot"),
                                                                  .no_stop = parsed->locator.contains("nostop"),
                                                                  .reversed = parsed->locator.contains("reversed")});
    }
    return std::make_unique<TestDevice>(TestDevice::Options{.reports_sweep = reports_sweep,
                                                            .disconnects = parsed->locator == "drop",
                                                            .signals = parsed->locator == "signals",
                                                            .loses_replies = parsed->locator == "lost",
                                                            .iq_without_rate = parsed->locator == "no_rate"});
  }
};

} // namespace

RFBENCH_PLUGIN(TestDriver)
