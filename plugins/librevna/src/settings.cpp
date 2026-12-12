// What the plugin reads from the GUI about a mode: its trace table, its settings and the device status (librevna.md §2b step 8, §2c).

#include "librevna_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::array<std::string_view, 4> sparameters{"S11", "S21", "S12", "S22"};
constexpr std::string_view analyzer_parameter = "PORT1";

Error unsupported(std::string message) { return Error{.code = Code::unsupported, .message = "librevna: " + std::move(message), .id = ""}; }

// The id the schema gives a choice read from the GUI, or an error naming what the GUI said.
Result<std::string> option_id(std::span<Option const> options, std::string const &reply, std::string_view what) {
  Option const *option = option_by_word(options, reply);
  if (option == nullptr) {
    return std::unexpected{device_error("the GUI reports the " + std::string{what} + " '" + reply + "', which this plugin does not know")};
  }
  return std::string{option->id};
}

} // namespace

std::optional<std::string> LibreVnaDevice::trace_of(std::string_view parameter) const {
  auto const found = std::ranges::find(traces, parameter, &Trace::parameter);
  if (found == traces.end()) {
    return std::nullopt;
  }
  return found->name;
}

std::vector<std::pair<std::string, std::string>> LibreVnaDevice::channels() const {
  std::vector<std::pair<std::string, std::string>> found;
  for (std::string_view const parameter : sparameters) {
    if (auto const trace = trace_of(parameter); trace.has_value()) {
      found.emplace_back(lower(parameter), trace.value());
    }
  }
  if (auto const trace = trace_of(analyzer_parameter); trace.has_value()) {
    found.emplace_back("trace[1]", trace.value());
  }
  return found;
}

Result<void> LibreVnaDevice::read_traces(Mode target) {
  std::string const prefix{mode_prefix(target)};
  auto const list = ask(prefix + ":TRAC:LIST?");
  if (!list.has_value()) {
    return std::unexpected{list.error()};
  }
  traces.clear();
  for (std::string const &name : split_list(list.value())) {
    auto const parameter = ask(std::format("{}:TRAC:PARAM? {}", prefix, name));
    if (!parameter.has_value()) {
      return std::unexpected{parameter.error()};
    }
    traces.push_back(Trace{.name = name, .parameter = upper(trim(parameter.value()))});
  }
  std::string_view const needed = target == Mode::vna ? "S11" : analyzer_parameter;
  if (!trace_of(needed).has_value()) {
    return std::unexpected{unsupported("the GUI has no " + std::string{needed} + " trace")};
  }
  return {};
}

