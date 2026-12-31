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

struct LibreVnaDevice::Entry {
  Id const *id;
  Value const *wanted;
  std::optional<std::string> refused; // why
};

struct LibreVnaDevice::WriteState {
  std::vector<Entry> entries; // in request order
  Values before;
  Values provenance_before;
  std::vector<SweepSegment> segments; // of a valid sweep.segments
  bool window_collapsed = false;
  bool shaping = false;      // an entry is of a shapes_data parameter
  bool shaping_sent = false; // a command for such a one went out (a mode switch or the generator packet)
  bool schema_changed = false;

  /** The entries of an id that are still to be applied, in order. */
  [[nodiscard]] std::vector<Entry *> of(std::string_view id) {
    std::vector<Entry *> found;
    for(Entry &entry : entries) {
      if(*entry.id == id && !entry.refused.has_value()) {
        found.push_back(&entry);
      }
    }
    return found;
  }
};

std::optional<std::string> LibreVnaDevice::reject_reason(Id const &id, Value const &value, Mode target, Schema const &target_schema) {
  if(find_parameter(target_schema.parameters, id) == nullptr && known_in_any_mode(id)) {
    return "the LibreVNA is in the " + describe_mode(target) + " mode";
  }
  return check_change(target_schema.parameters, id, value);
}

Result<Values> LibreVnaDevice::read(std::span<Id const> ids, Progress &progress) {
  Commander::Call const call{commander, &progress};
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
    auto const answer = commander.request(PacketType::RequestDeviceStatus, PacketType::DeviceStatus);
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    auto const status = parse_device_status(answer->payload);
    if(!status.has_value()) {
      return std::unexpected{status.error()};
    }
    temp_cpu_c = static_cast<double>(status->temp_mcu); // the other fields are not filled in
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
    auto const answer = commander.request(PacketType::RequestFrequencyCorrection, PacketType::FrequencyCorrection);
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
  auto const rows = commander.read_cal_points(request_type, point_type);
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
  commander.discard_input();
  pending.reset();
  return set_idle();
}

void LibreVnaDevice::rebuild_schema() {
  current_schema = build_schema(mode);
  schema_unannounced = true;
}

Result<void> LibreVnaDevice::apply_mode(WriteState &state) {
  auto const modes = state.of("mode");
  if(modes.empty()) {
    return {};
  }
  auto const target = mode_from_id(std::get<std::string>(*modes.back()->wanted));
  if(!target.has_value() || target.value() == mode) {
    return {};
  }
  // SetIdle stops every acquisition and switches every output off.
  if(auto const done = set_idle(); !done.has_value()) {
    if(done.error().code != Code::device_error) {
      return done;
    }
    modes.back()->refused = done.error().message;
    for(auto &entry : state.entries) {
      if(!entry.refused.has_value()) {
        entry.refused = "the mode switch failed";
      }
    }
    return {};
  }
  armed = false;        // an arm was for a sweep of the old mode
  frames_delivered = 0; // the acquisition limit's count starts over with the mode
  mode = target.value();
  active().output = false; // the outputs reset with the mode
  rebuild_schema();        // at once: a later step of the write may fail, and the mode stays
  state.schema_changed = true;
  state.shaping_sent = true;
  return {};
}

void LibreVnaDevice::apply_window(WriteState &state) {
  std::vector<std::pair<Id, double>> edges;
  for(auto const &entry : state.entries) {
    if(auto const wanted = as_number(*entry.wanted); !entry.refused.has_value() && is_window_id(*entry.id) && wanted.has_value()) {
      edges.emplace_back(*entry.id, *wanted);
    }
  }
  auto const plan =
      plan_window(edges, active().start_hz, active().stop_hz,
                  WindowLimits{.low_hz = static_cast<double>(info.min_freq_hz), .high_hz = static_cast<double>(info.max_freq_hz), .step_hz = 1});
  if(!plan.written) {
    return;
  }
  if(plan.rejected) {
    for(auto &entry : state.entries) {
      if(!entry.refused.has_value() && is_window_id(*entry.id)) {
        entry.refused = "a negative span leaves no edge to keep";
      }
    }
    return;
  }
  // No command: the edges go out in the next settings packet.
  active().start_hz = plan.start_hz;
  active().stop_hz = plan.stop_hz;
  state.window_collapsed = plan.collapsed;
}

