#include "rsa_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

RsaDevice::Reading const *RsaDevice::reading_of(std::string_view id) {
  using Dev = RsaDevice;
  static auto const table = std::to_array<Reading>({
      {"mode", 0,
       [](Dev const &dev) {
         if(dev.mode == Mode::analyzer) {
           return Value{std::string{"analyzer"}};
         }
         return Value{std::string{dev.mode == Mode::iq ? "iq" : "dpx"}};
       }},
      {"iq.center", center_group, [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      {"iq.sample_rate", stream_group, [](Dev const &dev) { return Value{dev.read_back.stream_rate_hz}; }},
      {"iq.bandwidth", stream_group, [](Dev const &dev) { return Value{dev.read_back.stream_bandwidth_hz}; }},
      {"sweep.center", center_group, [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      // zero span: the window is the center
      {"sweep.start", settings_group, [](Dev const &dev) { return Value{dev.zero_span ? dev.read_back.center_hz : dev.read_back.settings.actualStartFreq}; }},
      {"sweep.stop", settings_group, [](Dev const &dev) { return Value{dev.zero_span ? dev.read_back.center_hz : dev.read_back.settings.actualStopFreq}; }},
      {"sweep.span", settings_group, [](Dev const &dev) { return Value{dev.zero_span ? 0.0 : dev.read_back.settings.actualStopFreq - dev.read_back.settings.actualStartFreq}; }},
      // zero span: whole samples at the IQ rate
      {"sweep_time", 0, [](Dev const &dev) { return Value{dev.zero_span && dev.read_back.iq_rate_hz > 0 ? dev.read_back.iq_length / dev.read_back.iq_rate_hz : dev.sweep_time_s}; }},
      {"sweep.points", settings_group, [](Dev const &dev) { return Value{static_cast<std::int64_t>(dev.read_back.settings.traceLength)}; }},
      {"rbw", settings_group, [](Dev const &dev) { return Value{dev.read_back.settings.actualRBW}; }},
      // not actualVBW: it reads 0 with the VBW on
      {"vbw", settings_group, [](Dev const &dev) { return Value{dev.read_back.settings.vbw}; }},
      {"vbw.enabled", settings_group, [](Dev const &dev) { return Value{dev.read_back.settings.enableVBW}; }},
      {"unit.power", settings_group, [](Dev const &dev) { return Value{name_of(units, dev.read_back.settings.verticalUnit)}; }},
      {"window", settings_group, [](Dev const &dev) { return Value{name_of(windows, dev.read_back.settings.window)}; }},
      {"ref_level", reference_group, [](Dev const &dev) { return Value{from_dbm(dev.read_back.reference_dbm, dev.read_back.settings.verticalUnit)}; }},
      {"display.range", 0, [](Dev const &dev) { return Value{dev.display_range_db}; }},
      {"attenuation.auto", attenuation_auto_group, [](Dev const &dev) { return Value{dev.read_back.auto_attenuation}; }},
      {"attenuation", attenuation_group, [](Dev const &dev) { return Value{dev.read_back.attenuation_db}; }},
      // The data sheet's rule follows the attenuation the device holds (auto included) and the center.
      {"max_input_level", center_group | attenuation_group,
       [](Dev const &dev) {
         if(dev.read_back.center_hz < safe_input_min_center_hz) {
           return Value{safe_input_low_frequency_dbm};
         }
         return Value{dev.read_back.attenuation_db >= safe_input_min_attenuation_db ? safe_input_high_dbm : safe_input_low_attenuation_dbm};
       }},
      {"preamp", preamp_group, [](Dev const &dev) { return Value{dev.read_back.preamp}; }},
      {"detector", detector_group, [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[0])}; }},
      {"trace[2].enabled", detector_group, [](Dev const &dev) { return Value{dev.read_back.trace_enabled[1]}; }},
      {"trace[2].detector", detector_group, [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[1])}; }},
      {"trace[3].enabled", detector_group, [](Dev const &dev) { return Value{dev.read_back.trace_enabled[2]}; }},
      {"trace[3].detector", detector_group, [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[2])}; }},
      {"trigger.mode", trigger_group, [](Dev const &dev) { return Value{name_of(trigger_modes, dev.read_back.trigger_mode)}; }},
      {"trigger.source", trigger_group, [](Dev const &dev) { return Value{name_of(trigger_sources, dev.read_back.trigger_source)}; }},
      {"trigger.slope", trigger_group, [](Dev const &dev) { return Value{name_of(trigger_transitions, dev.read_back.trigger_transition)}; }},
      {"trigger.level", trigger_group, [](Dev const &dev) { return Value{dev.read_back.trigger_level_dbm}; }},
      {"trigger.position", trigger_group, [](Dev const &dev) { return Value{dev.read_back.trigger_position_percent}; }},
      {"generator.output", generator_group, [](Dev const &dev) { return Value{dev.read_back.generator_on}; }},
      // The library cannot report the level while the output is off; the plugin's copy stands in.
      {"generator.level", generator_group, [](Dev const &dev) { return dev.generator_level_copy.has_value() ? Value{dev.generator_level_copy.value()} : Value{}; }},
      // the generator follows the center; the API has no generator frequency
      {"generator.frequency", center_group, [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      {"continuous", 0, [](Dev const &dev) { return Value{dev.continuous}; }},
      {"info.model", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.nomenclature)}}; }},
      {"info.serial", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.serialNum)}}; }},
      {"info.firmware", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.fwVersion)}}; }},
      {"info.fpga", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.fpgaVersion)}}; }},
      {"info.hardware", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.hwVersion)}}; }},
      {"info.api_version", 0, [](Dev const &dev) { return Value{std::string{text_of(dev.info.apiVersion)}}; }},
      {"status.over_temperature", over_temperature_group, [](Dev const &dev) { return Value{dev.read_back.over_temperature}; }},
      {"status.warmed_up", warmup_group, [](Dev const &dev) { return Value{dev.read_back.warmed_up}; }},
      {"status.alignment_needed", alignment_group, [](Dev const &dev) { return Value{dev.read_back.alignment_needed}; }},
      {"gnss.antenna_power", gnss_group, [](Dev const &dev) { return Value{dev.read_back.gnss_power}; }},
      {"clock.source", clock_group, [](Dev const &dev) { return Value{name_of(clock_sources, dev.read_back.ref_source)}; }},
      {"clock.reference_rate", clock_group, [](Dev const &dev) { return dev.read_back.ref_rate_hz.has_value() ? Value{dev.read_back.ref_rate_hz.value()} : Value{}; }},
      {"gps.receiver", receiver_group, [](Dev const &dev) { return Value{dev.read_back.gnss_enabled}; }},
      {"gnss.system", receiver_group, [](Dev const &dev) { return dev.read_back.gnss_system.has_value() ? Value{name_of(satellite_systems, dev.read_back.gnss_system.value())} : Value{}; }},
      // no value while no fix is valid
      {"position.fix", position_group | receiver_group, [](Dev const &dev) { return Value{name_of(position_fixes, dev.read_back.position.has_value() ? dev.read_back.position->quality : 0)}; }},
      {"position.latitude", position_group | receiver_group, [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->latitude_deg} : Value{}; }},
      {"position.longitude", position_group | receiver_group, [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->longitude_deg} : Value{}; }},
      {"position.altitude", position_group | receiver_group, [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->altitude_m} : Value{}; }},
      {"position.satellites", position_group | receiver_group, [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{static_cast<std::int64_t>(dev.read_back.position->satellites)} : Value{}; }},
      {"gnss.freq_correction", correction_group, [](Dev const &dev) { return Value{name_of(correction_modes, dev.read_back.correction_mode)}; }},
      {"status.gnss_freq_correction", correction_group, [](Dev const &dev) { return Value{name_of(correction_states, dev.read_back.correction_state)}; }},
      {"status.gnss_freq_quality", correction_group, [](Dev const &dev) { return Value{name_of(correction_qualities, dev.read_back.correction_quality)}; }},
      {"gnss.time_align", correction_group, [](Dev const &dev) { return Value{dev.read_back.time_align}; }},
      {"status.gnss_time_aligned", correction_group, [](Dev const &dev) { return Value{dev.read_back.time_aligned}; }},
      {"status.reference_time_source", reference_time_group, [](Dev const &dev) { return Value{name_of(reference_time_sources, dev.read_back.reference_time)}; }},
      {"status.external_power", power_group, [](Dev const &dev) { return Value{dev.read_back.power.externalPowerPresent}; }},
      {"status.battery_present", power_group, [](Dev const &dev) { return Value{dev.read_back.power.batteryPresent}; }},
      {"status.battery_level", power_group, [](Dev const &dev) { return Value{dev.read_back.power.batteryChargeLevel}; }},
      {"status.battery_charging", power_group, [](Dev const &dev) { return Value{dev.read_back.power.batteryCharging}; }},
      {"status.battery_over_temperature", power_group, [](Dev const &dev) { return Value{dev.read_back.power.batteryOverTemperature}; }},
      {"status.battery_error", power_group, [](Dev const &dev) { return Value{dev.read_back.power.batteryHardwareError}; }},
      {"status.adc_overrange", 0, [](Dev const &dev) { return Value{dev.read_back.adc_overrange}; }},
      {"status.ref_osc_unlock", 0, [](Dev const &dev) { return Value{dev.read_back.ref_osc_unlock}; }},
      {"status.low_supply", 0, [](Dev const &dev) { return Value{dev.read_back.low_supply}; }},
      {"status.data_lost", 0, [](Dev const &dev) { return Value{dev.read_back.data_lost}; }},
      {"status.event_overrange", 0, [](Dev const &dev) { return Value{dev.read_back.event_overrange}; }},
      {"status.event_trigger", 0, [](Dev const &dev) { return Value{dev.read_back.event_trigger}; }},
      {"status.event_1pps", 0, [](Dev const &dev) { return Value{dev.read_back.event_1pps}; }},
  });
  auto const *const found = std::ranges::find(table, id, &Reading::id);
  return found == table.end() ? nullptr : found;
}

GroupFlags RsaDevice::groups_of(std::string_view id) {
  Reading const *const reading = reading_of(id);
  return reading == nullptr ? GroupFlags{0} : reading->groups;
}

Value RsaDevice::value_of(Id const &id) const {
  if(mode == Mode::dpx) {
    if(auto value = dpx_value_of(id); value.has_value()) {
      return std::move(*value);
    }
  }
  Reading const *const reading = reading_of(id);
  return reading == nullptr ? Value{} : reading->held(*this);
}

} // namespace rfbench::plugins::rsa
