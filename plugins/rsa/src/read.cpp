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
  if (auto const stream = refresh_stream(groups); !stream.has_value()) {
    return std::unexpected{stream.error()};
  }
  if (auto const trigger = refresh_trigger(groups); !trigger.has_value()) {
    return std::unexpected{trigger.error()};
  }
  if (auto const outputs = refresh_outputs(groups); !outputs.has_value()) {
    return std::unexpected{outputs.error()};
  }
  if (auto const status = refresh_status(groups); !status.has_value()) {
    return std::unexpected{status.error()};
  }
  if (auto const reference = refresh_reference(groups); !reference.has_value()) {
    return std::unexpected{reference.error()};
  }
  if (auto const gnss = refresh_gnss(groups); !gnss.has_value()) {
    return std::unexpected{gnss.error()};
  }
  return refresh_platform(groups);
}

// The IQ stream's bandwidth and rate (rsa.md §4 IQ mode); read only in the mode that has them.
Result<void> RsaDevice::refresh_stream(GroupFlags groups) {
  if ((groups & stream_group) == 0 || !iq_mode) {
    return {};
  }
  return check("IQSTREAM_GetAcqParameters", api.IQSTREAM_GetAcqParameters(&read_back.stream_bandwidth_hz, &read_back.stream_rate_hz));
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

namespace {

constexpr std::size_t max_pending_nmea_bytes = 4096; // a stream without a line end is dropped beyond this

} // namespace

// The frequency reference of Q7i (§2e): the source and, while the library says the external reference is not enabled
// (3010), no rate.
Result<void> RsaDevice::refresh_reference(GroupFlags groups) {
  if ((groups & clock_group) == 0) {
    return {};
  }
  if (auto const checked = check("CONFIG_GetFrequencyReferenceSource", api.CONFIG_GetFrequencyReferenceSource(&read_back.ref_source), "clock.source");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  double rate = 0;
  int const status = api.CONFIG_GetExternalRefFrequency(&rate);
  if (classify(status) == Kind::unavailable) {
    read_back.ref_rate_hz.reset();
  } else if (auto const checked = check("CONFIG_GetExternalRefFrequency", status, "clock.reference_rate"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  } else {
    read_back.ref_rate_hz = rate;
  }
  return {};
}

// The GNSS receiver of Q7i (§2e): the switch, the satellite system and the position while it is on, then the two
// corrections. The Gets of a unit without GNSS are never called.
Result<void> RsaDevice::refresh_gnss(GroupFlags groups) {
  if (!gnss_installed) {
    return {};
  }
  if ((groups & receiver_group) != 0) {
    if (auto const receiver = refresh_receiver(); !receiver.has_value()) {
      return std::unexpected{receiver.error()};
    }
  }
  if ((groups & position_group) != 0 && read_back.gnss_enabled) {
    if (auto const read = read_nav_messages(); !read.has_value()) {
      return std::unexpected{read.error()};
    }
  }
  if ((groups & correction_group) != 0) {
    return refresh_corrections();
  }
  return {};
}

// The receiver switch and, while it is on, the satellite system; a receiver that is off has no system and no position.
Result<void> RsaDevice::refresh_receiver() {
  int const status = api.GNSS_GetEnable(&read_back.gnss_enabled);
  if (classify(status) == Kind::unavailable) {
    read_back.gnss_enabled = false;
  } else if (auto const checked = check("GNSS_GetEnable", status, "gps.receiver"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  read_back.gnss_system.reset();
  if (!read_back.gnss_enabled) {
    read_back.position = Position{};
    nmea_pending.clear();
    return {};
  }
  v::GNSS_SATSYS system = v::GNSS_NOSYS;
  int const system_status = api.GNSS_GetSatSystem(&system);
  if (classify(system_status) == Kind::unavailable) {
    return {};
  }
  if (auto const checked = check("GNSS_GetSatSystem", system_status, "gnss.system"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (system != v::GNSS_NOSYS) {
    read_back.gnss_system = system;
  }
  return {};
}

// The GNSS frequency correction (mode, state, quality) and the time alignment (enable, state).
Result<void> RsaDevice::refresh_corrections() {
  if (auto const checked = check("CONFIG_GetModeGnssFreqRefCorrection", api.CONFIG_GetModeGnssFreqRefCorrection(&read_back.correction_mode),
                                 "gnss.freq_correction");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked = check("CONFIG_GetStatusGnssFreqRefCorrection",
                                 api.CONFIG_GetStatusGnssFreqRefCorrection(&read_back.correction_state, &read_back.correction_quality),
                                 "status.gnss_freq_correction");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked = check("CONFIG_GetEnableGnssTimeRefAlign", api.CONFIG_GetEnableGnssTimeRefAlign(&read_back.time_align), "gnss.time_align");
      !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  return check("CONFIG_GetStatusGnssTimeRefAlign", api.CONFIG_GetStatusGnssTimeRefAlign(&read_back.time_aligned), "status.gnss_time_aligned");
}

// Reads the receiver's message buffer (the bytes since the last call) and takes the position from the last complete GGA
// sentence in it (§4 Position); a status of the unavailable set is no data.
Result<void> RsaDevice::read_nav_messages() {
  int length = 0;
  char const *message = nullptr;
  int const status = api.GNSS_GetNavMessageData(&length, &message);
  if (classify(status) == Kind::unavailable) {
    return {};
  }
  if (auto const checked = check("GNSS_GetNavMessageData", status, "position.fix"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (message != nullptr && length > 0) {
    nmea_pending.append(message, static_cast<std::size_t>(length));
  }
  std::optional<Gga> latest;
  for (std::size_t end = nmea_pending.find('\n'); end != std::string::npos; end = nmea_pending.find('\n')) {
    if (auto const gga = parse_gga(std::string_view{nmea_pending}.substr(0, end)); gga.has_value()) {
      latest = gga;
    }
    nmea_pending.erase(0, end + 1);
  }
  if (nmea_pending.size() > max_pending_nmea_bytes) {
    nmea_pending.clear();
  }
  if (latest.has_value()) {
    read_back.position = Position{};
    if (latest->quality > 0) {
      read_back.position.fix = latest->quality;
      read_back.position.latitude_deg = latest->latitude_deg;
      read_back.position.longitude_deg = latest->longitude_deg;
      read_back.position.altitude_m = latest->altitude_m;
      read_back.position.satellites = latest->satellites;
    }
  }
  return {};
}

// The reference time source and the power status (§2e); the power Get is made only on a unit that answered it at open.
Result<void> RsaDevice::refresh_platform(GroupFlags groups) {
  if ((groups & reference_time_group) != 0) {
    if (auto const checked = check("REFTIME_GetReferenceTimeSource", api.REFTIME_GetReferenceTimeSource(&read_back.reference_time),
                                   "status.reference_time_source");
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  if ((groups & power_group) != 0 && power_installed) {
    return read_power();
  }
  return {};
}

Result<void> RsaDevice::read_power() {
  return check("POWER_GetStatus", api.POWER_GetStatus(&read_back.power), "status.external_power");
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