Result<void> LibreVnaDevice::send_setting_packet(Packet const &packet, WriteState &state, std::span<Entry *const> entries) {
  auto const done = commander.command(packet);
  if(!done.has_value()) {
    if(done.error().code != Code::device_error) {
      return done;
    }
    for(auto *const entry : entries) {
      entry->refused = done.error().message;
    }
    return {};
  }
  state.shaping_sent = true;
  return {};
}

std::vector<LibreVnaDevice::Entry *> LibreVnaDevice::hold_settings(WriteState &state) {
  std::vector<Entry *> generator_entries;
  for(Setting const &setting : setting_table()) {
    if((setting.modes & in_mode(mode)) == 0) {
      continue;
    }
    for(auto *const entry : state.of(setting.id)) {
      hold_value(setting, active(), *entry->wanted, info);
      if(setting.id == "rbw") {
        active().rbw_auto = false; // a written RBW stays
      }
      if(mode == Mode::gen && setting.id.starts_with("generator.")) {
        generator_entries.push_back(entry); // one packet carries all four values
      }
    }
  }
  return generator_entries;
}

Result<void> LibreVnaDevice::apply_entries(WriteState &state) {
  std::vector<Entry *> reference_entries; // set by the Reference packet
  // A refused packet leaves the device as it was, and the copies with it.
  ModeSettings const held = active();
  std::string const held_clock = clock_source;
  std::string const held_output = reference_output;
  auto const restore_reference = [&] {
    clock_source = held_clock;
    reference_output = held_output;
  };
  auto const generator_entries = hold_settings(state); // a Nack of the Generator packet refuses them
  if(!state.of("sweep.segments").empty()) {
    active().segments = state.segments;
  }
  couple();
  // The reference is the device's, not a mode's; one Reference packet carries both.
  for(auto const &[id, copy] : {std::pair{"clock.source", &clock_source}, std::pair{"reference.output", &reference_output}}) {
    for(auto *const entry : state.of(id)) {
      *copy = std::get<std::string>(*entry->wanted);
      reference_entries.push_back(entry);
    }
  }
  if(!generator_entries.empty()) {
    if(auto const done = send_setting_packet(generator_packet(), state, generator_entries); !done.has_value()) {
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
    if(generator_entries.front()->refused.has_value()) {
      active() = held;
    }
  }
  if(!reference_entries.empty()) {
    if(auto const done = send_setting_packet(reference_packet(), state, reference_entries); !done.has_value()) {
      restore_reference();
      return done;
    }
    if(reference_entries.front()->refused.has_value()) {
      restore_reference();
    }
  }
  return {};
}

std::vector<WriteResult> LibreVnaDevice::conclude(WriteState const &state) const {
  std::vector<WriteResult> results;
  for(auto const &[id, wanted, refused] : state.entries) {
    WriteResult result{.id = *id, .outcome = Outcome::rejected, .value = value_of(*id), .message = ""};
    if(refused.has_value()) {
      result.message = *id + ": " + *refused;
    } else {
      bool matches = same_value(*wanted, result.value);
      auto const asked = as_number(*wanted);
      auto const held = as_number(result.value);
      if(asked.has_value() && held.has_value()) {
        matches = close_enough(asked.value(), held.value());
      }
      matches = matches && !(is_window_id(*id) && state.window_collapsed);
      result.outcome = matches ? Outcome::applied : Outcome::coerced;
      if(!matches) {
        result.message = *id + ": the LibreVNA holds a different value";
      }
    }
    results.push_back(std::move(result));
  }
  return results;
}

void LibreVnaDevice::validate_entries(WriteState &state) {
  Mode target = mode;
  for(auto const *const entry : state.of("mode")) {
    if(!reject_reason(*entry->id, *entry->wanted, mode, current_schema).has_value()) {
      target = mode_from_id(std::get<std::string>(*entry->wanted)).value_or(mode);
    }
  }
  Schema const target_schema = target == mode ? current_schema : build_schema(target);
  for(auto &[id, wanted, refused] : state.entries) {
    bool const is_mode = *id == "mode";
    refused = reject_reason(*id, *wanted, is_mode ? mode : target, is_mode ? current_schema : target_schema);
    if(!refused.has_value() && *id == "sweep.segments") {
      auto segments = segments_from(std::get<Table>(*wanted), segment_limits(info));
      if(segments.has_value()) {
        state.segments = std::move(segments.value());
      } else {
        refused = segments.error();
      }
    }
    if(!refused.has_value()) {
      // `continuous` and `acquisition.limit` are copy only and drop no cycle.
      auto const *const known = find_parameter(target_schema.parameters, *id);
      state.shaping = state.shaping || (known != nullptr && known->shapes_data);
    }
  }
}

Result<void> LibreVnaDevice::write_entries(WriteState &state) {
  validate_entries(state);
  if(auto const done = apply_mode(state); !done.has_value()) {
    return done;
  }
  if(std::ranges::all_of(state.entries, [](Entry const &entry) { return entry.refused.has_value(); })) {
    return {}; // a refused mode switch leaves nothing to do, and no SetIdle to send again
  }
  if(state.shaping) {
    // SetIdle when the device is not idle.
    if(auto const dropped = drop_pending(); !dropped.has_value()) {
      return dropped;
    }
    trace_hold.clear(); // as the GUI's ResetLiveTraces does
    sparameter_hold.clear();
    whole_axis.reset();
  }
  apply_window(state);
  auto const channels = channels_of(mode, active());
  auto const done = apply_entries(state);
  if(channels_of(mode, active()) != channels) {
    state.schema_changed = true;
    rebuild_schema();
  }
  if(!done.has_value()) {
    return done;
  }
  // Either write starts the acquisition limit's count over.
  for(auto const *const entry : state.of("continuous")) {
    continuous = std::get<bool>(*entry->wanted);
    frames_delivered = 0;
  }
  for(auto const *const entry : state.of("acquisition.limit")) {
    acquisition_limit =
        static_cast<std::int64_t>(std::clamp(as_number(*entry->wanted).value_or(0.0), 0.0, static_cast<double>(max_acquisition_limit)));
    frames_delivered = 0;
  }
  return {};
}

void LibreVnaDevice::count_settings(WriteState const &state) {
  auto const after = provenance_now();
  bool const moved =
      after.size() != state.provenance_before.size() || !std::ranges::equal(after, state.provenance_before, [](auto const &left, auto const &right) {
        return left.first == right.first && same_value(left.second, right.second);
      });
  if(state.shaping_sent || moved) {
    ++settings_sequence;
  }
}

Result<WriteReport> LibreVnaDevice::write(Values const &changes, Progress &progress) {
  Commander::Call const call{commander, &progress};
  WriteState state{.entries = {}, .before = snapshot(), .provenance_before = provenance_now(), .segments = {}};
  for(auto const &[id, value] : changes) {
    state.entries.push_back({.id = &id, .wanted = &value, .refused = {}});
  }
  auto const done = write_entries(state);
  count_settings(state); // also after a failure: what was applied until then is in force
  if(!done.has_value()) {
    return std::unexpected{done.error()};
  }
  schema_unannounced = false; // the report carries it
  WriteReport report;
  report.results = conclude(state);
  report.changed = changed_since(state.before, snapshot());
  report.settings_sequence = settings_sequence;
  report.schema_changed = state.schema_changed;
  auto const tells = [&](char const *id, auto Flags::*flag) { // the report's receiver knows these now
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
  Commander::Call const call{commander, &progress};
  if(action != "single_sweep" || mode == Mode::gen) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "librevna: unknown action " + action, .id = action}};
  }
  armed = true;
  frames_delivered = 0; // an arm starts the acquisition limit's count over
  return Values{};
}

} // namespace rfbench::plugins::librevna
