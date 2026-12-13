// The schema and the values of the soapy plugin (doc/plugins/soapy.md §4): the parameters, the streams the device shows,
// and the value of one id from the settings the plugin and the device hold.

#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// The FFT sizes the trace parameter takes, powers of two; the derived size stays inside them (doc/plugins/soapy.md §3b).
constexpr std::array<std::int64_t, 7> fft_sizes = {256, 512, 1024, 2048, 4096, 8192, 16384};

} // namespace

void SoapyDevice::build_schema() {
  Schema schema;
  schema.device_label = name.empty() ? hardware_key : name + (serial.empty() ? "" : " " + serial);
  auto &list = schema.parameters;
  auto make = [](Id id, std::string label, std::string description, Type type, std::string unit, bool shapes, std::string tag) {
    Parameter param;
    param.id = std::move(id);
    param.label = std::move(label);
    param.description = std::move(description);
    param.type = type;
    param.unit = std::move(unit);
    param.shapes_data = shapes;
    param.tag = std::move(tag);
    return param;
  };

  // The sweep window and the RBW are the settings (§3b); the labels and tags are the analyzers' (soapy.md §4).
  {
    auto param = make("sweep.start", "Start", "the low edge of the sweep window.", Type::real, "Hz", true, "spectrum.start");
    for (SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.stop", "Stop", "the high edge of the sweep window.", Type::real, "Hz", true, "spectrum.stop");
    for (SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.center", "Center", "the middle of the window; the span stays.", Type::real, "Hz", true, "spectrum.center");
    for (SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.span", "Span", "the width of the window; the center stays; 0 is zero span.", Type::real, "Hz", true, "spectrum.span");
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep.points", "Points", "the points per trace; the window's bins combine into them by the detector.",
                      Type::integer, "", true, "spectrum.points");
    param.ranges = {Range{.min = static_cast<double>(min_sweep_points), .max = static_cast<double>(max_trace_points), .step = 1}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("rbw", "RBW", "the resolution bandwidth; the plugin resolves it to the FFT size.", Type::real, "Hz", true, "spectrum.rbw");
    list.push_back(std::move(param));
  }
  {
    auto param = make("detector", "Detector", "how the FFT bins of one output point combine.", Type::choice, "", true,
                      "spectrum.detector");
    param.choices = {Choice{.id = "peak", .label = "Positive peak", .tag_value = "peak"},
                     Choice{.id = "neg_peak", .label = "Negative peak", .tag_value = "neg_peak"},
                     Choice{.id = "sample", .label = "Sample", .tag_value = "sample"},
                     Choice{.id = "rms", .label = "RMS", .tag_value = "rms"}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("trace[1].mode", "Trace mode", "what the trace does over the frames.", Type::choice, "", true,
                      "spectrum.trace_mode");
    param.choices = {Choice{.id = "clear_write", .label = "Clear/write", .tag_value = "clear_write"},
                     Choice{.id = "max_hold", .label = "Max hold", .tag_value = "max_hold"},
                     Choice{.id = "min_hold", .label = "Min hold", .tag_value = "min_hold"},
                     Choice{.id = "average", .label = "Average", .tag_value = "average"}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("trace[1].average_count", "Sweep count", "the frames the average mode averages.", Type::integer, "",
                      true, "spectrum.average_count");
    param.ranges = {Range{.min = 1, .max = 1000, .step = 1}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("sweep_time", "Sweep time", "the length of one zero-span sweep; the envelope over it is the frame.",
                      Type::real, "s", true, "spectrum.sweep_time");
    param.ranges = {Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("ref_level", "Reference level", "the top of the display's level axis.", Type::real, "dBFS", false, "spectrum.ref_level");
    list.push_back(std::move(param));
  }
  {
    auto param = make("display.range", "Display range", "the level span from the reference level down.", Type::real, "dB", false, "spectrum.display_range");
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.frequency", "Center frequency", "the centre of the received band: the derived LO (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &range : frequency_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    param.access = Access::read; // a result of the window (§3b), not a setting
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.sample_rate", "Sample rate", "samples per second of the received stream, derived from the window (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &range : sample_rate_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("rf.bandwidth", "Bandwidth", "the analogue bandwidth of the receive filter; it follows the rate (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &range : bandwidth_range) {
      param.ranges.push_back(Range{.min = range.min, .max = range.max, .step = range.step});
    }
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("gain", "Gain", "the overall receive gain, distributed across the elements.", Type::real, "dB", true, "");
    param.ranges = {Range{.min = gain_range.min, .max = gain_range.max, .step = gain_range.step}};
    list.push_back(std::move(param));
  }
  for (auto const &[entry_index, element] : enumerate(gain_elements)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto param = make("gain." + gain_ids[index], element + " gain", "the gain of the " + element + " element.",
                      Type::real, "dB", true, "");
    param.ranges = {Range{.min = gain_element_ranges[index].min, .max = gain_element_ranges[index].max, .step = gain_element_ranges[index].step}};
    list.push_back(std::move(param));
  }
  {
    auto param = make("antenna", "Antenna", "the receive antenna port.", Type::choice, "", true, "");
    for (auto const &[entry_index, antenna_name] : enumerate(antennas)) {
      auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
      param.choices.push_back(Choice{.id = antenna_ids[index], .label = antenna_name, .tag_value = ""});
    }
    list.push_back(std::move(param));
  }
  {
    auto param = make("channel", "Channel", "the RX channel the stream is received on.", Type::integer, "", true, "");
    param.ranges = {Range{.min = 0, .max = static_cast<double>(num_channels - 1), .step = 1}};
    list.push_back(std::move(param));
  }
  {
    // Untagged: §5's spectrum.points is the points per trace, and the frame is cropped to the window (§3b step 7),
    // so its points are not this size.
    auto param = make("trace.fft_size", "FFT size", "the size of the trace FFT, a power of two the RBW sets (§3b).", Type::integer, "", true, "");
    for (std::int64_t size : fft_sizes) {
      param.allowed.push_back(static_cast<double>(size));
    }
    param.access = Access::read;
    list.push_back(std::move(param));
  }
  {
    auto param = make("trace.window", "Window", "the FFT window of the trace.", Type::choice, "", true, "");
    param.choices = {Choice{.id = "rectangle", .label = "Rectangle", .tag_value = ""},
                     Choice{.id = "hann", .label = "Hann", .tag_value = ""},
                     Choice{.id = "blackman_harris", .label = "Blackman-Harris", .tag_value = ""}};
    list.push_back(std::move(param));
  }
  for (auto const &[id, label] : {std::pair{"info.driver", "Driver"}, std::pair{"info.hardware", "Hardware"},
                                  std::pair{"info.serial", "Serial"}, std::pair{"info.name", "Name"}}) {
    auto param = make(id, label, "the " + std::string{label} + " the device reports at open.", Type::text, "", false, "");
    param.access = Access::read; // the info values are read at open and never written (§4)
    list.push_back(std::move(param));
  }

  Stream iq_stream;
  iq_stream.id = "iq";
  iq_stream.label = "IQ";
  iq_stream.kind = StreamKind::iq;
  iq_stream.channels = {Id{"rx[1]"}};
  schema.streams.push_back(std::move(iq_stream));
  Stream trace;
  trace.id = "trace";
  trace.label = "Spectrum";
  trace.kind = StreamKind::trace;
  trace.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(trace));

  built_schema = std::move(schema);
}

Value SoapyDevice::value_of(Id const &id) const {
  if (id == "sweep.start") {
    return Value{center_hz - (span_hz / 2)};
  }
  if (id == "sweep.stop") {
    return Value{center_hz + (span_hz / 2)};
  }
  if (id == "sweep.center") {
    return Value{center_hz};
  }
  if (id == "sweep.span") {
    return Value{span_hz};
  }
  if (id == "rbw") {
    // the resolved RBW: ENBW × rate / FFT size, always the number (§3b step 5)
    return Value{sample_rate > 0 && fft_size > 0 ? enbw_of(window) * sample_rate / static_cast<double>(fft_size) : 0.0};
  }
  if (id == "ref_level") {
    return Value{ref_level};
  }
  if (id == "display.range") {
    return Value{display_range};
  }
  if (id == "sweep.points") {
    // the frame's point count: the request capped by the window's bin count (§3)
    return Value{static_cast<std::int64_t>(std::min<std::int64_t>(points, static_cast<std::int64_t>(frame_bin_count())))};
  }
  if (id == "detector") {
    return Value{detector};
  }
  if (id == "trace[1].mode") {
    return Value{trace_mode};
  }
  if (id == "trace[1].average_count") {
    return Value{average_count};
  }
  if (id == "sweep_time") {
    return Value{sweep_time_s};
  }
  return value_of_reported(id);
}

// The value of the ids the device reports or the derivation shows (§4): the rf.*, the gain and its elements, the antenna,
// the channel, the FFT size and window, and the info values read at open.
Value SoapyDevice::value_of_reported(Id const &id) const {
  if (id == "rf.frequency") {
    return Value{frequency};
  }
  if (id == "rf.sample_rate") {
    return Value{sample_rate};
  }
  if (id == "rf.bandwidth") {
    return Value{bandwidth};
  }
  if (id == "gain") {
    return Value{gain};
  }
  if (id.starts_with("gain.")) {
    auto const found = gain_id_to_name.find(id);
    if (found != gain_id_to_name.end()) {
      auto const gain = element_gains.find(found->second);
      if (gain != element_gains.end()) {
        return Value{gain->second};
      }
    }
    return Value{};
  }
  if (id == "antenna") {
    auto const found = antenna_name_to_id.find(antenna);
    return found == antenna_name_to_id.end() ? Value{} : Value{found->second};
  }
  if (id == "channel") {
    return Value{static_cast<std::int64_t>(channel)};
  }
  if (id == "trace.fft_size") {
    return Value{fft_size};
  }
  if (id == "trace.window") {
    switch (window) {
    case Window::rectangle:
      return Value{std::string{"rectangle"}};
    case Window::hann:
      return Value{std::string{"hann"}};
    case Window::blackman_harris:
      return Value{std::string{"blackman_harris"}};
    }
    return Value{};
  }
  if (id == "info.driver") {
    return Value{driver_key};
  }
  if (id == "info.hardware") {
    return Value{hardware_key};
  }
  if (id == "info.serial") {
    return Value{serial};
  }
  if (id == "info.name") {
    return Value{name};
  }
  return Value{};
}

// The shapes_data values of the current settings sequence, built once and reused by every frame of the run (§3).
Values SoapyDevice::provenance_now() {
  if (provenance_valid) {
    return provenance;
  }
  Values out;
  for (Parameter const &param : built_schema.parameters) {
    if (param.shapes_data) {
      out.emplace_back(param.id, value_of(param.id));
    }
  }
  provenance = out;
  provenance_valid = true;
  return provenance;
}

} // namespace rfbench::plugins::soapy