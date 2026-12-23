// The read of the tinySA device: the values as read, the shaping values a read re-queries on the device, and the frame
// a finished scan keeps.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

Result<void> TinySaDevice::refresh_rbw(Progress &progress) {
  auto const body = ask("rbw", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (auto const value_hz = parse_with_unit(value_line(*body)); value_hz.has_value()) {
    rbw_hz = *value_hz; // the device prints the resolved number even in auto mode; other text keeps the last copy
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_attenuation(Progress &progress) {
  auto const body = ask("attenuate", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (auto const value_db = parse_with_unit(value_line(*body)); value_db.has_value()) {
    attenuation_db = *value_db;
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_sweep_time(Progress &progress) {
  auto const body = ask("sweeptime", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (auto const seconds = parse_with_unit(value_line(*body)); seconds.has_value()) {
    sweep_time_s = *seconds;
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_trace(Progress &progress) {
  auto const body = ask("trace", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  // The reply carries one line per configured trace; the values are trace 1's, the first line.
  if (auto const trace = parse_trace(first_line(*body)); trace.has_value()) {
    ref_level_dbm = (*trace)[0];
    scale_db_per_div = (*trace)[1];
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy
}

Result<void> TinySaDevice::refresh_ext_gain(Progress &progress) {
  auto const body = ask("ext_gain", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (auto const value_db = parse_with_unit(value_line(*body)); value_db.has_value()) {
    ext_gain_db = value_db; // the device prints the usage line and the value; the value line is the last
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_calc(Progress &progress) {
  auto const body = ask("calc 1", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  std::string mode{value_line(*body)}; // the device prints the current mode in caps
  std::ranges::transform(mode, mode.begin(), [](unsigned char byte) { return static_cast<char>(std::tolower(byte)); });
  if (std::ranges::find(calc_modes, std::string_view{mode}) != calc_modes.end()) {
    calc_mode = mode;
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy
}

// The device computes the channel powers on its own sweeps, which every scan of the plugin interrupts: one of them is run to
// its end (the device then pauses), the values are read and the device's sweep is resumed.
Result<void> TinySaDevice::refresh_channel_power(Progress &progress) {
  channel_power_dbm.reset();
  auto const sweep = std::chrono::milliseconds(static_cast<std::int64_t>(sweep_time_s * 2000)) + std::chrono::seconds(2);
  auto const waited = ask("waitscan 1", progress, sweep);
  auto const body = waited.has_value() ? ask("channel", progress) : waited;
  auto const resumed = ask("resume", progress); // also after a failure: the device is not left paused
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (!resumed.has_value()) {
    return std::unexpected(resumed.error());
  }
  channel_power_dbm = parse_channels(*body);
  return Result<void>{};
}

// The device queries a read triggers: the shaping values the plugin re-reads, the battery and the status line.
Result<void> TinySaDevice::refresh_for_read(Id const &id, Progress &progress, bool &trace_refreshed) {
  if (id == "rbw") {
    if (auto const error = refresh_rbw(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  } else if (id == "attenuation") {
    if (auto const error = refresh_attenuation(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  } else if (id == "sweep_time") {
    if (auto const error = refresh_sweep_time(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  } else if (id == "ref_level" || id == "display.range") {
    if (!trace_refreshed) {
      if (auto const error = refresh_trace(progress); !error.has_value()) {
        return std::unexpected(error.error());
      }
      trace_refreshed = true;
    }
  } else if (id == "ext_gain") {
    if (auto const error = refresh_ext_gain(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  } else if (id == "trace[1].mode") {
    if (auto const error = refresh_calc(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  } else if (id == "battery") {
    auto const body = ask("vbat", progress);
    if (!body.has_value()) {
      return std::unexpected(body.error());
    }
    if (auto const volts = parse_with_unit(value_line(*body)); volts.has_value()) {
      battery_v = *volts;
    }
    last_vbat = std::chrono::steady_clock::now();
  } else if (id == "status") {
    auto const body = ask("status", progress);
    if (!body.has_value()) {
      return std::unexpected(body.error());
    }
    status = std::string{trim(*body)};
  }
  return Result<void>{};
}

Result<Values> TinySaDevice::read(std::span<const Id> ids, Progress &progress) {
  auto const kept = finish_scan(progress);
  if (!kept.has_value()) {
    return std::unexpected(kept.error());
  }
  if (kept.has_value()) {
    pending_frame = *kept; // read keeps the finished scan's frame for the next acquire
  }
  const std::vector<Id> wanted = ids.empty() ? readable_ids(current_schema) : std::vector<Id>{ids.begin(), ids.end()};
  // The shaping values a read can find changed on the device (front panel): a change the plugin detects moves the
  // settings sequence too, not only a write.
  double const rbw_before = rbw_hz;
  bool channels_refreshed = false; // the three powers share one device sweep
  double const attenuation_before = attenuation_db;
  double const sweep_time_before = sweep_time_s;
  std::optional<double> const ext_gain_before = ext_gain_db;
  std::optional<std::string> const calc_before = calc_mode;
  bool trace_refreshed = false; // the two display ids share one `trace` read
  Values out;
  for (Id const &id : wanted) {
    const Parameter *parameter = find_parameter(current_schema, id);
    if (parameter == nullptr || parameter->access == Access::write) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: not a readable parameter", .id = id});
    }
    if (auto const error = refresh_for_read(id, progress, trace_refreshed); !error.has_value()) {
      return std::unexpected(error.error());
    }
    if (measuring() && !channels_refreshed && id.starts_with("measurement.") && id.ends_with("_power")) {
      if (auto const error = refresh_channel_power(progress); !error.has_value()) {
        return std::unexpected(error.error());
      }
      channels_refreshed = true;
    }
    out.emplace_back(id, value_of(id));
  }
  // ext_gain and the trace mode hold no value until this read fills them; filling an unknown value is not a change the
  // device made, so only a value that was already held and moved counts.
  if (rbw_hz != rbw_before || attenuation_db != attenuation_before || sweep_time_s != sweep_time_before ||
      (ext_gain_before.has_value() && ext_gain_db != ext_gain_before) ||
      (calc_before.has_value() && calc_mode != calc_before)) {
    ++settings_sequence; // a shaping change seen on the device; frames under the old value are stale
  }
  return out;
}

} // namespace rfbench::plugins::tinysa