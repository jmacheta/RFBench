// The read of the rsa plugin: the read-back list the Gets run in, and read(ids), which reads the groups its ids need
// after finishing a pending acquisition.

#include "rsa_internal.hpp"

#include <array>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

// One Get of the read-back list that stores what it reads: the group that asks for it and the id an error names.
struct Get {
  GroupFlags group;
  char const *function;
  char const *id;
  int (*call)(Api const &api, ReadBack &back);
};

namespace {

// The settings up to the trace types, in the order of the read-back list.
constexpr std::array<Get, 6> setting_gets = {{
    {.group = center_group,
     .function = "CONFIG_GetCenterFreq",
     .id = "sweep.center",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetCenterFreq(&back.center_hz)); }},
    {.group = settings_group,
     .function = "SPECTRUM_GetSettings",
     .id = "",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.SPECTRUM_GetSettings(&back.settings)); }},
    {.group = reference_group,
     .function = "CONFIG_GetReferenceLevel",
     .id = "ref_level",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetReferenceLevel(&back.reference_dbm)); }},
    {.group = attenuation_auto_group,
     .function = "CONFIG_GetAutoAttenuationEnable",
     .id = "attenuation.auto",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetAutoAttenuationEnable(&back.auto_attenuation)); }},
    {.group = attenuation_group,
     .function = "CONFIG_GetRFAttenuator",
     .id = "attenuation",
     .call =
         [](Api const &api, ReadBack &back) {
           double negative = 0;
           int const status = api.CONFIG_GetRFAttenuator(&negative);
           if(status == v::noError) {
             back.attenuation_db = std::round(-negative);
           }
           return status;
         }},
    {.group = preamp_group,
     .function = "CONFIG_GetRFPreampEnable",
     .id = "preamp",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetRFPreampEnable(&back.preamp)); }},
}};

// The trigger Gets, between the settings and the generator Gets.
constexpr std::array<Get, 5> trigger_gets = {{
    {.group = trigger_group,
     .function = "TRIG_GetTriggerMode",
     .id = "trigger.mode",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.TRIG_GetTriggerMode(&back.trigger_mode)); }},
    {.group = trigger_group,
     .function = "TRIG_GetTriggerSource",
     .id = "trigger.source",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.TRIG_GetTriggerSource(&back.trigger_source)); }},
    {.group = trigger_group,
     .function = "TRIG_GetTriggerTransition",
     .id = "trigger.slope",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.TRIG_GetTriggerTransition(&back.trigger_transition)); }},
    {.group = trigger_group,
     .function = "TRIG_GetIFPowerTriggerLevel",
     .id = "trigger.level",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.TRIG_GetIFPowerTriggerLevel(&back.trigger_level_dbm)); }},
    {.group = trigger_group,
     .function = "TRIG_GetTriggerPositionPercent",
     .id = "trigger.position",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.TRIG_GetTriggerPositionPercent(&back.trigger_position_percent)); }},
}};

// The status readings.
constexpr std::array<Get, 3> status_gets = {{
    {.group = over_temperature_group,
     .function = "DEVICE_GetOverTemperatureStatus",
     .id = "status.over_temperature",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.DEVICE_GetOverTemperatureStatus(&back.over_temperature)); }},
    {.group = warmup_group,
     .function = "ALIGN_GetWarmupStatus",
     .id = "status.warmed_up",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.ALIGN_GetWarmupStatus(&back.warmed_up)); }},
    {.group = alignment_group,
     .function = "ALIGN_GetAlignmentNeeded",
     .id = "status.alignment_needed",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.ALIGN_GetAlignmentNeeded(&back.alignment_needed)); }},
}};

// The GNSS frequency correction (mode, state, quality) and the time alignment (enable, state).
constexpr std::array<Get, 4> correction_gets = {{
    {.group = correction_group,
     .function = "CONFIG_GetModeGnssFreqRefCorrection",
     .id = "gnss.freq_correction",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetModeGnssFreqRefCorrection(&back.correction_mode)); }},
    {.group = correction_group,
     .function = "CONFIG_GetStatusGnssFreqRefCorrection",
     .id = "status.gnss_freq_correction",
     .call =
         [](Api const &api, ReadBack &back) {
           return static_cast<int>(api.CONFIG_GetStatusGnssFreqRefCorrection(&back.correction_state, &back.correction_quality));
         }},
    {.group = correction_group,
     .function = "CONFIG_GetEnableGnssTimeRefAlign",
     .id = "gnss.time_align",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetEnableGnssTimeRefAlign(&back.time_align)); }},
    {.group = correction_group,
     .function = "CONFIG_GetStatusGnssTimeRefAlign",
     .id = "status.gnss_time_aligned",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.CONFIG_GetStatusGnssTimeRefAlign(&back.time_aligned)); }},
}};

