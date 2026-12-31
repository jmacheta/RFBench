#pragma once

// What the tests of the processor share: frames, schemas, settings and markers.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace measure_test {

using rfbench::device::Frame;
using rfbench::measure::MarkerKind;
using rfbench::measure::MarkerSpec;
using rfbench::measure::Memory;
using rfbench::measure::Processor;
using rfbench::measure::Readout;
using rfbench::measure::Settings;
using rfbench::measure::TraceMode;
namespace device = rfbench::device;
using rfbench::measure::TransducerKind;
using rfbench::measure::TransducerSpec;

// With the two tags layer 2 reads: trace mode and RBW.
inline device::Schema schema() {
  device::Schema out;
  device::Parameter mode;
  mode.id = "trace[1].mode";
  mode.type = device::Type::choice;
  mode.tag = "spectrum.trace_mode";
  mode.choices = {{.id = "clear", .label = "Clear/write", .tag_value = "clear_write"}, {.id = "avg", .label = "Average", .tag_value = "average"}};
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  out.parameters = {mode, rbw};
  return out;
}

// One real channel on a grid from start to stop.
inline std::shared_ptr<Frame const> frame(std::vector<float> values, std::string unit = "dBm", std::uint64_t sequence = 1, double start = 0,
                                          double stop = 0, device::Values provenance = {}) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = start, .stop = stop == 0 ? count - 1.0 : stop, .count = count}, .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = std::move(unit), .data = std::move(values)});
  out->provenance = std::move(provenance);
  return out;
}

inline std::vector<float> const &values_of(rfbench::measure::Result const &result) {
  return std::get<std::vector<float>>(result.frame->channels.front().data);
}

inline Settings mode(TraceMode trace_mode, std::uint32_t average_count = 10) {
  Settings settings;
  settings.traces[0].mode = trace_mode;
  settings.traces[0].count = average_count;
  return settings;
}

// On a schema with the tags that read the provenance.
inline std::pair<device::Schema, std::shared_ptr<Frame const>> with_prov(std::shared_ptr<Frame const> const &input,
                                                                         rfbench::measure::Provenance const &prov) {
  device::Schema tags;
  device::Values provenance;
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and tag name different things; a wrapper type adds noise
  auto choice = [&tags, &provenance](std::string const &id, std::string tag, std::optional<std::string> value) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = std::move(tag);
    parameter.type = device::Type::choice;
    tags.parameters.push_back(std::move(parameter));
    if(value.has_value()) {
      tags.parameters.back().choices = {{.id = value.value(), .label = value.value(), .tag_value = value.value()}};
      provenance.emplace_back(id, value.value());
    }
  };
  choice("detector", "spectrum.detector", prov.detector.empty() ? std::nullopt : std::optional{prov.detector});
  choice("trace[1].mode", "spectrum.trace_mode", prov.device_trace_mode.empty() ? std::nullopt : std::optional{prov.device_trace_mode});
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and tag name different things; a wrapper type adds noise
  auto number = [&tags, &provenance](std::string const &id, std::string tag, std::optional<double> value) {
    if(!value.has_value()) {
      return;
    }
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = std::move(tag);
    parameter.type = device::Type::real;
    tags.parameters.push_back(std::move(parameter));
    provenance.emplace_back(id, value.value());
  };
  number("rbw", "spectrum.rbw", prov.rbw);
  number("enbw_ratio", "spectrum.enbw_ratio", prov.enbw_ratio);
  auto out = std::make_shared<Frame>(*input);
  out->provenance = std::move(provenance);
  return {std::move(tags), std::move(out)};
}

// The channel by id ("" the first) and the trace mode the marker sits on.
inline std::vector<rfbench::measure::MarkerPlace> places_of(std::vector<MarkerSpec> const &specs, Frame const &frame, TraceMode trace_mode) {
  std::vector<rfbench::measure::MarkerPlace> places;
  for(auto const &spec : specs) {
    std::optional<std::size_t> channel;
    if(spec.channel.empty()) {
      channel = frame.channels.empty() ? std::nullopt : std::optional<std::size_t>{0};
    } else {
      auto const found = std::ranges::find(frame.channels, spec.channel, &device::Channel::id);
      if(found != frame.channels.end()) {
        channel = static_cast<std::size_t>(found - frame.channels.begin());
      }
    }
    places.push_back(rfbench::measure::MarkerPlace{.channel = channel, .mode = trace_mode});
  }
  return places;
}

