#include "rsa_internal.hpp"

#include <algorithm>
#include <array>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

Parameter make_parameter(Id const &id, std::string const &label, std::string description, Type type, Access access, std::string unit, bool shapes,
                         std::string tag) {
  Parameter parameter = described(param(id, label, type, std::move(unit), std::move(tag), shapes), std::move(description));
  parameter.access = access;
  return parameter;
}

void add_choices(Parameter &parameter, std::span<Named const> table) {
  for(Named const &named : table) {
    parameter.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.tag_value});
  }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-value table, the branches are the schema's parameters; splitting it would only scatter the table
Value RsaDevice::value_of(Id const &id) const {
  v::Spectrum_Settings const &settings = read_back.settings;
  if(id == "mode") {
    if(mode == Mode::analyzer) {
      return Value{std::string{"analyzer"}};
    }
    return Value{std::string{mode == Mode::iq ? "iq" : "dpx"}};
  }
  if(mode == Mode::dpx) {
    if(auto value = dpx_value_of(id); value.has_value()) {
      return std::move(*value);
    }
  }
  if(id == "iq.center") {
    return Value{read_back.center_hz};
  }
  if(id == "iq.sample_rate") {
    return Value{read_back.stream_rate_hz};
  }
  if(id == "iq.bandwidth") {
    return Value{read_back.stream_bandwidth_hz};
  }
  if(id == "sweep.center") {
    return Value{read_back.center_hz};
  }
  if(id == "sweep.start") {
    return Value{zero_span ? read_back.center_hz : settings.actualStartFreq}; // zero span: the window is the center
  }
  if(id == "sweep.stop") {
    return Value{zero_span ? read_back.center_hz : settings.actualStopFreq};
  }
  if(id == "sweep.span") {
    return Value{zero_span ? 0.0 : settings.actualStopFreq - settings.actualStartFreq};
  }
  if(id == "sweep_time") {
    // Zero span: whole samples at the IQ rate.
    return Value{zero_span && read_back.iq_rate_hz > 0 ? read_back.iq_length / read_back.iq_rate_hz : sweep_time_s};
  }
  if(id == "sweep.points") {
    return Value{static_cast<std::int64_t>(settings.traceLength)};
  }
  if(id == "rbw") {
    return Value{settings.actualRBW};
  }
  if(id == "vbw") {
    return Value{settings.vbw}; // not actualVBW: it reads 0 with the VBW on
  }
  if(id == "vbw.enabled") {
    return Value{settings.enableVBW};
  }
  if(id == "unit.power") {
    return Value{name_of(units, settings.verticalUnit)};
  }
  if(id == "window") {
    return Value{name_of(windows, settings.window)};
  }
  if(id == "ref_level") {
    return Value{from_dbm(read_back.reference_dbm, settings.verticalUnit)};
  }
  if(id == "display.range") {
    return Value{display_range_db};
  }
  if(id == "attenuation.auto") {
    return Value{read_back.auto_attenuation};
  }
  if(id == "attenuation") {
    return Value{read_back.attenuation_db};
  }
  if(id == "max_input_level") {
    // The data sheet's rule follows the attenuation the device holds (auto included) and the center.
    if(read_back.center_hz < safe_input_min_center_hz) {
      return Value{safe_input_low_frequency_dbm};
    }
    return Value{read_back.attenuation_db >= safe_input_min_attenuation_db ? safe_input_high_dbm : safe_input_low_attenuation_dbm};
  }
  if(id == "preamp") {
    return Value{read_back.preamp};
  }
  if(id == "detector") {
    return Value{name_of(detectors, read_back.trace_detector[0])};
  }
  for(std::size_t const slot : {1U, 2U}) {
    std::string const prefix = "trace[" + std::to_string(slot + 1) + "].";
    if(id == prefix + "enabled") {
      return Value{read_back.trace_enabled[slot]};
    }
    if(id == prefix + "detector") {
      return Value{name_of(detectors, read_back.trace_detector[slot])};
    }
  }
  if(id == "trigger.mode") {
    return Value{name_of(trigger_modes, read_back.trigger_mode)};
  }
  if(id == "trigger.source") {
    return Value{name_of(trigger_sources, read_back.trigger_source)};
  }
  if(id == "trigger.slope") {
    return Value{name_of(trigger_transitions, read_back.trigger_transition)};
  }
  if(id == "trigger.level") {
    return Value{read_back.trigger_level_dbm};
  }
  if(id == "trigger.position") {
    return Value{read_back.trigger_position_percent};
  }
  if(id == "generator.output") {
    return Value{read_back.generator_on};
  }
  if(id == "generator.level") {
    // The library cannot report the level while the output is off; the plugin's copy stands in.
    if(generator_level_copy.has_value()) {
      return Value{generator_level_copy.value()};
    }
    return Value{};
  }
  if(id == "generator.frequency") {
    return Value{read_back.center_hz}; // the generator follows the center; the API has no generator frequency
  }
  if(id == "continuous") {
    return Value{continuous};
  }
  if(id == "info.model") {
    return Value{std::string{text_of(info.nomenclature)}};
  }
  if(id == "info.serial") {
    return Value{std::string{text_of(info.serialNum)}};
  }
  if(id == "info.firmware") {
    return Value{std::string{text_of(info.fwVersion)}};
  }
  if(id == "info.fpga") {
    return Value{std::string{text_of(info.fpgaVersion)}};
  }
  if(id == "info.hardware") {
    return Value{std::string{text_of(info.hwVersion)}};
  }
  if(id == "info.api_version") {
    return Value{std::string{text_of(info.apiVersion)}};
  }
  if(id == "status.over_temperature") {
    return Value{read_back.over_temperature};
  }
  if(id == "status.warmed_up") {
    return Value{read_back.warmed_up};
  }
  if(id == "status.alignment_needed") {
    return Value{read_back.alignment_needed};
  }
  if(id == "gnss.antenna_power") {
    return Value{read_back.gnss_power};
  }
  return reference_value_of(id);
}

