// read, write and run (librevna.md §2c, device model §4.2).

#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// The order the entries of a write are applied in, after the mode, the S-parameter set and the window (§2c).
constexpr std::array<std::string_view, 12> entry_order{"sweep.points",    "rbw",          "if_bandwidth", "detector",         "dft_window",
                                                       "trace[1].mode",   "trace[1].average_count", "generator.frequency", "generator.level",
                                                       "generator.offset", "generator.port", "generator.output"};

bool is_window_id(Id const &id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span"; }

bool is_integer_valued(double value) { return std::isfinite(value) && std::floor(value) == value; }

bool same_value(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  if (auto const *text = std::get_if<std::string>(&left); text != nullptr) {
    return *text == std::get<std::string>(right);
  }
  if (auto const *flag = std::get_if<bool>(&left); flag != nullptr) {
    return *flag == std::get<bool>(right);
  }
  if (auto const *integer = std::get_if<std::int64_t>(&left); integer != nullptr) {
    return *integer == std::get<std::int64_t>(right);
  }
  if (auto const *number = std::get_if<double>(&left); number != nullptr) {
    return *number == std::get<double>(right);
  }
  return true;
}

// The tolerance of a read-back comparison (§2c).
constexpr double absolute_tolerance = 1e-6;
constexpr double relative_tolerance = 1e-9;
bool close_enough(double wanted, double held) { return std::abs(wanted - held) <= absolute_tolerance + (relative_tolerance * std::abs(wanted)); }

std::string describe_mode(Mode mode) {
  std::string text{mode_id(mode)};
  std::ranges::replace(text, '_', ' ');
  return text;
}

} // namespace

struct LibreVnaDevice::WriteState {
  Values changes;
  Values before;            // the values before the write
  Values provenance_before; // the shapes_data values before the write
  std::vector<WriteResult> results;
  std::vector<bool> valid;  // the entry passed the checks and awaits its command
  std::vector<bool> final;  // the entry's result is set (rejected or applied)
  WindowPlan window;
  bool settings_sent = false;
  bool shaping_sent = false;
  bool schema_changed = false;

  [[nodiscard]] std::optional<std::size_t> find(std::string_view id) const {
    for (auto const &[index, change] : enumerate(changes)) {
      if (change.first == id && valid.at(static_cast<std::size_t>(index)) && !final.at(static_cast<std::size_t>(index))) {
        return static_cast<std::size_t>(index);
      }
    }
    return std::nullopt;
  }
  void reject(std::size_t index, std::string reason) {
    results.at(index).outcome = Outcome::rejected;
    results.at(index).message = changes.at(index).first + ": " + std::move(reason);
    final.at(index) = true;
  }
};

std::optional<std::string> LibreVnaDevice::reject_reason(Id const &id, Value const &value, Mode target, Schema const &target_schema) const {
  auto const found = std::ranges::find(target_schema.parameters, id, &Parameter::id);
  if (found == target_schema.parameters.end()) {
    if (known_in_any_mode(id)) {
      return "the LibreVNA is in the " + describe_mode(target) + " mode";
    }
    return "unknown parameter";
  }
  if (found->access == Access::read) {
    return "read-only";
  }
  switch (found->type) {
  case Type::boolean:
    return std::holds_alternative<bool>(value) ? std::nullopt : std::optional<std::string>{"a boolean is required"};
  case Type::integer: {
    auto const number = number_of(value);
    bool const ok = number.has_value() && is_integer_valued(number.value()) && !std::holds_alternative<double>(value);
    return ok ? std::nullopt : std::optional<std::string>{"an integer is required"};
  }
  case Type::real: {
    auto const number = number_of(value);
    return number.has_value() && std::isfinite(number.value()) ? std::nullopt : std::optional<std::string>{"a finite number is required"};
  }
  case Type::choice: {
    auto const *text = std::get_if<std::string>(&value);
    bool const known = text != nullptr && std::ranges::contains(found->choices, *text, &Choice::id);
    bool const selectable = id != "s_parameters.select" || (known && *text != "other");
    return known && selectable ? std::nullopt : std::optional<std::string>{"not one of the choices"};
  }
  default:
    return "cannot be written";
  }
}