// Without processing; the excursion is 0 unless a test sets it.
inline std::vector<Readout> markers(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                                    std::optional<double> rbw = std::nullopt, double excursion = 0) {
  auto [tags, with_values] =
      with_prov(input, rfbench::measure::Provenance{.rbw = rbw, .enbw_ratio = std::nullopt, .detector = "", .device_trace_mode = ""});
  return rfbench::measure::evaluate_markers(*with_values, tags, specs, places_of(specs, *with_values, TraceMode::clear_write), excursion);
}

inline MarkerSpec marker(std::string id, MarkerKind kind, std::string relative = "", double below = 3, std::string reference = "") {
  return MarkerSpec{.id = std::move(id),
                    .channel = "",
                    .kind = kind,
                    .x = 0,
                    .of = std::move(relative),
                    .db = below,
                    .reference = std::move(reference),
                    .track = true};
}

// On a grid from 0 to count − 1.
inline std::shared_ptr<Frame const> complex_frame(std::vector<std::complex<float>> values, std::uint64_t sequence = 1,
                                                  device::Values provenance = {}) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  out->provenance = std::move(provenance);
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = 0, .stop = static_cast<double>(count - 1), .count = count}, .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = "s21", .unit = "", .data = std::move(values)});
  return out;
}

// The RBW is as wide as the points are apart: a band's power is the sum of its points.
inline std::shared_ptr<Frame const> measured(std::vector<float> values, double start = 0, double stop = 0) {
  return frame(std::move(values), "dBm", 1, start, stop, {{"rbw", 1.0}});
}

inline rfbench::measure::MeasurementSpec spec_of(std::string const &id, char const *fields = "{}") {
  return {.id = id, .fields = nlohmann::json::parse(fields)};
}

/** The row of that id; a test fails without one. */
inline rfbench::measure::Row const &row(rfbench::measure::MeasurementResult const &result, std::string_view id) {
  static rfbench::measure::Row const none{};
  auto const found = std::ranges::find(result.rows, id, &rfbench::measure::Row::id);
  if(found == result.rows.end()) {
    ADD_FAILURE() << "no row " << id << " in " << result.id;
    return none;
  }
  return *found;
}

inline Settings measured_settings(rfbench::measure::MeasurementSpec spec) {
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = std::move(spec);
  return settings;
}

// One real channel on the time axis from 0 to stop in s, with the RBW in the provenance.
inline std::shared_ptr<Frame const> zero_span(std::vector<float> values, double stop = 0, std::string unit = "dBm",
                                              device::Values provenance = {{"rbw", 1000.0}}) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = 1;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = 0, .stop = stop == 0 ? static_cast<double>(count - 1) : stop, .count = count}, .unit = "s"};
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = std::move(unit), .data = std::move(values)});
  out->provenance = std::move(provenance);
  return out;
}

// The RBW and one detector in the provenance, on a dBm channel.
inline std::pair<device::Schema, std::shared_ptr<Frame const>> cnr_case(std::vector<float> values, std::string detector, double start = 0,
                                                                        double stop = 0) {
  device::Schema tags = schema();
  device::Parameter parameter;
  parameter.id = "detector";
  parameter.type = device::Type::choice;
  parameter.tag = "spectrum.detector";
  parameter.choices = {{.id = detector, .label = detector, .tag_value = detector}};
  tags.parameters.push_back(std::move(parameter));
  return {std::move(tags), frame(std::move(values), "dBm", 1, start, stop, {{"rbw", 1.0}, {"detector", detector}})};
}