Result<void> LibreVnaDevice::read_settings() {
  if (mode == Mode::vna) {
    auto const numbers = ask_numbers({"VNA:FREQ:START?", "VNA:FREQ:STOP?", "VNA:ACQ:POINTS?", "VNA:ACQ:IFBW?", "VNA:ACQ:AVG?", "VNA:STIM:LVL?"});
    if (!numbers.has_value()) {
      return std::unexpected{numbers.error()};
    }
    auto const calibration = ask("VNA:CAL:ACTIVE?");
    if (!calibration.has_value()) {
      return std::unexpected{calibration.error()};
    }
    auto const &read = numbers.value();
    constexpr std::size_t start_at = 0;
    constexpr std::size_t stop_at = 1;
    constexpr std::size_t points_at = 2;
    constexpr std::size_t bandwidth_at = 3;
    constexpr std::size_t average_at = 4;
    constexpr std::size_t level_at = 5;
    settings.start_hz = read.at(start_at);
    settings.stop_hz = read.at(stop_at);
    settings.points = std::llround(read.at(points_at));
    settings.bandwidth_hz = read.at(bandwidth_at);
    settings.average_count = std::llround(read.at(average_at));
    settings.level_dbm = read.at(level_at);
    settings.calibration = std::string{trim(calibration.value())};
    return {};
  }
  if (mode == Mode::gen) {
    auto const numbers = ask_numbers({"GEN:FREQ?", "GEN:LVL?", "GEN:PORT?"});
    if (!numbers.has_value()) {
      return std::unexpected{numbers.error()};
    }
    settings.generator_frequency_hz = numbers.value().at(0);
    settings.level_dbm = numbers.value().at(1);
    auto const port = std::llround(numbers.value().at(2));
    settings.generator_output = port != 0;
    settings.generator_port = port == 0 ? settings.generator_port : port;
    return {};
  }
  auto const first = ask_numbers({"SA:FREQ:START?", "SA:FREQ:STOP?", "SA:ACQ:RBW?"});
  auto const window = ask("SA:ACQ:WIND?");
  auto const detector = ask("SA:ACQ:DET?");
  auto const average = ask_numbers({"SA:ACQ:AVG?"});
  auto const trace_name = trace_of(analyzer_parameter);
  auto const trace_mode = ask("SA:TRAC:TYPE? " + trace_name.value_or(""));
  auto const output = ask_bool("SA:TRACK:EN?");
  auto const tracking = ask_numbers({"SA:TRACK:LVL?", "SA:TRACK:OFF?", "SA:TRACK:PORT?"});
  for (Error const *error : {first.has_value() ? nullptr : &first.error(), window.has_value() ? nullptr : &window.error(),
                             detector.has_value() ? nullptr : &detector.error(), average.has_value() ? nullptr : &average.error(),
                             trace_mode.has_value() ? nullptr : &trace_mode.error(), output.has_value() ? nullptr : &output.error(),
                             tracking.has_value() ? nullptr : &tracking.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  auto const window_id = option_id(dft_windows, window.value(), "DFT window");
  auto const detector_id = option_id(detectors, detector.value(), "detector");
  auto const trace_mode_id = option_id(trace_modes, trace_mode.value(), "trace type");
  for (auto const *id : {&window_id, &detector_id, &trace_mode_id}) {
    if (!id->has_value()) {
      return std::unexpected{id->error()};
    }
  }
  settings.start_hz = first.value().at(0);
  settings.stop_hz = first.value().at(1);
  settings.bandwidth_hz = first.value().at(2);
  settings.dft_window = window_id.value();
  settings.detector = detector_id.value();
  settings.average_count = std::llround(average.value().at(0));
  settings.trace_mode = trace_mode_id.value();
  settings.generator_output = output.value();
  settings.level_dbm = tracking.value().at(0);
  settings.generator_offset_hz = tracking.value().at(1);
  settings.generator_port = std::llround(tracking.value().at(2));
  return {};
}

Result<void> LibreVnaDevice::read_mode_state(Mode target) {
  mode = target;
  traces.clear();
  if (target != Mode::gen) {
    if (auto const read = read_traces(target); !read.has_value()) {
      return read;
    }
  }
  if (auto const read = read_settings(); !read.has_value()) {
    return read;
  }
  current_schema = build_schema(mode);
  return {};
}

Result<void> LibreVnaDevice::read_status() {
  auto const unlocked = ask_bool("DEV:STA:UNLO?");
  auto const level = ask_bool("DEV:STA:UNLEV?");
  auto const overload = ask_bool("DEV:STA:ADCOVER?");
  for (auto const *flag : {&unlocked, &level, &overload}) {
    if (!flag->has_value()) {
      return std::unexpected{flag->error()};
    }
  }
  pll_unlocked = unlocked.value();
  level_error = level.value();
  adc_overload = overload.value();
  return {};
}

Result<void> LibreVnaDevice::set_sparameters(bool full) {
  for (std::string_view const parameter : sparameters) {
    bool const wanted = full || parameter == "S11" || parameter == "S21";
    auto const trace = trace_of(parameter);
    if (trace.has_value() && !wanted) {
      if (auto const deleted = check("VNA:TRAC:DEL " + trace.value()); !deleted.has_value()) {
        return deleted;
      }
      std::erase_if(traces, [&](Trace const &entry) { return entry.parameter == parameter; });
    } else if (!trace.has_value() && wanted) {
      std::string const name{parameter};
      if (auto const created = check("VNA:TRAC:NEW " + name); !created.has_value()) {
        return created;
      }
      if (auto const assigned = check(std::format("VNA:TRAC:PARAM {} {}", name, name)); !assigned.has_value()) {
        return assigned;
      }
      traces.push_back(Trace{.name = name, .parameter = name});
    }
  }
  current_schema = build_schema(mode);
  return {};
}

} // namespace rfbench::plugins::librevna
