// The write and the action of the tinySA device: the entries with their coercion, clamping and read-back, the report's
// changed values, and the single_sweep action.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

// The word-taking settings' allowed values: the firmware's ladders; the device silently takes more.
constexpr std::array<std::string_view, 9> gain_steps = {"auto", "0", "1", "2", "3", "4", "5", "6", "7"};
constexpr std::array<std::string_view, 3> on_off_auto = {"off", "on", "auto"};
constexpr std::array<std::string_view, 3> trigger_modes = {"auto", "normal", "single"};

// Value equality: the variant has no operator== because Table has none, so the alternatives are compared here.
bool value_equals(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &lhs) -> bool {
        using T = std::decay_t<decltype(lhs)>;
        if constexpr (std::is_same_v<T, Table>) {
          auto const &rhs = std::get<Table>(right);
          return lhs.columns == rhs.columns && lhs.rows == rhs.rows; // Scalar compares itself
        } else {
          return lhs == std::get<T>(right);
        }
      },
      left);
}

} // namespace

// Sends one command of a write and records the answer: true when the device answered, false when it answered `?` (its
// message lands in the entry's result), an error when the call itself could not go on.
Result<bool> TinySaDevice::send_command(std::string const &command, std::size_t index, WriteState &state) {
  auto const body = ask(command, state.progress);
  if (body.has_value()) {
    if (!body->starts_with("usage:")) {
      return true;
    }
    state.results[index].message = "tinysa: the device does not take '" + command + "'"; // it printed its usage
    return false;
  }
  if (body.error().code == Code::device_error) {
    state.results[index].message = body.error().message; // the device answered `?`: this entry is rejected
    return false;
  }
  return std::unexpected(body.error()); // the call itself cannot go on
}