inline rfbench::measure::LimitSpec limit_line(std::string id, std::vector<rfbench::measure::LimitPoint> points, std::string unit = "dBm") {
  return rfbench::measure::LimitSpec{.id = std::move(id),
                                     .name = "",
                                     .kind = rfbench::measure::LimitKind::upper,
                                     .interp = rfbench::measure::LimitInterp::lin,
                                     .unit = std::move(unit),
                                     .channel = "",
                                     .trace_no = 1,
                                     .relative = false,
                                     .reference = "",
                                     .points = std::move(points)};
}

inline Settings with_limits(std::vector<rfbench::measure::LimitSpec> limits) {
  Settings settings;
  settings.limits = std::move(limits);
  return settings;
}

// nullptr when the frame carries no such result.
inline rfbench::measure::LimitResult const *only_line(rfbench::measure::Result const &result) {
  if(!result.limits.has_value() || result.limits->lines.size() != 1U) {
    return nullptr;
  }
  return result.limits->lines.data();
}

// One complex channel at f_k = (k+1)·Δf, for the time domain's low-pass.
inline std::shared_ptr<Frame const> harmonic_frame(std::vector<std::complex<float>> values, double delta_f, std::string id = "s21") {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = 1;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = delta_f, .stop = delta_f * static_cast<double>(count), .count = count}, .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = std::move(id), .unit = "", .data = std::move(values)});
  return out;
}

// The S of a delay line on the harmonic grid f_k = (k+1)·Δf: S_k = ρ·exp(−j·2π·mult·f_k·τ). mult 1 is a
// transmission's one-way delay, mult 2 a reflection's round trip.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the four doubles are the grid step, the round-trip multiplier, the delay and the reflection coefficient
inline std::vector<std::complex<float>> delay_line(double delta_f, double mult, double tau, double rho, std::size_t count) {
  std::vector<std::complex<float>> values;
  for(auto index : std::views::iota(0U, static_cast<std::uint32_t>(count))) {
    double const freq = static_cast<double>(index + 1) * delta_f;
    double const phase = -2.0 * std::numbers::pi * mult * freq * tau;
    values.emplace_back(static_cast<float>(rho * std::cos(phase)), static_cast<float>(rho * std::sin(phase)));
  }
  return values;
}

// The names of the parameterised cases.
template <class Value> Value named(std::string_view name, std::initializer_list<std::string_view> names) {
  auto const found = std::ranges::find(names, name);
  EXPECT_NE(found, names.end()) << "no such name: " << name;
  return static_cast<Value>(found - names.begin());
}

inline std::shared_ptr<Frame const> points_frame(std::vector<double> freqs, std::vector<float> values, std::string unit = "dBm",
                                                 std::string x_unit = "Hz", std::uint64_t sequence = 1) {
  auto out = std::make_shared<Frame>(*frame(std::move(values), std::move(unit), sequence));
  out->x = device::Axis{.points = std::move(freqs), .unit = std::move(x_unit)};
  return out;
}

inline TransducerSpec factor(std::string name, TransducerKind kind, std::vector<rfbench::measure::TransducerPoint> points) {
  return TransducerSpec{.name = std::move(name), .enabled = true, .kind = kind, .points = std::move(points)};
}

constexpr double bin_step = 1e7; // Hz
constexpr std::array<double, 8> sweep{0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2};

inline rfbench::measure::MeasurementResult measurement_of(std::shared_ptr<Frame const> const &input, rfbench::measure::MeasurementSpec spec) {
  Processor processor{measured_settings(std::move(spec))};
  auto const result = processor.process(input, cnr_case({}, "rms").first, 1);
  return result.has_value() && result->measurement.has_value() ? *result->measurement : rfbench::measure::MeasurementResult{};
}

// -80 dBm over 0...100 Hz in 1 Hz points and 1 Hz RBW, with the named points set.
inline std::shared_ptr<Frame const> mask_trace(std::vector<std::pair<std::size_t, float>> const &points) {
  std::vector<float> levels(101, -80.0F);
  for(auto const &[point, level] : points) {
    levels[point] = level;
  }
  return frame(std::move(levels), "dBm", 1, 0, 100, {{"rbw", 1.0}, {"detector", "rms"}});
}

} // namespace measure_test
