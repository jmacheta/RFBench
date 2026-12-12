// The read of the tinySA device (doc/plugins/tinysa.md §2b, device model §4.2): the values as read, the shaping
// values a read re-queries on the device, and the frame a finished scan keeps.

#include "tinysa_internal.hpp"

#include <chrono>
#include <span>
#include <string>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

Result<void> TinySaDevice::refresh_rbw(Progress &progress) {
  auto const body = ask("rbw", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  if (auto const value_hz = parse_with_unit(value_line(*body)); value_hz.has_value()) {
    rbw_hz = *value_hz; // the device prints the resolved number even in auto mode; other text keeps the last copy (§2)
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
  if (auto const trace = parse_trace(value_line(*body)); trace.has_value()) {
    ref_level_dbm = (*trace)[0];
    scale_db_per_div = (*trace)[1];
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy (§2)
}

// The device queries a read triggers: the shaping values the plugin re-reads, the battery and the status line (§2b, §4.2).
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
    pending_frame = *kept; // read keeps the finished scan's frame for the next acquire (§2b)
  }
  const std::vector<Id> wanted = ids.empty() ? readable_ids(current_schema) : std::vector<Id>{ids.begin(), ids.end()};
  // The shaping values a read can find changed on the device (front panel): a change the plugin detects moves the
  // settings sequence too, not only a write (§6.1).
  double const rbw_before = rbw_hz;
  double const attenuation_before = attenuation_db;
  double const sweep_time_before = sweep_time_s;
  bool trace_refreshed = false; // the two display ids share one `trace` read (§2b)
  Values out;
  for (Id const &id : wanted) {
    const Parameter *parameter = find_parameter(current_schema, id);
    if (parameter == nullptr || parameter->access == Access::write) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: not a readable parameter", .id = id});
    }
    if (auto const error = refresh_for_read(id, progress, trace_refreshed); !error.has_value()) {
      return std::unexpected(error.error());
    }
    out.emplace_back(id, value_of(id));
  }
  if (rbw_hz != rbw_before || attenuation_db != attenuation_before || sweep_time_s != sweep_time_before) {
    ++settings_sequence; // a shaping change seen on the device (§6.1); frames under the old value are stale by §6.1
  }
  return out;
}

} // namespace rfbench::plugins::tinysa