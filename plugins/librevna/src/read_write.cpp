// The device reports nothing but its status: the answers come from the plugin's copies, and a write clamps where the GUI does.

#include "librevna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr double absolute_tolerance = 1e-6;
constexpr double relative_tolerance = 1e-9;
bool close_enough(double wanted, double held) { return std::abs(wanted - held) <= absolute_tolerance + (relative_tolerance * std::abs(wanted)); }

std::string describe_mode(Mode mode) {
  std::string text{mode_id(mode)};
  std::ranges::replace(text, '_', ' ');
  return text;
}

// Hz from 10 Hz steps, dB from 0.01 dB steps (FW Cal.cpp:15).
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
  Values before;
  Values provenance_before;
  std::vector<WriteResult> results;
  std::vector<bool> valid; // the entry passed the checks and is applied
  std::vector<bool> final; // the entry's result is set (rejected or applied)
  WindowPlan window;
  std::vector<SweepSegment> segments; // of a valid write of sweep.segments
  bool shaping_sent = false;          // the write sent a command for a shapes_data parameter (a mode switch or the generator packet)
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

std::optional<std::string> LibreVnaDevice::reject_reason(Id const &id, Value const &value, Mode target, Schema const &target_schema) {
  if(find_parameter(target_schema.parameters, id) == nullptr && known_in_any_mode(id)) {
    return "the LibreVNA is in the " + describe_mode(target) + " mode";
  }
  return check_change(target_schema.parameters, id, value);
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
    if(find_parameter(current_schema.parameters, id) == nullptr) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown parameter " + id, .id = id}};
    }
  }
  bool const asks_status =
      everything || std::ranges::any_of(wanted, [](Id const &id) { return id.starts_with("status.") || id.starts_with("temperature."); });
  if(asks_status) {
    // A pending sweep stays pending: datapoints that arrive during the read join it.
    auto const answer = request(PacketType::RequestDeviceStatus, PacketType::DeviceStatus);
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    auto const status = parse_device_status(answer->payload);
    if(!status.has_value()) {
      return std::unexpected{status.error()};
    }
    apply_status(status.value());
  }
  // The stored values cannot change in a session: a read of everything fetches them once, one by name again.
  auto const due = [&](char const *id, bool held) { return std::ranges::contains(ids, Id{id}) || (everything && !held); };
  if(due("calibration.source", calibration_source.has_value())) {
    if(auto const done = fetch_table(calibration_source, PacketType::RequestSourceCal, PacketType::SourceCalPoint); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  if(due("calibration.receiver", calibration_receiver.has_value())) {
    if(auto const done = fetch_table(calibration_receiver, PacketType::RequestReceiverCal, PacketType::ReceiverCalPoint); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  if(due("frequency.correction", frequency_correction.has_value())) {
    auto const answer = request(PacketType::RequestFrequencyCorrection, PacketType::FrequencyCorrection);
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

Result<void> LibreVnaDevice::fetch_table(std::optional<device::Table> &slot, PacketType request_type, PacketType point_type) {
  auto const rows = read_cal_points(request_type, point_type);
  if(!rows.has_value()) {
    return std::unexpected{rows.error()};
  }
  slot = cal_table(rows.value());
  return {};
}

Result<void> LibreVnaDevice::drop_pending() {
  if(!pending.has_value() && !flags.sweeping) {
    return {};
  }
  link->discard_input();
  pending.reset();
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
  // SetIdle stops every acquisition and switches every output off.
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
  frames_delivered = 0; // the acquisition limit's count starts over with the mode
  mode = target.value();
  active().output = false; // the outputs reset with the mode
  rebuild_schema();        // at once: a later step of the write may fail, and the mode stays
  state.schema_changed = true;
  state.shaping_sent = true;
  return {};
}

Result<void> LibreVnaDevice::apply_sparameters(WriteState &state) {
  // The two entries that change the stream's channels.
  for(std::string_view const id : {"s_parameters.select", "trace[2].enabled"}) {
    auto const index = state.find(id);
    Setting const *const setting = setting_of(id, mode);
    if(!index.has_value() || setting == nullptr) {
      continue;
    }
    state.final.at(index.value()) = true;
    state.results.at(index.value()).outcome = Outcome::applied;
    auto const before = channels_of(mode, active());
    hold_value(*setting, active(), state.changes.at(index.value()).second, info);
    if(channels_of(mode, active()) != before) {
      state.schema_changed = true;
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
  // No command: the edges go out in the next settings packet.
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
  // A refused packet leaves the device as it was, and the copies with it.
  ModeSettings const held = active();
  std::string const held_clock = clock_source;
  std::string const held_output = reference_output;
  auto const restore_reference = [&] {
    clock_source = held_clock;
    reference_output = held_output;
  };
  auto const take = [&](std::size_t index) {
    state.final.at(index) = true;
    state.results.at(index).outcome = Outcome::applied;
  };
  for(Setting const &setting : setting_table()) {
    auto const found = state.find(setting.id);
    if(!found.has_value() || (setting.modes & in_mode(mode)) == 0) {
      continue;
    }
    hold_value(setting, active(), state.changes.at(found.value()).second, info);
    if(setting.id == "rbw") {
      active().rbw_auto = false; // a written RBW stays
    } else if(setting.id == "rbw.auto") {
      couple_rbw();
    }
    take(found.value());
    if(mode == Mode::gen && setting.id.starts_with("generator.")) {
      generator_indices.push_back(found.value()); // one packet carries all four values
    }
  }
  if(auto const found = state.find("sweep.segments"); found.has_value()) {
    active().segments = state.segments;
    take(found.value());
  }
  // The reference is the device's, not a mode's; one Reference packet carries both.
  for(auto const &[id, copy] : {std::pair{"clock.source", &clock_source}, std::pair{"reference.output", &reference_output}}) {
    if(auto const found = state.find(id); found.has_value()) {
      *copy = std::get<std::string>(state.changes.at(found.value()).second);
      take(found.value());
      reference_indices.push_back(found.value());
    }
  }
  if(!generator_indices.empty()) {
    if(auto const done = send_setting_packet(generator_packet(), state, generator_indices); !done.has_value()) {
      // The device may have taken a switch-on whose Ack was lost: it is not left emitting. An off that is not confirmed keeps reading on.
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
    auto const asked = as_number(wanted);
    auto const held = as_number(result.value);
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
    if(!reason.has_value() && id == "sweep.segments") {
      auto segments = segments_from(std::get<Table>(value), segment_limits(info));
      if(segments.has_value()) {
        state.segments = std::move(segments.value());
      } else {
        reason = segments.error();
      }
    }
    if(reason.has_value()) {
      state.reject(index, reason.value());
      continue;
    }
    state.valid.at(index) = true;
    // `continuous` and `acquisition.limit` are copy only and drop no cycle.
    auto const *const known = find_parameter(target_schema.parameters, id);
    shaping = shaping || (known != nullptr && known->shapes_data);
  }
  return shaping;
}

Result<void> LibreVnaDevice::write_entries(WriteState &state) {
  for(auto const &[id, value] : state.changes) {
    state.results.push_back(WriteResult{.id = id, .outcome = Outcome::rejected, .value = value_of(id), .message = ""});
  }
  bool const shaping = validate_entries(state);
  if(auto const done = apply_mode(state); !done.has_value()) {
    return done;
  }
  if(shaping) {
    // SetIdle when the device is not idle.
    if(auto const dropped = drop_pending(); !dropped.has_value()) {
      return dropped;
    }
    trace_hold.clear(); // as the GUI's ResetLiveTraces does
    sparameter_hold.clear();
    whole_axis.reset();
  }
  state.window = plan_window(state.changes, state.valid, HzRange{.low_hz = active().start_hz, .high_hz = active().stop_hz},
                             HzRange{.low_hz = static_cast<double>(info.min_freq_hz), .high_hz = static_cast<double>(info.max_freq_hz)});
  for(auto const &step : {&LibreVnaDevice::apply_sparameters, &LibreVnaDevice::apply_window}) {
    if(auto const done = (this->*step)(state); !done.has_value()) {
      return done;
    }
  }
  if(auto const done = apply_entries(state); !done.has_value()) {
    return done;
  }
  // Either write starts the acquisition limit's count over.
  if(auto const index = state.find("continuous"); index.has_value()) {
    continuous = std::get<bool>(state.changes.at(index.value()).second);
    frames_delivered = 0;
  }
  if(auto const index = state.find("acquisition.limit"); index.has_value()) {
    acquisition_limit = static_cast<std::int64_t>(
        std::clamp(as_number(state.changes.at(index.value()).second).value_or(0.0), 0.0, static_cast<double>(max_acquisition_limit)));
    frames_delivered = 0;
  }
  conclude(state);
  return {};
}

void LibreVnaDevice::count_settings(WriteState const &state) {
  auto const after = provenance_now();
  bool const moved = after.size() != state.provenance_before.size() ||
                     !std::ranges::equal(after, state.provenance_before, [](auto const &left, auto const &right) {
                       return left.first == right.first && same_value(left.second, right.second);
                     });
  if(state.shaping_sent || moved) {
    ++settings_sequence;
  }
}

Result<WriteReport> LibreVnaDevice::write(Values const &changes, Progress &progress) {
  Current const guard{*this, &progress};
  WriteState state{.changes = changes,
                   .before = snapshot(),
                   .provenance_before = provenance_now(),
                   .results = {},
                   .valid = std::vector<bool>(changes.size(), false),
                   .final = std::vector<bool>(changes.size(), false),
                   .window = {},
                   .segments = {}};
  auto const done = write_entries(state);
  count_settings(state); // also after a failure: what was applied until then is in force
  if(!done.has_value()) {
    return std::unexpected{done.error()};
  }
  schema_unannounced = false; // the report carries it
  WriteReport report;
  report.results = std::move(state.results);
  report.changed = changed_since(state.before, snapshot());
  report.settings_sequence = settings_sequence;
  report.schema_changed = state.schema_changed;
  auto const tells = [&](char const *id, bool Flags::*flag) { // the report's receiver knows these now
    if(std::ranges::contains(report.changed, Id{id}, &Values::value_type::first)) {
      told.*flag = flags.*flag;
    }
  };
  tells("sweeping", &Flags::sweeping);
  tells("status.pll_unlocked", &Flags::pll_unlocked);
  tells("status.level_error", &Flags::level_error);
  tells("status.adc_overload", &Flags::adc_overload);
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
