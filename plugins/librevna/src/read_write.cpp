// Read, write and run: the device reports nothing but its status, so the answers come from the plugin's copies and a
// write clamps exactly where the GUI's setter clamps.

#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// The order the entries of a write are applied in, after the mode, the S-parameter set, trace[2] and the window.
// `continuous` and `acquisition.limit` are copy only and follow the entries.
constexpr std::array<std::string_view, 27> entry_order{"sweep.points",
                                                       "dwell_time",
                                                       "sweep.spacing",
                                                       "sweep.type",
                                                       "sweep.stimulus_frequency",
                                                       "sweep.power_start",
                                                       "sweep.power_stop",
                                                       "sweep.fixed_power",
                                                       "sweep.suppress_peaks",
                                                       "rbw",
                                                       "rbw.auto",
                                                       "if_bandwidth",
                                                       "detector",
                                                       "dft_window",
                                                       "signal_id",
                                                       "dft_mode",
                                                       "apply_receiver_correction",
                                                       "apply_source_correction",
                                                       "trace[1].mode",
                                                       "trace[1].average_count",
                                                       "generator.frequency",
                                                       "generator.level",
                                                       "generator.offset",
                                                       "generator.port",
                                                       "generator.output",
                                                       "clock.source",
                                                       "reference.output"};

bool is_window_id(Id const &id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span"; }

bool is_integer_valued(double value) { return std::isfinite(value) && std::floor(value) == value; }

constexpr double minimum_sweep_points = 2.0; // the schema gives sweep.points at least two points

bool same_value(Value const &left, Value const &right) {
  if(left.index() != right.index()) {
    return false;
  }
  if(auto const *text = std::get_if<std::string>(&left); text != nullptr) {
    return *text == std::get<std::string>(right);
  }
  if(auto const *flag = std::get_if<bool>(&left); flag != nullptr) {
    return *flag == std::get<bool>(right);
  }
  if(auto const *integer = std::get_if<std::int64_t>(&left); integer != nullptr) {
    return *integer == std::get<std::int64_t>(right);
  }
  if(auto const *number = std::get_if<double>(&left); number != nullptr) {
    return *number == std::get<double>(right);
  }
  return true;
}

// The tolerance of a read-back comparison.
constexpr double absolute_tolerance = 1e-6;
constexpr double relative_tolerance = 1e-9;
bool close_enough(double wanted, double held) { return std::abs(wanted - held) <= absolute_tolerance + (relative_tolerance * std::abs(wanted)); }

std::string describe_mode(Mode mode) {
  std::string text{mode_id(mode)};
  std::ranges::replace(text, '_', ' ');
  return text;
}

double clamped(double wanted, double low, double high) { return std::clamp(wanted, low, high); }

// The stored table as the schema's table value: the frequency in Hz from the 10 Hz steps, the corrections in dB from
// the 0.01 dB steps (FW Cal.cpp:15).
device::Table cal_table(std::span<CalPoint const> rows) {
  constexpr double hz_per_step = 10.0;
  constexpr double db_per_step = 0.01;
  device::Table table;
  table.columns = {"frequency", "port1", "port2"};
  table.rows.reserve(rows.size());
  for(CalPoint const &row : rows) {
    table.rows.push_back({static_cast<double>(row.freq_lsb10hz) * hz_per_step, static_cast<double>(row.port1_dbm100) * db_per_step,
                          static_cast<double>(row.port2_dbm100) * db_per_step});
  }
  return table;
}

} // namespace

struct LibreVnaDevice::WriteState {
  Values changes;
  Values before;            // the values before the write
  Values provenance_before; // the shapes_data values before the write
  std::vector<WriteResult> results;
  std::vector<bool> valid; // the entry passed the checks and is applied
  std::vector<bool> final; // the entry's result is set (rejected or applied)
  WindowPlan window;
  bool shaping_sent = false; // the write sent a command for a shapes_data parameter (a mode switch or the generator packet)
  bool schema_changed = false;