// The values of the reference rows: the reference, the GNSS receiver and its position, the reference time, the power
// status and the flags of the last frame.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-value table like value_of
Value RsaDevice::reference_value_of(Id const &id) const {
  if(id == "clock.source") {
    return Value{name_of(clock_sources, read_back.ref_source)};
  }
  if(id == "clock.reference_rate") {
    return read_back.ref_rate_hz.has_value() ? Value{read_back.ref_rate_hz.value()} : Value{};
  }
  if(id == "gps.receiver") {
    return Value{read_back.gnss_enabled};
  }
  if(id == "gnss.system") {
    return read_back.gnss_system.has_value() ? Value{name_of(satellite_systems, read_back.gnss_system.value())} : Value{};
  }
  Position const &position = read_back.position;
  if(id == "position.fix") {
    return Value{name_of(position_fixes, position.fix)};
  }
  if(id == "position.latitude") {
    return position.latitude_deg.has_value() ? Value{position.latitude_deg.value()} : Value{};
  }
  if(id == "position.longitude") {
    return position.longitude_deg.has_value() ? Value{position.longitude_deg.value()} : Value{};
  }
  if(id == "position.altitude") {
    return position.altitude_m.has_value() ? Value{position.altitude_m.value()} : Value{};
  }
  if(id == "position.satellites") {
    return position.satellites.has_value() ? Value{position.satellites.value()} : Value{};
  }
  if(id == "gnss.freq_correction") {
    return Value{name_of(correction_modes, read_back.correction_mode)};
  }
  if(id == "status.gnss_freq_correction") {
    return Value{name_of(correction_states, read_back.correction_state)};
  }
  if(id == "status.gnss_freq_quality") {
    return Value{name_of(correction_qualities, read_back.correction_quality)};
  }
  if(id == "gnss.time_align") {
    return Value{read_back.time_align};
  }
  if(id == "status.gnss_time_aligned") {
    return Value{read_back.time_aligned};
  }
  if(id == "status.reference_time_source") {
    return Value{name_of(reference_time_sources, read_back.reference_time)};
  }
  return power_or_flag_value_of(id);
}