// Reads back what the changes can affect; the device's answer is the value.
Result<void> TinySaDevice::read_back_entries(WriteState &state, bool window_applied, Progress &progress) {
  if (window_applied) {
    // The window lets the device recompute the auto RBW from the span and the sweep time from the span and RBW: both
    // read back once per write, whether or not the batch carried their own entry.
    state.read_back_rbw = true;
    state.read_back_sweep_time = true;
  }
  if (state.read_back_rbw) {
    if (auto const error = refresh_rbw(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if (state.read_back_attenuation) {
    if (auto const error = refresh_attenuation(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if (state.read_back_sweep_time) {
    if (auto const error = refresh_sweep_time(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if (state.read_back_trace) {
    if (auto const error = refresh_trace(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if (state.read_back_ext_gain) {
    if (auto const error = refresh_ext_gain(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if (state.read_back_calc) {
    if (auto const error = refresh_calc(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  return Result<void>{};
}

Result<WriteResult> TinySaDevice::write_points(Value const &value) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "sweep.points", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  ModelInfo const model = info();
  double const clamped = std::clamp(*wanted, 2.0, static_cast<double>(model.max_points));
  if (clamped != std::floor(clamped)) {
    return WriteResult{.id = "sweep.points", .outcome = Outcome::rejected, .value = Value{},
                       .message = "a whole number is expected"};
  }
  points = static_cast<std::int64_t>(clamped); // no device command; every scan sends it
  return WriteResult{.id = "sweep.points",
                     .outcome = clamped == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = value_of("sweep.points"),
                     .message = clamped == *wanted ? "" : "outside 2-" + std::to_string(model.max_points) + ", clamped"};
}

Result<WriteResult> TinySaDevice::write_rbw(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted) || *wanted <= 0) {
    return WriteResult{.id = "rbw", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not a positive number"}; // a non-finite number is rejected, not coerced
  }
  ModelInfo const model = info();
  auto const nearest = std::ranges::min_element(model.rbw_allowed_khz, [&](double lhs, double rhs) {
    return std::abs((lhs * 1e3) - *wanted) < std::abs((rhs * 1e3) - *wanted);
  });
  double const chosen = *nearest * 1e3;
  auto const sent = send_command("rbw " + format_khz(chosen), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "rbw", .outcome = Outcome::rejected, .value = Value{}, .message = state.results[index].message};
  }
  rbw_hz = chosen;
  rbw_auto = false;
  state.read_back_rbw = true;
  state.read_back_sweep_time = true; // the device sets the sweep time from the span and the RBW
  state.round_check.emplace_back(index, chosen);
  return WriteResult{.id = "rbw", .outcome = chosen == *wanted ? Outcome::applied : Outcome::coerced, .value = Value{},
                     .message = ""};
}

Result<WriteResult> TinySaDevice::write_rbw_auto(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<bool>(&value);
  if (wanted == nullptr) {
    return WriteResult{.id = "rbw.auto", .outcome = Outcome::rejected, .value = Value{}, .message = "not a boolean"};
  }
  auto const sent = send_command(*wanted ? "rbw auto" : "rbw " + format_khz(rbw_hz), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "rbw.auto", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  rbw_auto = *wanted;
  state.read_back_rbw = true;
  state.read_back_sweep_time = true; // the device sets the sweep time from the span and the RBW it picked
  return WriteResult{.id = "rbw.auto", .outcome = Outcome::applied, .value = Value{}, .message = ""};
}

Result<WriteResult> TinySaDevice::write_attenuation(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "attenuation", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  double const clamped = std::clamp(*wanted, 0.0, max_attenuation_db); // coerced to the nearest limit
  auto const steps = static_cast<int>(std::llround(clamped));
  auto const sent = send_command("attenuate " + std::to_string(steps), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "attenuation", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  attenuation_db = static_cast<double>(steps);
  attenuation_auto = false;
  state.read_back_attenuation = true;
  state.round_check.emplace_back(index, static_cast<double>(steps));
  return WriteResult{.id = "attenuation",
                     .outcome = static_cast<double>(steps) == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = Value{},
                     .message = ""};
}

Result<WriteResult> TinySaDevice::write_attenuation_auto(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<bool>(&value);
  if (wanted == nullptr) {
    return WriteResult{.id = "attenuation.auto", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not a boolean"};
  }
  auto const sent = send_command(
      *wanted ? "attenuate auto" : "attenuate " + std::to_string(static_cast<int>(std::llround(attenuation_db))), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "attenuation.auto", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  attenuation_auto = *wanted;
  state.read_back_attenuation = true;
  return WriteResult{.id = "attenuation.auto", .outcome = Outcome::applied, .value = Value{}, .message = ""};
}

Result<WriteResult> TinySaDevice::write_sweep_time(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "sweep_time", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  double const clamped = std::clamp(*wanted, min_sweep_time_s, max_sweep_time_s); // coerced to the nearest limit
  auto const sent = send_command("sweeptime " + format_seconds(clamped), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "sweep_time", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  sweep_time_s = clamped;
  state.read_back_sweep_time = true;
  state.round_check.emplace_back(index, clamped);
  return WriteResult{.id = "sweep_time",
                     .outcome = clamped == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = Value{},
                     .message = ""};
}

Result<WriteResult> TinySaDevice::write_ref_level(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "ref_level", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not a number"}; // a non-finite number is rejected, never sent
  }
  auto const sent = send_command("trace reflevel " + format_plain(*wanted), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "ref_level", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  state.read_back_trace = true;
  state.round_check.emplace_back(index, *wanted); // the device reads the level back unchanged, checked all the same
  return WriteResult{.id = "ref_level", .outcome = Outcome::applied, .value = Value{}, .message = ""};
}

Result<WriteResult> TinySaDevice::write_display_range(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "display.range", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  double const clamped = std::clamp(*wanted, min_display_range_db, max_display_range_db); // coerced to the nearest limit
  auto const sent = send_command("trace scale " + format_plain(clamped / display_divisions), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "display.range", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  state.read_back_trace = true;
  state.round_check.emplace_back(index, clamped); // the device rounds the scale up to its ladder
  return WriteResult{.id = "display.range",
                     .outcome = clamped == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = Value{},
                     .message = ""};
}

Result<WriteResult> TinySaDevice::write_preamp(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<bool>(&value);
  if (wanted == nullptr) {
    return WriteResult{.id = "preamp", .outcome = Outcome::rejected, .value = Value{}, .message = "not a boolean"};
  }
  auto const sent = send_command(*wanted ? "lna on" : "lna off", index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "preamp", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  lna = *wanted; // the device prints no state; the copy answers
  return WriteResult{.id = "preamp", .outcome = Outcome::applied, .value = value_of("preamp"), .message = ""};
}

Result<WriteResult> TinySaDevice::write_spur_removal(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || (*wanted != "off" && *wanted != "on" && *wanted != "auto")) {
    return WriteResult{.id = "spur_removal", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not off, on or auto"};
  }
  auto const sent = send_command("spur " + *wanted, index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "spur_removal", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  spur_removal = *wanted;
  return WriteResult{.id = "spur_removal", .outcome = Outcome::applied, .value = value_of("spur_removal"), .message = ""};
}

Result<WriteResult> TinySaDevice::write_ext_gain(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "ext_gain", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  double const clamped = std::clamp(*wanted, min_ext_gain_db, max_ext_gain_db); // coerced to the nearest limit
  auto const sent = send_command("ext_gain " + format_plain(clamped), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "ext_gain", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  ext_gain_db = clamped;
  state.read_back_ext_gain = true;
  state.round_check.emplace_back(index, clamped); // the device reads the written value back unchanged, checked all the same
  return WriteResult{.id = "ext_gain",
                     .outcome = clamped == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = Value{},
                     .message = ""};
}

Result<WriteResult> TinySaDevice::write_trace_mode(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || std::ranges::find(calc_modes, *wanted) == calc_modes.end()) {
    return WriteResult{.id = "trace[1].mode", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not one of the trace modes"};
  }
  auto const sent = send_command("calc 1 " + *wanted, index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "trace[1].mode", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  calc_mode = *wanted;
  state.read_back_calc = true; // the device prints the mode in caps; the read-back is the value
  return WriteResult{.id = "trace[1].mode", .outcome = Outcome::applied, .value = Value{}, .message = ""};
}

Result<WriteResult> TinySaDevice::write_trigger_level(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "trigger.level", .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  auto const sent = send_command("trigger " + format_plain(*wanted), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "trigger.level", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  trigger_level_dbm = wanted; // the device reports no trigger state; the copy answers
  return WriteResult{.id = "trigger.level", .outcome = Outcome::applied, .value = value_of("trigger.level"), .message = ""};
}

Result<WriteResult> TinySaDevice::write_word_choice(Id const &id, std::string_view command,
                                                    std::span<std::string_view const> allowed, Value const &value,
                                                    std::optional<std::string> &copy, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || std::ranges::find(allowed, *wanted) == allowed.end()) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = "not an allowed value"};
  }
  auto const sent = send_command(std::string{command} + *wanted, index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = state.results[index].message};
  }
  copy = *wanted; // the device prints no state; the copy answers
  return WriteResult{.id = id, .outcome = Outcome::applied, .value = value_of(id), .message = ""};
}

Result<WriteResult> TinySaDevice::write_continuous(Value const &value) {
  auto const *const wanted = std::get_if<bool>(&value);
  if (wanted == nullptr) {
    return WriteResult{.id = "continuous", .outcome = Outcome::rejected, .value = Value{}, .message = "not a boolean"};
  }
  continuous = *wanted; // no device command: acquire is what sends the scans
  return WriteResult{.id = "continuous", .outcome = Outcome::applied, .value = value_of("continuous"), .message = ""};
}

// The mode entry: the device switches between the two modes; a change changes the schema.
Result<WriteResult> TinySaDevice::write_mode(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || (*wanted != "analyzer" && *wanted != "generator")) {
    return WriteResult{.id = "mode", .outcome = Outcome::rejected, .value = Value{}, .message = "not analyzer or generator"};
  }
  auto const sent = send_command(*wanted == "analyzer" ? "mode low input" : "mode low output", index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "mode", .outcome = Outcome::rejected, .value = Value{}, .message = state.results[index].message};
  }
  mode = *wanted; // the copy answers: the device prints no mode
  forget_generator_settings();
  measurement.reset();
  if (in_generator_mode()) {
    // A device that prints no range keeps the model's.
    if (auto const usage = ask("level", state.progress); usage.has_value()) {
      level_range_dbm = parse_range(*usage);
      current_schema = build_schema();
    }
  }
  state.schema_changed = true;
  return WriteResult{.id = "mode", .outcome = Outcome::applied, .value = value_of("mode"), .message = ""};
}

// The generator's entries are sent only in the generator mode, where the device takes them (apply_entry).
Result<WriteResult> TinySaDevice::write_generator_number(Id const &id, std::string_view command, double min, double max,
                                                         bool integral, Value const &value, std::optional<double> &copy,
                                                         std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = "not a number"};
  }
  double const clamped = std::clamp(*wanted, min, max);
  double const chosen = integral ? std::round(clamped) : clamped;
  auto const sent = send_command(std::string{command} + format_plain(chosen), index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = state.results[index].message};
  }
  copy = chosen;
  return WriteResult{.id = id, .outcome = chosen == *wanted ? Outcome::applied : Outcome::coerced, .value = Value{},
                     .message = ""};
}

// The generator's frequency sweep is the device's sweep window in the generator mode; the device moves the other edge as it
// needs, so the window is read back. The analyzer's window copy stays: every scan carries its own.
Result<WriteResult> TinySaDevice::write_generator_sweep(Id const &id, Value const &value, std::size_t index,
                                                        WriteState &state) {
  bool const span = id == "generator.sweep.span";
  std::string const command = "sweep " + id.substr(std::string_view{"generator.sweep."}.size()) + " ";
  double const max = info().generator_f_max_hz;
  std::optional<double> written;
  auto result = write_generator_number(id, command, span ? 0 : generator_min_hz, span ? max - generator_min_hz : max, true,
                                       value, written, index, state);
  if (!result.has_value() || result->outcome == Outcome::rejected) {
    return result;
  }
  auto const body = ask("sweep", state.progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  auto const window = parse_window(value_line(*body));
  sweep_start_hz = window.has_value() ? std::optional{(*window)[0]} : std::nullopt;
  sweep_stop_hz = window.has_value() ? std::optional{(*window)[1]} : std::nullopt;
  generator_frequency_hz.reset(); // a sweep, not the one frequency last written
  state.round_check.emplace_back(index, written.value_or(0));
  return result;
}

Result<WriteResult> TinySaDevice::write_generator_output(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<bool>(&value);
  if (wanted == nullptr) {
    return WriteResult{.id = "generator.output", .outcome = Outcome::rejected, .value = Value{}, .message = "not a boolean"};
  }
  auto const sent = send_command(*wanted ? "output on" : "output off", index, state);
  if (!sent.has_value()) {
    // The device may have taken a switch-on whose reply was lost: it is not left emitting. An off that is not confirmed
    // is not off: the output reads on. The switch-on's error is the one to report.
    if (*wanted && !generator_output) {
      generator_output = !ask("output off", state.progress).has_value();
    }
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "generator.output", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  generator_output = *wanted; // the copy answers: the device prints no output state
  return WriteResult{.id = "generator.output", .outcome = Outcome::applied, .value = value_of("generator.output"),
                     .message = ""};
}

// The calibration output is an RF output the device prints no state of. A switch-on whose reply does not come is followed by
// an off; an off that is not confirmed leaves the output reading on.
Result<WriteResult> TinySaDevice::write_calibration_output(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || std::ranges::find(calibration_outputs, *wanted) == calibration_outputs.end()) {
    return WriteResult{.id = "calibration.output", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not off or a calibration frequency"};
  }
  auto const sent = send_command("caloutput " + *wanted, index, state);
  if (!sent.has_value()) {
    if (*wanted != "off") {
      calibration_output = ask("caloutput off", state.progress).has_value() ? std::string{"off"} : *wanted;
    }
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "calibration.output", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  calibration_output = *wanted;
  return WriteResult{.id = "calibration.output", .outcome = Outcome::applied, .value = value_of("calibration.output"),
                     .message = ""};
}

// The generator's entries are the generator mode's alone.
Result<WriteResult> TinySaDevice::apply_generator_entry(Id const &id, Value const &value, std::size_t index,
                                                        WriteState &state) {
  if (!in_generator_mode()) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{},
                       .message = "the device is not in the generator mode"};
  }
  ModelInfo const model = info();
  if (id == "generator.frequency") {
    auto result = write_generator_number(id, "freq ", generator_min_hz, model.generator_f_max_hz, true, value,
                                         generator_frequency_hz, index, state);
    if (result.has_value() && result->outcome != Outcome::rejected) {
      sweep_start_hz.reset(); // one frequency ends the sweep
      sweep_stop_hz.reset();
    }
    return result;
  }
  if (id == "generator.level") {
    return write_generator_number(id, "level ", model.generator_level_min_dbm, model.generator_level_max_dbm, false, value,
                                  generator_level_dbm, index, state);
  }
  if (id == "generator.modulation") {
    auto const words = this->model == Model::basic ? std::span<std::string_view const>{basic_modulations}
                                                   : std::span<std::string_view const>{ultra_modulations};
    return write_word_choice(id, "modulation ", words, value, modulation, index, state);
  }
  if (id == "generator.modulation.frequency") {
    return write_generator_number(id, "modulation freq ", min_modulation_hz, max_modulation_hz, true, value, modulation_hz,
                                  index, state);
  }
  if (id == "generator.modulation.depth") {
    return write_generator_number(id, "modulation depth ", 0, max_depth_percent, true, value, modulation_depth, index, state);
  }
  if (id == "generator.modulation.deviation") {
    return write_generator_number(id, "modulation deviation ", min_deviation_hz, max_deviation_hz, true, value,
                                  modulation_deviation_hz, index, state);
  }
  if (id == "generator.level_change") {
    return write_generator_number(id, "levelchange ", -max_level_change_db, max_level_change_db, false, value,
                                  level_change_db, index, state);
  }
  if (id == "generator.sweep.start" || id == "generator.sweep.stop" || id == "generator.sweep.span") {
    return write_generator_sweep(id, value, index, state);
  }
  if (id == "generator.sweep.time") {
    auto result = write_sweep_time(value, index, state);
    if (result.has_value()) {
      result->id = id;
    }
    return result;
  }
  if (id == "generator.output") {
    return write_generator_output(value, index, state);
  }
  return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = "no such parameter"};
}

std::string TinySaDevice::measure_command() const {
  return "measure channel_power " + format_hz((start_hz + stop_hz) / 2) + " " + format_hz(channel_width_hz);
}

Result<WriteResult> TinySaDevice::write_measurement(Value const &value, std::size_t index, WriteState &state) {
  auto const *const wanted = std::get_if<std::string>(&value);
  if (wanted == nullptr || (*wanted != "off" && *wanted != "channel_power")) {
    return WriteResult{.id = "measurement", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not off or channel_power"};
  }
  if (in_generator_mode()) {
    return WriteResult{.id = "measurement", .outcome = Outcome::rejected, .value = Value{},
                       .message = "the generator mode measures nothing"};
  }
  if (auto const low = ensure_low_input(state.progress); !low.has_value()) {
    return std::unexpected(low.error());
  }
  bool const switched_on = *wanted == "channel_power";
  auto const sent = send_command(switched_on ? measure_command() : "measure off", index, state);
  if (!sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (!*sent) {
    return WriteResult{.id = "measurement", .outcome = Outcome::rejected, .value = Value{},
                       .message = state.results[index].message};
  }
  measurement = *wanted;
  channel_power_dbm.reset();
  if (switched_on) { // the device set these for the measurement
    rbw_auto.reset();
    attenuation_auto.reset();
    state.read_back_rbw = true;
    state.read_back_attenuation = true;
    state.read_back_sweep_time = true;
    state.read_back_trace = true;
  } else if (auto const window = send_window(WindowPlan{.indices = {}, .clamped = {}, .start_hz = start_hz, .stop_hz = stop_hz}, state.progress);
             !window.has_value()) { // `measure off` leaves the measurement's window
    return std::unexpected(window.error());
  }
  return WriteResult{.id = "measurement", .outcome = Outcome::applied, .value = value_of("measurement"), .message = ""};
}

Result<WriteResult> TinySaDevice::write_channel_width(Value const &value, std::size_t index, WriteState &state) {
  auto const wanted = parse_scalar_real(value);
  if (!wanted.has_value() || !std::isfinite(*wanted)) {
    return WriteResult{.id = "measurement.channel_width", .outcome = Outcome::rejected, .value = Value{},
                       .message = "not a number"};
  }
  double const chosen = std::round(std::clamp(*wanted, min_channel_width_hz, info().f_max_hz / 3));
  channel_width_hz = chosen;
  if (measuring()) {
    auto const sent = send_command(measure_command(), index, state);
    if (!sent.has_value()) {
      return std::unexpected(sent.error());
    }
    state.read_back_rbw = true;
    state.read_back_sweep_time = true;
  }
  return WriteResult{.id = "measurement.channel_width", .outcome = chosen == *wanted ? Outcome::applied : Outcome::coerced,
                     .value = value_of("measurement.channel_width"), .message = ""};
}

// The write of one non-window entry, dispatched by its id; an error ends the whole write.
Result<WriteResult> TinySaDevice::apply_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if (id.starts_with("generator.")) {
    return apply_generator_entry(id, value, index, state);
  }
  if (find_parameter(current_schema, id) == nullptr) {
    return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = "no such parameter"};
  }
  if (id == "sweep.points") {
    return write_points(value);
  }
  if (id == "rbw") {
    return write_rbw(value, index, state);
  }
  if (id == "rbw.auto") {
    return write_rbw_auto(value, index, state);
  }
  if (id == "attenuation") {
    return write_attenuation(value, index, state);
  }
  if (id == "attenuation.auto") {
    return write_attenuation_auto(value, index, state);
  }
  if (id == "sweep_time") {
    return write_sweep_time(value, index, state);
  }
  if (id == "ref_level") {
    return write_ref_level(value, index, state);
  }
  if (id == "display.range") {
    return write_display_range(value, index, state);
  }
  if (id == "preamp") {
    return write_preamp(value, index, state);
  }
  if (id == "spur_removal") {
    return write_spur_removal(value, index, state);
  }
  if (id == "ext_gain") {
    return write_ext_gain(value, index, state);
  }
  if (id == "lna2") {
    return write_word_choice(id, "lna2 ", gain_steps, value, lna2, index, state);
  }
  if (id == "agc") {
    return write_word_choice(id, "agc ", gain_steps, value, agc, index, state);
  }
  if (id == "avoid") {
    return write_word_choice(id, "avoid ", on_off_auto, value, avoid, index, state);
  }
  if (id == "ultra") {
    return write_word_choice(id, "ultra ", on_off_auto, value, ultra, index, state);
  }
  if (id == "trace[1].mode") {
    return write_trace_mode(value, index, state);
  }
  if (id == "trigger.mode") {
    return write_word_choice(id, "trigger ", trigger_modes, value, trigger_mode, index, state);
  }
  if (id == "trigger.level") {
    return write_trigger_level(value, index, state);
  }
  if (id == "continuous") {
    return write_continuous(value);
  }
  if (id == "mode") {
    return write_mode(value, index, state);
  }
  if (id == "measurement") {
    return write_measurement(value, index, state);
  }
  if (id == "measurement.channel_width") {
    return write_channel_width(value, index, state);
  }
  if (id == "calibration.output") {
    return write_calibration_output(value, index, state);
  }
  return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = "read-only"};
}

// Fills the entries' values as read back and coerces what the device rounds differently.
void TinySaDevice::report_read_back_values(WriteState &state) {
  for (WriteResult &result : state.results) {
    if (result.outcome != Outcome::rejected && result.value.index() == 0) {
      result.value = value_of(result.id); // the value as read back
    }
  }
  for (auto const &[index, sent] : state.round_check) { // what the device rounds is coerced
    if (auto const back = parse_scalar_real(state.results[index].value); back.has_value() && *back != sent) {
      state.results[index].outcome = Outcome::coerced;
    }
  }
}

// The values the write changed, into the report; true when a shaping value moved.
bool TinySaDevice::collect_changes(Values const &before, WriteReport &report) {
  bool shapes_changed = false;
  for (auto const &[id, old_value] : before) {
    Value new_value = value_of(id);
    if (!value_equals(new_value, old_value)) {
      report.changed.emplace_back(id, std::move(new_value));
      if (id != "continuous" && id != "ref_level" && id != "display.range") {
        shapes_changed = true; // every other tracked parameter is shapes_data; the display values shape no data
      }
    }
  }
  return shapes_changed;
}

Result<WriteReport> TinySaDevice::write(Values const &changes, Progress &progress) {
  auto const kept = finish_scan(progress);
  if (!kept.has_value()) {
    return std::unexpected(kept.error());
  }
  if (kept.has_value()) {
    pending_frame = *kept; // the frame drops only if a shaping value changes
  }
  WriteReport report;
  std::vector<WriteResult> results(changes.size());
  std::vector<std::pair<std::size_t, double>> round_check; // entries whose device read-back may differ (coerced)
  WriteState state{.results = results, .round_check = round_check, .progress = progress};
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index);
    results[index] = WriteResult{.id = entry.first, .outcome = Outcome::rejected, .value = Value{}, .message = "not applied"};
  }

  // The values a write can move, with the values they hold now; the report compares them afterwards.
  Values before;
  for (auto const *id : {"sweep.start",
                         "sweep.stop",
                         "sweep.center",
                         "sweep.span",
                         "sweep.points",
                         "rbw",
                         "rbw.auto",
                         "attenuation",
                         "attenuation.auto",
                         "sweep_time",
                         "ref_level",
                         "display.range",
                         "preamp",
                         "spur_removal",
                         "ext_gain",
                         "lna2",
                         "agc",
                         "avoid",
                         "ultra",
                         "trace[1].mode",
                         "trigger.mode",
                         "trigger.level",
                         "continuous",
                         "mode",
                         "generator.frequency",
                         "generator.level",
                         "generator.output",
                         "generator.modulation",
                         "generator.modulation.frequency",
                         "generator.modulation.depth",
                         "generator.modulation.deviation",
                         "generator.level_change",
                         "generator.sweep.start",
                         "generator.sweep.stop",
                         "generator.sweep.span",
                         "generator.sweep.time",
                         "calibration.output",
                         "measurement",
                         "measurement.channel_width",
                         "measurement.lower_power",
                         "measurement.channel_power",
                         "measurement.upper_power"}) {
    before.emplace_back(Id{id}, value_of(Id{id}));
  }

  // The window: all start/stop/center/span entries set one candidate, applied in request order; a written edge outside
  // the model range is clamped to the nearest limit first. A negative span has no edge to keep and rejects every window
  // entry.
  WindowPlan const window = plan_window(changes);
  bool window_applied = false;
  if (!window.indices.empty()) {
    // The derived window stays inside the model range (place_window_entry clamps it), so only the type and the negative
    // span can still reject the write.
    bool const valid = window.valid_types && !window.rejected && !window.nonfinite;
    if (!valid) {
      reject_window_entries(changes, window, results);
    } else if (auto const sent = send_window(window, progress); !sent.has_value()) {
      return std::unexpected(sent.error());
    } else {
      // The hoist is a general rule on purpose: a window change makes the device raise a previously written sweeptime
      // below the new span's minimum, so a batch that sets both cannot apply in the given order; applying the window
      // first keeps every later read-back about the final window.
      window_applied = true;
      sweep_start_hz.reset(); // the window commands move the device's one sweep window
      sweep_stop_hz.reset();
      if (measuring()) { // the measurement follows the window's middle
        if (auto const again = ask(measure_command(), state.progress); !again.has_value()) {
          return std::unexpected(again.error());
        }
      }
    }
  }

  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index);
    auto const &[id, value] = entry;
    if (std::ranges::find(window.indices, index) != window.indices.end()) {
      if (window_applied) {
        report_window_entry(id, index, window, state);
      }
      continue; // the window was applied above
    }
    auto applied = apply_entry(id, value, index, state);
    if (!applied.has_value()) {
      return std::unexpected(applied.error());
    }
    state.results[index] = std::move(*applied);
  }

  if (auto const error = read_back_entries(state, window_applied, progress); !error.has_value()) {
    return std::unexpected(error.error());
  }
  report_read_back_values(state);
  bool const shapes_changed = collect_changes(before, report);
  if (shapes_changed) {
    ++settings_sequence;   // the counter moves with every shaping change
    pending_frame.reset(); // a write that shapes data drops the pending frame
  }
  report.schema_changed = state.schema_changed; // a mode write changes the schema
  report.results = std::move(results);
  report.settings_sequence = settings_sequence;
  return report;
}

Result<Values> TinySaDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  (void)arguments; // single_sweep takes none
  if (action == "single_sweep" && in_generator_mode()) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "tinysa: the generator mode has no sweep", .id = action});
  }
  auto const kept = finish_scan(progress);
  if (!kept.has_value()) {
    return std::unexpected(kept.error());
  }
  if (kept.has_value()) {
    pending_frame = *kept;
  }
  if (action == "single_sweep") {
    armed = true; // acquire delivers the armed scan
    return Values{};
  }
  return std::unexpected(Error{.code = Code::unsupported, .message = "tinysa: unknown action", .id = action});
}

} // namespace rfbench::plugins::tinysa