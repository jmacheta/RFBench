#include "rsa_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

namespace {

constexpr std::array mode_names = {"analyzer", "iq", "dpx"}; // in the order of Mode

} // namespace

RsaDevice::Reading const *RsaDevice::reading_of(std::string_view id) {
  using Dev = RsaDevice;
  static auto const table = std::to_array<Reading>({
      {.id = "mode", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{mode_names.at(static_cast<std::size_t>(dev.mode))}}; }},
      {.id = "iq.center", .groups = center_group, .held = [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      {.id = "iq.sample_rate", .groups = stream_group, .held = [](Dev const &dev) { return Value{dev.read_back.stream_rate_hz}; }},
      {.id = "iq.bandwidth", .groups = stream_group, .held = [](Dev const &dev) { return Value{dev.read_back.stream_bandwidth_hz}; }},
      {.id = "sweep.center", .groups = center_group, .held = [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      // zero span: the window is the center
      {.id = "sweep.start", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.zero_span ? dev.read_back.center_hz : dev.read_back.settings.actualStartFreq}; }},
      {.id = "sweep.stop", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.zero_span ? dev.read_back.center_hz : dev.read_back.settings.actualStopFreq}; }},
      {.id = "sweep.span", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.zero_span ? 0.0 : dev.read_back.settings.actualStopFreq - dev.read_back.settings.actualStartFreq}; }},
      // zero span: whole samples at the IQ rate
      {.id = "sweep_time", .groups = 0, .held = [](Dev const &dev) { return Value{dev.zero_span && dev.read_back.iq_rate_hz > 0 ? dev.read_back.iq_length / dev.read_back.iq_rate_hz : dev.sweep_time_s}; }},
      {.id = "sweep.points", .groups = settings_group, .held = [](Dev const &dev) { return Value{static_cast<std::int64_t>(dev.read_back.settings.traceLength)}; }},
      {.id = "rbw", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.zero_span ? dev.read_back.iq_bandwidth_hz : dev.read_back.settings.actualRBW}; }},
      // not actualVBW: it reads 0 with the VBW on
      {.id = "vbw", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.read_back.settings.vbw}; }},
      {.id = "vbw.enabled", .groups = settings_group, .held = [](Dev const &dev) { return Value{dev.read_back.settings.enableVBW}; }},
      {.id = "unit.power", .groups = settings_group, .held = [](Dev const &dev) { return Value{name_of(units, dev.read_back.settings.verticalUnit)}; }},
      {.id = "window", .groups = settings_group, .held = [](Dev const &dev) { return Value{name_of(windows, dev.read_back.settings.window)}; }},
      {.id = "ref_level", .groups = reference_group, .held = [](Dev const &dev) { return Value{from_dbm(dev.read_back.reference_dbm, dev.level_unit(dev.read_back.settings.verticalUnit))}; }},
      {.id = "display.range", .groups = 0, .held = [](Dev const &dev) { return Value{dev.display_range_db}; }},
      {.id = "attenuation.auto", .groups = attenuation_auto_group, .held = [](Dev const &dev) { return Value{dev.read_back.auto_attenuation}; }},
      {.id = "attenuation", .groups = attenuation_group, .held = [](Dev const &dev) { return Value{dev.read_back.attenuation_db}; }},
      // The data sheet's rule follows the attenuation the device holds (auto included) and the center.
      {.id = "max_input_level", .groups = center_group | attenuation_group,
       .held = [](Dev const &dev) {
         if(dev.read_back.center_hz < safe_input_min_center_hz) {
           return Value{safe_input_low_frequency_dbm};
         }
         return Value{dev.read_back.attenuation_db >= safe_input_min_attenuation_db ? safe_input_high_dbm : safe_input_low_attenuation_dbm};
       }},
      {.id = "preamp", .groups = preamp_group, .held = [](Dev const &dev) { return Value{dev.read_back.preamp}; }},
      {.id = "detector", .groups = detector_group, .held = [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[0])}; }},
      {.id = "trace[2].enabled", .groups = detector_group, .held = [](Dev const &dev) { return Value{dev.read_back.trace_enabled[1]}; }},
      {.id = "trace[2].detector", .groups = detector_group, .held = [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[1])}; }},
      {.id = "trace[3].enabled", .groups = detector_group, .held = [](Dev const &dev) { return Value{dev.read_back.trace_enabled[2]}; }},
      {.id = "trace[3].detector", .groups = detector_group, .held = [](Dev const &dev) { return Value{name_of(detectors, dev.read_back.trace_detector[2])}; }},
      {.id = "trigger.mode", .groups = trigger_group, .held = [](Dev const &dev) { return Value{name_of(trigger_modes, dev.read_back.trigger_mode)}; }},
      {.id = "trigger.source", .groups = trigger_group, .held = [](Dev const &dev) { return Value{name_of(trigger_sources, dev.read_back.trigger_source)}; }},
      {.id = "trigger.slope", .groups = trigger_group, .held = [](Dev const &dev) { return Value{name_of(trigger_transitions, dev.read_back.trigger_transition)}; }},
      {.id = "trigger.level", .groups = trigger_group, .held = [](Dev const &dev) { return Value{dev.read_back.trigger_level_dbm}; }},
      {.id = "trigger.position", .groups = trigger_group, .held = [](Dev const &dev) { return Value{dev.read_back.trigger_position_percent}; }},
      {.id = "generator.output", .groups = generator_group, .held = [](Dev const &dev) { return Value{dev.read_back.generator_on}; }},
      // The library cannot report the level while the output is off; the plugin's copy stands in.
      {.id = "generator.level", .groups = generator_group, .held = [](Dev const &dev) { return dev.generator_level_copy.has_value() ? Value{dev.generator_level_copy.value()} : Value{}; }},
      // the generator follows the center; the API has no generator frequency
      {.id = "generator.frequency", .groups = center_group, .held = [](Dev const &dev) { return Value{dev.read_back.center_hz}; }},
      {.id = "continuous", .groups = 0, .held = [](Dev const &dev) { return Value{dev.continuous}; }},
      {.id = "info.model", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.nomenclature)}}; }},
      {.id = "info.serial", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.serialNum)}}; }},
      {.id = "info.firmware", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.fwVersion)}}; }},
      {.id = "info.fpga", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.fpgaVersion)}}; }},
      {.id = "info.hardware", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.hwVersion)}}; }},
      {.id = "info.api_version", .groups = 0, .held = [](Dev const &dev) { return Value{std::string{text_of(dev.info.apiVersion)}}; }},
      {.id = "status.over_temperature", .groups = over_temperature_group, .held = [](Dev const &dev) { return Value{dev.read_back.over_temperature}; }},
      {.id = "status.warmed_up", .groups = warmup_group, .held = [](Dev const &dev) { return Value{dev.read_back.warmed_up}; }},
      {.id = "status.alignment_needed", .groups = alignment_group, .held = [](Dev const &dev) { return Value{dev.read_back.alignment_needed}; }},
      {.id = "gnss.antenna_power", .groups = gnss_group, .held = [](Dev const &dev) { return Value{dev.read_back.gnss_power}; }},
      {.id = "clock.source", .groups = clock_group, .held = [](Dev const &dev) { return Value{name_of(clock_sources, dev.read_back.ref_source)}; }},
      {.id = "clock.reference_rate", .groups = clock_group, .held = [](Dev const &dev) { return dev.read_back.ref_rate_hz.has_value() ? Value{dev.read_back.ref_rate_hz.value()} : Value{}; }},
      {.id = "gps.receiver", .groups = receiver_group, .held = [](Dev const &dev) { return Value{dev.read_back.gnss_enabled}; }},
      {.id = "gnss.system", .groups = receiver_group, .held = [](Dev const &dev) { return dev.read_back.gnss_system.has_value() ? Value{name_of(satellite_systems, dev.read_back.gnss_system.value())} : Value{}; }},
      // no value while no fix is valid
      {.id = "position.fix", .groups = position_group | receiver_group, .held = [](Dev const &dev) { return Value{name_of(position_fixes, dev.read_back.position.has_value() ? dev.read_back.position->quality : 0)}; }},
      {.id = "position.latitude", .groups = position_group | receiver_group, .held = [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->latitude_deg} : Value{}; }},
      {.id = "position.longitude", .groups = position_group | receiver_group, .held = [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->longitude_deg} : Value{}; }},
      {.id = "position.altitude", .groups = position_group | receiver_group, .held = [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{dev.read_back.position->altitude_m} : Value{}; }},
      {.id = "position.satellites", .groups = position_group | receiver_group, .held = [](Dev const &dev) { return dev.read_back.position.has_value() ? Value{static_cast<std::int64_t>(dev.read_back.position->satellites)} : Value{}; }},
      {.id = "gnss.freq_correction", .groups = correction_group, .held = [](Dev const &dev) { return Value{name_of(correction_modes, dev.read_back.correction_mode)}; }},
      {.id = "status.gnss_freq_correction", .groups = correction_group, .held = [](Dev const &dev) { return Value{name_of(correction_states, dev.read_back.correction_state)}; }},
      {.id = "status.gnss_freq_quality", .groups = correction_group, .held = [](Dev const &dev) { return Value{name_of(correction_qualities, dev.read_back.correction_quality)}; }},
      {.id = "gnss.time_align", .groups = correction_group, .held = [](Dev const &dev) { return Value{dev.read_back.time_align}; }},
      {.id = "status.gnss_time_aligned", .groups = correction_group, .held = [](Dev const &dev) { return Value{dev.read_back.time_aligned}; }},
      {.id = "status.reference_time_source", .groups = reference_time_group, .held = [](Dev const &dev) { return Value{name_of(reference_time_sources, dev.read_back.reference_time)}; }},
      {.id = "status.external_power", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.externalPowerPresent}; }},
      {.id = "status.battery_present", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.batteryPresent}; }},
      {.id = "status.battery_level", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.batteryChargeLevel}; }},
      {.id = "status.battery_charging", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.batteryCharging}; }},
      {.id = "status.battery_over_temperature", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.batteryOverTemperature}; }},
      {.id = "status.battery_error", .groups = power_group, .held = [](Dev const &dev) { return Value{dev.read_back.power.batteryHardwareError}; }},
      {.id = "status.adc_overrange", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.adc_overrange}; }},
      {.id = "status.ref_osc_unlock", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.ref_osc_unlock}; }},
      {.id = "status.low_supply", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.low_supply}; }},
      {.id = "status.data_lost", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.data_lost}; }},
      {.id = "status.event_overrange", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.event_overrange}; }},
      {.id = "status.event_trigger", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.event_trigger}; }},
      {.id = "status.event_1pps", .groups = 0, .held = [](Dev const &dev) { return Value{dev.read_back.event_1pps}; }},
  });
  std::span<Reading const> const rows{table}; // an array's iterator is no pointer with MSVC
  auto const found = std::ranges::find(rows, id, &Reading::id);
  return found == rows.end() ? nullptr : &*found;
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