  [[nodiscard]] std::optional<std::size_t> find(std::string_view id) const {
    for(auto const &[index, change] : enumerate(changes)) {
      if(change.first == id && valid.at(static_cast<std::size_t>(index)) && !final.at(static_cast<std::size_t>(index))) {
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
  if(found == target_schema.parameters.end()) {
    if(known_in_any_mode(id)) {
      return "the LibreVNA is in the " + describe_mode(target) + " mode";
    }
    return "unknown parameter";
  }
  if(found->access == Access::read) {
    return "read-only";
  }
  switch(found->type) {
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
    return known ? std::nullopt : std::optional<std::string>{"not one of the choices"};
  }
  default:
    return "cannot be written";
  }
}

Result<Values> LibreVnaDevice::read(std::span<Id const> ids, Progress &progress) {
  Current const guard{*this, &progress};
  std::vector<Id> wanted{ids.begin(), ids.end()};
  bool const everything = wanted.empty();
  if(everything) {
    for(Parameter const &parameter : current_schema.parameters) {
      if(parameter.access != Access::write) {
        wanted.push_back(parameter.id);
      }
    }
  }
  for(Id const &id : wanted) {
    if(!std::ranges::contains(current_schema.parameters, id, &Parameter::id)) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown parameter " + id, .id = id}};
    }
  }
  bool const asks_status =
      everything || std::ranges::any_of(wanted, [](Id const &id) { return id.starts_with("status.") || id.starts_with("temperature."); });
  if(asks_status) {
    // status.*, temperature.* and read({}) send RequestDeviceStatus and update the copies first; a pending sweep stays
    // pending and datapoints that arrive during the read join its accumulator.
    auto const answer = request(PacketType::RequestDeviceStatus, PacketType::DeviceStatus);
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    auto const status = parse_device_status(answer->payload);
    if(!status.has_value()) {
      return std::unexpected{status.error()};
    }
    apply_status(status.value(), nullptr);
  }
  // The stored tables and the frequency correction: the reads fetch them into the copies.
  if(everything || std::ranges::contains(wanted, Id{"calibration.source"})) {
    auto const rows = read_cal_points(PacketType::RequestSourceCal, PacketType::SourceCalPoint, nullptr);
    if(!rows.has_value()) {
      return std::unexpected{rows.error()};
    }
    calibration_source = cal_table(rows.value());
  }
  if(everything || std::ranges::contains(wanted, Id{"calibration.receiver"})) {
    auto const rows = read_cal_points(PacketType::RequestReceiverCal, PacketType::ReceiverCalPoint, nullptr);
    if(!rows.has_value()) {
      return std::unexpected{rows.error()};
    }
    calibration_receiver = cal_table(rows.value());
  }
  if(everything || std::ranges::contains(wanted, Id{"frequency.correction"})) {
    auto const answer = request(PacketType::RequestFrequencyCorrection, PacketType::FrequencyCorrection, nullptr);
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    auto const ppm = parse_frequency_correction(answer->payload);
    if(!ppm.has_value()) {
      return std::unexpected{ppm.error()};
    }
    frequency_correction = static_cast<double>(ppm.value());
  }
  Values values;
  for(Id const &id : wanted) {
    values.emplace_back(id, value_of(id));
  }
  return values;
}

Result<void> LibreVnaDevice::drop_pending() {
  if(!pending.has_value() && !sweeping) {
    return {};
  }
  link->discard_input();
  pending.reset();
  sweeping = false;
  return set_idle();
}

void LibreVnaDevice::rebuild_schema() {
  current_schema = build_schema(mode);
  schema_unannounced = true;
}

Result<void> LibreVnaDevice::apply_mode(WriteState &state) {
  auto const index = state.find("mode");
  if(!index.has_value()) {
    return {};
  }
  auto const target = mode_from_id(std::get<std::string>(state.changes.at(index.value()).second));
  state.final.at(index.value()) = true;
  state.results.at(index.value()).outcome = Outcome::applied;
  if(!target.has_value() || target.value() == mode) {
    return {};
  }
  // The entry switches the copy and sends SetIdle: the device stops every acquisition and switches every output off.
  if(auto const done = set_idle(); !done.has_value()) {
    if(done.error().code != Code::device_error) {
      return done;
    }
    state.reject(index.value(), done.error().message);
    for(auto const &[other, change] : enumerate(state.changes)) {
      if(!state.final.at(static_cast<std::size_t>(other))) {
        state.reject(static_cast<std::size_t>(other), "the mode switch failed");
      }
    }
    return {};
  }
  pending.reset();
  sweeping = false;
  frames_delivered = 0; // the acquisition limit's count starts over with the mode
  mode = target.value();
  active().output = false; // the tracking generator's enable and the generator output reset with the mode
  rebuild_schema();        // at once: a later step of the write may fail, and the mode stays
  state.schema_changed = true;
  state.shaping_sent = true;
  return {};
}

Result<void> LibreVnaDevice::apply_sparameters(WriteState &state) {
  // The two entries that change the stream's channels: s_parameters.select and trace[2].enabled.
  if(auto const index = state.find("s_parameters.select"); index.has_value()) {
    state.final.at(index.value()) = true;
    auto const before = active().sparameters;
    active().sparameters = std::get<std::string>(state.changes.at(index.value()).second);
    state.results.at(index.value()).outcome = Outcome::applied;
    if(active().sparameters != before) {
      state.schema_changed = true; // the stream's channels change
      rebuild_schema();
    }
  }
  if(auto const index = state.find("trace[2].enabled"); index.has_value()) {
    state.final.at(index.value()) = true;
    auto const before = active().port2_trace;
    active().port2_trace = std::get<bool>(state.changes.at(index.value()).second);
    state.results.at(index.value()).outcome = Outcome::applied;
    if(active().port2_trace != before) {
      state.schema_changed = true; // the stream's channels change, as the sim's trace[2].enabled does
      rebuild_schema();
    }
  }
  return {};
}

Result<void> LibreVnaDevice::apply_window(WriteState &state) {
  if(state.window.indices.empty()) {
    return {};
  }
  if(state.window.rejected) {
    for(std::size_t const index : state.window.indices) {
      state.reject(index, "a negative span leaves no edge to keep");
    }
    return {};
  }
  // No command: the plugin computes the window and sends the edges in the next settings packet.
  active().start_hz = state.window.start_hz;
  active().stop_hz = state.window.stop_hz;
  couple_rbw();
  return {};
}

Result<void> LibreVnaDevice::send_setting_packet(Packet const &packet, WriteState &state, std::span<std::size_t const> indices) {
  auto const done = command(packet);
  if(!done.has_value()) {
    if(done.error().code != Code::device_error) {
      return done;
    }
    for(std::size_t const index : indices) {
      state.reject(index, done.error().message);
    }
    return {};
  }
  state.shaping_sent = true;
  return {};
}

Result<void> LibreVnaDevice::apply_entries(WriteState &state) {
  std::vector<std::size_t> generator_indices; // the entries the Generator packet sets; a Nack refuses them
  std::vector<std::size_t> reference_indices; // the entries the Reference packet sets
  // The copies of the two packets' entries: a refused packet leaves the device as it was, and the copies with it.
  ModeSettings const held = active();
  std::string const held_clock = clock_source;
  std::string const held_output = reference_output;
  auto const restore_reference = [&] {
    clock_source = held_clock;
    reference_output = held_output;
  };
  for(std::string_view const id : entry_order) {
    auto const found = state.find(id);
    if(!found.has_value()) {
      continue;
    }
    Value const &value = state.changes.at(found.value()).second;
    if(!apply_choice(id, value)) {
      auto const number = number_of(value);
      if(number.has_value()) {
        apply_number(id, number.value()); // validate_entries refused a non-number on these ids already
      }
    }
    state.final.at(found.value()) = true;
    state.results.at(found.value()).outcome = Outcome::applied;
    if(mode == Mode::gen && id.starts_with("generator.")) {
      generator_indices.push_back(found.value()); // the packet is the setter: one with all four values
    }
    if(id == "clock.source" || id == "reference.output") {
      reference_indices.push_back(found.value()); // one Reference packet carries both
    }
  }
  if(!generator_indices.empty()) {
    if(auto const done = send_setting_packet(generator_packet(), state, generator_indices); !done.has_value()) {
      // The device may have taken a switch-on whose Ack was lost: it is not left emitting. An off that is not confirmed
      // is not off: the output keeps reading on.
      if(held.output) {
        active().output = true;
      } else if(active().output) {
        bool const idle = set_idle().has_value(); // the write's error is the one to report
        active() = held;
        active().output = !idle;
      }
      restore_reference(); // its packet was not sent
      return done;
    }
    if(state.results.at(generator_indices.front()).outcome == Outcome::rejected) {
      active() = held;
    }
  }
  if(!reference_indices.empty()) {
    if(auto const done = send_setting_packet(reference_packet(), state, reference_indices); !done.has_value()) {
      restore_reference();
      return done;
    }
    if(state.results.at(reference_indices.front()).outcome == Outcome::rejected) {
      restore_reference();
    }
  }
  return {};
}

// The choice and flag entries of a write; nothing for the other ids, which carry a number.
bool LibreVnaDevice::apply_choice(std::string_view id, Value const &value) {
  if(id == "detector") {
    active().detector = std::get<std::string>(value);
    return true;
  }
  if(id == "rbw.auto") {
    active().rbw_auto = std::get<bool>(value);
    couple_rbw();
    return true;
  }
  if(id == "dft_window") {
    active().dft_window = std::get<std::string>(value);
    return true;
  }
  if(id == "trace[1].mode") {
    active().trace_mode = std::get<std::string>(value);
    return true;
  }
  if(id == "generator.port") {
    active().port = std::get<std::string>(value) == "port2" ? 2 : 1;
    return true;
  }
  if(id == "generator.output") {
    active().output = std::get<bool>(value);
    return true;
  }
  if(id == "sweep.spacing") {
    active().log_spacing = std::get<std::string>(value) == "log";
    return true;
  }
  if(id == "sweep.type") {
    active().power_sweep = std::get<std::string>(value) == "power";
    return true;
  }
  if(id == "sweep.fixed_power") {
    active().fixed_power = std::get<bool>(value);
    return true;
  }
  if(id == "sweep.suppress_peaks") {
    active().suppress_peaks = std::get<bool>(value);
    return true;
  }
  if(id == "signal_id") {
    active().signal_id = std::get<bool>(value);
    return true;
  }
  if(id == "dft_mode") {
    active().dft_mode = std::get<bool>(value);
    return true;
  }
  if(id == "apply_receiver_correction") {
    active().arc = std::get<bool>(value);
    return true;
  }
  if(id == "apply_source_correction") {
    active().asc = std::get<bool>(value);
    return true;
  }
  if(id == "clock.source") {
    clock_source = std::get<std::string>(value); // the device's reference is not per mode
    return true;
  }
  if(id == "reference.output") {
    reference_output = std::get<std::string>(value);
    return true;
  }
  return false;
}

// The numeric entries of a write, clamped into the device's range.
void LibreVnaDevice::apply_number(std::string_view id, double number) {
  if(id == "sweep.points") {
    active().points =
        static_cast<std::int64_t>(clamped(static_cast<double>(std::llround(number)), minimum_sweep_points, static_cast<double>(info.max_points)));
  } else if(id == "dwell_time") {
    active().dwell_time_s = clamped(number, 0.0, static_cast<double>(info.max_dwell_time_us) / 1e6);
  } else if(id == "sweep.stimulus_frequency") {
    active().stimulus_freq_hz = clamped(number, static_cast<double>(info.min_freq_hz), static_cast<double>(info.max_freq_hz));
  } else if(id == "sweep.power_start") {
    active().power_start_dbm = clamped(number, info.cdbm_min / 100.0, info.cdbm_max / 100.0);
  } else if(id == "sweep.power_stop") {
    active().power_stop_dbm = clamped(number, info.cdbm_min / 100.0, info.cdbm_max / 100.0);
  } else if(id == "rbw") {
    active().rbw_hz = clamped(number, static_cast<double>(info.min_rbw_hz), static_cast<double>(info.max_rbw_hz));
    active().rbw_auto = false; // a written RBW stays
  } else if(id == "if_bandwidth") {
    active().if_bandwidth_hz = clamped(number, static_cast<double>(info.min_ifbw_hz), static_cast<double>(info.max_ifbw_hz));
  } else if(id == "trace[1].average_count") {
    active().average_count =
        static_cast<std::int64_t>(clamped(static_cast<double>(std::llround(number)), 1.0, static_cast<double>(max_average_count)));
  } else if(id == "generator.frequency") {
    active().frequency_hz = clamped(number, static_cast<double>(info.min_freq_hz), static_cast<double>(info.max_freq_hz));
  } else if(id == "generator.level") {
    auto const level = clamped(number, info.cdbm_min / 100.0, info.cdbm_max / 100.0);
    if(mode == Mode::vna) {
      active().stimulus_dbm = level;
    } else if(mode == Mode::sa) {
      active().tracking_level_dbm = level;
    } else {
      active().level_dbm = level;
    }
  } else if(id == "generator.offset") {
    active().tracking_offset_hz = clamped(number, -static_cast<double>(info.max_freq_hz), static_cast<double>(info.max_freq_hz));
  }
}

void LibreVnaDevice::conclude(WriteState &state) {
  for(auto const &[position, change] : enumerate(state.changes)) {
    auto const index = static_cast<std::size_t>(position);
    auto const &[id, wanted] = change;
    WriteResult &result = state.results.at(index);
    if(state.final.at(index) && result.outcome == Outcome::rejected) {
      continue;
    }
    result.value = value_of(id);
    result.outcome = Outcome::applied;
    result.message.clear();
    if(id == "continuous") {
      continue;
    }
    bool matches = same_value(wanted, result.value);
    auto const asked = number_of(wanted);
    auto const held = number_of(result.value);
    if(asked.has_value() && held.has_value()) {
      matches = close_enough(asked.value(), held.value());
    }
    if(is_window_id(id) && state.window.collapsed) {
      matches = false;
    }
    if(!matches) {
      result.outcome = Outcome::coerced;
      result.message = id + ": the LibreVNA holds a different value";
    }
  }
}

bool LibreVnaDevice::validate_entries(WriteState &state) {
  Mode target = mode;
  for(auto const &[id, value] : state.changes) {
    if(id == "mode" && !reject_reason(id, value, mode, current_schema).has_value()) {
      target = mode_from_id(std::get<std::string>(value)).value_or(mode);
    }
  }
  Schema const target_schema = target == mode ? current_schema : build_schema(target);
  bool shaping = false;
  for(auto const &[position, change] : enumerate(state.changes)) {
    auto const index = static_cast<std::size_t>(position);
    auto const &[id, value] = change;
    auto reason = reject_reason(id, value, id == "mode" ? mode : target, id == "mode" ? current_schema : target_schema);
    if(reason.has_value()) {
      state.reject(index, reason.value());
      continue;
    }
    state.valid.at(index) = true;
    // A shapes_data entry drops a pending cycle; `continuous` and `acquisition.limit` are copy only.
    auto const known = std::ranges::find(target_schema.parameters, id, &Parameter::id);
    shaping = shaping || (known != target_schema.parameters.end() && known->shapes_data);
  }
  return shaping;
}

WriteReport LibreVnaDevice::report_of(WriteState &state) {
  Values const &before = state.before;
  Values const &provenance_before = state.provenance_before;
  WriteReport report;
  report.results = std::move(state.results);
  for(auto const &[id, value] : snapshot()) {
    auto const held = std::ranges::find(before, id, &Values::value_type::first);
    if(held == before.end() || !same_value(held->second, value)) {
      report.changed.emplace_back(id, value);
    }
  }
  auto const provenance_after = provenance_now();
  bool const moved = provenance_after.size() != provenance_before.size() ||
                     !std::ranges::equal(provenance_after, provenance_before, [](auto const &left, auto const &right) {
                       return left.first == right.first && same_value(left.second, right.second);
                     });
  if(state.shaping_sent || moved) {
    ++settings_sequence;
  }
  report.settings_sequence = settings_sequence;
  report.schema_changed = state.schema_changed;
  return report;
}

Result<WriteReport> LibreVnaDevice::write(Values const &changes, Progress &progress) {
  Current const guard{*this, &progress};
  WriteState state{.changes = changes,
                   .before = snapshot(),
                   .provenance_before = provenance_now(),
                   .results = {},
                   .valid = std::vector<bool>(changes.size(), false),
                   .final = std::vector<bool>(changes.size(), false),
                   .window = {}};
  for(auto const &[id, value] : changes) {
    state.results.push_back(WriteResult{.id = id, .outcome = Outcome::rejected, .value = value_of(id), .message = ""});
  }
  bool const shaping = validate_entries(state);
  if(auto const done = apply_mode(state); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  if(shaping) {
    // A write with an entry of a shapes_data parameter drops the pending cycle, SetIdle when the device is not idle.
    if(auto const dropped = drop_pending(); !dropped.has_value()) {
      return std::unexpected{dropped.error()};
    }
    trace_hold.clear(); // a shapes_data write resets the hold, as the GUI's ResetLiveTraces does
    sparameter_hold.clear();
  }
  state.window = plan_window(changes, state.valid, HzRange{.low_hz = active().start_hz, .high_hz = active().stop_hz},
                             HzRange{.low_hz = static_cast<double>(info.min_freq_hz), .high_hz = static_cast<double>(info.max_freq_hz)});
  for(auto const &step : {&LibreVnaDevice::apply_sparameters, &LibreVnaDevice::apply_window}) {
    if(auto const done = (this->*step)(state); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  if(auto const done = apply_entries(state); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  // `continuous` and `acquisition.limit` are copy only and follow the entries; either write starts the acquisition
  // limit's count over.
  if(auto const index = state.find("continuous"); index.has_value()) {
    continuous = std::get<bool>(changes.at(index.value()).second);
    frames_delivered = 0;
  }
  if(auto const index = state.find("acquisition.limit"); index.has_value()) {
    acquisition_limit = static_cast<std::int64_t>(
        clamped(number_of(changes.at(index.value()).second).value_or(0.0), 0.0, static_cast<double>(max_acquisition_limit)));
    frames_delivered = 0;
  }
  conclude(state);
  schema_unannounced = false; // the report carries it
  auto report = report_of(state);
  if(std::ranges::contains(report.changed, Id{"sweeping"}, &Values::value_type::first)) {
    told_sweeping = sweeping;
  }
  return report;
}

Result<Values> LibreVnaDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  Current const guard{*this, &progress};
  if(action != "single_sweep" || mode == Mode::gen) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown action " + action, .id = action}};
  }
  armed = true;
  frames_delivered = 0; // an arm starts the acquisition limit's count over
  return Values{};
}

} // namespace rfbench::plugins::librevna