Value RsaDevice::power_or_flag_value_of(Id const &id) const {
  v::POWER_INFO const &power = read_back.power;
  if(id == "status.external_power") {
    return Value{power.externalPowerPresent};
  }
  if(id == "status.battery_present") {
    return Value{power.batteryPresent};
  }
  if(id == "status.battery_level") {
    return Value{power.batteryChargeLevel};
  }
  if(id == "status.battery_charging") {
    return Value{power.batteryCharging};
  }
  if(id == "status.battery_over_temperature") {
    return Value{power.batteryOverTemperature};
  }
  if(id == "status.battery_error") {
    return Value{power.batteryHardwareError};
  }
  if(id == "status.adc_overrange") {
    return Value{read_back.adc_overrange};
  }
  if(id == "status.ref_osc_unlock") {
    return Value{read_back.ref_osc_unlock};
  }
  if(id == "status.low_supply") {
    return Value{read_back.low_supply};
  }
  if(id == "status.data_lost") {
    return Value{read_back.data_lost};
  }
  if(id == "status.event_overrange") {
    return Value{read_back.event_overrange};
  }
  if(id == "status.event_trigger") {
    return Value{read_back.event_trigger};
  }
  if(id == "status.event_1pps") {
    return Value{read_back.event_1pps};
  }
  return Value{};
}

Values RsaDevice::snapshot() const {
  Values out;
  for(Parameter const &parameter : built_schema.parameters) {
    out.emplace_back(parameter.id, value_of(parameter.id));
  }
  return out;
}