Result<std::optional<std::string>> LibreVnaDevice::read_live(std::vector<Id> const &wanted) {
  auto const asks = [&](std::string_view id) { return std::ranges::contains(wanted, id); };
  std::optional<std::string> reported_mode;
  if (asks("mode")) {
    auto const reply = ask("DEV:MODE?");
    if (!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    auto const active = mode_from_command(trim(reply.value()));
    reported_mode = active.has_value() ? std::string{mode_id(active.value())} : std::string{};
  }
  if (asks("sweeping") && mode != Mode::gen) {
    auto const running = ask_bool(std::string{mode_prefix(mode)} + ":ACQ:RUN?");
    if (!running.has_value()) {
      return std::unexpected{running.error()};
    }
    sweeping = running.value();
  }
  for (auto const &[id, query, flag] : {std::tuple{"status.pll_unlocked", "DEV:STA:UNLO?", &pll_unlocked}, std::tuple{"status.level_error", "DEV:STA:UNLEV?", &level_error},
                                       std::tuple{"status.adc_overload", "DEV:STA:ADCOVER?", &adc_overload}}) {
    if (asks(id)) {
      auto const value = ask_bool(query);
      if (!value.has_value()) {
        return std::unexpected{value.error()};
      }
      *flag = value.value();
    }
  }
  return reported_mode;
}

Result<Values> LibreVnaDevice::read(std::span<Id const> ids, Progress &progress) {
  Current const guard{*this, &progress};
  std::vector<Id> wanted{ids.begin(), ids.end()};
  bool const everything = wanted.empty();
  if (everything) {
    for (Parameter const &parameter : current_schema.parameters) {
      if (parameter.access != Access::write) {
        wanted.push_back(parameter.id);
      }
    }
  }
  for (Id const &id : wanted) {
    if (!std::ranges::contains(current_schema.parameters, id, &Parameter::id)) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown parameter " + id, .id = id}};
    }
  }
  auto const asks = [&](std::string_view id) { return std::ranges::contains(wanted, id); };
  auto const reported_mode = read_live(wanted);
  if (!reported_mode.has_value()) {
    return std::unexpected{reported_mode.error()};
  }
  bool const needs_settings = std::ranges::any_of(wanted, [](Id const &id) {
    return id != "mode" && id != "sweeping" && id != "firmware" && id != "hardware" && id != "continuous" && !id.starts_with("status.") &&
           id != "s_parameters.select";
  });
  if (needs_settings) {
    if (auto const read_done = read_settings(); !read_done.has_value()) {
      return std::unexpected{read_done.error()};
    }
  }
  if (everything || asks("s_parameters.select")) {
    if (mode != Mode::gen) {
      auto const before = channels();
      if (auto const read_done = read_traces(mode); !read_done.has_value()) {
        return std::unexpected{read_done.error()};
      }
      traces_changed = traces_changed || before != channels();
    }
  }
  Values values;
  for (Id const &id : wanted) {
    values.emplace_back(id, id == "mode" && reported_mode.value().has_value() ? Value{reported_mode.value().value()} : value_of(id));
  }
  return values;
}

Result<void> LibreVnaDevice::drop_pending() {
  if (!pending.has_value() && !sweeping) {
    return {};
  }
  return stop_sweep();
}

Result<void> LibreVnaDevice::apply_mode(WriteState &state) {
  auto const index = state.find("mode");
  if (!index.has_value()) {
    return {};
  }
  auto const target = mode_from_id(std::get<std::string>(state.changes.at(index.value()).second));
  state.final.at(index.value()) = true;
  state.results.at(index.value()).outcome = Outcome::applied;
  if (!target.has_value() || target.value() == mode) {
    return {};
  }
  if (auto const done = check("DEV:MODE " + std::string{mode_command(target.value())}); !done.has_value()) {
    if (done.error().code != Code::device_error) {
      return done;
    }
    state.reject(index.value(), done.error().message);
    for (auto const &[other, change] : enumerate(state.changes)) {
      if (!state.final.at(static_cast<std::size_t>(other))) {
        state.reject(static_cast<std::size_t>(other), "the mode switch failed");
      }
    }
    return {};
  }
  pending.reset();
  sweeping = false;
  state.schema_changed = true;
  state.shaping_sent = true;
  if (target.value() != Mode::gen) { // every mode of the GUI starts running when it is entered
    if (auto const done = check(std::string{mode_prefix(target.value())} + ":ACQ:STOP"); !done.has_value()) {
      return done;
    }
  }
  return read_mode_state(target.value());
}

Result<void> LibreVnaDevice::apply_sparameters(WriteState &state) {
  auto const index = state.find("s_parameters.select");
  if (!index.has_value()) {
    return {};
  }
  state.final.at(index.value()) = true;
  bool const full = std::get<std::string>(state.changes.at(index.value()).second) == "full";
  auto const before = sparameter_set();
  if (auto const done = set_sparameters(full); !done.has_value()) {
    return done;
  }
  state.results.at(index.value()).outcome = Outcome::applied;
  if (sparameter_set() != before) {
    state.schema_changed = true;
    state.shaping_sent = true;
  }
  return {};
}

