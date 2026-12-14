// The read of the rsa plugin (doc/plugins/rsa.md §2e): the read-back list the Gets run in, and read(ids), which reads
// the groups its ids need after finishing a pending acquisition.

#include "rsa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

// Calls the Gets of the groups in the order of the read-back list (§2e): the settings first, then the trigger, then
// the generator, then the status readings.
Result<void> RsaDevice::refresh(GroupFlags groups) {
  if (auto const settings = refresh_settings(groups); !settings.has_value()) {
    return std::unexpected{settings.error()};
  }
  if (auto const trigger = refresh_trigger(groups); !trigger.has_value()) {
    return std::unexpected{trigger.error()};
  }
  if (auto const outputs = refresh_outputs(groups); !outputs.has_value()) {
    return std::unexpected{outputs.error()};
  }
  return refresh_status(groups);
}

Result<void> RsaDevice::refresh_settings(GroupFlags groups) {
  if ((groups & center_group) != 0) {
    if (auto const checked = check("CONFIG_GetCenterFreq", api.CONFIG_GetCenterFreq(&read_back.center_hz), "sweep.center"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & settings_group) != 0) {
    if (auto const checked = check("SPECTRUM_GetSettings", api.SPECTRUM_GetSettings(&read_back.settings)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & reference_group) != 0) {
    if (auto const checked = check("CONFIG_GetReferenceLevel", api.CONFIG_GetReferenceLevel(&read_back.reference_dbm), "ref_level");
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & attenuation_auto_group) != 0) {
    if (auto const checked =
            check("CONFIG_GetAutoAttenuationEnable", api.CONFIG_GetAutoAttenuationEnable(&read_back.auto_attenuation), "attenuation.auto");
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & attenuation_group) != 0) {
    double negative = 0;
    if (auto const checked = check("CONFIG_GetRFAttenuator", api.CONFIG_GetRFAttenuator(&negative), "attenuation"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    read_back.attenuation_db = std::round(-negative);
  }
  if ((groups & preamp_group) != 0) {
    if (auto const checked = check("CONFIG_GetRFPreampEnable", api.CONFIG_GetRFPreampEnable(&read_back.preamp), "preamp"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & detector_group) != 0) {
    for (auto const trace : iota(0, 3)) {
      bool enabled = false;
      v::SpectrumDetectors detector = v::SpectrumDetector_PosPeak;
      Id const id = trace == 0 ? Id{"detector"} : "trace[" + std::to_string(trace + 1) + "].detector";
      if (auto const checked = check("SPECTRUM_GetTraceType", api.SPECTRUM_GetTraceType(static_cast<v::SpectrumTraces>(trace), &enabled, &detector), id);
          !checked.has_value()) {
        return std::unexpected{checked.error()};
      }
      auto const slot = static_cast<std::size_t>(trace);
      read_back.trace_enabled[slot] = trace == 0 || enabled; // trace 1 is always in the stream
      read_back.trace_detector[slot] = detector;
    }
  }
  return {};
}

// The trigger Gets of Q7h (rsa.md §2e), between the settings and the generator Gets of the read-back list.
Result<void> RsaDevice::refresh_trigger(GroupFlags groups) {
  if ((groups & trigger_group) == 0) {
    return {};
  }
  if (auto const checked = check("TRIG_GetTriggerMode", api.TRIG_GetTriggerMode(&read_back.trigger_mode), "trigger.mode"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked = check("TRIG_GetTriggerSource", api.TRIG_GetTriggerSource(&read_back.trigger_source), "trigger.source"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked =
          check("TRIG_GetTriggerTransition", api.TRIG_GetTriggerTransition(&read_back.trigger_transition), "trigger.slope");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked = check("TRIG_GetIFPowerTriggerLevel", api.TRIG_GetIFPowerTriggerLevel(&read_back.trigger_level_dbm), "trigger.level");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked =
          check("TRIG_GetTriggerPositionPercent", api.TRIG_GetTriggerPositionPercent(&read_back.trigger_position_percent), "trigger.position");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  return {};
}

Result<void> RsaDevice::refresh_outputs(GroupFlags groups) {
  if ((groups & generator_group) != 0 && generator_installed) {
    if (auto const checked = check("TRKGEN_GetEnable", api.TRKGEN_GetEnable(&read_back.generator_on), "generator.output"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if (read_back.generator_on) {
      if (auto const checked = check("TRKGEN_GetOutputLevel", api.TRKGEN_GetOutputLevel(&read_back.generator_dbm), "generator.level");
          !checked.has_value()) {
        return std::unexpected{checked.error()};
      }
      generator_level_copy = read_back.generator_dbm;
    }
  }
  return {};
}

Result<void> RsaDevice::refresh_status(GroupFlags groups) {
  if ((groups & over_temperature_group) != 0) {
    if (auto const checked =
            check("DEVICE_GetOverTemperatureStatus", api.DEVICE_GetOverTemperatureStatus(&read_back.over_temperature), "status.over_temperature");
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & warmup_group) != 0) {
    if (auto const checked = check("ALIGN_GetWarmupStatus", api.ALIGN_GetWarmupStatus(&read_back.warmed_up), "status.warmed_up"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & alignment_group) != 0) {
    if (auto const checked = check("ALIGN_GetAlignmentNeeded", api.ALIGN_GetAlignmentNeeded(&read_back.alignment_needed), "status.alignment_needed");
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & gnss_group) != 0 && gnss_installed) {
    // An unavailable status of the GNSS Get reads as "not on" (§2e).
    int const status = api.GNSS_GetAntennaPower(&read_back.gnss_power);
    if (classify(status) == Kind::unavailable) {
      read_back.gnss_power = false;
    } else if (auto const checked = check("GNSS_GetAntennaPower", status, "gnss.antenna_power"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  return {};
}

Result<Values> RsaDevice::read(std::span<const Id> ids, Progress &progress) {
  if (auto const finished = finish_pending(progress); !finished.has_value()) {
    return std::unexpected{finished.error()};
  }
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if (wanted.empty()) {
    for (Parameter const &parameter : built_schema.parameters) {
      wanted.push_back(parameter.id);
    }
  }
  GroupFlags groups = 0;
  for (Id const &id : wanted) {
    bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; });
    if (!known) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "rsa: not a readable parameter", .id = id}};
    }
    groups |= groups_of(id);
  }
  if (auto const refreshed = refresh(groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  Values out;
  for (Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

} // namespace rfbench::plugins::rsa
