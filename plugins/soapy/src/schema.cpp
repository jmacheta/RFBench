#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <complex>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// By the id's ending, `.re` or `.im`.
Value component_of(bool offered, std::complex<double> correction, Id const &id) {
  return offered ? Value{id.ends_with("re") ? correction.real() : correction.imag()} : Value{};
}

constexpr std::array<std::int64_t, 7> fft_sizes = {256, 512, 1024, 2048, 4096, 8192, 16384};

// "RX1 gain", "RX2 LNA gain"
std::string receiver_prefixed(std::string const &receiver, std::string label) {
  if(receiver.empty()) {
    return label;
  }
  if(label.size() > 1 && std::islower(static_cast<unsigned char>(label[1])) != 0) {
    label.front() = static_cast<char>(std::tolower(static_cast<unsigned char>(label.front())));
  }
  return receiver + " " + label;
}

// "" is the top level.
std::string group_of(std::string_view id) {
  if(id.starts_with(second_receiver_prefix)) {
    id.remove_prefix(second_receiver_prefix.size());
  }
  if(id == "rf.frequency" || id == "rf.ppm") {
    return "frequency";
  }
  if(id.starts_with("rf.sample_rate") || id.starts_with("rf.bandwidth") || id.starts_with("trace.") || id == "rf.oversampling" || id == "rf.gfir") {
    return "bandwidth";
  }
  if(id == "receiver" || id == "antenna" || id == "rf.bias_tee") {
    return "input";
  }
  if(id == "gain" || id.starts_with("gain.") || id == "agc.mode" || id == "rf.digital_agc") {
    return "amplitude";
  }
  if(id.starts_with("status.") || id.starts_with("info.") || id == "rf.rssi" || id == "clock.master_rate" || id == "max_input_level") {
    return "status";
  }
  return "";
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat table of the schema's parameters and rows, one block per id; splitting it would scatter the table
void SoapyDevice::build_schema() {
  Schema schema;
  schema.device_label = name.empty() ? hardware_key : name + (serial.empty() ? "" : " " + serial);
  auto &list = schema.parameters;
  auto make = [](Id const &id, std::string const &label, std::string description, Type type, std::string unit, bool shapes, std::string tag) {
    return described(param(id, label, type, std::move(unit), std::move(tag), shapes), std::move(description));
  };
  // The first receiver's under its id, the second's beside it.
  auto per_receiver = [&](Id const &id, std::string const &label, std::string const &description, Type type, std::string const &unit,
                          std::string const &tag, auto const &shape) {
    for(auto const &[entry_index, channel_index] : enumerate(stream_channels())) {
      auto const receiver = mimo ? "RX" + std::to_string(channel_index + 1) : std::string{};
      auto param = make((entry_index == 0 ? "" : std::string{second_receiver_prefix}) + id, receiver_prefixed(receiver, label), description, type,
                        unit, true, tag);
      shape(param);
      list.push_back(std::move(param));
    }
  };
  auto const plain = [](Parameter & /*param*/) {};

  {
    auto param = make("sweep.start", "Start", "the low edge of the sweep window.", Type::real, "Hz", true, "spectrum.start");
    for(SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.stop", "Stop", "the high edge of the sweep window.", Type::real, "Hz", true, "spectrum.stop");
    for(SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.center", "Center", "the middle of the window; the span stays.", Type::real, "Hz", true, "spectrum.center");
    for(SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.span", "Span", "the width of the window; the center stays; 0 is zero span.", Type::real, "Hz", true, "spectrum.span");
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.points", "Points", "the points per trace; the window's bins combine into them by the detector.", Type::integer, "", true,
                      "spectrum.points");
    param.ranges = {Range{.min = static_cast<double>(min_sweep_points), .max = static_cast<double>(max_trace_points), .step = 1}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("rbw", "RBW", "the resolution bandwidth; the plugin resolves it to the FFT size.", Type::real, "Hz", true, "spectrum.rbw");
    list.push_back(std::move(param));
  }
  {
    auto param =
        make("enbw_ratio", "ENBW ratio", "the RBW is the noise bandwidth of the FFT window, so 1.", Type::real, "", true, "spectrum.enbw_ratio");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("detector", "Detector", "how the FFT bins of one output point combine.", Type::choice, "", true, "spectrum.detector");
    param.choices = {Choice{.id = "peak", .label = "Positive peak", .tag_value = "peak"},
                     Choice{.id = "neg_peak", .label = "Negative peak", .tag_value = "neg_peak"},
                     Choice{.id = "sample", .label = "Sample", .tag_value = "sample"}, Choice{.id = "rms", .label = "RMS", .tag_value = "rms"}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("trace[1].mode", "Trace mode", "what the trace does over the frames.", Type::choice, "", true, "spectrum.trace_mode");
    param.choices = {Choice{.id = "clear_write", .label = "Clear/write", .tag_value = "clear_write"},
                     Choice{.id = "max_hold", .label = "Max hold", .tag_value = "max_hold"},
                     Choice{.id = "min_hold", .label = "Min hold", .tag_value = "min_hold"},
                     Choice{.id = "average", .label = "Average", .tag_value = "average"}};
    list.push_back(std::move(param));
  }
  {
    auto param =
        make("trace[1].average_count", "Sweep count", "how many frames the average reaches back.", Type::integer, "", true, "spectrum.average_count");
    param.ranges = {Range{.min = 1, .max = 1000, .step = 1}};
    param.applies_when = AppliesWhen{.id = "trace[1].mode", .values = {"average"}};
    list.push_back(std::move(param));
  }
  if(mimo) {
    // The one detector, mode and count act on both receivers' traces: the second trace shows them.
    for(auto const &[id, label] : {std::pair{"detector", "Detector (as T1)"}, std::pair{"trace[1].mode", "Trace mode (as T1)"},
                                   std::pair{"trace[1].average_count", "Sweep count (as T1)"}}) {
      Parameter param = *find_parameter(list, id);
      param.id = id == std::string_view{"detector"} ? "trace[2].detector" : "trace[2]" + std::string{id}.substr(std::string_view{"trace[1]"}.size());
      param.label = label;
      param.description = "shared by both receivers: set it on the first trace.";
      param.access = Access::read;
      list.push_back(std::move(param));
    }
  }
  {
    auto param = make("sweep_time", "Sweep time", "the length of one zero-span sweep; the envelope over it is the frame.", Type::real, "s", true,
                      "spectrum.sweep_time");
    param.ranges = {Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("ref_level", "Reference level", "the top of the display's level axis.", Type::real, "dBFS", false, "spectrum.ref_level");
    list.push_back(std::move(param));
  }
  {
    auto param =
        make("display.range", "Display range", "the level span from the reference level down.", Type::real, "dB", false, "spectrum.display_range");
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.frequency", "LO frequency", "the centre of the received band: the derived LO.", Type::real, "Hz", true, "iq.center");
    for(SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.sample_rate", "Sample rate",
                      "samples per second of the received stream: the derived rate while the auto is on, the fixed setting while it is off.",
                      Type::real, "Hz", true, "iq.sample_rate");
    for(SoapyRange const &range : sample_rate_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.sample_rate.auto", "Sample rate auto", "on: the derivation picks the rate; a rf.sample_rate write turns it off.",
                      Type::boolean, "", false, "");
    param.auto_of = "rf.sample_rate";
    list.push_back(std::move(param));
  }
  if(!bandwidth_range.empty()) {
    auto param =
        make("rf.bandwidth", "Bandwidth",
             "the analogue bandwidth of the receive filter: the rate-following value while the auto is on, the fixed setting while it is off.",
             Type::real, "Hz", true, "");
    for(SoapyRange const &range : bandwidth_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  if(!bandwidth_range.empty()) {
    auto param = make("rf.bandwidth.auto", "Bandwidth auto", "on: the bandwidth follows the rate; a rf.bandwidth write turns it off.", Type::boolean,
                      "", false, "");
    param.auto_of = "rf.bandwidth";
    list.push_back(std::move(param));
  }
  if(has_ppm) {
    auto param = make("rf.ppm", "Frequency correction", "of the device's reference.", Type::real, "ppm", true, "");
    param.ranges = {Range{.min = -max_ppm, .max = max_ppm, .step = 0}};
    list.push_back(std::move(param));
  }
  for(Switch const &entry : switches) {
    list.push_back(make(entry.id, entry.label,
                        entry.id == "rf.bias_tee" ? "supply voltage on the antenna port." : "the gain control after the converter.", Type::boolean,
                        "", true, ""));
  }
  if(has_oversampling) {
    auto param = make("rf.oversampling", "Oversampling", "the chip's oversampling ratio; 0 is the auto choice.", Type::integer, "", true, "");
    for(std::int64_t ratio : oversampling_ratios) {
      param.allowed.push_back(static_cast<double>(ratio));
    }
    list.push_back(std::move(param));
  }
  if(has_gfir) {
    auto param = make("rf.gfir", "GFIR LPF", "the wide GFIR low-pass filter of the Lime.", Type::boolean, "", true, "");
    list.push_back(std::move(param));
  }
  if(has_dc_offset_mode || pluto_dc_offset_mode) {
    per_receiver("rf.dc_offset_mode", "DC offset mode", "automatic DC offset tracking (Lime) or the chip's DC offset tracking (LibreSDR).",
                 Type::boolean, "", "", plain);
  }
  if(has_dc_offset) {
    per_receiver("rf.dc_offset.re", "DC offset I", "the real part of the chip's manual DC offset (Lime).", Type::real, "", "", plain);
    per_receiver("rf.dc_offset.im", "DC offset Q", "the imaginary part of the chip's manual DC offset (Lime).", Type::real, "", "", plain);
  }
  if(has_iq_balance) {
    per_receiver("rf.iq_balance.re", "IQ balance I", "the real part of the chip's IQ balance (Lime).", Type::real, "", "", plain);
    per_receiver("rf.iq_balance.im", "IQ balance Q", "the imaginary part of the chip's IQ balance (Lime).", Type::real, "", "", plain);
  }
  {
    // The Pluto's libiio attributes (ip: only).
    if(iq_tracking.has_value()) {
      auto param = make("rf.iq_tracking", "IQ tracking", "the chip's quadrature (image) tracking.", Type::boolean, "", true, "");
      list.push_back(std::move(param));
    }
    if(agc_libiio || has_gain_mode) {
      per_receiver("agc.mode", "AGC mode", "the receive chain's automatic gain control.", Type::choice, "", "iq.agc", [this](Parameter &param) {
        param.choices = {Choice{.id = "manual", .label = "Manual", .tag_value = "manual"},
                         Choice{.id = automatic_mode(), .label = automatic_mode() == "automatic" ? "Automatic" : "Slow attack", .tag_value = ""}};
        if(agc_libiio) {
          param.choices.push_back(Choice{.id = "fast_attack", .label = "Fast attack", .tag_value = ""});
          param.choices.push_back(Choice{.id = "hybrid", .label = "Hybrid", .tag_value = ""});
        }
      });
    }
    if(has_clocking) {
      auto source = make("clock.source", "Clock source", "the device's reference clock source.", Type::choice, "", false, "");
      for(std::string const &source_name : clock_sources) {
        source.choices.push_back(Choice{.id = source_name, .label = source_name, .tag_value = ""});
      }
      list.push_back(std::move(source));
      if(profile.reference_rate) {
        list.push_back(make("clock.reference_rate", "Reference rate", "the reference clock rate the device takes.", Type::real, "Hz", false, ""));
      }
      auto master = make("clock.master_rate", "Master rate", "the rate the device's master clock runs at.", Type::real, "Hz", false, "");
      master.access = Access::read;
      list.push_back(std::move(master));
    }
    if(freq_correction_present) {
      // Not ppm: the attribute reads 40000000, and writes outside a narrow window around it are refused.
      auto param = make("rf.freq_correction", "Frequency correction", "the reference oscillator correction, written to the driver at run time only.",
                        Type::real, "", true, "");
      list.push_back(std::move(param));
    }
    if(rssi_present) {
      per_receiver("rf.rssi", "RSSI", "the chip's received signal strength indication.", Type::real, "", "", [](Parameter &param) {
        param.access = Access::read;
        param.shapes_data = false;
      });
    }
  }
  if(num_channels >= 2) {
    auto param = make("receiver", "Receiver", "the RX channel the stream is received on, or both sharing the LO, the rate and the bandwidth.",
                      Type::choice, "", true, "iq.receiver");
    for(std::size_t const index : iota(std::size_t{0}, num_channels)) {
      auto const number = std::to_string(index + 1);
      param.choices.push_back(Choice{.id = "rx" + number, .label = "RX" + number, .tag_value = ""});
    }
    if(offers_mimo()) {
      param.choices.push_back(Choice{.id = "both", .label = "RX1 + RX2 (MIMO)", .tag_value = "both"});
    }
    list.push_back(std::move(param));
  }
  per_receiver("antenna", "Antenna", "the receive antenna port.", Type::choice, "", "iq.antenna", [this](Parameter &param) {
    for(auto const &[entry_index, antenna_name] : enumerate(antennas)) {
      auto const index = static_cast<std::size_t>(entry_index);
      param.choices.push_back(Choice{.id = antenna_ids[index], .label = antenna_name, .tag_value = ""});
    }
  });
  std::string const gain_unit{profile.gain_unit};
  auto const manual_only = [this](Parameter &param) {
    if(has_gain_mode && automatic_mode() == "automatic") {
      param.applies_when = AppliesWhen{.id = "agc.mode", .values = {"manual"}};
    }
  };
  if(gain_range.min < gain_range.max) {
    per_receiver("gain", "Gain", "the overall receive gain, distributed across the elements.", Type::real, gain_unit, "iq.gain",
                 [&](Parameter &param) {
                   param.ranges = {Range{.min = gain_range.min, .max = gain_range.max, .step = gain_range.step}};
                   manual_only(param);
                 });
  }
  for(auto const &[entry_index, element] : enumerate(gain_elements)) {
    auto const index = static_cast<std::size_t>(entry_index);
    per_receiver("gain." + gain_ids[index], element + " gain", "the gain of the " + element + " element.", Type::real, gain_unit, "iq.gain_element",
                 [&, index](Parameter &param) {
                   SoapyRange const &range = gain_element_ranges[index];
                   param.ranges = {Range{.min = range.min, .max = range.max, .step = range.step}};
                   manual_only(param);
                 });
  }
  {
    // Untagged: the frame is cropped to the window, so the FFT size is not the points per trace.
    auto param = make("trace.fft_size", "FFT size", "the size of the trace FFT, a power of two the RBW sets.", Type::integer, "", true, "");
    for(std::int64_t size : fft_sizes) {
      param.allowed.push_back(static_cast<double>(size));
    }
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("trace.window", "Window", "the FFT window of the trace.", Type::choice, "", true, "spectrum.window");
    param.choices = {Choice{.id = "rectangle", .label = "Rectangle", .tag_value = "rectangle"},
                     Choice{.id = "hann", .label = "Hann", .tag_value = "hann"},
                     Choice{.id = "blackman_harris", .label = "Blackman-Harris", .tag_value = "blackman_harris"},
                     Choice{.id = "flat_top", .label = "Flat top", .tag_value = "flat_top"}};
    if(generator != nullptr) {
      param.applies_when = AppliesWhen{.id = "generator.tracking", .values = {"false"}}; // a tracking sweep takes no window
    }
    list.push_back(std::move(param));
  }
  if(profile.max_input_dbm.has_value()) {
    auto param = make("max_input_level", "Max input level", "the maximum safe input level of the driver's SDR, its data sheet's limit.", Type::real,
                      "dBm", false, "device.max_input_level");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  for(auto const &[id, label] : {std::pair{"info.driver", "Driver"}, std::pair{"info.hardware", "Hardware"},
                                 std::pair{"info.serial", "Serial number"}, std::pair{"info.name", "Name"}}) {
    if((std::string_view{id} == "info.name" && name == hardware_key) || (std::string_view{id} == "info.serial" && serial.empty())) {
      continue;
    }
    auto param = make(id, label, "the " + std::string{label} + " the device reports at open.", Type::text, "", false, "");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  if(hw_serial.has_value()) {
    auto param = make("info.hw_serial", "Hardware serial", "the device's hardware serial.", Type::text, "", false, "");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  if(fw_version.has_value()) {
    auto param = make("info.fw_version", "Firmware version", "the device's firmware version.", Type::text, "", false, "");
    param.access = Access::read;
    list.push_back(std::move(param));
  }

  for(Sensor const &sensor : sensors) {
    std::string label = sensor.info.name.empty() ? sensor.id : sensor.info.name;
    if(sensor.id == "status.temperature") {
      label = "Temperature";
    }
    auto param = make(sensor.id, label, "the device's status sensor.", sensor.info.is_bool ? Type::boolean : Type::real,
                      sensor.info.unit == "C" ? "°C" : sensor.info.unit, false, "");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  if(driver_key == "PlutoSDR") {
    auto param = make("status.receiver_fault", "RX fault", "why the received data is of no use.", Type::text, "", false, "device.fault");
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  // What no chip holds and no group names goes to Setup in the web UI.
  schema.groups = {Group{.id = "input", .label = "Input", .parent = ""}, Group{.id = "frequency", .label = "Frequency", .parent = ""},
                   Group{.id = "bandwidth", .label = "Bandwidth", .parent = ""}, Group{.id = "amplitude", .label = "Amplitude", .parent = ""},
                   Group{.id = "status", .label = "Status", .parent = ""}};
  for(Parameter &parameter : list) {
    parameter.group = group_of(parameter.id);
  }

  if(generator != nullptr) {
    generator->add_to_schema(schema);
  }

  add_streams(schema);

  if(has_calibrate_rx) {
    Action action;
    action.id = "calibrate_rx";
    action.label = "Calibrate RX";
    action.description = "runs the chip's RX calibration at the current bandwidth.";
    action.long_running = false;
    action.cancellable = false;
    schema.actions.push_back(std::move(action));
  }
  if(has_calibrate_rx && generator != nullptr) {
    Action action;
    action.id = "calibrate_tx";
    action.label = "Calibrate TX";
    action.description = "cancels the transmitter's LO leakage and image at its present settings; the output must be on.";
    action.group = "generator";
    schema.actions.push_back(std::move(action));
  }

  mark_advanced(schema.parameters, std::array{
                                       Advanced{.id = "rf.dc_offset_mode"},
                                       Advanced{.id = "rf.dc_offset.re"},
                                       Advanced{.id = "rf.dc_offset.im"},
                                       Advanced{.id = "rf.iq_balance.re"},
                                       Advanced{.id = "rf.iq_balance.im"},
                                       Advanced{.id = "gain.lna"},
                                       Advanced{.id = "gain.tia"},
                                       Advanced{.id = "gain.pga"},
                                       Advanced{.id = "rx[2].rf.dc_offset_mode"},
                                       Advanced{.id = "rx[2].rf.dc_offset.re"},
                                       Advanced{.id = "rx[2].rf.dc_offset.im"},
                                       Advanced{.id = "rx[2].rf.iq_balance.re"},
                                       Advanced{.id = "rx[2].rf.iq_balance.im"},
                                       Advanced{.id = "rx[2].gain.lna"},
                                       Advanced{.id = "rx[2].gain.tia"},
                                       Advanced{.id = "rx[2].gain.pga"},
                                       Advanced{.id = "rf.oversampling"},
                                       Advanced{.id = "rf.gfir"},
                                       Advanced{.id = "trace.window"},
                                       Advanced{.id = "enbw_ratio"},
                                       Advanced{.id = "rf.iq_tracking"},
                                       Advanced{.id = "rf.freq_correction"},
                                       Advanced{.id = "clock.reference_rate"},
                                       Advanced{.id = "generator.offset"},
                                   });

  Modulation const carrier;
  Values defaults{{"sweep.start", Value{default_frequency_hz - (default_span_hz / 2)}},
                  {"sweep.stop", Value{default_frequency_hz + (default_span_hz / 2)}},
                  {"sweep.points", Value{default_sweep_points}},
                  {"rbw", Value{default_rbw_hz}},
                  {"detector", Value{std::string{"peak"}}},
                  {"trace[1].mode", Value{std::string{"clear_write"}}},
                  {"trace[1].average_count", Value{default_average_count}},
                  {"trace.window", Value{std::string{"flat_top"}}},
                  {"sweep_time", Value{default_sweep_time_s}},
                  {"ref_level", Value{default_ref_level_dbfs}},
                  {"display.range", Value{default_display_range_db}},
                  {"rf.sample_rate.auto", Value{true}},
                  {"rf.bandwidth.auto", Value{true}},
                  {"rf.oversampling", Value{std::int64_t{0}}},
                  {"rf.gfir", Value{false}},
                  {"rf.iq_tracking", Value{true}},
                  {"rf.bias_tee", Value{false}},
                  {"rf.digital_agc", Value{false}},
                  {"generator.output", Value{false}},
                  {"generator.tracking", Value{false}},
                  {"generator.waveform", Value{std::string{"cw"}}},
                  {"generator.offset", Value{carrier.offset_hz}},
                  {"generator.mod_rate", Value{carrier.rate_hz}},
                  {"generator.depth", Value{carrier.depth * 100}},
                  {"generator.deviation", Value{carrier.deviation_hz}},
                  {"generator.spacing", Value{carrier.spacing_hz}}};
  for(Parameter const &parameter : schema.parameters) {
    std::string_view const base = std::string_view{parameter.id}.substr(parameter.id.starts_with("rx[2].") ? 6 : 0);
    if(base == "gain") {
      defaults.emplace_back(parameter.id, Value{std::clamp(default_gain_db, gain_range.min, gain_range.max)});
    } else if(base == "agc.mode") {
      defaults.emplace_back(parameter.id, Value{std::string{"manual"}});
    } else if(base == "rf.dc_offset_mode") {
      defaults.emplace_back(parameter.id, Value{true});
    } else if(base.starts_with("generator.gain.")) {
      defaults.emplace_back(parameter.id, Value{parameter.ranges.empty() ? 0.0 : parameter.ranges.front().min});
    }
  }
  set_defaults(schema.parameters, defaults);

  built_schema = std::move(schema);
}

std::string SoapyDevice::receiver_label(std::size_t slot) const {
  if(num_channels < 2) {
    return {};
  }
  std::string const label = "RX" + std::to_string(stream_channels()[slot] + 1);
  std::string const &antenna = receivers.at(slot).antenna;
  return antenna.empty() ? label : label + " · " + antenna;
}

void SoapyDevice::add_streams(Schema &schema) const {
  Stream iq_stream;
  iq_stream.id = "iq";
  iq_stream.label = "IQ";
  iq_stream.kind = StreamKind::iq;
  Stream trace;
  trace.id = "trace";
  trace.label = "Spectrum";
  trace.kind = StreamKind::trace;
  for(std::size_t const slot : iota(std::size_t{0}, stream_channels().size())) {
    auto const number = std::to_string(slot + 1);
    iq_stream.channels.emplace_back("rx[" + number + "]");
    trace.channels.emplace_back("trace[" + number + "]");
    if(std::string const label = receiver_label(slot); !label.empty()) {
      iq_stream.channel_labels.push_back(label);
      trace.channel_labels.push_back(label);
    }
  }
  schema.streams.push_back(std::move(iq_stream));
  schema.streams.push_back(std::move(trace));
}

Value SoapyDevice::value_of(Id const &id) const {
  if(id == "sweep.start") {
    return Value{center_hz - (span_hz / 2)};
  }
  if(id == "sweep.stop") {
    return Value{center_hz + (span_hz / 2)};
  }
  if(id == "sweep.center") {
    return Value{center_hz};
  }
  if(id == "sweep.span") {
    return Value{span_hz};
  }
  if(id == "rbw") {
    // ENBW * rate / FFT size
    return Value{sample_rate > 0 && fft_size > 0 ? enbw_of(effective_window()) * sample_rate / static_cast<double>(fft_size) : 0.0};
  }
  if(id == "enbw_ratio") {
    return Value{1.0};
  }
  if(id == "ref_level") {
    return Value{ref_level};
  }
  if(id == "display.range") {
    return Value{display_range};
  }
  if(id == "sweep.points") {
    return Value{static_cast<std::int64_t>(std::min<std::int64_t>(points, static_cast<std::int64_t>(frame_bin_count())))};
  }
  if(id == "detector" || (id == "trace[2].detector" && mimo)) {
    return Value{detector};
  }
  if(id == "trace[1].mode" || (id == "trace[2].mode" && mimo)) {
    return Value{trace_mode};
  }
  if(id == "trace[1].average_count" || (id == "trace[2].average_count" && mimo)) {
    return Value{average_count};
  }
  if(id == "sweep_time") {
    return Value{sweep_time_s};
  }
  return value_of_reported(id);
}

// The value of the ids the device reports or the derivation shows: the rf.*, the gain and its elements, the antenna,
// the channel, the FFT size and window, and the info values read at open.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-value table, the branches are the schema's parameters; splitting it would only scatter the table
Value SoapyDevice::value_of_reported(Id const &id) const {
  if(id.starts_with("generator.")) {
    return generator != nullptr ? generator->value_of(id) : Value{};
  }
  if(id.starts_with(second_receiver_prefix)) {
    return mimo ? value_of_receiver(receivers[1], id.substr(second_receiver_prefix.size())) : Value{};
  }
  if(id == "rf.frequency") {
    return Value{frequency};
  }
  if(id == "rf.sample_rate") {
    return Value{sample_rate};
  }
  if(id == "rf.sample_rate.auto") {
    return Value{sample_rate_auto};
  }
  if(id == "rf.bandwidth") {
    return bandwidth > 0 ? Value{bandwidth} : Value{}; // SoapyLMS7 reads -1 while none was set
  }
  if(id == "rf.bandwidth.auto") {
    return Value{bandwidth_auto};
  }
  if(id == "rf.ppm") {
    return has_ppm ? Value{ppm} : Value{};
  }
  if(auto const found = std::ranges::find(switches, id, &Switch::id); found != switches.end()) {
    return Value{found->on};
  }
  if(id == "rf.oversampling") {
    return has_oversampling ? Value{oversampling} : Value{};
  }
  if(id == "rf.gfir") {
    return has_gfir ? Value{gfir_on} : Value{};
  }
  if(id == "rf.iq_tracking") {
    return iq_tracking.has_value() ? Value{*iq_tracking} : Value{};
  }
  if(id == "clock.source") {
    return has_clocking ? Value{clock_source} : Value{};
  }
  if(id == "clock.reference_rate") {
    return has_clocking ? Value{reference_clock_rate_hz} : Value{};
  }
  if(id == "clock.master_rate") {
    return has_clocking ? Value{master_clock_rate_hz} : Value{};
  }
  if(id == "rf.freq_correction") {
    return freq_correction_present ? Value{freq_correction_value} : Value{};
  }
  if(id == "status.receiver_fault") {
    return Value{receiver_fault};
  }
  if(id.starts_with("status.")) {
    auto const found = std::ranges::find_if(sensors, [&](Sensor const &sensor) { return sensor.id == id; });
    return found == sensors.end() ? Value{} : found->value;
  }
  if(id == "receiver") {
    if(num_channels < 2) {
      return Value{};
    }
    return Value{mimo ? std::string{"both"} : "rx" + std::to_string(channel + 1)};
  }
  if(id == "trace.fft_size") {
    return Value{fft_size};
  }
  if(id == "trace.window") {
    switch(window) {
    case Window::rectangle:
      return Value{std::string{"rectangle"}};
    case Window::hann:
      return Value{std::string{"hann"}};
    case Window::blackman_harris:
      return Value{std::string{"blackman_harris"}};
    case Window::flat_top:
      return Value{std::string{"flat_top"}};
    }
    return Value{};
  }
  if(id == "max_input_level") {
    return profile.max_input_dbm.has_value() ? Value{*profile.max_input_dbm} : Value{};
  }
  if(id == "info.driver") {
    return Value{driver_key};
  }
  if(id == "info.hardware") {
    return Value{hardware_key};
  }
  if(id == "info.serial") {
    return Value{serial};
  }
  if(id == "info.name") {
    return Value{name};
  }
  if(id == "info.hw_serial") {
    return hw_serial.has_value() ? Value{*hw_serial} : Value{};
  }
  if(id == "info.fw_version") {
    return fw_version.has_value() ? Value{*fw_version} : Value{};
  }
  return value_of_receiver(receivers[0], id);
}

// `base` is the first receiver's id.
Value SoapyDevice::value_of_receiver(Receiver const &receiver, Id const &base) const {
  if(base == "rf.dc_offset_mode") {
    if(has_dc_offset_mode) {
      return Value{receiver.dc_offset_mode_auto};
    }
    return pluto_dc_offset_mode ? Value{bb_dc_offset_tracking} : Value{};
  }
  if(base == "rf.dc_offset.re" || base == "rf.dc_offset.im") {
    return component_of(has_dc_offset, receiver.dc_offset, base);
  }
  if(base == "rf.iq_balance.re" || base == "rf.iq_balance.im") {
    return component_of(has_iq_balance, receiver.iq_balance, base);
  }
  if(base == "agc.mode") {
    if(agc_libiio) {
      return Value{receiver.agc_mode};
    }
    return has_gain_mode ? Value{receiver.gain_mode_auto ? automatic_mode() : std::string{"manual"}} : Value{};
  }
  if(base == "rf.rssi") {
    return receiver.rssi.has_value() ? Value{*receiver.rssi} : Value{};
  }
  if(base == "gain") {
    return Value{receiver.gain};
  }
  if(base.starts_with("gain.")) {
    auto const found = gain_id_to_name.find(base);
    if(found != gain_id_to_name.end()) {
      auto const element = receiver.element_gains.find(found->second);
      if(element != receiver.element_gains.end()) {
        return Value{element->second};
      }
    }
    return Value{};
  }
  if(base == "antenna") {
    auto const found = antenna_name_to_id.find(receiver.antenna);
    return found == antenna_name_to_id.end() ? Value{} : Value{found->second};
  }
  return Value{};
}

// Built once per settings sequence.
Values const &SoapyDevice::provenance_now() {
  if(provenance_valid) {
    return provenance;
  }
  Values out;
  for(Parameter const &param : built_schema.parameters) {
    if(param.shapes_data) {
      out.emplace_back(param.id, value_of(param.id));
    }
  }
  provenance = std::move(out);
  provenance_valid = true;
  return provenance;
}

} // namespace rfbench::plugins::soapy