Result<void> LibreVnaDevice::apply_window(WriteState &state) {
  if (state.window.indices.empty()) {
    return {};
  }
  std::string const prefix{mode_prefix(mode)};
  if (state.window.rejected) {
    for (std::size_t const index : state.window.indices) {
      state.reject(index, "a negative span leaves no edge to keep");
    }
    return {};
  }
  for (std::string const &command : {prefix + ":FREQ:START " + format_integer(state.window.start_hz), prefix + ":FREQ:STOP " + format_integer(state.window.stop_hz)}) {
    if (auto const done = check(command); !done.has_value()) {
      if (done.error().code != Code::device_error) {
        return done;
      }
      for (std::size_t const index : state.window.indices) {
        state.reject(index, done.error().message);
      }
      return {};
    }
  }
  state.settings_sent = true;
  state.shaping_sent = true;
  return {};
}

Result<void> LibreVnaDevice::apply_command(WriteState &state, std::size_t index, std::string const &command) {
  if (!command.empty()) {
    if (auto const done = check(command); !done.has_value()) {
      if (done.error().code != Code::device_error) {
        return done;
      }
      state.reject(index, done.error().message);
      return {};
    }
    state.settings_sent = true;
    state.shaping_sent = true;
  }
  return {};
}

std::string LibreVnaDevice::entry_command(std::string_view id, Value const &value) {
  std::string const prefix{mode_prefix(mode)};
  double const number = number_of(value).value_or(0);
  double const level = std::clamp(number, limits.min_power_dbm, max_level_dbm());
  if (id == "sweep.points") {
    return mode == Mode::vna ? "VNA:ACQ:POINTS " + format_integer(number) : std::string{};
  }
  if (id == "rbw") {
    return "SA:ACQ:RBW " + format_integer(number);
  }
  if (id == "if_bandwidth") {
    return "VNA:ACQ:IFBW " + format_integer(number);
  }
  if (id == "detector") {
    return "SA:ACQ:DET " + std::string{option_by_id(detectors, std::get<std::string>(value))->word};
  }
  if (id == "dft_window") {
    return "SA:ACQ:WIND " + std::string{option_by_id(dft_windows, std::get<std::string>(value))->word};
  }
  if (id == "trace[1].mode") {
    return "SA:TRAC:TYPE " + trace_of("PORT1").value_or("") + " " + std::string{option_by_id(trace_modes, std::get<std::string>(value))->word};
  }
  if (id == "trace[1].average_count") {
    return prefix + ":ACQ:AVG " + format_integer(number);
  }
  if (id == "generator.frequency") {
    return "GEN:FREQ " + format_integer(number);
  }
  if (id == "generator.level") {
    std::string command = "GEN:LVL ";
    if (mode == Mode::vna) {
      command = "VNA:STIM:LVL ";
    } else if (mode == Mode::sa) {
      command = "SA:TRACK:LVL ";
    }
    return command + format_general(level);
  }
  if (id == "generator.offset") {
    return "SA:TRACK:OFF " + format_integer(number);
  }
  if (id == "generator.port") {
    std::int64_t const port = std::get<std::string>(value) == "port2" ? 2 : 1;
    if (mode == Mode::gen && !settings.generator_output) {
      settings.generator_port = port; // the GUI keeps no port while the output is off
      return {};
    }
    return std::string{mode == Mode::sa ? "SA:TRACK:PORT " : "GEN:PORT "} + std::to_string(port);
  }
  bool const enabled = std::get<bool>(value); // generator.output
  if (mode == Mode::sa) {
    return std::string{"SA:TRACK:EN "} + (enabled ? "TRUE" : "FALSE");
  }
  return "GEN:PORT " + std::to_string(enabled ? settings.generator_port : 0);
}

Result<void> LibreVnaDevice::apply_entries(WriteState &state) {
  for (std::string_view const id : entry_order) {
    auto const found = state.find(id);
    if (!found.has_value()) {
      continue;
    }
    std::string const command = entry_command(id, state.changes.at(found.value()).second);
    if (auto const done = apply_command(state, found.value(), command); !done.has_value()) {
      return done;
    }
  }
  return {};
}