// The reference time source.
constexpr std::array<Get, 1> reference_time_gets = {{
    {.group = reference_time_group,
     .function = "REFTIME_GetReferenceTimeSource",
     .id = "status.reference_time_source",
     .call = [](Api const &api, ReadBack &back) { return static_cast<int>(api.REFTIME_GetReferenceTimeSource(&back.reference_time)); }},
}};

} // namespace

// Calls the Gets of the groups in the order of the read-back list: the settings first, then the trigger, then the
// generator, then the status readings.
Result<void> RsaDevice::refresh(GroupFlags groups) {
  for(auto const step : {&RsaDevice::refresh_settings, &RsaDevice::refresh_stream, &RsaDevice::refresh_trigger, &RsaDevice::refresh_outputs,
                         &RsaDevice::refresh_status, &RsaDevice::refresh_reference, &RsaDevice::refresh_gnss, &RsaDevice::refresh_platform}) {
    if(auto const done = (this->*step)(groups); !done.has_value()) {
      return std::unexpected{done.error()};
    }
  }
  return {};
}

// The Gets of a table whose group is asked for, in its order, up to the first that fails.
Result<void> RsaDevice::run_gets(std::span<Get const> gets, GroupFlags groups) {
  for(Get const &get : gets) {
    if((groups & get.group) == 0) {
      continue;
    }
    if(auto const checked = check(get.function, get.call(api, read_back), get.id); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  return {};
}

// The IQ stream's bandwidth and rate; read only in the mode that has them.
Result<void> RsaDevice::refresh_stream(GroupFlags groups) {
  if((groups & stream_group) == 0 || mode != Mode::iq) {
    return {};
  }
  return check("IQSTREAM_GetAcqParameters", api.IQSTREAM_GetAcqParameters(&read_back.stream_bandwidth_hz, &read_back.stream_rate_hz));
}

Result<void> RsaDevice::refresh_settings(GroupFlags groups) {
  if(auto const read = run_gets(setting_gets, groups); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  if((groups & detector_group) != 0) {
    for(auto const trace : iota(0, 3)) {
      bool enabled = false;
      v::SpectrumDetectors detector = v::SpectrumDetector_PosPeak;
      Id const id = trace == 0 ? Id{"detector"} : "trace[" + std::to_string(trace + 1) + "].detector";
      if(auto const checked =
             check("SPECTRUM_GetTraceType", api.SPECTRUM_GetTraceType(static_cast<v::SpectrumTraces>(trace), &enabled, &detector), id);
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

Result<void> RsaDevice::refresh_trigger(GroupFlags groups) { return run_gets(trigger_gets, groups); }

Result<void> RsaDevice::refresh_outputs(GroupFlags groups) {
  if((groups & generator_group) != 0 && generator_installed) {
    if(auto const checked = check("TRKGEN_GetEnable", api.TRKGEN_GetEnable(&read_back.generator_on), "generator.output"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if(read_back.generator_on) {
      if(auto const checked = check("TRKGEN_GetOutputLevel", api.TRKGEN_GetOutputLevel(&read_back.generator_dbm), "generator.level");
         !checked.has_value()) {
        return std::unexpected{checked.error()};
      }
      generator_level_copy = read_back.generator_dbm;
    }
  }
  return {};
}

Result<void> RsaDevice::refresh_status(GroupFlags groups) {
  if(auto const read = run_gets(status_gets, groups); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  if((groups & gnss_group) != 0 && gnss_installed) {
    // An unavailable status of the GNSS Get reads as "not on".
    int const status = api.GNSS_GetAntennaPower(&read_back.gnss_power);
    if(classify(status) == Kind::unavailable) {
      read_back.gnss_power = false;
    } else if(auto const checked = check("GNSS_GetAntennaPower", status, "gnss.antenna_power"); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  return {};
}

namespace {

constexpr std::size_t max_pending_nmea_bytes = 4096; // a stream without a line end is dropped beyond this

} // namespace

// The frequency reference: the source and, while the library says the external reference is not enabled (3010), no
// rate.
Result<void> RsaDevice::refresh_reference(GroupFlags groups) {
  if((groups & clock_group) == 0) {
    return {};
  }
  if(auto const checked = check("CONFIG_GetFrequencyReferenceSource", api.CONFIG_GetFrequencyReferenceSource(&read_back.ref_source), "clock.source");
     !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  double rate = 0;
  int const status = api.CONFIG_GetExternalRefFrequency(&rate);
  if(classify(status) == Kind::unavailable) {
    read_back.ref_rate_hz.reset();
  } else if(auto const checked = check("CONFIG_GetExternalRefFrequency", status, "clock.reference_rate"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  } else {
    read_back.ref_rate_hz = rate;
  }
  return {};
}

// The GNSS receiver: the switch, the satellite system and the position while it is on, then the two corrections. The
// Gets of a unit without GNSS are never called.
Result<void> RsaDevice::refresh_gnss(GroupFlags groups) {
  if(!gnss_installed) {
    return {};
  }
  if((groups & receiver_group) != 0) {
    if(auto const receiver = refresh_receiver(); !receiver.has_value()) {
      return std::unexpected{receiver.error()};
    }
  }
  if((groups & position_group) != 0 && read_back.gnss_enabled) {
    if(auto const read = read_nav_messages(); !read.has_value()) {
      return std::unexpected{read.error()};
    }
  }
  return run_gets(correction_gets, groups);
}

// The receiver switch and, while it is on, the satellite system; a receiver that is off has no system and no position.
Result<void> RsaDevice::refresh_receiver() {
  int const status = api.GNSS_GetEnable(&read_back.gnss_enabled);
  if(classify(status) == Kind::unavailable) {
    read_back.gnss_enabled = false;
  } else if(auto const checked = check("GNSS_GetEnable", status, "gps.receiver"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  read_back.gnss_system.reset();
  if(!read_back.gnss_enabled) {
    read_back.position = Position{};
    nmea_pending.clear();
    return {};
  }
  v::GNSS_SATSYS system = v::GNSS_NOSYS;
  int const system_status = api.GNSS_GetSatSystem(&system);
  if(classify(system_status) == Kind::unavailable) {
    return {};
  }
  if(auto const checked = check("GNSS_GetSatSystem", system_status, "gnss.system"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(system != v::GNSS_NOSYS) {
    read_back.gnss_system = system;
  }
  return {};
}

// Reads the receiver's message buffer (the bytes since the last call) and takes the position from the last complete GGA
// sentence in it; a status of the unavailable set is no data.
Result<void> RsaDevice::read_nav_messages() {
  int length = 0;
  char const *message = nullptr;
  int const status = api.GNSS_GetNavMessageData(&length, &message);
  if(classify(status) == Kind::unavailable) {
    return {};
  }
  if(auto const checked = check("GNSS_GetNavMessageData", status, "position.fix"); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(message != nullptr && length > 0) {
    nmea_pending.append(message, static_cast<std::size_t>(length));
  }
  std::optional<Gga> latest;
  for(std::size_t end = nmea_pending.find('\n'); end != std::string::npos; end = nmea_pending.find('\n')) {
    if(auto const gga = parse_gga(std::string_view{nmea_pending}.substr(0, end)); gga.has_value()) {
      latest = gga;
    }
    nmea_pending.erase(0, end + 1);
  }
  if(nmea_pending.size() > max_pending_nmea_bytes) {
    nmea_pending.clear();
  }
  if(latest.has_value()) {
    read_back.position = Position{};
    if(latest->quality > 0) {
      read_back.position.fix = latest->quality;
      read_back.position.latitude_deg = latest->latitude_deg;
      read_back.position.longitude_deg = latest->longitude_deg;
      read_back.position.altitude_m = latest->altitude_m;
      read_back.position.satellites = latest->satellites;
    }
  }
  return {};
}

// The reference time source and the power status; the power Get is made only on a unit that answered it at open.
Result<void> RsaDevice::refresh_platform(GroupFlags groups) {
  if(auto const read = run_gets(reference_time_gets, groups); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  if((groups & power_group) != 0 && power_installed) {
    return read_power();
  }
  return {};
}

Result<void> RsaDevice::read_power() { return check("POWER_GetStatus", api.POWER_GetStatus(&read_back.power), "status.external_power"); }

Result<Values> RsaDevice::read(std::span<Id const> ids, Progress &progress) {
  if(auto const finished = finish_pending(progress); !finished.has_value()) {
    return std::unexpected{finished.error()};
  }
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if(wanted.empty()) {
    for(Parameter const &parameter : built_schema.parameters) {
      wanted.push_back(parameter.id);
    }
  }
  GroupFlags groups = 0;
  for(Id const &id : wanted) {
    if(find_parameter(built_schema.parameters, id) == nullptr) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "rsa: not a readable parameter", .id = id}};
    }
    groups |= groups_of(id);
  }
  if(auto const refreshed = refresh(groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  Values out;
  for(Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

} // namespace rfbench::plugins::rsa
