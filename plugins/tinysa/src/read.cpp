#include "tinysa_internal.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

Result<void> TinySaDevice::refresh_rbw(Progress &progress) {
  auto const body = ask("rbw", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(auto const value_hz = parse_with_unit(value_line(*body)); value_hz.has_value()) {
    rbw_hz = *value_hz; // the device prints the resolved number even in auto mode; other text keeps the last copy
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_attenuation(Progress &progress) {
  auto const body = ask("attenuate", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(auto const value_db = parse_with_unit(value_line(*body)); value_db.has_value()) {
    attenuation_db = *value_db;
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_sweep_time(Progress &progress) {
  auto const body = ask("sweeptime", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  sweep_time_s = parse_sweep_time(value_line(*body));
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_trace(Progress &progress) {
  auto const body = ask("trace", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  // One line per configured trace; trace 1's is the first.
  if(auto const trace = parse_trace(first_line(*body)); trace.has_value()) {
    ref_level_dbm = (*trace)[0];
    scale_db_per_div = (*trace)[1];
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy
}

Result<void> TinySaDevice::refresh_ext_gain(Progress &progress) {
  auto const body = ask("ext_gain", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(auto const value_db = parse_with_unit(value_line(*body)); value_db.has_value()) {
    ext_gain_db = value_db; // below the usage line
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_calc(Progress &progress) {
  auto const body = ask("calc 1", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  std::string mode{value_line(*body)}; // in caps
  std::ranges::transform(mode, mode.begin(), [](unsigned char byte) { return static_cast<char>(std::tolower(byte)); });
  Parameter const *const trace_mode = find_parameter(current_schema.parameters, "trace[1].mode");
  if(trace_mode != nullptr && std::ranges::contains(trace_mode->choices, mode, &Choice::id)) {
    calc_mode = mode;
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy
}

Result<void> TinySaDevice::refresh_battery(Progress &progress) {
  auto const body = ask("vbat", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  battery_v = parse_with_unit(value_line(*body)).value_or(battery_v);
  last_vbat = std::chrono::steady_clock::now();
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_status(Progress &progress) {
  auto const body = ask("status", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  status = std::string{trim(*body)};
  return Result<void>{};
}

// The device measures on its own sweeps, which every scan of the plugin interrupts: one is run to its end (the device then
// pauses), the values are read and the sweep is resumed.
Result<void> TinySaDevice::refresh_channel_power(Progress &progress) {
  channel_power_dbm.reset();
  auto const sweep = std::chrono::milliseconds(static_cast<std::int64_t>(sweep_time_s * 2000)) + std::chrono::seconds(2);
  auto const waited = ask("waitscan 1", progress, sweep);
  auto const body = waited.has_value() ? ask("channel", progress) : waited;
  auto const resumed = ask("resume", progress); // also after a failure: the device is not left paused
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(!resumed.has_value()) {
    return std::unexpected(resumed.error());
  }
  channel_power_dbm = parse_channels(*body);
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_for_read(Id const &id, Progress &progress, bool &trace_refreshed) {
  if(id == "rbw") {
    return refresh_rbw(progress);
  }
  if(id == "attenuation") {
    return refresh_attenuation(progress);
  }
  if(id == "sweep_time" || id == "generator.sweep.time") {
    return refresh_sweep_time(progress);
  }
  if((id == "ref_level" || id == "display.range") && !trace_refreshed) {
    trace_refreshed = true;
    return refresh_trace(progress);
  }
  if(id == "ext_gain") {
    return refresh_ext_gain(progress);
  }
  if(id == "trace[1].mode") {
    return refresh_calc(progress);
  }
  if(id == "generator.modulation.ctcss") {
    return refresh_ctcss(progress);
  }
  if(id == "battery") {
    return refresh_battery(progress);
  }
  if(id == "status") {
    return refresh_status(progress);
  }
  return Result<void>{};
}

void TinySaDevice::note_changes(bool filled_counts) {
  Values now;
  bool changed = false;
  for(Parameter const &parameter : current_schema.parameters) {
    if(!parameter.shapes_data || parameter.access == Access::write) {
      continue;
    }
    Value value = value_of(parameter.id);
    if(auto const *const old = find_value(sequenced, parameter.id); old != nullptr) {
      bool const known = !std::holds_alternative<std::monostate>(value);
      bool const filled = std::holds_alternative<std::monostate>(*old);
      // Also a known value that the device reset: it may differ now.
      changed = changed || ((known ? filled_counts || !filled : !filled) && !same_value(value, *old));
    }
    now.emplace_back(parameter.id, std::move(value));
  }
  sequenced = std::move(now);
  if(changed) {
    ++settings_sequence;
    pending_frame.reset();
  }
}

Result<Values> TinySaDevice::read(std::span<Id const> ids, Progress &progress) {
  auto values = read_values(ids, progress);
  note_changes(false); // a change made on the front panel, also when a later query failed
  return values;
}

Result<Values> TinySaDevice::read_values(std::span<Id const> ids, Progress &progress) {
  if(auto const kept = keep_pending_scan(progress); !kept.has_value()) {
    return std::unexpected(kept.error());
  }
  std::vector<Id> const wanted = ids.empty() ? readable_ids(current_schema) : std::vector<Id>{ids.begin(), ids.end()};
  bool channels_refreshed = false; // the three powers share one device sweep
  bool trace_refreshed = false;    // the two display ids share one `trace` read
  Values out;
  for(Id const &id : wanted) {
    Parameter const *parameter = find_parameter(current_schema.parameters, id);
    if(parameter == nullptr || parameter->access == Access::write) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: not a readable parameter", .id = id});
    }
    if(auto const error = refresh_for_read(id, progress, trace_refreshed); !error.has_value()) {
      return std::unexpected(error.error());
    }
    if(measuring() && !channels_refreshed && id.starts_with("measurement.") && id.ends_with("_power")) {
      if(auto const error = refresh_channel_power(progress); !error.has_value()) {
        return std::unexpected(error.error());
      }
      channels_refreshed = true;
    }
    out.emplace_back(id, value_of(id));
  }
  return out;
}

} // namespace rfbench::plugins::tinysa