Values RsaDevice::provenance_now() const {
  Values out;
  for(Parameter const &parameter : built_schema.parameters) {
    if(parameter.shapes_data) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

void RsaDevice::add_reference_parameters(std::vector<Parameter> &list) const {
  auto source = make_parameter("clock.source", "Clock source",
                               "the frequency reference the analyzer locks to; a source the device cannot lock to reads back as it was.",
                               Type::choice, Access::read_write, "", false, "");
  add_choices(source, clock_sources);
  list.push_back(std::move(source));
  list.push_back(make_parameter("clock.reference_rate", "Reference rate",
                                "the frequency of the external reference; no value while the source is not external.", Type::real, Access::read, "Hz",
                                false, ""));
  list.back().applies_when = AppliesWhen{.id = "clock.source", .values = {"external"}};
  auto reference_time = make_parameter("status.reference_time_source", "Reference time source", "where the analyzer's reference time comes from.",
                                       Type::choice, Access::read, "", false, "");
  add_choices(reference_time, reference_time_sources);
  list.push_back(std::move(reference_time));
  if(gnss_installed) {
    auto const first_gnss = list.size();
    list.push_back(make_parameter("gnss.antenna_power", "GNSS antenna power", "the bias voltage at the GNSS antenna input.", Type::boolean,
                                  Access::read_write, "", false, ""));
    list.push_back(make_parameter("gps.receiver", "GPS receiver", "the GNSS receiver is on; the position and the corrections need it.", Type::boolean,
                                  Access::read_write, "", false, ""));
    auto system = make_parameter("gnss.system", "GNSS system", "the satellite systems the receiver uses; no value while the receiver is off.",
                                 Type::choice, Access::read_write, "", false, "");
    add_choices(system, satellite_systems);
    system.applies_when = AppliesWhen{.id = "gps.receiver", .values = {"true"}};
    list.push_back(std::move(system));
    auto correction = make_parameter("gnss.freq_correction", "GNSS frequency correction", "how the GNSS receiver corrects the reference frequency.",
                                     Type::choice, Access::read_write, "", false, "");
    add_choices(correction, correction_modes);
    list.push_back(std::move(correction));
    auto state = make_parameter("status.gnss_freq_correction", "GNSS correction state", "what the frequency correction is doing.", Type::choice,
                                Access::read, "", false, "");
    add_choices(state, correction_states);
    list.push_back(std::move(state));
    auto quality = make_parameter("status.gnss_freq_quality", "GNSS correction quality", "the quality of the frequency correction.", Type::choice,
                                  Access::read, "", false, "");
    add_choices(quality, correction_qualities);
    list.push_back(std::move(quality));
    list.push_back(make_parameter("gnss.time_align", "GNSS time alignment", "aligns the reference time to the GNSS time.", Type::boolean,
                                  Access::read_write, "", false, ""));
    list.push_back(make_parameter("status.gnss_time_aligned", "GNSS time aligned", "the reference time is aligned to the GNSS time.", Type::boolean,
                                  Access::read, "", false, ""));
    auto latitude = make_parameter("position.latitude", "Latitude", "the latitude the GNSS receiver reports; no value while there is no fix.",
                                   Type::real, Access::read, "°", false, "device.position");
    latitude.ranges = {Range{.min = -max_latitude_deg, .max = max_latitude_deg, .step = 0}};
    list.push_back(std::move(latitude));
    auto longitude = make_parameter("position.longitude", "Longitude", "the longitude the GNSS receiver reports; no value while there is no fix.",
                                    Type::real, Access::read, "°", false, "device.position");
    longitude.ranges = {Range{.min = -max_longitude_deg, .max = max_longitude_deg, .step = 0}};
    list.push_back(std::move(longitude));
    list.push_back(make_parameter("position.altitude", "Altitude", "the altitude in m above sea level; no value while there is no fix.", Type::real,
                                  Access::read, "m", false, "device.position"));
    auto fix = make_parameter("position.fix", "Fix", "the fix state: `none` while no GGA sentence reports a fix, else the NMEA fix quality.",
                              Type::choice, Access::read, "", false, "device.position");
    add_choices(fix, position_fixes);
    list.push_back(std::move(fix));
    list.push_back(make_parameter("position.satellites", "Satellites", "the satellites in use; no value while there is no fix.", Type::integer,
                                  Access::read, "", false, "device.position"));
    for(Parameter &parameter : list | std::views::drop(first_gnss)) {
      if(parameter.tag.empty()) {
        parameter.group = "position";
      }
    }
  }
  if(power_installed) {
    list.push_back(
        make_parameter("status.external_power", "External power", "external power is connected.", Type::boolean, Access::read, "", false, ""));
    list.push_back(
        make_parameter("status.battery_present", "Battery present", "a battery is installed.", Type::boolean, Access::read, "", false, ""));
    auto level = make_parameter("status.battery_level", "Battery level", "the battery charge.", Type::real, Access::read, "%", false, "");
    level.ranges = {Range{.min = 0, .max = 100, .step = 0}};
    list.push_back(std::move(level));
    list.push_back(
        make_parameter("status.battery_charging", "Battery charging", "the battery is charging.", Type::boolean, Access::read, "", false, ""));
    list.push_back(make_parameter("status.battery_over_temperature", "Battery over temperature", "the battery is too hot.", Type::boolean,
                                  Access::read, "", false, "device.fault"));
    list.push_back(make_parameter("status.battery_error", "Battery error", "the battery or its charger reports a hardware error.", Type::boolean,
                                  Access::read, "", false, "device.fault"));
  }
  for(auto const &[id, label, description] : std::array<std::array<char const *, 3>, 7>{
          {{"status.adc_overrange", "ADC overrange", "the last frame's ADC overranged."},
           {"status.ref_osc_unlock", "Reference oscillator unlocked", "the reference oscillator was not locked during the last frame."},
           {"status.low_supply", "Low supply voltage", "the supply voltage was low during the last frame."},
           {"status.data_lost", "Data lost", "the last frame lost ADC data."},
           {"status.event_overrange", "Overrange event", "the device's overrange event after the last frame."},
           {"status.event_trigger", "Trigger event", "the device's trigger event after the last frame."},
           {"status.event_1pps", "1PPS event", "the device's 1PPS event after the last frame."}}}) {
    // The events report what happened; the rest of these say something is wrong.
    std::string const tag = std::string_view{id}.starts_with("status.event_") ? "" : "device.fault";
    list.push_back(make_parameter(id, label, description, Type::boolean, Access::read, "", false, tag));
  }
}

// The spectrum parameters and stream give way to those of the IQ stream; the others stay.
Schema RsaDevice::build_iq_schema(Schema schema) const {
  std::erase_if(schema.parameters, [](Parameter const &parameter) {
    Id const &id = parameter.id;
    return id.starts_with("sweep.") || id.starts_with("trace[") || id == "sweep_time" || id == "rbw" || id == "window" || id == "vbw" ||
           id == "vbw.enabled" || id == "unit.power" || id == "display.range" || id == "detector" || id == "continuous";
  });
  std::vector<Parameter> stream_parameters;
  auto center =
      make_parameter("iq.center", "Center", "the center frequency of the IQ stream.", Type::real, Access::read_write, "Hz", true, "iq.center");
  center.ranges = {Range{.min = min_center_hz, .max = max_center_hz, .step = 0}};
  stream_parameters.push_back(std::move(center));
  auto rate = make_parameter("iq.sample_rate", "Sample rate", "the sample rate, 56 MS/s / 2^N; a write sets the widest bandwidth of the rate.",
                             Type::real, Access::read_write, "Hz", true, "iq.sample_rate");
  for(int step = stream_rate_steps - 1; step >= 0; --step) { // ascending
    rate.allowed.push_back(stream_max_rate_hz / static_cast<double>(1U << static_cast<unsigned>(step)));
  }
  stream_parameters.push_back(std::move(rate));
  auto bandwidth = make_parameter("iq.bandwidth", "Bandwidth", "the IQ bandwidth; the library picks the lowest rate that holds it.", Type::real,
                                  Access::read_write, "Hz", true, "");
  bandwidth.ranges = {Range{.min = read_back.stream_min_bandwidth_hz, .max = read_back.stream_max_bandwidth_hz, .step = 0}};
  bandwidth.log_scale = true;
  bandwidth.group = "bandwidth";
  stream_parameters.push_back(std::move(bandwidth));
  schema.parameters.insert(schema.parameters.begin() + 1, std::make_move_iterator(stream_parameters.begin()),
                           std::make_move_iterator(stream_parameters.end()));
  std::erase_if(schema.actions, [](Action const &action) { return action.id == "single_sweep"; });
  schema.streams.clear();
  Stream receiver;
  receiver.id = "rx";
  receiver.label = "IQ";
  receiver.kind = StreamKind::iq;
  receiver.channels = {"rx[1]"};
  schema.streams.push_back(std::move(receiver));
  return schema;
}

Schema RsaDevice::build_schema() const {
  Schema schema;
  schema.device_label =
      "Tektronix " + std::string{text_of(info.nomenclature)} + " " + serial + " (firmware " + std::string{text_of(info.fwVersion)} + ")";
  double const max_span = limits.maxSpan;
  double const edge_low = std::max(0.0, min_center_hz - (max_span / 2));
  double const edge_high = max_center_hz + (max_span / 2);

  auto const make = make_parameter;
  auto &list = schema.parameters;

  auto mode_choice =
      make("mode", "Mode", "the analyzer sweeps the spectrum, the IQ mode streams samples, DPX shows the real-time persistence spectrum.",
           Type::choice, Access::read_write, "", true, "device.mode");
  mode_choice.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""}, Choice{.id = "iq", .label = "IQ", .tag_value = ""},
                         Choice{.id = "dpx", .label = "DPX", .tag_value = ""}};
  list.push_back(std::move(mode_choice));

  auto center = make("sweep.center", "Center", "the middle of the sweep window.", Type::real, Access::read_write, "Hz", true, "spectrum.center");
  center.ranges = {Range{.min = min_center_hz, .max = max_center_hz, .step = 0}};
  list.push_back(std::move(center));
  auto start = make("sweep.start", "Start", "the low edge of the sweep window; a write sets center and span.", Type::real, Access::read_write, "Hz",
                    true, "spectrum.start");
  start.ranges = {Range{.min = edge_low, .max = edge_high, .step = 0}};
  list.push_back(std::move(start));
  auto stop = make("sweep.stop", "Stop", "the high edge of the sweep window; a write sets center and span.", Type::real, Access::read_write, "Hz",
                   true, "spectrum.stop");
  stop.ranges = {Range{.min = edge_low, .max = edge_high, .step = 0}};
  list.push_back(std::move(stop));
  auto span = make("sweep.span", "Span", "the width of the sweep window; 0 is zero span, the level at the center against time.", Type::real,
                   Access::read_write, "Hz", true, "spectrum.span");
  span.ranges = {Range{.min = 0.0, .max = limits.maxSpan, .step = 0}}; // 0, or minSpan and more (a span between is coerced up)
  list.push_back(std::move(span));
  auto sweep_time = make("sweep_time", "Sweep time", "the length of one zero-span sweep; the level over it is the frame.", Type::real,
                         Access::read_write, "s", true, "spectrum.sweep_time");
  sweep_time.ranges = {Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0}};
  list.push_back(std::move(sweep_time));
  auto points = make("sweep.points", "Points", "points per trace; the library accepts odd counts only.", Type::integer, Access::read_write, "", true,
                     "spectrum.points");
  points.ranges = {
      Range{.min = static_cast<double>(limits.minTraceLength), .max = static_cast<double>(limits.maxTraceLength), .step = 2}}; // odd counts only
  list.push_back(std::move(points));
  auto rbw = make("rbw", "RBW", "the resolution bandwidth of the window set below; the library rounds it.", Type::real, Access::read_write, "Hz",
                  true, "spectrum.rbw");
  rbw.ranges = {Range{.min = limits.minRBW, .max = limits.maxRBW, .step = 0}};
  rbw.log_scale = true;
  list.push_back(std::move(rbw));
  auto window = make("window", "Window", "the FFT window; the RBW is that of this window.", Type::choice, Access::read_write, "", true, "");
  add_choices(window, windows);
  window.group = "bandwidth";
  list.push_back(std::move(window));
  auto vbw = make("vbw", "VBW", "the video bandwidth; it applies while vbw.enabled is on (the library has no automatic VBW).", Type::real,
                  Access::read_write, "Hz", true, "spectrum.vbw");
  vbw.ranges = {Range{.min = limits.minVBW, .max = limits.maxVBW, .step = 0}};
  vbw.log_scale = true;
  vbw.applies_when = AppliesWhen{.id = "vbw.enabled", .values = {"true"}};
  list.push_back(std::move(vbw));
  list.push_back(make("vbw.enabled", "VBW enabled", "applies the video bandwidth to the trace.", Type::boolean, Access::read_write, "", true, ""));
  list.back().group = "bandwidth";
  auto unit = make("unit.power", "Unit", "the unit of the level axis; the reference level and the frames follow it.", Type::choice,
                   Access::read_write, "", true, "spectrum.level_unit");
  add_choices(unit, units);
  list.push_back(std::move(unit));
  auto const level_unit = read_back.settings.verticalUnit;
  auto reference = make("ref_level", "Reference level", "the top of the input range; alone it barely moves the noise floor.", Type::real,
                        Access::read_write, name_of(units, level_unit), true, "spectrum.ref_level");
  reference.ranges = {Range{.min = from_dbm(min_ref_level_dbm, level_unit), .max = from_dbm(max_ref_level_dbm, level_unit), .step = 0}};
  list.push_back(std::move(reference));
  auto display_range = make("display.range", "Display range", "the level span from the reference level down.", Type::real, Access::read_write, "dB",
                            false, "spectrum.display_range");
  display_range.ranges = {Range{.min = min_display_range_db, .max = max_display_range_db, .step = 0}};
  list.push_back(std::move(display_range));
  list.push_back(make("attenuation.auto", "Attenuation auto", "the library picks the input attenuator from the reference level.", Type::boolean,
                      Access::read_write, "", true, ""));
  list.back().auto_of = "attenuation";
  list.back().group = "amplitude";
  auto attenuation = make("attenuation", "Attenuation", "the input attenuator in whole dB; it changes the noise floor by 1 to 2 dB.", Type::real,
                          Access::read_write, "dB", true, "spectrum.attenuation");
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = 1}};
  list.push_back(std::move(attenuation));
  list.push_back(make("max_input_level", "Max input level",
                      "the maximum safe input power of the data sheet; it follows the attenuation and the center.", Type::real, Access::read, "dBm",
                      false, "device.max_input_level"));
  list.push_back(make("preamp", "Preamp", "the RF preamplifier; it lowers the noise floor by about 20 dB (not below a reference level of -50 dBm).",
                      Type::boolean, Access::read_write, "", true, "spectrum.preamp"));
  auto detector = make("detector", "Detector", "what trace 1 holds per point; RMS is the library's AverageVRMS (the RMS of the voltage).",
                       Type::choice, Access::read_write, "", true, "spectrum.detector");
  add_choices(detector, detectors);
  list.push_back(std::move(detector));
  for(int const trace : {2, 3}) {
    std::string const prefix = "trace[" + std::to_string(trace) + "].";
    list.push_back(make(prefix + "enabled", "Trace " + std::to_string(trace), "adds this trace to the spectrum stream.", Type::boolean,
                        Access::read_write, "", true, "spectrum.trace_enabled"));
    auto trace_detector =
        make(prefix + "detector", "Trace " + std::to_string(trace) + " detector", "what trace " + std::to_string(trace) + " holds per point.",
             Type::choice, Access::read_write, "", true, "spectrum.detector");
    add_choices(trace_detector, detectors);
    list.push_back(std::move(trace_detector));
  }
  // Not verified on the bench.
  auto trigger_mode = make("trigger.mode", "Trigger mode", "free-running acquisition or one that waits for its trigger.", Type::choice,
                           Access::read_write, "", true, "spectrum.trigger");
  auto trigger_source = make("trigger.source", "Trigger source", "what the trigger waits for: the external input or the IF power level.",
                             Type::choice, Access::read_write, "", true, "spectrum.trigger");
  auto trigger_slope = make("trigger.slope", "Trigger slope", "the edge the external trigger trips on.", Type::choice, Access::read_write, "", true,
                            "spectrum.trigger");
  add_choices(trigger_mode, trigger_modes);
  add_choices(trigger_source, trigger_sources);
  add_choices(trigger_slope, trigger_transitions);
  trigger_source.applies_when = AppliesWhen{.id = "trigger.mode", .values = {"normal"}};
  trigger_slope.applies_when = AppliesWhen{.id = "trigger.source", .values = {"external", "video"}};
  list.push_back(std::move(trigger_mode));
  list.push_back(std::move(trigger_source));
  list.push_back(std::move(trigger_slope));
  auto trigger_level = make("trigger.level", "Trigger level", "the IF power the video trigger trips at; the library reports no range.", Type::real,
                            Access::read_write, "dBm", true, "spectrum.trigger");
  trigger_level.applies_when = AppliesWhen{.id = "trigger.source", .values = {"video"}};
  list.push_back(std::move(trigger_level));
  auto trigger_position = make("trigger.position", "Trigger position", "where in the acquired record the trigger point sits, in percent.", Type::real,
                               Access::read_write, "%", true, "spectrum.trigger");
  trigger_position.ranges = {Range{.min = 0, .max = 100, .step = 0}}; // the plugin's range
  trigger_position.applies_when = AppliesWhen{.id = "trigger.mode", .values = {"normal"}};
  list.push_back(std::move(trigger_position));
  if(generator_installed) {
    list.push_back(
        make("generator.output", "Output", "the tracking generator output.", Type::boolean, Access::read_write, "", true, "generator.output"));
    list.push_back(make("generator.level", "Level", "the output level; the library clamps levels below -43 dBm.", Type::real, Access::read_write,
                        "dBm", true, "generator.level"));
    list.push_back(make("generator.frequency", "Frequency", "the generator carrier; it follows the center frequency.", Type::real, Access::read, "Hz",
                        true, "generator.frequency"));
  }
  list.push_back(make("continuous", "Continuous", "false: the analyzer acquires only after a single sweep is armed.", Type::boolean,
                      Access::read_write, "", false, "spectrum.continuous"));
  for(auto const &[id, label] : std::array<std::pair<char const *, char const *>, 6>{{{"info.model", "Model"},
                                                                                      {"info.serial", "Serial number"},
                                                                                      {"info.firmware", "Firmware"},
                                                                                      {"info.fpga", "FPGA"},
                                                                                      {"info.hardware", "Hardware"},
                                                                                      {"info.api_version", "API version"}}}) {
    list.push_back(make(id, label, std::string{"the "} + label + " the analyzer reports at open.", Type::text, Access::read, "", false, ""));
  }
  list.push_back(make("status.over_temperature", "Over temperature", "the analyzer reports it is too hot; the library gives no degrees.",
                      Type::boolean, Access::read, "", false, "device.fault"));
  list.push_back(
      make("status.warmed_up", "Warmed up", "the analyzer has reached its operating temperature.", Type::boolean, Access::read, "", false, ""));
  list.push_back(make("status.alignment_needed", "Alignment needed", "the library asks for an alignment (always true after the preset).",
                      Type::boolean, Access::read, "", false, ""));
  add_reference_parameters(list);
  // The web UI places the untagged parameters in its chips by these groups; the rest is setup.
  for(Parameter &parameter : list) {
    if(parameter.tag.empty() && parameter.group.empty()) {
      parameter.group = "setup";
    }
  }
  schema.groups = {Group{.id = "bandwidth", .label = "Bandwidth", .parent = ""}, Group{.id = "amplitude", .label = "Amplitude", .parent = ""},
                   Group{.id = "position", .label = "Position", .parent = ""}, Group{.id = "setup", .label = "Setup", .parent = ""}};

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one acquisition.";
  single.cancellable = true;
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  Action align;
  align.id = "align";
  align.label = "Align";
  align.description = "runs the analyzer's internal alignment.";
  align.prompt = "Runs the internal alignment (about 2 s); the acquisition stops while it runs.";
  align.long_running = false;
  align.cancellable = false;
  schema.actions.push_back(std::move(align));

  Action store_reference;
  store_reference.id = "store_reference";
  store_reference.label = "Store reference";
  store_reference.description = "keeps the present frequency reference for the clock source \"User setting\", until the device is closed.";
  schema.actions.push_back(std::move(store_reference));

  Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {"trace[1]"};
  if(read_back.trace_enabled[1]) {
    spectrum.channels.emplace_back("trace[2]");
  }
  if(read_back.trace_enabled[2]) {
    spectrum.channels.emplace_back("trace[3]");
  }
  schema.streams.push_back(std::move(spectrum));
  if(mode == Mode::iq) {
    schema = build_iq_schema(std::move(schema));
  } else if(mode == Mode::dpx) {
    schema = build_dpx_schema(std::move(schema));
  }
  mark_advanced(schema.parameters, std::array{
                                       Advanced{.id = "window", .default_value = Value{std::string{"kaiser"}}},
                                       Advanced{.id = "gnss.freq_correction"},
                                       Advanced{.id = "gnss.time_align", .default_value = Value{false}},
                                       Advanced{.id = "dpx.points_per_pixel"},
                                   });
  Action preset;
  preset.id = "preset";
  preset.label = "Preset";
  preset.description = "the library's preset: center, span, RBW, reference level and trigger.";
  preset.tag = "device.preset";
  schema.actions.push_back(std::move(preset));
  // What the library's preset leaves as it is.
  set_defaults(schema.parameters, {{"display.range", Value{100.0}},
                                   {"attenuation.auto", Value{true}},
                                   {"preamp", Value{false}},
                                   {"detector", Value{std::string{"peak"}}},
                                   {"trace[2].enabled", Value{false}},
                                   {"trace[3].enabled", Value{false}},
                                   {"generator.output", Value{false}},
                                   {"unit.power", Value{std::string{"dBm"}}},
                                   {"trigger.mode", Value{std::string{"auto"}}},
                                   {"continuous", Value{true}}});
  if(mode == Mode::dpx) {
    set_defaults(schema.parameters, dpx_defaults());
  }
  return schema;
}

} // namespace rfbench::plugins::rsa