void LibreVnaDevice::conclude(WriteState &state) {
  for (auto const &[position, change] : enumerate(state.changes)) {
    auto const index = static_cast<std::size_t>(position);
    auto const &[id, wanted] = change;
    WriteResult &result = state.results.at(index);
    if (state.final.at(index) && result.outcome == Outcome::rejected) {
      continue;
    }
    result.value = value_of(id);
    result.outcome = Outcome::applied;
    result.message.clear();
    if (id == "continuous") {
      continue;
    }
    bool matches = same_value(wanted, result.value);
    auto const asked = number_of(wanted);
    auto const held = number_of(result.value);
    if (asked.has_value() && held.has_value()) {
      matches = close_enough(asked.value(), held.value());
    }
    if (is_window_id(id) && state.window.collapsed) {
      matches = false;
    }
    if (!matches) {
      result.outcome = Outcome::coerced;
      result.message = id + ": the LibreVNA holds a different value";
    }
  }
}

bool LibreVnaDevice::validate_entries(WriteState &state) {
  Mode target = mode;
  for (auto const &[id, value] : state.changes) {
    if (id == "mode" && !reject_reason(id, value, mode, current_schema).has_value()) {
      target = mode_from_id(std::get<std::string>(value)).value_or(mode);
    }
  }
  Schema const target_schema = target == mode ? current_schema : build_schema(target);
  bool shaping = false;
  for (auto const &[position, change] : enumerate(state.changes)) {
    auto const index = static_cast<std::size_t>(position);
    auto const &[id, value] = change;
    auto reason = reject_reason(id, value, id == "mode" ? mode : target, id == "mode" ? current_schema : target_schema);
    if (!reason.has_value() && id == "sweep.points" && target == Mode::sa && number_of(value).value_or(0) != static_cast<double>(analyzer_points)) {
      reason = "the analyzer delivers " + std::to_string(analyzer_points) + " points";
    }
    if (reason.has_value()) {
      state.reject(index, reason.value());
    } else {
      state.valid.at(index) = true;
      shaping = shaping || id != "continuous";
    }
  }
  return shaping;
}

WriteReport LibreVnaDevice::report_of(WriteState &state) {
  Values const &before = state.before;
  Values const &provenance_before = state.provenance_before;
  WriteReport report;
  report.results = std::move(state.results);
  for (auto const &[id, value] : snapshot()) {
    auto const held = std::ranges::find(before, id, &Values::value_type::first);
    if (held == before.end() || !same_value(held->second, value)) {
      report.changed.emplace_back(id, value);
    }
  }
  auto const provenance_after = provenance_now();
  bool const moved = provenance_after.size() != provenance_before.size() ||
                     !std::ranges::equal(provenance_after, provenance_before, [](auto const &left, auto const &right) {
                       return left.first == right.first && same_value(left.second, right.second);
                     });
  if (state.shaping_sent || moved) {
    ++settings_sequence;
  }
  report.settings_sequence = settings_sequence;
  report.schema_changed = state.schema_changed;
  return report;
}

Result<WriteReport> LibreVnaDevice::write(Values const &changes, Progress &progress) {
  Current const guard{*this, &progress};
  WriteState state{.changes = changes, .before = snapshot(), .provenance_before = provenance_now(), .results = {}, .valid = std::vector<bool>(changes.size(), false), .final = std::vector<bool>(changes.size(), false),
                   .window = {}};
  for (auto const &[id, value] : changes) {
    state.results.push_back(WriteResult{.id = id, .outcome = Outcome::rejected, .value = value_of(id), .message = ""});
  }
  bool const shaping = validate_entries(state);
  if (shaping) {
    if (auto const done = drop_pending(); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  if (auto const done = apply_mode(state); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  state.window = plan_window(changes, state.valid, HzRange{.low_hz = settings.start_hz, .high_hz = settings.stop_hz},
                                  HzRange{.low_hz = limits.min_frequency_hz, .high_hz = limits.max_frequency_hz});
  for (auto const &step : {&LibreVnaDevice::apply_sparameters, &LibreVnaDevice::apply_window}) {
    if (auto const done = (this->*step)(state); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  if (auto const done = apply_entries(state); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  if (auto const index = state.find("continuous"); index.has_value()) {
    continuous = std::get<bool>(changes.at(index.value()).second);
  }
  if (state.settings_sent) {
    if (auto const done = read_settings(); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  conclude(state);
  if (state.schema_changed) {
    current_schema = build_schema(mode);
  }
  return report_of(state);
}

Result<Values> LibreVnaDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  Current const guard{*this, &progress};
  if (action != "single_sweep" || mode == Mode::gen) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown action " + action, .id = action}};
  }
  armed = true;
  return Values{};
}

} // namespace rfbench::plugins::librevna
