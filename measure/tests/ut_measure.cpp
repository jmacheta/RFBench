// Unit tests of layer 2: the power average, the max/min hold with its restart and sweep counter, the markers on
// synthetic traces, and the settings check.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/measure.hpp"

namespace {

using rfbench::device::Frame;
using rfbench::measure::MarkerKind;
using rfbench::measure::MarkerSpec;
using rfbench::measure::Memory;
using rfbench::measure::Processor;
using rfbench::measure::Readout;
using rfbench::measure::Settings;
using rfbench::measure::TraceMode;
namespace device = rfbench::device;

// A schema with the two tags layer 2 reads: trace mode and RBW.
device::Schema schema() {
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

// A frame of one real channel on a grid from start to stop.
std::shared_ptr<Frame const> frame(std::vector<float> values, std::string unit = "dBm", std::uint64_t sequence = 1, double start = 0, double stop = 0,
                                   device::Values provenance = {}) {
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

// The first channel's values of a result.
std::vector<float> const &values_of(rfbench::measure::Result const &result) {
  return std::get<std::vector<float>>(result.frame->channels.front().data);
}

Settings mode(TraceMode trace_mode, std::uint32_t average_count = 10) {
  Settings settings;
  settings.traces[0].mode = trace_mode;
  settings.traces[0].count = average_count;
  return settings;
}

// A frame copy whose provenance carries the values of a Provenance, on a schema with the tags that read them.
std::pair<device::Schema, std::shared_ptr<Frame const>> with_prov(std::shared_ptr<Frame const> const &input,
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

// The place of a marker on a frame: its channel by id ("" the first) and the trace mode it sits on.
std::vector<rfbench::measure::MarkerPlace> places_of(std::vector<MarkerSpec> const &specs, Frame const &frame, TraceMode trace_mode) {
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

// The readouts of markers on a frame, without processing; the excursion is 0 unless a test sets it.
std::vector<Readout> markers(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                             std::optional<double> rbw = std::nullopt, double excursion = 0) {
  auto [tags, with_values] =
      with_prov(input, rfbench::measure::Provenance{.rbw = rbw, .enbw_ratio = std::nullopt, .detector = "", .device_trace_mode = ""});
  return rfbench::measure::evaluate_markers(*with_values, tags, specs, places_of(specs, *with_values, TraceMode::clear_write), excursion);
}

// The readouts of markers with a full provenance, for the noise density.
std::vector<Readout> markers_with(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                                  rfbench::measure::Provenance const &prov, double excursion = 0, TraceMode trace_mode = TraceMode::clear_write) {
  auto [tags, with_values] = with_prov(input, prov);
  return rfbench::measure::evaluate_markers(*with_values, tags, specs, places_of(specs, *with_values, trace_mode), excursion);
}

MarkerSpec marker(std::string id, MarkerKind kind, std::string relative = "", double below = 3, std::string reference = "") {
  return MarkerSpec{.id = std::move(id),
                    .channel = "",
                    .trace = "",
                    .kind = kind,
                    .x = 0,
                    .of = std::move(relative),
                    .db = below,
                    .reference = std::move(reference),
                    .track = true};
}

TEST(Measure, AnAverageOfMinus10AndMinus20DbmIsMinus12Point6Dbm) {
  Processor processor{mode(TraceMode::average)};
  auto const tags = schema();
  ASSERT_TRUE(processor.process(frame({-10}), tags, 1).has_value());
  auto const result = processor.process(frame({-20}, "dBm", 2), tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], -12.596, 1e-3);
  EXPECT_EQ(result->traces.front().count, 2U);
  EXPECT_EQ(result->traces.front().sweeps, 2U);
}

TEST(Measure, ADbMicroVoltTraceAveragesInPowerAsDbmDoes) {
  Processor processor{mode(TraceMode::average)};
  auto const tags = schema();
  std::ignore = processor.process(frame({96.99F}, "dBµV"), tags, 1);
  auto const result = processor.process(frame({86.99F}, "dBµV", 2), tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], 96.99 - 2.596, 1e-3);
}

TEST(Measure, WattsAverageAsTheyAreAndVoltsInTheirSquare) {
  auto const tags = schema();
  Processor watts{mode(TraceMode::average)};
  std::ignore = watts.process(frame({1e-3F}, "W"), tags, 1);
  auto const in_watts = watts.process(frame({3e-3F}, "W", 2), tags, 1);
  ASSERT_TRUE(in_watts.has_value());
  EXPECT_NEAR(values_of(in_watts.value())[0], 2e-3, 1e-9);
  Processor volts{mode(TraceMode::average)};
  std::ignore = volts.process(frame({1.0F}, "V"), tags, 1);
  auto const in_volts = volts.process(frame({0.0F}, "V", 2), tags, 1);
  ASSERT_TRUE(in_volts.has_value());
  EXPECT_NEAR(values_of(in_volts.value())[0], std::sqrt(0.5), 1e-6);
}

TEST(Measure, AnAverageIsExponentialWithWeightOneOverNAfterNFrames) {
  Processor processor{mode(TraceMode::average, 2)};
  auto const tags = schema();
  std::ignore = processor.process(frame({1.0F}, "W", 1), tags, 1);
  std::ignore = processor.process(frame({3.0F}, "W", 2), tags, 1);       // mean 2
  auto const result = processor.process(frame({6.0F}, "W", 3), tags, 1); // 2 + (6 − 2) / 2
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], 4.0, 1e-6);
  EXPECT_EQ(result->traces.front().count, 3U);
}

TEST(Measure, MaxHoldKeepsTheLargestAndMinHoldTheSmallestValue) {
  auto const tags = schema();
  Processor max{mode(TraceMode::max_hold)};
  Processor min{mode(TraceMode::min_hold)};
  for(auto const &[sequence, values] :
      std::vector<std::pair<std::uint64_t, std::vector<float>>>{{1, {-50, -10, -30}}, {2, {-20, -40, -35}}, {3, {-60, -15, -5}}}) {
    std::ignore = max.process(frame(values, "dBm", sequence), tags, 1);
    std::ignore = min.process(frame(values, "dBm", sequence), tags, 1);
  }
  auto const held_max = max.process(frame({-100, -100, -100}, "dBm", 4), tags, 1);
  auto const held_min = min.process(frame({0, 0, 0}, "dBm", 4), tags, 1);
  ASSERT_TRUE(held_max.has_value());
  ASSERT_TRUE(held_min.has_value());
  EXPECT_EQ(values_of(held_max.value()), (std::vector<float>{-20, -10, -5}));
  EXPECT_EQ(values_of(held_min.value()), (std::vector<float>{-60, -40, -35}));
}

TEST(Measure, AHoldRestartsWhenTheWindowTheUnitOrTheProvenanceChanges) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::max_hold)};
  std::ignore = processor.process(frame({-10, -10}, "dBm", 1, 0, 100), tags, 1);
  auto const window = processor.process(frame({-50, -50}, "dBm", 2, 0, 200), tags, 1);
  ASSERT_TRUE(window.has_value());
  EXPECT_EQ(values_of(window.value()), (std::vector<float>{-50, -50}));
  EXPECT_EQ(window->traces.front().count, 1U);
  auto const unit = processor.process(frame({40, 40}, "dBµV", 3, 0, 200), tags, 1);
  ASSERT_TRUE(unit.has_value());
  EXPECT_EQ(unit->traces.front().count, 1U);
  auto const same = processor.process(frame({30, 30}, "dBµV", 4, 0, 200), tags, 1);
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->traces.front().count, 2U);
  EXPECT_EQ(values_of(same.value()), (std::vector<float>{40, 40}));
  auto const rbw = processor.process(frame({30, 30}, "dBµV", 5, 0, 200, {{"rbw", 1000.0}}), tags, 1);
  ASSERT_TRUE(rbw.has_value());
  EXPECT_EQ(rbw->traces.front().count, 1U);
  EXPECT_EQ(values_of(rbw.value()), (std::vector<float>{30, 30}));
}

TEST(Measure, AHoldCountsMissedSweepsByTheDeviceCounterAndOtherwiseBySequence) {
  auto const tags = schema();
  Processor counter{mode(TraceMode::max_hold)};
  auto with_count = [](std::uint64_t sequence, std::uint64_t sweeps) {
    auto out = std::make_shared<Frame>(*frame({-10}, "dBm", sequence));
    out->device_sweep_count = sweeps;
    return std::shared_ptr<Frame const>(out);
  };
  std::ignore = counter.process(with_count(1, 100), tags, 1);
  auto const counted = counter.process(with_count(2, 104), tags, 1);
  ASSERT_TRUE(counted.has_value());
  EXPECT_EQ(counted->traces.front().count, 2U);
  EXPECT_EQ(counted->traces.front().sweeps, 5U);
  Processor sequence{mode(TraceMode::min_hold)};
  std::ignore = sequence.process(frame({-10}, "dBm", 1), tags, 1);
  auto const jumped = sequence.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(jumped.has_value());
  EXPECT_EQ(jumped->traces.front().count, 2U);
  EXPECT_EQ(jumped->traces.front().sweeps, 4U);
}

TEST(Measure, IncompleteFramesAndFramesOlderThanTheSettingsAreNotUsed) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::average)};
  auto partial = std::make_shared<Frame>(*frame({-10}));
  partial->complete = false;
  EXPECT_FALSE(processor.process(partial, tags, 1).has_value());
  EXPECT_FALSE(processor.process(frame({-10}), tags, 2).has_value()); // settings sequence 1 < 2
  auto const used = processor.process(frame({-10}), tags, 1);
  ASSERT_TRUE(used.has_value());
  EXPECT_EQ(used->traces.front().count, 1U);
}

TEST(Measure, ConfigureRestartsOnlyWhenTheModeOrTheCountChanges) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::average)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), tags, 1);
  Settings with_marker = mode(TraceMode::average);
  with_marker.markers.push_back(marker("m1", MarkerKind::peak));
  processor.configure(with_marker);
  auto const kept = processor.process(frame({-10}, "dBm", 2), tags, 1);
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept->traces.front().count, 2U);
  processor.configure(mode(TraceMode::average, 5));
  auto const restarted = processor.process(frame({-10}, "dBm", 3), tags, 1);
  ASSERT_TRUE(restarted.has_value());
  EXPECT_EQ(restarted->traces.front().count, 1U);
  processor.reset();
  auto const reset = processor.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(reset.has_value());
  EXPECT_EQ(reset->traces.front().count, 1U);
}

TEST(Measure, ComplexChannelsPassThroughTraceProcessing) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::max_hold)};
  auto complex_frame = [](std::uint64_t sequence, std::complex<float> value) {
    auto out = std::make_shared<Frame>(*frame({0}, "", sequence));
    out->channels.front().data = std::vector<std::complex<float>>{value};
    return std::shared_ptr<Frame const>(out);
  };
  std::ignore = processor.process(complex_frame(1, {1, 0}), tags, 1);
  auto const result = processor.process(complex_frame(2, {0.1F, 0.2F}), tags, 1);
  ASSERT_TRUE(result.has_value());
  auto const &data = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_EQ(data.front(), std::complex<float>(0.1F, 0.2F));
}

TEST(Measure, TheDeviceTraceModeIsNamedWhenBothTheDeviceAndLayer2Process) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::max_hold)};
  auto const on_average = processor.process(frame({-10}, "dBm", 1, 0, 0, {{"trace[1].mode", std::string{"avg"}}}), tags, 1);
  ASSERT_TRUE(on_average.has_value());
  EXPECT_EQ(on_average->device_trace_mode, "average");
  auto const on_clear = processor.process(frame({-10}, "dBm", 2, 0, 0, {{"trace[1].mode", std::string{"clear"}}}), tags, 1);
  ASSERT_TRUE(on_clear.has_value());
  EXPECT_EQ(on_clear->device_trace_mode, "");
  Settings marker_settings = mode(TraceMode::clear_write);
  marker_settings.markers = {marker("m1", MarkerKind::peak)};
  Processor markers_only{std::move(marker_settings)};
  auto const plain = markers_only.process(frame({-10}, "dBm", 1, 0, 0, {{"trace[1].mode", std::string{"avg"}}}), tags, 1);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->device_trace_mode, "");
}

TEST(Measure, APeakIsRefinedByTheParabolaThroughItsNeighbours) {
  // Samples of −(x − 5.3)² at x = 0 … 10: the parabola's vertex is the true peak.
  std::vector<float> values;
  for(int x = 0; x <= 10; ++x) {
    values.push_back(static_cast<float>(-((x - 5.3) * (x - 5.3))));
  }
  auto const readouts = markers(frame(values), {marker("m1", MarkerKind::peak)});
  ASSERT_EQ(readouts.size(), 1U);
  EXPECT_TRUE(readouts[0].found);
  EXPECT_NEAR(readouts[0].x, 5.3, 1e-5);
  ASSERT_TRUE(readouts[0].y.has_value());
  EXPECT_NEAR(readouts[0].y.value(), 0.0, 1e-5);
}

TEST(Measure, APeakAtTheTraceEdgeKeepsItsPoint) {
  auto const readouts = markers(frame({-5, -10, -20, -30}), {marker("m1", MarkerKind::peak)});
  EXPECT_TRUE(readouts[0].found);
  EXPECT_DOUBLE_EQ(readouts[0].x, 0.0);
  EXPECT_DOUBLE_EQ(readouts[0].y.value(), -5.0);
}

TEST(Measure, APeakOnAPlateauSitsInTheMiddleOfTheFirstHighestRun) {
  auto const readouts = markers(frame({-30, -10, -10, -10, -30, -10, -30}), {marker("m1", MarkerKind::peak)});
  EXPECT_DOUBLE_EQ(readouts[0].x, 2.0);
  EXPECT_DOUBLE_EQ(readouts[0].y.value(), -10.0);
}

TEST(Measure, NextPeakStepsDownThePeaksAndIsNotFoundBelowTheLast) {
  auto const input = frame({-50, -20, -50, -10, -50, -30, -50});
  auto const readouts =
      markers(input, {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"), marker("m3", MarkerKind::next_peak, "m2"),
                      marker("m4", MarkerKind::next_peak, "m3"), marker("m5", MarkerKind::next_peak, "m4")});
  EXPECT_NEAR(readouts[0].x, 3.0, 1e-9);
  EXPECT_NEAR(readouts[1].x, 1.0, 1e-9);
  EXPECT_NEAR(readouts[2].x, 5.0, 1e-9);
  EXPECT_FALSE(readouts[3].found); // the edge points (−50 beside a higher one) are no peaks
  EXPECT_FALSE(readouts[4].found);
}

TEST(Measure, NextPeakSkipsPeaksThatDoNotRiseByTheExcursion) {
  // The secondary peak at x 3 rises 6.5 dB above the dip at x 2 (−36.5) before the tone and falls to −60 on its right: it
  // counts at 6 dB and not at 7 dB; the bump at x 6 rises at most 4 dB above its sides.
  auto const input = frame({-60, -10, -36.5F, -30, -60, -58, -56, -60});
  std::vector<MarkerSpec> const specs{marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")};
  auto const at_six = markers(input, specs, std::nullopt, 6);
  ASSERT_TRUE(at_six[1].found);
  EXPECT_NEAR(at_six[1].x, 3.0, 0.5);
  EXPECT_FALSE(markers(input, specs, std::nullopt, 7)[1].found);
  auto const at_one = markers(input, specs, std::nullopt, 1);
  EXPECT_TRUE(at_one[1].found);
  // Peak itself is not subject to the excursion.
  EXPECT_TRUE(markers(frame({-50, -49.5F, -50}), {marker("m1", MarkerKind::peak)}, std::nullopt, 6)[0].found);
}

TEST(Measure, NextPeakIsNotFoundOnNoiseThatStaysWithinTheExcursion) {
  // One tone on noise of ±1 dB: next peak after the tone finds a noise peak without excursion and nothing at 6 dB.
  std::vector<float> values(401);
  for(auto [index, value] : std::views::enumerate(values)) {
    value = static_cast<float>(-100.0 + std::sin(static_cast<double>(index) * 1.7) + std::cos(static_cast<double>(index) * 0.9));
  }
  values[200] = -40;
  auto const input = frame(values);
  std::vector<MarkerSpec> const specs{marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")};
  EXPECT_TRUE(markers(input, specs, std::nullopt, 0)[1].found);
  auto const readouts = markers(input, specs, std::nullopt, 6);
  EXPECT_NEAR(readouts[0].x, 200.0, 0.5);
  EXPECT_FALSE(readouts[1].found);
}

TEST(Measure, AMarkerThatDoesNotTrackStaysWhereItsSearchFoundThePeak) {
  auto const tags = schema();
  Settings settings = mode(TraceMode::clear_write);
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak)};
  settings.markers[1].track = false;
  Processor processor{settings};
  auto const first = processor.process(frame({-50, -10, -50, -50, -50}, "dBm", 1), tags, 1);
  ASSERT_TRUE(first.has_value());
  EXPECT_DOUBLE_EQ(first->markers[1].x, 1.0);
  // The peak moves: the tracking marker follows, the other one stays and reads the level at its x.
  auto const moved = processor.process(frame({-50, -45, -50, -10, -50}, "dBm", 2), tags, 1);
  EXPECT_DOUBLE_EQ(moved->markers[0].x, 3.0);
  EXPECT_DOUBLE_EQ(moved->markers[1].x, 1.0);
  EXPECT_DOUBLE_EQ(moved->markers[1].y.value(), -45.0);
  // Unchanged settings keep the place; a window without its x reports it out of window.
  processor.configure(settings);
  EXPECT_DOUBLE_EQ(processor.process(frame({-50, -45, -50, -10, -50}, "dBm", 3), tags, 1)->markers[1].x, 1.0);
  auto const narrowed = processor.process(frame({-50, -10, -50}, "dBm", 4, 2, 4), tags, 1);
  EXPECT_FALSE(narrowed->markers[1].found);
  EXPECT_EQ(narrowed->markers[1].warnings, std::vector<std::string>{"out of window"});
  // The marker changed (track on and off again): its search runs again.
  settings.markers[1].track = true;
  processor.configure(settings);
  settings.markers[1].track = false;
  processor.configure(settings);
  EXPECT_DOUBLE_EQ(processor.process(frame({-50, -45, -50, -10, -50}, "dBm", 5), tags, 1)->markers[1].x, 3.0);
}

TEST(Measure, NDbDownInterpolatesBothSidesLinearly) {
  // Peak 0 dB at x 2; −3 dB is crossed halfway between x 1 (−2) and x 0 (−4) and a quarter of the way from x 3 (−1) to x 4 (−9).
  MarkerSpec at_peak = marker("m1", MarkerKind::x);
  at_peak.x = 2;
  auto const readouts = markers(frame({-4, -2, 0, -1, -9}), {at_peak, marker("m2", MarkerKind::ndb, "m1", 3)});
  ASSERT_TRUE(readouts[1].found);
  EXPECT_NEAR(readouts[1].left.value(), 0.5, 1e-9);
  EXPECT_NEAR(readouts[1].right.value(), 3.25, 1e-9);
  EXPECT_NEAR(readouts[1].right.value() - readouts[1].left.value(), 2.75, 1e-9);
  EXPECT_NEAR(readouts[1].y.value(), -3.0, 1e-9);
}

TEST(Measure, NDbDownIsNotFoundWhenTheTraceNeverFallsThatFar) {
  auto const readouts = markers(frame({-2, -1, 0, -1, -9}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::ndb, "m1", 3)});
  EXPECT_TRUE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found);
  EXPECT_FALSE(readouts[1].left.has_value());
}

TEST(Measure, ADeltaMarkerReportsItsDistanceAndLevelDifference) {
  auto const readouts = markers(frame({-50, -20, -50, -10, -50}, "dBm", 1, 0, 400),
                                {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1", 3, "m1")});
  EXPECT_FALSE(readouts[0].dx.has_value());
  EXPECT_NEAR(readouts[1].dx.value(), -200.0, 1e-9);
  EXPECT_NEAR(readouts[1].dy.value(), -10.0, 1e-9);
}

TEST(Measure, AnXMarkerReadsTheNearestPointAndIsNotFoundOutsideTheWindow) {
  MarkerSpec inside = marker("m1", MarkerKind::x);
  inside.x = 260;
  MarkerSpec outside = marker("m2", MarkerKind::x);
  outside.x = 401;
  auto const readouts = markers(frame({-1, -2, -3, -4, -5}, "dBm", 1, 0, 400), {inside, outside});
  EXPECT_DOUBLE_EQ(readouts[0].x, 300.0);
  EXPECT_DOUBLE_EQ(readouts[0].y.value(), -4.0);
  EXPECT_FALSE(readouts[1].found);
}

TEST(Measure, MarkersInWattsReadWattsAndDeltaInDb) {
  auto const readouts =
      markers(frame({1e-3F, 1e-2F, 1e-3F, 1e-4F, 1e-3F}, "W"), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1", 3, "m1")});
  EXPECT_NEAR(readouts[0].y.value(), 1e-2, 1e-6);
  EXPECT_EQ(readouts[0].unit, "W");
  EXPECT_NEAR(readouts[1].x, 4.0, 1e-9); // the edge run at x 4 rises above its neighbour
  EXPECT_NEAR(readouts[1].dy.value(), -10.0, 1e-4);
}

TEST(Measure, AMarkerOnAComplexChannelIsPlacedByMagnitudeAndReadsTheComplexValue) {
  auto input = std::make_shared<Frame>(*frame({0, 0, 0}));
  input->channels.front().id = "s21";
  input->channels.front().unit = "";
  input->channels.front().data = std::vector<std::complex<float>>{{0.1F, 0}, {0, 0.5F}, {0.2F, 0.2F}};
  auto const readouts = markers(input, {marker("m1", MarkerKind::peak)});
  ASSERT_TRUE(readouts[0].found);
  EXPECT_DOUBLE_EQ(readouts[0].x, 1.0);
  EXPECT_FALSE(readouts[0].y.has_value());
  ASSERT_TRUE(readouts[0].value.has_value());
  EXPECT_NEAR(readouts[0].value->imag(), 0.5, 1e-7);
  EXPECT_EQ(readouts[0].channel, "s21");
}

TEST(Measure, APeakWarnsWhenThePointSpacingExceedsHalfTheRbw) {
  auto const input = frame({-30, -10, -30}, "dBm", 1, 0, 2000);
  EXPECT_EQ(markers(input, {marker("m1", MarkerKind::peak)}, 1000.0)[0].warnings.size(), 1U);
  EXPECT_TRUE(markers(input, {marker("m1", MarkerKind::peak)}, 3000.0)[0].warnings.empty());
}

TEST(Measure, SettingsThatBreakARuleAreRefused) {
  std::vector<device::Id> const channels{"trace[1]"};
  EXPECT_FALSE(rfbench::measure::check(mode(TraceMode::average), channels).has_value());
  EXPECT_TRUE(rfbench::measure::check(mode(TraceMode::average, 1), channels).has_value());
  Settings twice = mode(TraceMode::clear_write);
  twice.markers = {marker("m1", MarkerKind::peak), marker("m1", MarkerKind::peak)};
  EXPECT_TRUE(rfbench::measure::check(twice, channels).has_value());
  Settings forward = mode(TraceMode::clear_write);
  forward.markers = {marker("m1", MarkerKind::next_peak, "m2"), marker("m2", MarkerKind::peak)};
  EXPECT_TRUE(rfbench::measure::check(forward, channels).has_value());
  Settings no_db = mode(TraceMode::clear_write);
  no_db.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::ndb, "m1", 0)};
  EXPECT_TRUE(rfbench::measure::check(no_db, channels).has_value());
  Settings channel = mode(TraceMode::clear_write);
  channel.markers = {marker("m1", MarkerKind::peak)};
  channel.markers[0].channel = "trace[9]";
  EXPECT_TRUE(rfbench::measure::check(channel, channels).has_value());
  Settings excursion = mode(TraceMode::clear_write);
  excursion.excursion = -1;
  EXPECT_TRUE(rfbench::measure::check(excursion, channels).has_value());
}

TEST(Measure, AMinIsTheLowestPointAndIsRefinedByTheParabola) {
  // Samples of (x − 3.7)²: the parabola's vertex is the true minimum.
  std::vector<float> values;
  for(int x = 0; x <= 8; ++x) {
    values.push_back(static_cast<float>((x - 3.7) * (x - 3.7)));
  }
  auto const readouts = markers(frame(values), {marker("m1", MarkerKind::min)});
  ASSERT_TRUE(readouts[0].found);
  EXPECT_NEAR(readouts[0].x, 3.7, 1e-4);
  ASSERT_TRUE(readouts[0].y.has_value());
  EXPECT_NEAR(readouts[0].y.value(), 0.0, 1e-4);
}

TEST(Measure, AMinOnAPlateauSitsInTheMiddleOfTheFirstLowestRun) {
  auto const readouts = markers(frame({-10, -30, -30, -30, -10}), {marker("m1", MarkerKind::min)});
  EXPECT_DOUBLE_EQ(readouts[0].x, 2.0);
  EXPECT_DOUBLE_EQ(readouts[0].y.value(), -30.0);
}

TEST(Measure, PeakLeftAndPeakRightFindTheNextPeakEitherSideOfTheirMarker) {
  // Peaks at x 1 (−20), 3 (−10) and 5 (−30); the marker on the highest (x 3) searches both sides.
  auto const input = frame({-50, -20, -50, -10, -50, -30, -50});
  auto const readouts =
      markers(input, {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_right, "m1"), marker("m3", MarkerKind::peak_left, "m1")},
              std::nullopt, 0);
  EXPECT_NEAR(readouts[0].x, 3.0, 1e-9);
  EXPECT_NEAR(readouts[1].x, 5.0, 1e-9);
  EXPECT_NEAR(readouts[2].x, 1.0, 1e-9);
}

TEST(Measure, PeakLeftSkipsAPeakThatDoesNotRiseByTheExcursion) {
  // The only peak left of the highest (x 4) is at x 1; its dip (x 0, −21) is 1 dB below it, so it stands out at 0 dB
  // of excursion and not at 2 dB.
  auto const input = frame({-21, -20, -24, -30, -10, -30});
  std::vector<MarkerSpec> const specs{marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_left, "m1")};
  auto const at_zero = markers(input, specs, std::nullopt, 0);
  ASSERT_TRUE(at_zero[1].found);
  EXPECT_GT(at_zero[1].x, 0.0); // the peak at x 1, refined by the parabola, lies left of the highest at x 4
  EXPECT_LT(at_zero[1].x, 4.0);
  EXPECT_FALSE(markers(input, specs, std::nullopt, 2)[1].found);
}

TEST(Measure, ANoiseMarkerReportsTheDensityForASampleDetector) {
  // P = −100 dBm, RBW 1 kHz, no ENBW ratio (uses 1), sample detector with no averaging: C = 2.51.
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const readouts = markers_with(input, {noise}, prov);
  ASSERT_TRUE(readouts[0].found);
  ASSERT_TRUE(readouts[0].noise.has_value());
  EXPECT_NEAR(readouts[0].noise.value(), -127.49, 1e-2); // −100 − 10·log10(1000) + 2.51
  EXPECT_EQ(readouts[0].warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, ANoiseMarkerUsesNoCorrectionForAnRmsDetectorAndTheEnbwRatioWhenPresent) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  rfbench::measure::Provenance const rms{.rbw = 1000.0, .enbw_ratio = 1.065, .detector = "rms", .device_trace_mode = ""};
  auto const readouts = markers_with(input, {noise}, rms);
  ASSERT_TRUE(readouts[0].noise.has_value());
  EXPECT_NEAR(readouts[0].noise.value(), -130.27, 1e-2); // −100 − 10·log10(1065) + 0
  EXPECT_TRUE(readouts[0].warnings.empty());
  rfbench::measure::Provenance const with_enbw{.rbw = 1000.0, .enbw_ratio = 1.065, .detector = "sample", .device_trace_mode = ""};
  auto const density = markers_with(input, {noise}, with_enbw);
  ASSERT_TRUE(density[0].noise.has_value());
  EXPECT_NEAR(density[0].noise.value(), -127.76, 1e-2); // −100 − 10·log10(1065) + 2.51
  EXPECT_TRUE(density[0].warnings.empty());
}

TEST(Measure, ANoiseMarkerReadsTheDeviceTraceModeOfItsOwnChannel) {
  // Trace 1 is held by the device, trace 2 is not: only trace 2 has a noise density.
  auto two = std::make_shared<Frame>(*frame({-100, -100, -100}, "dBm", 1, 0, 2));
  two->channels.push_back(two->channels.front());
  two->channels.back().id = "trace[2]";
  auto [tags, with_values] =
      with_prov(two, rfbench::measure::Provenance{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = "max_hold"});
  device::Parameter second;
  second.id = "trace[2].mode";
  second.type = device::Type::choice;
  second.tag = "spectrum.trace_mode";
  second.choices = {{.id = "clear", .label = "Clear/write", .tag_value = "clear_write"}};
  tags.parameters.push_back(second);
  auto valued = std::make_shared<Frame>(*with_values);
  valued->provenance.emplace_back("trace[2].mode", std::string{"clear"});
  std::vector<MarkerSpec> specs{marker("m1", MarkerKind::noise), marker("m2", MarkerKind::noise)};
  specs[0].x = specs[1].x = 1;
  specs[1].channel = "trace[2]";
  auto const readouts = rfbench::measure::evaluate_markers(*valued, tags, specs, places_of(specs, *valued, TraceMode::clear_write), 0);
  EXPECT_FALSE(readouts[0].noise.has_value());
  EXPECT_TRUE(readouts[1].noise.has_value());
}

TEST(Measure, ANoiseMarkerSaysSoWhenTheProvenanceLacksATerm) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  // No RBW.
  rfbench::measure::Provenance const no_rbw{.rbw = std::nullopt, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const without = markers_with(input, {noise}, no_rbw);
  EXPECT_FALSE(without[0].noise.has_value());
  EXPECT_EQ(without[0].warnings, std::vector<std::string>{"no RBW in the provenance"});
  // A detector the rule does not correct.
  rfbench::measure::Provenance const peak{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "peak", .device_trace_mode = ""};
  auto const unsupported = markers_with(input, {noise}, peak);
  EXPECT_FALSE(unsupported[0].noise.has_value());
  EXPECT_EQ(unsupported[0].warnings.size(), 1U);
  EXPECT_NE(unsupported[0].warnings[0].find("peak"), std::string::npos);
  // A device average whose domain the provenance lacks.
  rfbench::measure::Provenance const averaged{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = "average"};
  auto const no_domain = markers_with(input, {noise}, averaged);
  EXPECT_FALSE(no_domain[0].noise.has_value());
  EXPECT_EQ(no_domain[0].warnings.size(), 1U);
}

TEST(Measure, ANoiseMarkerFollowsTheLayerTwoTraceMode) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  // The layer-2 average runs in power, so it drops the correction whatever the detector.
  rfbench::measure::Provenance const plain{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const layered = markers_with(input, {noise}, plain, 0, TraceMode::average);
  ASSERT_TRUE(layered[0].noise.has_value());
  EXPECT_NEAR(layered[0].noise.value(), -130.0, 1e-2);
}

TEST(Measure, ANoiseMarkerCarriesNoDensityOnAHeldTraceAPlainUnitOrAComplexChannel) {
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const held = markers_with(frame({-100, -100, -100}, "dBm", 1, 0, 2), {noise}, prov, 0, TraceMode::max_hold);
  EXPECT_FALSE(held[0].noise.has_value());
  EXPECT_EQ(held[0].warnings, std::vector<std::string>{"held trace"});
  auto const plain = markers_with(frame({1, 1, 1}, "xyz", 1, 0, 2), {noise}, prov);
  EXPECT_FALSE(plain[0].noise.has_value());
  EXPECT_EQ(plain[0].warnings, std::vector<std::string>{"not a power unit"});
  auto complex_frame = std::make_shared<Frame>(*frame({0, 0, 0}));
  complex_frame->channels.front().unit = "";
  complex_frame->channels.front().data = std::vector<std::complex<float>>{{0.1F, 0}, {0.2F, 0}, {0.1F, 0}};
  auto const complex = markers_with(complex_frame, {noise}, prov);
  EXPECT_FALSE(complex[0].noise.has_value());
  EXPECT_EQ(complex[0].warnings, std::vector<std::string>{"not a real channel"});
}

TEST(Measure, ANoiseMarkerIsFixedAtItsXAndOutofWindowBeyondIt) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec inside = marker("m1", MarkerKind::noise);
  inside.x = 1.4; // the grid is 0, 1, 2; the nearest point to 1.4 is x 1
  MarkerSpec outside = marker("m2", MarkerKind::noise);
  outside.x = 9;
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const readouts = markers_with(input, {inside, outside}, prov);
  EXPECT_NEAR(readouts[0].x, 1.0, 1e-9); // the nearest point
  EXPECT_FALSE(readouts[1].found);
  EXPECT_EQ(readouts[1].warnings, std::vector<std::string>{"out of window"});
}

TEST(Measure, TheNewMarkerKindsAreCheckedAndTheOldSettingsStillLoad) {
  std::vector<device::Id> const channels{"trace[1]"};
  Settings old = mode(TraceMode::clear_write);
  old.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"), marker("m3", MarkerKind::ndb, "m1")};
  EXPECT_FALSE(rfbench::measure::check(old, channels).has_value());
  Settings added = mode(TraceMode::clear_write);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  added.markers = {noise, marker("m2", MarkerKind::min), marker("m3", MarkerKind::peak_left, "m1"), marker("m4", MarkerKind::peak_right, "m1")};
  EXPECT_FALSE(rfbench::measure::check(added, channels).has_value());
  Settings noise_without_x = mode(TraceMode::clear_write);
  noise_without_x.markers = {marker("m1", MarkerKind::noise)}; // x defaults to 0, finite, so it is accepted
  EXPECT_FALSE(rfbench::measure::check(noise_without_x, channels).has_value());
  Settings left_without_of = mode(TraceMode::clear_write);
  left_without_of.markers = {marker("m1", MarkerKind::peak_left)};
  EXPECT_TRUE(rfbench::measure::check(left_without_of, channels).has_value());
}

TEST(Measure, AProcessorKeepsUpWithALargeTraceAtFrameRate) {
  auto const tags = schema();
  Settings settings = mode(TraceMode::average);
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"), marker("m3", MarkerKind::ndb, "m1")};
  settings.memory_math = "MEM1";
  Memory memory;
  Processor processor{settings};
  std::vector<float> values(10001);
  for(auto [index, value] : std::views::enumerate(values)) {
    value = static_cast<float>(-100.0 + (50.0 * std::exp(-std::pow((static_cast<double>(index) - 5000.0) / 50.0, 2))));
  }
  constexpr int frames = 50;
  auto const begin = std::chrono::steady_clock::now();
  for(int sequence = 1; sequence <= frames; ++sequence) {
    ASSERT_TRUE(processor.process(frame(values, "dBm", static_cast<std::uint64_t>(sequence)), tags, 1, &memory).has_value());
    if(sequence == 1) {
      memory.slots[0] = Memory::Slot{.frame = processor.last_processed()}; // the store: the first frame into MEM1
    }
  }
  double const per_frame_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / frames;
  std::cout << "10001 points, average, 3 markers and the math: " << per_frame_ms << " ms per frame\n";
  EXPECT_LT(per_frame_ms, 10.0); // 100 frames/s; the frame building above is counted too
}

// A frame of one complex channel on a grid from 0 to count − 1, with the provenance given.
std::shared_ptr<Frame const> complex_frame(std::vector<std::complex<float>> values, std::uint64_t sequence = 1, device::Values provenance = {}) {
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

TEST(Measure, DataMinusMemoryInDbOnARealChannel) {
  // −10 dBm against −20 dBm is +10 dB; 2 W against 1 W is +3.01 dB; 2 V against 1 V is +6.02 dB; a plain unit keeps
  // its own unit and the plain difference.
  Memory memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  auto const dbm = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(dbm.has_value());
  EXPECT_EQ(dbm->frame->channels.front().unit, "dB");
  EXPECT_EQ(dbm->memory_math, "MEM1");
  EXPECT_EQ(dbm->memory_math_reason, "");
  auto const &dbm_values = std::get<std::vector<float>>(dbm->frame->channels.front().data);
  EXPECT_NEAR(dbm_values[0], 10.0, 1e-5);
  EXPECT_NEAR(dbm_values[1], -10.0, 1e-5);
  memory.slots[0] = Memory::Slot{.frame = frame({1.0F, 1.0F}, "W"), .mode = TraceMode::clear_write};
  auto const watt = processor.process(frame({2.0F, 0.5F}, "W"), schema(), 1, &memory);
  ASSERT_TRUE(watt.has_value());
  auto const &watt_values = std::get<std::vector<float>>(watt->frame->channels.front().data);
  EXPECT_NEAR(watt_values[0], 3.0103, 1e-3);
  EXPECT_NEAR(watt_values[1], -3.0103, 1e-3);
  memory.slots[0] = Memory::Slot{.frame = frame({1.0F, 1.0F}, "V"), .mode = TraceMode::clear_write};
  auto const volt = processor.process(frame({2.0F, 0.5F}, "V"), schema(), 1, &memory);
  ASSERT_TRUE(volt.has_value());
  auto const &volt_values = std::get<std::vector<float>>(volt->frame->channels.front().data);
  EXPECT_NEAR(volt_values[0], 6.0206, 1e-3);
  EXPECT_NEAR(volt_values[1], -6.0206, 1e-3);
  memory.slots[0] = Memory::Slot{.frame = frame({2.0F, 2.0F}, "counts"), .mode = TraceMode::clear_write};
  auto const plain = processor.process(frame({5.0F, 1.0F}, "counts"), schema(), 1, &memory);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->frame->channels.front().unit, "counts");
  auto const &plain_values = std::get<std::vector<float>>(plain->frame->channels.front().data);
  EXPECT_NEAR(plain_values[0], 3.0, 1e-5);
  EXPECT_NEAR(plain_values[1], -1.0, 1e-5);
}

TEST(Measure, ARealMemorysOneChannelServesEveryTrace) {
  // The memory holds one channel; trace 2's math, the memory math on both traces and a marker naming another channel all read it.
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::max_hold;
  settings.traces[1].math = "MEM1";
  Processor per_trace{settings};
  auto const mathed = per_trace.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(mathed.has_value());
  ASSERT_EQ(mathed->frame->channels.size(), 2U);
  EXPECT_EQ(mathed->traces[1].math_reason, "");
  EXPECT_EQ(std::get<std::vector<float>>(mathed->frame->channels[1].data), (std::vector<float>{10.0F, -10.0F}));
  settings.traces[1].math = "";
  settings.memory_math = "MEM1";
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.trace = "MEM1";
  on_memory.channel = "no such channel";
  settings.markers = {on_memory};
  Processor whole{settings};
  auto const both = whole.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(both.has_value());
  EXPECT_EQ(both->memory_math_reason, "");
  for(auto const &channel : both->frame->channels) {
    EXPECT_EQ(std::get<std::vector<float>>(channel.data), (std::vector<float>{10.0F, -10.0F}));
  }
  ASSERT_EQ(both->markers.size(), 1U);
  EXPECT_TRUE(both->markers[0].found);
}

TEST(Measure, DataOverMemoryOnAComplexChannel) {
  // (1 + 1j) / (1 + 0j) is 1 + 1j; (2 + 0j) / (1 + 1j) is 1 − 1j; the result channel carries no unit.
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = complex_frame({{1, 0}, {1, 1}}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  auto const result = processor.process(complex_frame({{1, 1}, {2, 0}}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->frame->channels.front().unit, "");
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0].real(), 1.0, 1e-6);
  EXPECT_NEAR(values[0].imag(), 1.0, 1e-6);
  EXPECT_NEAR(values[1].real(), 1.0, 1e-6);
  EXPECT_NEAR(values[1].imag(), -1.0, 1e-6);
}

TEST(Measure, TheMemoryMathIsRefusedWhenTheXAxisDoesNotMatch) {
  // The memory holds three points, the frame two: the math is refused and the frame is delivered unchanged.
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->memory_math, "MEM1");
  EXPECT_EQ(result->memory_math_reason, "the memory's x axis does not match the frame's");
  auto const &values = std::get<std::vector<float>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0], -10.0F, 1e-6);
  EXPECT_NEAR(values[1], -30.0F, 1e-6);
}

TEST(Measure, TheMemoryMathIsRefusedWhenTheChannelsDoNotMatch) {
  // A unit change (dBm to dBµV) leaves the x axis alone; the channels differ and the math is refused.
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}, "dBµV"), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}, "dBm"), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->memory_math_reason, "the memory's channels do not match the frame's");
}

TEST(Measure, ATrackingReferenceIsRefusedOnceASettingChanged) {
  // A reference stored with the generator's output on normalises only frames taken with the same settings.
  auto const with = [](std::shared_ptr<Frame const> const &taken, bool output, double gain) {
    Frame copy = *taken;
    copy.provenance = {{"generator.output", rfbench::device::Value{output}}, {"generator.gain.pga", rfbench::device::Value{gain}}};
    return std::make_shared<Frame const>(std::move(copy));
  };
  Memory memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  auto const reason = [&](std::shared_ptr<Frame const> const &live) {
    auto const result = processor.process(live, schema(), 1, &memory);
    EXPECT_TRUE(result.has_value());
    return result.has_value() ? result->memory_math_reason : std::string{"failed"};
  };
  memory.slots[0] = Memory::Slot{.frame = with(frame({-20.0F, -20.0F}), true, 10), .mode = TraceMode::clear_write};
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), true, 10)), "");
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), true, 20)), "the settings changed since the reference was stored with the output on");
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), false, 10)), "the settings changed since the reference was stored with the output on");
  // any other memory keeps comparing across a settings change
  memory.slots[0] = Memory::Slot{.frame = with(frame({-20.0F, -20.0F}), false, 10), .mode = TraceMode::clear_write};
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), false, 20)), "");
}

TEST(Measure, TheMemoryMathIsRefusedWhenTheSlotHoldsNoTrace) {
  Memory const memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.memory_math = "MEM2";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->memory_math, "MEM2");
  EXPECT_EQ(result->memory_math_reason, "memory MEM2 holds no trace");
}

TEST(Measure, AMarkerOnAMemoryReadsTheMemorysTrace) {
  // The peak marker sits on MEM1, whose trace peaks at its first point (−10 dBm at the edge, so no parabola moves it).
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-10.0F, -30.0F, -50.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.trace = "MEM1";
  settings.markers = {on_memory};
  Processor processor{settings};
  auto const result = processor.process(frame({-30.0F, -50.0F, -10.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].trace, "MEM1");
  EXPECT_NEAR(result->markers[0].x, 0.0, 1e-9);
  EXPECT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(result->markers[0].y.value(), -10.0, 1e-5);
  EXPECT_EQ(result->markers[0].unit, "dBm");
}

TEST(Measure, AMarkerOnAnEmptyMemoryIsNotFound) {
  Memory const memory;
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.trace = "MEM1";
  settings.markers = {on_memory};
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_FALSE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].trace, "MEM1");
  EXPECT_EQ(result->markers[0].warnings, std::vector<std::string>{"memory MEM1 holds no trace"});
}

TEST(Measure, TheMemoryFieldsAreCheckedAndTheOldSettingsStillLoad) {
  std::vector<device::Id> const channels{"trace[1]"};
  Settings const old = mode(TraceMode::clear_write); // no memory_math, no marker trace: a settings object from before those fields
  EXPECT_FALSE(rfbench::measure::check(old, channels).has_value());
  Settings bad_math = mode(TraceMode::clear_write);
  bad_math.memory_math = "M1";
  EXPECT_TRUE(rfbench::measure::check(bad_math, channels).has_value());
  Settings bad_trace = mode(TraceMode::clear_write);
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.trace = "M1";
  bad_trace.markers = {on_memory};
  EXPECT_TRUE(rfbench::measure::check(bad_trace, channels).has_value());
  Settings good = mode(TraceMode::clear_write);
  good.memory_math = "MEM1";
  MarkerSpec on_second = marker("m2", MarkerKind::peak);
  on_second.trace = "MEM2";
  good.markers = {on_second};
  EXPECT_FALSE(rfbench::measure::check(good, channels).has_value());
}

// A frame of the two real channels of the sim's analyzer stream, on a grid from 0 to count − 1.
std::shared_ptr<Frame const> two_channel_frame(std::vector<float> first, std::vector<float> second, std::uint64_t sequence = 1) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(first.size());
  out->x = device::Axis{.points = device::Grid{.start = 0, .stop = static_cast<double>(count - 1), .count = count}, .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(first)});
  out->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::move(second)});
  return out;
}

TEST(Measure, TwoTracesOnOneSourceDeliverClearWriteAndMaxHold) {
  // The cheap way: the device delivers trace[1] once, layer 2 computes both results.
  Settings settings;
  settings.traces[1].mode = TraceMode::max_hold;
  Processor processor{settings};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->frame->channels.size(), 2U); // one channel per trace, both of the source's id
  EXPECT_EQ(result->frame->channels[0].id, "trace[1]");
  EXPECT_EQ(result->frame->channels[1].id, "trace[1]");
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -30.0, 1e-6); // the clear write
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -10.0, 1e-6); // the hold
  ASSERT_EQ(result->traces.size(), 2U);
  EXPECT_EQ(result->traces[0].mode, TraceMode::clear_write);
  EXPECT_EQ(result->traces[0].count, 1U); // a clear_write trace counts 1
  EXPECT_EQ(result->traces[1].mode, TraceMode::max_hold);
  EXPECT_EQ(result->traces[1].count, 2U);
  EXPECT_EQ(result->traces[1].sweeps, 2U);
}

TEST(Measure, TheAverageCountIsPerTrace) {
  Settings settings;
  settings.traces[0].mode = TraceMode::average;
  settings.traces[0].count = 2;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::average;
  settings.traces[1].count = 10;
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-10.0F}, {-10.0F}, 1), schema(), 1);
  std::ignore = processor.process(two_channel_frame({-20.0F}, {-20.0F}, 2), schema(), 1);
  auto const result = processor.process(two_channel_frame({-40.0F}, {-40.0F}, 3), schema(), 1);
  // The power average with weight 1/min(count, k) after −10, −20 and −40 dBm: −15.60 dBm at count 2, −14.35 dBm at 10.
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -15.599, 1e-2);
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -14.354, 1e-2);
  EXPECT_EQ(result->traces[0].average_count, 2U);
  EXPECT_EQ(result->traces[1].average_count, 10U);
}

TEST(Measure, ABlankTraceDeliversNoChannelAndNoEntry) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]"; // blank: its channel is appended raw
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-30}, {5}, 1), schema(), 1);
  auto const result = processor.process(two_channel_frame({-10}, {7}, 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->traces.size(), 1U);
  ASSERT_EQ(result->frame->channels.size(), 2U); // the held trace[1] and the raw trace[2]
  EXPECT_EQ(result->frame->channels[1].id, "trace[2]");
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -10.0, 1e-6);
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], 7.0, 1e-6);
}

TEST(Measure, AViewTraceFreezesTheLastResultOfAnotherMode) {
  Processor processor{mode(TraceMode::average, 2)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  ASSERT_TRUE(processor.process(frame({-20}, "dBm", 2), schema(), 1).has_value());
  processor.configure(mode(TraceMode::view));
  auto const frozen = processor.process(frame({-30}, "dBm", 3), schema(), 1);
  ASSERT_TRUE(frozen.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(frozen->frame->channels[0].data)[0], -12.596, 1e-3); // the average froze
  EXPECT_EQ(frozen->traces.front().count, 2U);                                                  // the counts froze at the switch
  auto const later = processor.process(frame({-40}, "dBm", 4), schema(), 1);
  ASSERT_TRUE(later.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(later->frame->channels[0].data)[0], -12.596, 1e-3);
  EXPECT_EQ(later->traces.front().count, 2U); // they do not advance afterwards
  EXPECT_EQ(later->traces.front().sweeps, 2U);
}

TEST(Measure, AViewTraceFromTheStartFreezesTheFirstFrame) {
  Processor processor{mode(TraceMode::view)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-20}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -10.0, 1e-6);
  EXPECT_EQ(result->traces.front().count, 1U);
  EXPECT_EQ(result->traces.front().sweeps, 1U);
}

TEST(Measure, AMarkerOnTraceTwoReadsTraceTwo) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::clear_write;
  MarkerSpec on_two = marker("m1", MarkerKind::peak);
  on_two.trace_no = 2;
  settings.markers = {on_two};
  Processor processor{settings};
  auto const result = processor.process(two_channel_frame({-10, -50, -10}, {-50, -10, -50}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].channel, "trace[2]");
  EXPECT_NEAR(result->markers[0].x, 1.0, 1e-9);
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(result->markers[0].y.value(), -10.0, 1e-5);
}

TEST(Measure, AMarkerOnABlankTraceReadsTheFirstChannelWithItsSourceId) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]"; // blank
  MarkerSpec on_blank = marker("m1", MarkerKind::peak);
  on_blank.trace_no = 2;
  settings.markers = {on_blank};
  Processor processor{settings};
  auto const result = processor.process(two_channel_frame({-10, -50, -10}, {-50, -10, -50}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].channel, "trace[2]"); // the raw channel no non-blank trace sources
  EXPECT_NEAR(result->markers[0].x, 1.0, 1e-9);
}

TEST(Measure, ANoiseMarkerJudgesTheModeOfTheTraceItSitsOn) {
  Settings settings;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::max_hold;
  MarkerSpec on_two = marker("m1", MarkerKind::noise);
  on_two.trace_no = 2;
  settings.markers = {on_two};
  Processor processor{settings};
  auto with_rbw = std::make_shared<Frame>(*two_channel_frame({-10, -50, -10}, {-50, -10, -50}));
  with_rbw->provenance.emplace_back("rbw", 1000.0);
  auto const result = processor.process(with_rbw, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_EQ(result->markers[0].warnings, std::vector<std::string>{"held trace"});
}

TEST(Measure, AReferenceOnAnotherChannelIsFoundWithoutDx) {
  // The two markers sit on the two delivered channels of one source: same id, but another channel, so no dx and dy.
  Settings settings;
  settings.traces[1].mode = TraceMode::max_hold;
  MarkerSpec second = marker("m2", MarkerKind::peak, "", 3, "m1");
  second.trace_no = 2;
  settings.markers = {marker("m1", MarkerKind::peak), second};
  Processor processor{settings};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 2U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_TRUE(result->markers[1].found);
  EXPECT_FALSE(result->markers[1].dx.has_value());
  EXPECT_FALSE(result->markers[1].dy.has_value());
}

TEST(Measure, ASourceThatLeftTheStreamDeliversNoChannelAndClearsTheState) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::average;
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-30}, {5}, 1), schema(), 1);
  auto const both = processor.process(two_channel_frame({-10}, {7}, 2), schema(), 1);
  ASSERT_TRUE(both.has_value());
  ASSERT_EQ(both->traces.size(), 2U);
  auto const gone = processor.process(frame({-20}, "dBm", 3), schema(), 1); // trace[2] written off: one channel only
  ASSERT_TRUE(gone.has_value());
  ASSERT_EQ(gone->traces.size(), 1U);
  EXPECT_EQ(gone->frame->channels.size(), 1U);
  auto const back = processor.process(two_channel_frame({-40}, {9}, 4), schema(), 1);
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->traces.size(), 2U);
  EXPECT_EQ(back->traces[1].count, 1U); // its state was cleared while its source was gone
}

TEST(Measure, ALastProcessedHoldsTheFrameBeforeTheTraceMath) {
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::max_hold);
  settings.memory_math = "MEM1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->memory_math, "MEM1");
  EXPECT_EQ(result->frame->channels[0].unit, "dB"); // the math replaced the displayed channels
  ASSERT_TRUE(processor.last_processed() != nullptr);
  EXPECT_EQ(processor.last_processed()->channels[0].unit, "dBm");
  auto const &held = std::get<std::vector<float>>(processor.last_processed()->channels[0].data);
  EXPECT_NEAR(held[0], -10.0, 1e-6);
  EXPECT_NEAR(held[1], -30.0, 1e-6);
}

TEST(Measure, ATraceSettingThatBreaksARuleIsRefused) {
  std::vector<device::Id> const channels{"trace[1]"};
  Settings bad_source = mode(TraceMode::clear_write);
  bad_source.traces[1].source = "trace[9]";
  EXPECT_EQ(rfbench::measure::check(bad_source, channels).value_or(""), "trace 2: source is not a channel of the stream");
  Settings bad_count = mode(TraceMode::clear_write);
  bad_count.traces[0].count = 1;
  EXPECT_EQ(rfbench::measure::check(bad_count, channels).value_or(""), "trace 1: count is not within 2-10000");
  Settings bad_trace_no = mode(TraceMode::clear_write);
  MarkerSpec out_of_range = marker("m1", MarkerKind::peak);
  out_of_range.trace_no = 7;
  bad_trace_no.markers = {out_of_range};
  EXPECT_EQ(rfbench::measure::check(bad_trace_no, channels).value_or(""), "marker m1: trace_no is not within 1-6");
}

TEST(Measure, AViewTraceOnAnotherPointCountDeliversNothingAndKeepsTheFreeze) {
  // The frozen result cannot ride a frame of another point count: every channel holds x.count values.
  Processor processor{mode(TraceMode::average, 2)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  ASSERT_TRUE(processor.process(frame({-20}, "dBm", 2), schema(), 1).has_value());
  processor.configure(mode(TraceMode::view));
  auto const other = processor.process(frame({-30, -40}, "dBm", 3), schema(), 1);
  ASSERT_TRUE(other.has_value());
  EXPECT_TRUE(other->traces.empty()); // no entry, and the device's frame goes through unchanged
  EXPECT_EQ(other->frame->channels.size(), 1U);
  auto const back = processor.process(frame({-50}, "dBm", 4), schema(), 1);
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->traces.size(), 1U);
  EXPECT_NEAR(std::get<std::vector<float>>(back->frame->channels[0].data)[0], -12.596, 1e-3); // the freeze kept
}

TEST(Measure, ANoiseMarkerUsesTheChannelItsOwnDetectorParameter) {
  // `trace[2]` carries its own `detector` parameter: the noise marker on it reads that channel's detector, and the
  // stream's `detector` stays trace[1]'s.
  device::Schema schema;
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and tag name different things; a wrapper type adds noise
  auto choice = [&schema](std::string const &id, std::string const &tag, std::string const &value) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = tag;
    parameter.type = device::Type::choice;
    parameter.choices = {{.id = value, .label = value, .tag_value = value}};
    schema.parameters.push_back(std::move(parameter));
  };
  choice("detector", "spectrum.detector", "sample");
  choice("trace[2].detector", "spectrum.detector", "rms");
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  rbw.type = device::Type::real;
  schema.parameters.push_back(rbw);
  auto input = std::make_shared<Frame>(*two_channel_frame({-100, -100, -100}, {-100, -100, -100}));
  input->provenance = {{"detector", "sample"}, {"trace[2].detector", "rms"}, {"rbw", 1000.0}};
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  auto const readouts =
      rfbench::measure::evaluate_markers(*input, schema, {noise}, {rfbench::measure::MarkerPlace{.channel = 1, .mode = TraceMode::clear_write}}, 0);
  ASSERT_TRUE(readouts[0].found);
  ASSERT_TRUE(readouts[0].noise.has_value());
  EXPECT_NEAR(readouts[0].noise.value(), -130.0, 1e-2); // −100 − 10·log10(1000) + 0, the rms detector's correction
  EXPECT_EQ(readouts[0].warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AReferenceThatNamesNoEarlierMarkerIsRefused) {
  // `reference` is the id of an earlier marker.
  std::vector<device::Id> const channels{"trace[1]"};
  Settings reference = mode(TraceMode::clear_write);
  reference.markers = {marker("m1", MarkerKind::peak, "", 3, "m9")};
  EXPECT_EQ(rfbench::measure::check(reference, channels).value_or(""), "marker m1: reference names no earlier marker");
}

TEST(Measure, AnXMarkerWithANonFiniteXIsRefused) {
  // `x` is a number, needed by the x and noise markers.
  std::vector<device::Id> const channels{"trace[1]"};
  Settings infinite = mode(TraceMode::clear_write);
  MarkerSpec x_marker = marker("m1", MarkerKind::x);
  x_marker.x = std::numeric_limits<double>::infinity();
  infinite.markers = {x_marker};
  EXPECT_EQ(rfbench::measure::check(infinite, channels).value_or(""), "marker m1: x is not a finite number");
}

TEST(Measure, APeakRightOfTheHighestPeakAndPeakLeftOfTheLowestEdgeAreNotFound) {
  // `peak_right` and `peak_left` are not found when no peak is left on their side.
  auto const falling = markers(frame({-10, -20, -30}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_right, "m1")});
  EXPECT_TRUE(falling[0].found);
  EXPECT_FALSE(falling[1].found);
  auto const rising = markers(frame({-30, -20, -10}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_left, "m1")});
  EXPECT_TRUE(rising[0].found);
  EXPECT_FALSE(rising[1].found);
}

TEST(Measure, AMarkerOfAMarkerThatIsNotFoundIsNotFound) {
  // A marker whose of is not found is not found either.
  MarkerSpec outside = marker("m1", MarkerKind::x);
  outside.x = 1e9; // beyond the frame's x range of 0..2 Hz
  // The frame rises to the right, so a search from x = 0 would find its peak at x = 2.
  auto const readouts = markers(frame({-30, -20, -10}), {outside, marker("m2", MarkerKind::peak_right, "m1")});
  EXPECT_FALSE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found);
}

TEST(Measure, AMarkerOfAnotherChannelIsNotFound) {
  // An of that resolves to another channel is not found.
  auto both = std::make_shared<Frame>(*frame({-10, -20, -30}));
  both->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>{-30, -20, -10}});
  MarkerSpec first = marker("m1", MarkerKind::peak);
  first.channel = "trace[1]";
  MarkerSpec second = marker("m2", MarkerKind::peak_right, "m1");
  second.channel = "trace[2]";
  auto const readouts = markers(both, {first, second});
  EXPECT_TRUE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found);
}

TEST(Measure, AVoltChannelSearchesInDecibels) {
  // A V unit compares as 20·log10; a drop of 6 dB from 0.45 V is 0.1 V, below 0.25 V.
  auto const readouts =
      markers(frame({0.5F, 0.1F, 0.45F}, "V"), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")}, std::nullopt, 6);
  ASSERT_TRUE(readouts[0].found);
  ASSERT_TRUE(readouts[0].y.has_value());
  EXPECT_NEAR(*readouts[0].y, 0.5, 1e-6); // read in the unit
  EXPECT_TRUE(readouts[1].found);
  EXPECT_EQ(readouts[1].x, 2.0);
}

TEST(Measure, AnIntegerProvenanceValueIsANumber) {
  // The RBW of the provenance is read as a number whether the device sent it as an integer or a real.
  auto input = std::make_shared<Frame>(*frame({-10, -20, -30}));
  device::Schema tags;
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  rbw.type = device::Type::real;
  tags.parameters = {rbw};
  input->provenance = {{"rbw", std::int64_t{1}}}; // a point spacing of 1 Hz is above RBW / 2
  auto const specs = std::vector<MarkerSpec>{marker("m1", MarkerKind::peak)};
  auto const readouts = rfbench::measure::evaluate_markers(*input, tags, specs, places_of(specs, *input, TraceMode::clear_write), 0);
  ASSERT_EQ(readouts.size(), 1U);
  EXPECT_EQ(readouts[0].warnings, std::vector<std::string>{"point spacing above RBW / 2"});
}

TEST(Measure, APeakDetectorLeavesNoPeakBetweenThePoints) {
  auto input = std::make_shared<Frame>(*frame({-30, -10, -30}));
  device::Schema tags;
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  device::Parameter detector;
  detector.id = "detector";
  detector.tag = "spectrum.detector";
  detector.type = device::Type::choice;
  detector.choices = {device::Choice{.id = "positive", .label = "Positive peak", .tag_value = "peak"}};
  tags.parameters = {rbw, detector};
  input->provenance = {{"rbw", 1.0}, {"detector", std::string{"positive"}}};
  auto const specs = std::vector<MarkerSpec>{marker("m1", MarkerKind::peak), marker("m2", MarkerKind::ndb, "m1")};
  auto const readouts = rfbench::measure::evaluate_markers(*input, tags, specs, places_of(specs, *input, TraceMode::clear_write), 0);
  ASSERT_EQ(readouts.size(), 2U);
  EXPECT_TRUE(readouts[0].warnings.empty());
  EXPECT_TRUE(std::ranges::contains(readouts[1].warnings, std::string{"point spacing above RBW / 2"})) << "a width is still coarse";
}

TEST(Measure, ANextPeakOfAMarkerOffAPeakSearchesBelowItsLevel) {
  // When of is not a peak, next_peak takes the first peak below its level.
  MarkerSpec at_one = marker("m1", MarkerKind::x);
  at_one.x = 1;
  auto const readouts = markers(frame({-5, -20, -10, -30, -25}), {at_one, marker("m2", MarkerKind::next_peak, "m1")});
  ASSERT_TRUE(readouts[1].found);
  EXPECT_EQ(readouts[1].x, 4.0); // the peak at -25, the first of the peaks below -20 (-5 and -10 are above it)
}

TEST(Measure, ANextPeakDoesNotCountAPeakThatRisesAboveItBeforeItFalls) {
  // A side counts only when the level falls E below the peak before it rises above the peak.
  auto const readouts =
      markers(frame({-40, -5, -12, -10, -30}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")}, std::nullopt, 6);
  ASSERT_TRUE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found); // the peak at -10 has -5 above it on its left, before the -40 that would fall 6 dB
}

TEST(Measure, APeakRightIsTheNearestPeakThatStandsOut) {
  // `peak_right` is the local maximum nearest to the right of of's x that stands out.
  MarkerSpec at_zero = marker("m1", MarkerKind::x);
  at_zero.x = 0;
  auto const readouts = markers(frame({-30, -10, -30, -5, -30}), {at_zero, marker("m2", MarkerKind::peak_right, "m1")}, std::nullopt, 6);
  ASSERT_TRUE(readouts[1].found);
  EXPECT_EQ(readouts[1].x, 1.0); // the peak at -5 lies farther, at x = 3
}

TEST(Measure, AMarkerNamingAChannelReadsTheFirstDeliveredChannelWithThatId) {
  // A channel given on a marker selects the first delivered channel with that id.
  Settings settings;
  settings.traces[1].mode = TraceMode::average;
  settings.traces[1].count = 2;
  MarkerSpec named = marker("m1", MarkerKind::peak);
  named.channel = "trace[1]";
  named.trace_no = 2;
  MarkerSpec by_trace = marker("m2", MarkerKind::peak);
  by_trace.trace_no = 2;
  settings.markers = {named, by_trace};
  Processor processor{settings};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 2U);
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(*result->markers[0].y, -30.0, 1e-3); // trace 1's own channel, the last frame as delivered
  ASSERT_TRUE(result->markers[1].y.has_value());
  EXPECT_NEAR(*result->markers[1].y, 10.0 * std::log10(0.0505), 0.01); // trace 2's power average of -10 and -30 dBm
}

TEST(Measure, ASecondTrackingPeakOnOneTraceChainsToTheFirst) {
  // The first tracking peak stays, each further one becomes a next_peak of the one before it in the chain; the chain
  // never touches the delta reference.
  Settings settings;
  settings.markers = {marker("M1", MarkerKind::peak), marker("M2", MarkerKind::peak), marker("M3", MarkerKind::peak)};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[0].kind, MarkerKind::peak);
  EXPECT_EQ(settings.markers[0].of, "");
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[1].of, "M1");
  EXPECT_EQ(settings.markers[1].reference, "");
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[2].of, "M2"); // the marker before it in the chain
  EXPECT_EQ(settings.markers[2].reference, "");
}

TEST(Measure, TheChainKeepsAnExplicitReferenceAndSkipsFixedAndOffMarkers) {
  // A marker that does not track or is off leaves the chain; an explicit reference stays.
  Settings settings;
  MarkerSpec fixed = marker("M1", MarkerKind::peak);
  fixed.track = false;
  MarkerSpec off = marker("M2", MarkerKind::peak);
  off.enabled = false;
  MarkerSpec kept = marker("M3", MarkerKind::peak);
  kept.reference = "M1";
  settings.markers = {fixed, off, kept};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[0].kind, MarkerKind::peak);
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::peak); // off: untouched
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::peak); // the only on, tracking peak: the chain's first
  EXPECT_EQ(settings.markers[2].reference, "M1");
}

TEST(Measure, TheChainGroupsPerTraceAndPerMemory) {
  // Markers on another trace or on a memory do not join the chain.
  Settings settings;
  MarkerSpec on_trace_2 = marker("M1", MarkerKind::peak);
  on_trace_2.trace_no = 2;
  MarkerSpec on_memory = marker("M2", MarkerKind::peak);
  on_memory.trace = "MEM1";
  settings.markers = {marker("M0", MarkerKind::peak), on_trace_2, on_memory, marker("M3", MarkerKind::peak)};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::peak); // the first on trace 2
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::peak); // the first on MEM1
  EXPECT_EQ(settings.markers[3].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[3].of, "M0");
}

TEST(Measure, ATraceMathSubtractsAnotherTracesChannel) {
  // Trace 2 sources trace[1] and takes T1 − T1: every point reads 0 dB, whatever the levels are.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "T1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->traces.size(), 2U);
  EXPECT_EQ(result->traces[1].math_reason, "");
  EXPECT_EQ(result->frame->channels[1].unit, "dB");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[1].data);
  EXPECT_NEAR(values[0], 0.0, 1e-5);
  EXPECT_NEAR(values[1], 0.0, 1e-5);
}

TEST(Measure, ATraceMathAddsInPower) {
  // T1 + T1 of −10 dBm is 10·log10(2·10^(−1)) = −6.99 dBm: a level, in the channel's unit.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "+T1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -10.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[1].math_reason, "");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[1].data);
  EXPECT_NEAR(values[0], -6.9897, 1e-3);
  EXPECT_NEAR(values[1], -6.9897, 1e-3);
  EXPECT_EQ(result->frame->channels[1].unit, result->frame->channels[0].unit);
}

TEST(Measure, ATraceMathSumOfVoltsAndWattsKeepsTheUnit) {
  // 3 V and 3 V add in power to √18 V; 3 W and 3 W to 6 W.
  for(auto const &[unit, expected] : {std::pair{"V", std::sqrt(18.0)}, std::pair{"W", 6.0}}) {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[1].mode = TraceMode::clear_write;
    settings.traces[1].source = "trace[1]";
    settings.traces[1].math = "+T1";
    Processor processor{settings};
    auto input = frame({3.0F, 3.0F});
    auto linear = std::make_shared<Frame>(*input);
    linear->channels[0].unit = unit;
    auto const result = processor.process(linear, schema(), 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->frame->channels[1].unit, unit);
    EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], expected, 1e-5);
  }
}

TEST(Measure, ATraceMathSubtractsAMemory) {
  // The memory holds −20 dBm; the frame reads −10 dBm: T2 = T2 − MEM1 reads +10 dB (trace 1 blank, so the processed
  // frame carries one channel and the memory's frame matches it).
  Memory memory;
  memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].mode = TraceMode::blank;
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "MEM1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[0].data);
  EXPECT_NEAR(values[0], 10.0, 1e-5);
  EXPECT_NEAR(values[1], -10.0, 1e-5);
}

TEST(Measure, TheTraceMathReasonNamesWhyItDidNotApply) {
  // A complex channel, a blank target and a mismatched memory each carry their reason; the frame is delivered as it was.
  {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[1].mode = TraceMode::clear_write;
    settings.traces[1].source = "s21";
    settings.traces[1].math = "T1";
    Processor processor{settings};
    auto const result = processor.process(complex_frame({{1, 1}, {2, 0}}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[1].math_reason, "the trace math does not apply to a complex channel");
  }
  {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[0].math = "T2"; // trace 2 is blank: it delivers no channel
    Processor processor{settings};
    auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[0].math_reason, "trace 2 delivers no channel");
  }
  {
    Memory memory;
    memory.slots[0] = Memory::Slot{.frame = frame({-20.0F, -20.0F, -20.0F}), .mode = TraceMode::clear_write};
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[1].mode = TraceMode::clear_write;
    settings.traces[1].source = "trace[1]";
    settings.traces[1].math = "MEM1";
    Processor processor{settings};
    auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[1].math_reason, "the memory's x axis does not match the frame's");
  }
}

TEST(Measure, AnOffMarkerCarriesNoReadout) {
  // An off marker is not evaluated; the on one beside it still reads.
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec off = marker("M1", MarkerKind::peak);
  off.enabled = false;
  settings.markers = {off, marker("M2", MarkerKind::peak)};
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F, -50.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_EQ(result->markers[0].id, "M2");
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(*result->markers[0].y, -10.0, 1e-3);
}

TEST(Measure, AnOffMarkerStillPlacesTheMarkerRelativeToOne) {
  // An off marker carries no readout, but a marker that places relative to it still resolves it on the frame — the on
  // marker keeps its place below the off one's peak.
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec off = marker("M1", MarkerKind::peak);
  off.enabled = false;
  settings.markers = {off, marker("M2", MarkerKind::next_peak, "M1")};
  Processor processor{settings};
  // Two peaks (−5 at x 1–2, −10 at x 4–5) over a −30 valley, so the second stands out by the 6 dB excursion. Both
  // plateaus place without interpolation: M1 at x = 1, M2 at the next peak's first point, x = 4.
  auto const result = processor.process(frame({-30.0F, -5.0F, -5.0F, -30.0F, -10.0F, -10.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U); // only the on marker reads
  EXPECT_EQ(result->markers[0].id, "M2");
  ASSERT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].x, 4.0); // the peak below M1's
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(*result->markers[0].y, -10.0, 1e-3);
}

// A frame of one dBm channel whose provenance carries the RBW the measurements need, as wide as the points of the
// default x are apart: a band's power is the sum of its points.
std::shared_ptr<Frame const> measured(std::vector<float> values, double start = 0, double stop = 0) {
  return frame(std::move(values), "dBm", 1, start, stop, {{"rbw", 1.0}});
}

// The settings of a stream whose measurement is `spec`.
Settings measured_settings(rfbench::measure::MeasurementSpec spec) {
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = std::move(spec);
  return settings;
}

// The RBW caveat every zero-span result carries.
constexpr char const *zero_span_caveat = "the envelope is the level filtered by the RBW and read by the channel's detector;"
                                         " rise and fall faster than about 1/RBW are not resolved";

// A zero-span frame: one real channel on the time axis from 0 to stop in s, with the RBW in the provenance.
std::shared_ptr<Frame const> zero_span(std::vector<float> values, double stop = 0, std::string unit = "dBm",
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

// A level in dBm whose linear power is `power`.
float dbm_of(double power) { return static_cast<float>(10.0 * std::log10(power)); }

TEST(Measure, AChannelPowerSumsThePointsInItsWindow) {
  // −10 dBm and −20 dBm sum to 10·log10(0.1 + 0.01) = −9.59 dBm over the whole window and the density is it per
  // Hz; a narrower window reads one point and carries no density; a window without a point carries no value and says so.
  Settings settings = measured_settings(rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0, .stop = 2});
  Processor processor{settings};
  auto const result = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_EQ(result->measurement->id, "channel_power");
  EXPECT_EQ(result->measurement->unit, "dBm");
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -9.5861, 1e-3);
  ASSERT_TRUE(result->measurement->density.has_value());
  EXPECT_NEAR(*result->measurement->density, -9.5861 - (10.0 * std::log10(2.0)), 1e-3);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
  settings.measurement->start = 1;
  settings.measurement->stop = 1;
  processor.configure(settings);
  auto const one = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(one.has_value());
  ASSERT_TRUE(one->measurement->value.has_value());
  EXPECT_NEAR(*one->measurement->value, -20.0, 1e-5);
  EXPECT_FALSE(one->measurement->density.has_value()); // a window of no width has no density per Hz
  settings.measurement->start = 5;
  settings.measurement->stop = 9;
  processor.configure(settings);
  auto const empty = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(empty.has_value());
  ASSERT_TRUE(empty->measurement.has_value());
  EXPECT_FALSE(empty->measurement->value.has_value());
  EXPECT_EQ(empty->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "no points in the window"}));
}

TEST(Measure, AChannelPowerOnAComplexChannelCarriesNoValue) {
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0, .stop = 1};
  Processor processor{settings};
  auto const result = processor.process(complex_frame({{1, 1}, {2, 0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a real channel"});
}

TEST(Measure, TheMathAndMeasurementFieldsAreChecked) {
  // The math names, the trace's own number and the measurement's fields are refused.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "T7";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: math is not none, T1–T6, +T1–+T6 or MEM1–MEM4");
  settings.traces[0].math = "T1";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: the math names its own trace");
  settings.traces[0].math = "+MEM1";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: math is not none, T1–T6, +T1–+T6 or MEM1–MEM4");
  for(auto const *const outside : {"MEM0", "MEM5"}) {
    settings.traces[0].math = outside;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: math is not none, T1–T6, +T1–+T6 or MEM1–MEM4") << outside;
  }
  settings.traces[0].math = "";
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "noise_figure", .start = 0, .stop = 1};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""),
            "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am, cable_loss, phase_noise, sem or "
            "spurious");
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 2, .stop = 1};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the channel's start is above its stop");
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0, .stop = 1};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}), std::nullopt);
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "obw", .start = 0, .stop = 1};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}), std::nullopt); // every kind checks its own fields
}

TEST(Measure, TheMeasurementSettingsOfEveryKindAreChecked) {
  // Each kind refuses the fields it does not hold within their rules.
  Settings settings = mode(TraceMode::clear_write);
  auto const refused = [&settings](rfbench::measure::MeasurementSpec spec) {
    settings.measurement = std::move(spec);
    return rfbench::measure::check(settings, {"trace[1]"}).value_or("");
  };
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "aclr"}), "measurement: aclr needs an adjacent channel");
  EXPECT_EQ(
      refused(rfbench::measure::MeasurementSpec{.id = "aclr",
                                                .adjacent = {rfbench::measure::AclrBandSpec{.offset = 1}, rfbench::measure::AclrBandSpec{.offset = 2},
                                                             rfbench::measure::AclrBandSpec{.offset = 3}, rfbench::measure::AclrBandSpec{.offset = 4},
                                                             rfbench::measure::AclrBandSpec{.offset = 5}}}),
      "measurement: more than 4 adjacent channels");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "aclr", .adjacent = {rfbench::measure::AclrBandSpec{.offset = 1, .bandwidth = 0}}}),
            "measurement: an adjacent bandwidth is not above 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "obw", .mode = "x"}), "measurement: mode is not percent or db_down");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "obw", .percent = 101}), "measurement: percent is not within 0-100");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "obw", .db_down = 0}), "measurement: db_down is not above 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "cnr", .noise_bandwidth = 0}), "measurement: the noise bandwidth is not above 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "cnr", .stop = 10, .noise_offset = 0, .noise_bandwidth = 4}),
            "measurement: the noise band overlaps the carrier");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "harmonics", .count = 1}), "measurement: count is not within 2-10");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "harmonics", .count = 11}), "measurement: count is not within 2-10");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "harmonics", .window = -1}), "measurement: window is not a number of at least 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "toi", .tone1 = 100}), "measurement: toi needs both tones or none");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "peak_table", .peaks = 0}), "measurement: peaks is not within 1-100");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "peak_table", .peaks = 101}), "measurement: peaks is not within 1-100");
  // The valid settings of every kind.
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "aclr", .adjacent = {rfbench::measure::AclrBandSpec{.offset = 1, .bandwidth = 2}}}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "obw", .mode = "db_down", .db_down = 3}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "cnr", .stop = 10, .noise_offset = 20, .noise_bandwidth = 4}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "harmonics", .count = 10}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "toi", .tone1 = 100, .tone2 = 200}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "peak_table", .peaks = 100}), "");
  EXPECT_EQ(refused({.id = "phase_noise", .sides = "upper"}), "measurement: sides is not both or better");
  EXPECT_EQ(refused({.id = "phase_noise", .offsets = {0}}), "measurement: offsets are not up to 16 numbers above 0");
  EXPECT_EQ(refused({.id = "phase_noise", .int_start = 10, .int_stop = 5}), "measurement: int_stop is not above int_start");
  EXPECT_EQ(refused({.id = "phase_noise", .offsets = {1e3, 1e4}, .offset_limits = {-80}}),
            "measurement: offset_limits are not one number or null per offset");
  EXPECT_EQ(refused({.id = "phase_noise", .offsets = {1e3}, .offset_limits = {std::numeric_limits<double>::infinity()}}),
            "measurement: offset_limits are not one number or null per offset");
  EXPECT_EQ(refused({.id = "sem"}), "measurement: sem needs 1 to 16 segments");
  EXPECT_EQ(refused({.id = "sem", .segments = {{.start = 1, .stop = 2}}}), "measurement: a segment has no limit");
  EXPECT_EQ(refused({.id = "spurious"}), "measurement: spurious needs 1 to 16 ranges");
  EXPECT_EQ(refused({.id = "spurious", .ranges = {{.start = 2, .stop = 1}}}), "measurement: a range is not start < stop with a limit");
}

// The schema and frame of a CNR case: the RBW and one detector in the provenance, on a dBm channel.
std::pair<device::Schema, std::shared_ptr<Frame const>> cnr_case(std::vector<float> values, std::string detector, double start = 0, double stop = 0) {
  device::Schema tags = schema();
  device::Parameter parameter;
  parameter.id = "detector";
  parameter.type = device::Type::choice;
  parameter.tag = "spectrum.detector";
  parameter.choices = {{.id = detector, .label = detector, .tag_value = detector}};
  tags.parameters.push_back(std::move(parameter));
  return {std::move(tags), frame(std::move(values), "dBm", 1, start, stop, {{"rbw", 1.0}, {"detector", detector}})};
}

TEST(Measure, AFlatNoiseFloorGivesTheChannelPowerAndItsDensity) {
  // Ten points of −100 dBm over 0…9 sum to 10·10⁻¹⁰ = −90 dBm exactly, and the density is it over the 9 Hz wide window.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0, .stop = 9})};
  auto const result = processor.process(measured(std::vector<float>(10, -100.0F), 0, 9), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -90.0, 1e-9);
  ASSERT_TRUE(result->measurement->density.has_value());
  EXPECT_NEAR(*result->measurement->density, -90.0 - (10.0 * std::log10(9.0)), 1e-9);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AnAclrReadsTheMainChannelAndBothAdjacentSides) {
  // The main channel 9…11 at −20 dBm and the adjacent bands 5…7 and 13…15 at −40 dBm: three points each side, so every
  // side's ratio is 10·log10(3·10⁻⁴ / 3·10⁻²) = −20 dBc.
  std::vector<float> levels(21, -100.0F);
  for(std::size_t const index : {5U, 6U, 7U, 13U, 14U, 15U}) {
    levels[index] = -40.0F;
  }
  for(std::size_t const index : {9U, 10U, 11U}) {
    levels[index] = -20.0F;
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{
      .id = "aclr", .start = 9, .stop = 11, .adjacent = {rfbench::measure::AclrBandSpec{.offset = 4, .bandwidth = 2}}})};
  auto const result = processor.process(measured(levels), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, 10.0 * std::log10(3 * 1e-2), 1e-3);
  ASSERT_EQ(result->measurement->adjacent.size(), 1U);
  auto const &band = result->measurement->adjacent[0];
  EXPECT_EQ(band.offset, 4.0);
  EXPECT_EQ(band.bandwidth, 2.0);
  ASSERT_TRUE(band.lower_power.has_value());
  EXPECT_NEAR(*band.lower_power, 10.0 * std::log10(3e-4), 1e-3);
  ASSERT_TRUE(band.lower_ratio.has_value());
  EXPECT_NEAR(*band.lower_ratio, -20.0, 1e-9);
  ASSERT_TRUE(band.upper_power.has_value());
  ASSERT_TRUE(band.upper_ratio.has_value());
  EXPECT_NEAR(*band.upper_ratio, -20.0, 1e-9);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AnAclrBandWithoutPointsCarriesNoPowerAndAWarning) {
  // An adjacent channel whose band lies outside the frame's x range carries no power or ratio, and the warning names
  // its offset.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{
      .id = "aclr", .start = 4, .stop = 6, .adjacent = {rfbench::measure::AclrBandSpec{.offset = 20, .bandwidth = 2}}})};
  auto const result = processor.process(measured(std::vector<float>(11, -20.0F), 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  ASSERT_EQ(result->measurement->adjacent.size(), 1U);
  EXPECT_FALSE(result->measurement->adjacent[0].lower_power.has_value());
  EXPECT_FALSE(result->measurement->adjacent[0].upper_ratio.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "adjacent channel A1 is outside the span"}));
}

TEST(Measure, AnAclrBandCutByTheSpanCarriesNoPower) {
  // The upper band 8…10 ends with the sweep and is measured, the lower one, −1…1, is only half in it.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{
      .id = "aclr", .start = 3, .stop = 6, .adjacent = {rfbench::measure::AclrBandSpec{.offset = 4.5, .bandwidth = 2}}})};
  auto const result = processor.process(measured(std::vector<float>(11, -20.0F), 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->measurement->adjacent.size(), 1U);
  EXPECT_FALSE(result->measurement->adjacent[0].lower_power.has_value());
  EXPECT_TRUE(result->measurement->adjacent[0].upper_power.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "adjacent channel A1 is outside the span"}));
}

TEST(Measure, AnObwInPercentModeFindsTheRectanglesEdges) {
  // The rectangle 4…6 at −10 dBm over a −100 dBm floor: the running sums from both ends reach the 99 % share at the
  // rectangle's first and last point, so the OBW is 2 Hz wide around x = 5, the span's centre.
  std::vector<float> levels(11, -100.0F);
  levels[4] = levels[5] = levels[6] = -10.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "obw"})};
  auto const result = processor.process(measured(levels, 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->unit, "Hz");
  EXPECT_NEAR(*result->measurement->value, 2.0, 1e-9);
  EXPECT_NEAR(*result->measurement->lower, 4.0, 1e-9);
  EXPECT_NEAR(*result->measurement->upper, 6.0, 1e-9);
  EXPECT_NEAR(*result->measurement->centre, 5.0, 1e-9);
  EXPECT_NEAR(*result->measurement->offset, 0.0, 1e-9);
}

TEST(Measure, AnObwInDbDownModeFindsTheRectanglesEdges) {
  // The rectangle 4…6 at −10 dBm with the points 3 and 7 exactly at the 3 dB down threshold: the interpolated edges are
  // x = 3 and x = 7, the bandwidth 4 Hz.
  std::vector<float> levels(11, -100.0F);
  levels[3] = levels[7] = -13.0F;
  levels[4] = levels[5] = levels[6] = -10.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "obw", .mode = "db_down", .db_down = 3})};
  auto const result = processor.process(measured(levels, 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, 4.0, 1e-9);
  EXPECT_NEAR(*result->measurement->lower, 3.0, 1e-9);
  EXPECT_NEAR(*result->measurement->upper, 7.0, 1e-9);
  EXPECT_NEAR(*result->measurement->centre, 5.0, 1e-9);
  EXPECT_NEAR(*result->measurement->offset, 0.0, 1e-9);
}

TEST(Measure, AnObwWhosePeakSitsAtTheTraceEdgeCarriesNoValue) {
  // The highest point of a falling ramp sits at its first point, so the level never falls 3 dB below it on the left
  // side: no result and the warning names the side.
  std::vector<float> levels;
  levels.reserve(10);
  for(std::size_t index = 0; index < 10; ++index) {
    levels.push_back(static_cast<float>(-10 - (static_cast<int>(index) * 10)));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "obw", .mode = "db_down", .db_down = 3})};
  auto const result = processor.process(measured(levels, 0, 9), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the level does not fall 3 dB on the lower side"});
}

TEST(Measure, AFlatFloorGivesTheCnrAndItsNoiseDensity) {
  // A flat −50 dBm floor: the carrier 0…4 sums to 5·10⁻⁵ = −43.01 dBm, the noise band's mean level is −50 dBm and its
  // density with the 1 Hz RBW and no ENBW ratio −50 dBm/Hz; C/N0 = −43.01 + 50 and C/N drops the 4 Hz carrier
  // bandwidth.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{
      measured_settings(rfbench::measure::MeasurementSpec{.id = "cnr", .start = 0, .stop = 4, .noise_offset = 10, .noise_bandwidth = 4})};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->measurement->unit, "dB");
  ASSERT_TRUE(result->measurement->carrier.has_value());
  EXPECT_NEAR(*result->measurement->carrier, 10.0 * std::log10(5e-5), 1e-3);
  ASSERT_TRUE(result->measurement->noise.has_value());
  EXPECT_NEAR(*result->measurement->noise, 10.0 * std::log10(5e-5), 1e-3);
  ASSERT_TRUE(result->measurement->density.has_value());
  EXPECT_NEAR(*result->measurement->density, -50.0, 1e-9);
  ASSERT_TRUE(result->measurement->cn0.has_value());
  EXPECT_NEAR(*result->measurement->cn0, (10.0 * std::log10(5e-5)) + 50.0, 1e-3);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, (10.0 * std::log10(5e-5)) + 50.0 - (10.0 * std::log10(4.0)), 1e-3);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, ACnrOnAHeldDetectorCarriesThePowersAndNoDensity) {
  // The peak detector has no noise correction: the carrier and the band's power stay, the density, C/N and C/N0 do not,
  // and the warning names the detector.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "peak");
  Processor processor{
      measured_settings(rfbench::measure::MeasurementSpec{.id = "cnr", .start = 0, .stop = 4, .noise_offset = 10, .noise_bandwidth = 4})};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->carrier.has_value());
  ASSERT_TRUE(result->measurement->noise.has_value());
  EXPECT_FALSE(result->measurement->density.has_value());
  EXPECT_FALSE(result->measurement->cn0.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings,
            (std::vector<std::string>{"no ENBW ratio, using 1", "a noise density needs the RMS or sample detector, not peak"}));
}

TEST(Measure, ACnrWhoseNoiseBandHoldsNoPointsCarriesTheWarning) {
  // The noise band centred at x = 102 over the 0…14 span holds no point: the result carries no carrier nor band power,
  // density, C/N or C/N0, and the warning names the band.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{
      measured_settings(rfbench::measure::MeasurementSpec{.id = "cnr", .start = 0, .stop = 4, .noise_offset = 100, .noise_bandwidth = 4})};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->carrier.has_value());
  EXPECT_FALSE(result->measurement->noise.has_value());
  EXPECT_FALSE(result->measurement->density.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "the noise band is outside the span"}));
}

TEST(Measure, TheHarmonicsReadThePeaksAndGiveTheThd) {
  // The fundamental at x = 10 (−20 dBm) and the harmonics at 20, 30, 40 and 50 at −30, −40, −100 and −100 dBm: −10,
  // −20, −80 and −80 dBc, and the THD of 10⁻¹ + 10⁻² + 2·10⁻⁸ is 33.166 % or −9.586 dB.
  std::vector<float> levels(51, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  levels[30] = -40.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "harmonics"})};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->fundamental_x.has_value());
  EXPECT_NEAR(*result->measurement->fundamental_x, 10.0, 1e-9);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -20.0, 1e-5);
  ASSERT_EQ(result->measurement->harmonics.size(), 4U);
  EXPECT_EQ(result->measurement->harmonics[0].n, 2U);
  EXPECT_NEAR(*result->measurement->harmonics[0].x, 20.0, 1e-9);
  EXPECT_NEAR(*result->measurement->harmonics[0].level, -10.0, 1e-9);
  EXPECT_NEAR(*result->measurement->harmonics[1].level, -20.0, 1e-9);
  EXPECT_NEAR(*result->measurement->harmonics[2].level, -80.0, 1e-9);
  EXPECT_NEAR(*result->measurement->harmonics[3].level, -80.0, 1e-9);
  EXPECT_TRUE(result->measurement->harmonics[0].reason.empty());
  ASSERT_TRUE(result->measurement->thd_percent.has_value());
  EXPECT_NEAR(*result->measurement->thd_percent, 100.0 * std::sqrt(0.1 + 0.01 + 2e-8), 1e-2);
  ASSERT_TRUE(result->measurement->thd_db.has_value());
  EXPECT_NEAR(*result->measurement->thd_db, 10.0 * std::log10(0.1 + 0.01 + 2e-8), 1e-3);
}

TEST(Measure, AHarmonicOutsideTheSpanIsReportedAndNotGuessed) {
  // With the span to x = 25 the harmonics at 30, 40 and 50 lie outside it: they are reported as `outside span` with no
  // level, and the THD sums the one harmonic in the span.
  std::vector<float> levels(26, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "harmonics"})};
  auto const result = processor.process(measured(levels, 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->measurement->harmonics.size(), 4U);
  EXPECT_EQ(result->measurement->harmonics[1].reason, "outside span");
  EXPECT_FALSE(result->measurement->harmonics[1].x.has_value());
  EXPECT_FALSE(result->measurement->harmonics[1].level.has_value());
  ASSERT_TRUE(result->measurement->thd_percent.has_value());
  EXPECT_NEAR(*result->measurement->thd_percent, 100.0 * std::sqrt(0.1), 1e-3);
}

TEST(Measure, NoHarmonicInTheSpanCarriesTheWarning) {
  // The fundamental given at x = 40 over the span to 50: the harmonics 2…5 sit at 80…200, all outside it, so no level
  // is read, the THD stays out and the warning names the span.
  std::vector<float> levels(51, -100.0F);
  levels[40] = -20.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "harmonics", .fundamental = 40, .count = 5})};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -20.0, 1e-5);
  ASSERT_EQ(result->measurement->harmonics.size(), 4U);
  for(auto const &harmonic : result->measurement->harmonics) {
    EXPECT_EQ(harmonic.reason, "outside span");
  }
  EXPECT_FALSE(result->measurement->thd_percent.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no harmonics in the span"});
}

TEST(Measure, AGivenFundamentalOutsideTheSpanCarriesNoValue) {
  // The fundamental given at x = 40 over the span to 25: the warning names it, the result carries no value and no
  // harmonic is searched.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "harmonics", .fundamental = 40})};
  auto const result = processor.process(measured(std::vector<float>(26, -100.0F), 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  ASSERT_TRUE(result->measurement->fundamental_x.has_value());
  EXPECT_NEAR(*result->measurement->fundamental_x, 40.0, 1e-9);
  EXPECT_TRUE(result->measurement->harmonics.empty());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the fundamental is outside span"});
}

TEST(Measure, AtOiFindsTheTwoHighestTonesAndTheProducts) {
  // The two highest peaks at x = 10 (−20 dBm) and x = 20 (−25 dBm) over the products at 0 (−50) and 30 (−45): the lower
  // TOI is −20 + (−20 + 50)/2 = −5 dBm, the upper −25 + (−25 + 45)/2 = −15 dBm and the value their mean.
  std::vector<float> levels(31, -100.0F);
  levels[0] = -50.0F;
  levels[10] = -20.0F;
  levels[20] = -25.0F;
  levels[30] = -45.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "toi"})};
  auto const result = processor.process(measured(levels, 0, 30), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->tone1_x.has_value());
  EXPECT_NEAR(*result->measurement->tone1_x, 10.0, 1e-9);
  EXPECT_NEAR(*result->measurement->tone1_power, -20.0, 1e-5);
  EXPECT_NEAR(*result->measurement->tone2_x, 20.0, 1e-9);
  EXPECT_NEAR(*result->measurement->tone2_power, -25.0, 1e-5);
  ASSERT_TRUE(result->measurement->im3_lower.x.has_value());
  EXPECT_NEAR(*result->measurement->im3_lower.x, 0.0, 1e-9);
  EXPECT_NEAR(*result->measurement->im3_lower.power, -50.0, 1e-5);
  ASSERT_TRUE(result->measurement->im3_lower.toi.has_value());
  EXPECT_NEAR(*result->measurement->im3_lower.toi, -5.0, 1e-3);
  ASSERT_TRUE(result->measurement->im3_upper.toi.has_value());
  EXPECT_NEAR(*result->measurement->im3_upper.toi, -15.0, 1e-3);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AGivenTonesReadTheProductsAtTwiceMinusThemselves) {
  // The tones given at 20 and 40: the products are searched at 0 and 60, and the sides follow the tone on their own
  // frequency.
  std::vector<float> levels(101, -100.0F);
  levels[0] = -50.0F;
  levels[20] = -20.0F;
  levels[40] = -25.0F;
  levels[60] = -45.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "toi", .tone1 = 20, .tone2 = 40})};
  auto const result = processor.process(measured(levels, 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->tone1_x.has_value());
  EXPECT_NEAR(*result->measurement->tone1_x, 20.0, 1e-9);
  EXPECT_NEAR(*result->measurement->tone2_x, 40.0, 1e-9);
  EXPECT_NEAR(*result->measurement->im3_lower.x, 0.0, 1e-9);
  EXPECT_NEAR(*result->measurement->im3_lower.toi, -5.0, 1e-3);
  EXPECT_NEAR(*result->measurement->im3_upper.x, 60.0, 1e-9);
  EXPECT_NEAR(*result->measurement->im3_upper.toi, -15.0, 1e-3);
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AtOiWithBothProductsOutsideTheSpanCarriesNoValue) {
  // The tones at 10 and 90 over the span to 100 put both products at −70 and 170, outside it: the sides are reported
  // and the value is absent.
  std::vector<float> levels(101, -100.0F);
  levels[10] = -20.0F;
  levels[90] = -25.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "toi", .tone1 = 10, .tone2 = 90})};
  auto const result = processor.process(measured(levels, 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->measurement->im3_lower.reason, "outside span");
  EXPECT_EQ(result->measurement->im3_upper.reason, "outside span");
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"both IM3 products are outside span"});
}

TEST(Measure, AToneOutsideTheSpanCarriesNoValue) {
  // The tone given at 150 over the span to 100: the warning names it and the result carries no value.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "toi", .tone1 = 150, .tone2 = 20})};
  auto const result = processor.process(measured(std::vector<float>(101, -20.0F), 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the tone at 150 is outside span"});
}

TEST(Measure, AtOiOnAChannelWithFewerThanTwoPeaksCarriesNoValue) {
  // One peak only: the two tones cannot be found and the warning says so.
  std::vector<float> levels(5, -100.0F);
  levels[1] = -10.0F;
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "toi"})};
  auto const result = processor.process(measured(levels, 0, 4), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"fewer than two peaks"});
}

TEST(Measure, APeakTableListsTheHighestPeaksByTheExcursion) {
  // The three peaks of the trace at −10, −20 and −30 dBm, each over a −100 dBm floor, stand out by the 6 dB excursion;
  // the table keeps the two highest, at the runs' middles.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "peak_table", .peaks = 2})};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->measurement->peaks.size(), 2U);
  EXPECT_NEAR(result->measurement->peaks[0].x, 1.0, 1e-9);
  EXPECT_NEAR(result->measurement->peaks[0].y, -10.0, 1e-5);
  EXPECT_NEAR(result->measurement->peaks[1].x, 4.0, 1e-9);
  EXPECT_NEAR(result->measurement->peaks[1].y, -20.0, 1e-5);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-5);
}

TEST(Measure, APeakTableThresholdLeavesThePeaksAtOrAboveIt) {
  // The −15 dBm threshold leaves the −10 dBm peak of the trace alone: the other two runs fall below it.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "peak_table", .threshold = -15})};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->measurement->peaks.size(), 1U);
  EXPECT_NEAR(result->measurement->peaks[0].x, 1.0, 1e-9);
  EXPECT_NEAR(result->measurement->peaks[0].y, -10.0, 1e-5);
}

TEST(Measure, AThresholdAboveEveryPeakCarriesTheWarning) {
  // The 0 dBm threshold over the −10, −20 and −30 dBm peaks: nothing reaches it, the table stays empty and the warning
  // names the threshold.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "peak_table", .peaks = 2, .threshold = 0.0})};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_TRUE(result->measurement->peaks.empty());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no peaks above the threshold"});
}

TEST(Measure, APlainUnitCarriesNotAPowerUnit) {
  // A channel in no power scale carries the reason and no result, whatever the measurement.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0, .stop = 1})};
  auto const result = processor.process(frame({-1.0F, -2.0F}, "A", 1, 0, 1, {{"rbw", 1000.0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a power unit"});
}

TEST(Measure, WithoutRbwTheMeasurementsCarryNoResult) {
  // Every measurement needs the RBW of the provenance: a frame without it carries the reason and no value.
  for(char const *const id : {"channel_power", "aclr", "obw", "harmonics", "toi", "peak_table"}) {
    rfbench::measure::MeasurementSpec spec{.id = id};
    if(std::string_view{id} == "aclr") {
      spec.adjacent = {rfbench::measure::AclrBandSpec{.offset = 1, .bandwidth = 2}};
    }
    Processor processor{measured_settings(std::move(spec))};
    auto const result = processor.process(frame({-10.0F, -5.0F, -10.0F}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value()) << id;
    EXPECT_FALSE(result->measurement->value.has_value()) << id;
    EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no RBW in the provenance"}) << id;
  }
}

// The zero-span measurements: burst, gate and AM depth on synthetic frames.

TEST(Measure, ARectangularBurstTrainGivesItsBurstPowerOffLevelWidthPeriodAndDutyCycle) {
  // Three rectangular bursts of −20 dBm over −60 dBm, ten points on and ten off, x spacing 1: the burst power is the
  // mean on power, the off level the mean off power, the width the first complete on-period's extent, the period the
  // distance between the complete bursts' first on-points, the duty cycle the width over the period.
  std::vector<float> levels;
  for(int burst = 0; burst < 3; ++burst) {
    levels.insert(levels.end(), 10, dbm_of(1e-2));
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, 59), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.id, "burst");
  EXPECT_EQ(measurement.unit, "dBm");
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  ASSERT_TRUE(measurement.off_level.has_value());
  EXPECT_NEAR(measurement.off_level.value(), -60.0, 1e-6);
  ASSERT_TRUE(measurement.threshold.has_value());
  EXPECT_NEAR(measurement.threshold.value(), -23.0, 1e-6); // the peak − 3 dB
  ASSERT_TRUE(measurement.width.has_value());
  // The width spans the threshold crossings of the first complete burst (the second on-period, x 20…29), interpolated
  // at both edges: a 10-point burst of a 20-point period reads its full 10 points, not the 9 between the on-points.
  EXPECT_NEAR(measurement.width.value(), 10.0, 1e-2);
  ASSERT_TRUE(measurement.period.has_value());
  EXPECT_NEAR(measurement.period.value(), 20.0, 1e-9);
  ASSERT_TRUE(measurement.frequency.has_value());
  EXPECT_NEAR(measurement.frequency.value(), 0.05, 1e-9);
  ASSERT_TRUE(measurement.duty_cycle.has_value());
  EXPECT_NEAR(measurement.duty_cycle.value(), 50.0, 1e-1); // 100·10/20
  ASSERT_EQ(measurement.on_periods.size(), 3U);
  EXPECT_EQ(measurement.on_periods[0].start, 0.0);
  EXPECT_EQ(measurement.on_periods[0].end, 9.0);
  EXPECT_TRUE(measurement.warnings.empty());
}

TEST(Measure, ABurstWithLinearRampsGivesItsRiseAndFallTime) {
  // One burst with linear power ramps of ten intervals each between flat −60 dBm regions: the 10–90 % points of the
  // linear power step span eight intervals, so rise and fall time read within one point of 8.
  constexpr double off_power = 1e-6;
  constexpr double on_power = 1e-2;
  std::vector<float> levels(50, dbm_of(off_power));
  for(int r = 0; r <= 10; ++r) { // ramp up, linear in power
    levels.push_back(dbm_of(off_power + ((static_cast<double>(r) / 10.0) * (on_power - off_power))));
  }
  levels.insert(levels.end(), 5, dbm_of(on_power)); // flat top
  for(int r = 10; r >= 0; --r) {                    // ramp down
    levels.push_back(dbm_of(off_power + ((static_cast<double>(r) / 10.0) * (on_power - off_power))));
  }
  levels.insert(levels.end(), 50, dbm_of(off_power));
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.rise_time.has_value());
  // The 100 % level is the burst's mean on-level power, which the two ramps pull below the flat top, so the 10–90 %
  // span of that step reads 6.39 intervals here and not the 8 of the ramp alone.
  EXPECT_NEAR(measurement.rise_time.value(), 6.38845, 1e-4);
  ASSERT_TRUE(measurement.fall_time.has_value());
  EXPECT_NEAR(measurement.fall_time.value(), 6.38845, 1e-4);
  ASSERT_EQ(measurement.rise_points.size(), 2U); // the 10 % and 90 % points of the rise
  ASSERT_EQ(measurement.fall_points.size(), 2U);
  // The ramp points between the 10 % and 90 % crossings are no off level: only the flat regions are.
  ASSERT_TRUE(measurement.off_level.has_value());
  EXPECT_NEAR(measurement.off_level.value(), -60.0, 1e-6);
}

TEST(Measure, ASingleBurstAnswersNeedsTwoBurstsForPeriodAndDutyCycle) {
  // One rectangular burst in the window: the burst power, off level and width read, but the period, repetition
  // frequency and duty cycle need two bursts and are not guessed.
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, 29), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  ASSERT_TRUE(measurement.width.has_value());
  EXPECT_NEAR(measurement.width.value(), 10.0, 1e-2); // the threshold crossings, interpolated at both edges
  EXPECT_FALSE(measurement.period.has_value());
  EXPECT_FALSE(measurement.frequency.has_value());
  EXPECT_FALSE(measurement.duty_cycle.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"needs two bursts"}));
}

TEST(Measure, ABurstCutByTheWindowEdgeLeavesTheWidthAndPeriodToTheCompleteOnes) {
  // The first burst is cut by the window's left edge: the width and the edges read from the first complete burst and
  // the period from the complete bursts' spacing, while the burst power still averages every on-point.
  std::vector<float> levels(5, dbm_of(1e-2)); // the cut burst, from the window's first point
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6); // every on-point, the cut burst included
  ASSERT_TRUE(measurement.width.has_value());
  EXPECT_NEAR(measurement.width.value(), 10.0, 1e-2); // the complete burst's crossings, not the cut one's
  ASSERT_TRUE(measurement.period.has_value());
  EXPECT_NEAR(measurement.period.value(), 15.0, 1e-9); // x 10 to x 25
  ASSERT_TRUE(measurement.duty_cycle.has_value());
  EXPECT_NEAR(measurement.duty_cycle.value(), 66.65, 1e-2); // 100·width/15
  EXPECT_TRUE(measurement.warnings.empty());
}

TEST(Measure, AWindowWhoseBurstsTouchTheEdgesCarriesNoWidth) {
  // One burst at each end of the window with an off gap between: both bursts touch an edge, so their width and period
  // are not observable and the reason says so.
  std::vector<float> levels(10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, 24), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  EXPECT_FALSE(measurement.width.has_value());
  EXPECT_FALSE(measurement.period.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"the bursts touch the window's edge"}));
}

TEST(Measure, AGateOverAKnownIntervalGivesItsMeanPeakAndMinimum) {
  // A zero-span frame whose level steps −40, −20, 0 dBm at x = 0…1, 2…3, 4…5; the gate 2.5…4.5 holds the x = 3 (−20)
  // and x = 4 (0) points, so the mean power is their mean in linear power and the peak and minimum are their levels.
  std::vector<float> const levels{-40.0F, -40.0F, -20.0F, -20.0F, 0.0F, 0.0F};
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "gate", .gate_start = 2.5, .gate_stop = 4.5})};
  auto const result = processor.process(zero_span(levels, 5), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.id, "gate");
  EXPECT_EQ(measurement.unit, "dBm");
  ASSERT_TRUE(measurement.value.has_value());
  // The mean of 10^(−2) and 10^0 = 0.505, as 10·log10(0.505) = −2.967 dB.
  EXPECT_NEAR(measurement.value.value(), 10.0 * std::log10(0.505), 1e-6);
  ASSERT_TRUE(measurement.peak.has_value());
  EXPECT_NEAR(measurement.peak.value(), 0.0, 1e-9);
  ASSERT_TRUE(measurement.min.has_value());
  EXPECT_NEAR(measurement.min.value(), -20.0, 1e-9);
  EXPECT_TRUE(measurement.warnings.empty());
}

TEST(Measure, AGateOutsideTheWindowCarriesNoResult) {
  // A gate that holds no point carries the reason and no value.
  std::vector<float> const levels{-40.0F, -20.0F, 0.0F};
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "gate", .gate_start = 10, .gate_stop = 20})};
  auto const result = processor.process(zero_span(levels, 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no points in the gate"}));
}

// The AM modulation depth of a zero-span envelope of a known depth and frequency.
TEST(Measure, AnAMEnvelopeOfKnownDepthGivesItsModulationDepthAndFrequency) {
  // The envelope 1 + m·cos(2π·f·t) over 0…0.1 s at 1001 points: Vmax = 1 + m and Vmin = 1 − m, so the depth reads
  // 100·m % and the rising crossings of the mid level give the modulation frequency.
  auto const check = [](double depth, double expected_percent) {
    std::vector<float> levels;
    levels.reserve(1001);
    for(int i = 0; i < 1001; ++i) {
      double const time_s = 0.1 * static_cast<double>(i) / 1000.0;
      double const envelope = 1.0 + (depth * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * time_s));
      levels.push_back(static_cast<float>(20.0 * std::log10(envelope)));
    }
    Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
    auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    auto const &measurement = *result->measurement;
    EXPECT_EQ(measurement.id, "am");
    EXPECT_EQ(measurement.unit, "%");
    ASSERT_TRUE(measurement.value.has_value()) << depth;
    EXPECT_NEAR(measurement.value.value(), expected_percent, 0.5) << depth;
    ASSERT_TRUE(measurement.frequency.has_value()) << depth;
    EXPECT_NEAR(measurement.frequency.value(), 100.0, 2.0) << depth;
    ASSERT_TRUE(measurement.vmax.has_value()) << depth;
    ASSERT_TRUE(measurement.vmin.has_value()) << depth;
    EXPECT_TRUE(measurement.vmax.value() > measurement.vmin.value()) << depth;
    EXPECT_TRUE(measurement.warnings.empty()) << depth;
  };
  check(0.3, 30.0);
  check(0.8, 80.0);
}

TEST(Measure, AnAMEnvelopeWithFewerThanTwoPeaksCarriesNoFrequency) {
  // A flat envelope has no two peaks, so the modulation frequency is not reported.
  std::vector<float> const levels(50, -40.0F);
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
  auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), 0.0, 1e-9); // Vmax = Vmin: no modulation
  EXPECT_FALSE(measurement.frequency.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"the envelope holds no two peaks"}));
}

TEST(Measure, AnAMEnvelopeOfNoLevelCarriesNoDepth) {
  // A channel of −inf dBm has no level, so the depth is not computed.
  std::vector<float> const levels(50, -std::numeric_limits<float>::infinity());
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
  auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"the envelope is zero"}));
}

// A noisy or quantised AM envelope of a known depth: the frequency comes from the rising crossings of the mid level,
// which noise and flat tops do not multiply.
TEST(Measure, ANoisyAMEnvelopeOfKnownDepthGivesItsModulationFrequency) {
  auto const check = [](double depth) {
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's noise reproducible
    std::mt19937 gen(42);
    std::uniform_real_distribution<double> noise(-0.5, 0.5);
    std::vector<float> levels;
    levels.reserve(1001);
    for(int i = 0; i < 1001; ++i) {
      double const time_s = 0.1 * static_cast<double>(i) / 1000.0;
      double const envelope = 1.0 + (depth * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * time_s));
      double const level_db = (20.0 * std::log10(envelope)) + noise(gen);
      levels.push_back(static_cast<float>(std::round(level_db * 100.0) / 100.0)); // 0.01 dB quantisation
    }
    Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
    auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    auto const &measurement = *result->measurement;
    ASSERT_TRUE(measurement.value.has_value()) << depth;
    ASSERT_TRUE(measurement.frequency.has_value()) << depth;
    EXPECT_NEAR(measurement.frequency.value(), 100.0, 1.0) << depth;
    EXPECT_TRUE(measurement.warnings.empty()) << depth;
  };
  check(0.3);
  check(0.8);
}

// A pulse train with ripple on its top: the threshold crossings give the width and the duty cycle of every pulse, and
// the rise and fall read at the pulse's true edges.
TEST(Measure, APulseTrainWithRippleOnItsTopGivesTheWidthAndDutyCycleOfEveryPulse) {
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's ripple reproducible
  std::mt19937 gen(7);
  std::uniform_real_distribution<double> ripple(-0.5, 0.5);
  std::vector<float> levels;
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  for(int pulse = 0; pulse < 3; ++pulse) {
    for(int k = 0; k < 10; ++k) {
      levels.push_back(dbm_of(1e-2 * std::pow(10.0, ripple(gen) / 10.0)));
    }
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_EQ(measurement.on_periods.size(), 3U); // one burst per pulse
  ASSERT_TRUE(measurement.width.has_value());
  EXPECT_NEAR(measurement.width.value(), 10.0, 0.2); // the threshold crossings at both edges
  ASSERT_TRUE(measurement.duty_cycle.has_value());
  EXPECT_NEAR(measurement.duty_cycle.value(), 50.0, 1.0);
  ASSERT_TRUE(measurement.rise_time.has_value());
  EXPECT_NEAR(measurement.rise_time.value(), 0.8, 0.2);
  ASSERT_TRUE(measurement.fall_time.has_value());
  EXPECT_NEAR(measurement.fall_time.value(), 0.8, 0.2);
  ASSERT_EQ(measurement.rise_points.size(), 2U);
  EXPECT_GT(measurement.rise_points[0].x, 9.0); // the 10 % point sits in the gap before the pulse
  EXPECT_LT(measurement.rise_points[0].x, 10.0);
}

// Ripple near the threshold does not split one burst: a point leaves the on state only below threshold minus 1 dB.
TEST(Measure, ARippleNearTheThresholdDoesNotSplitOneBurst) {
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's ripple reproducible
  std::mt19937 gen(7);
  std::uniform_real_distribution<double> ripple(-0.8, 0.8); // dips below the 1 dB threshold, stays above its hold
  std::vector<float> levels;
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  for(int pulse = 0; pulse < 3; ++pulse) {
    for(int k = 0; k < 10; ++k) {
      levels.push_back(dbm_of(1e-2 * std::pow(10.0, ripple(gen) / 10.0)));
    }
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst", .db = 1.0})};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.on_periods.size(), 3U); // the dips below the threshold stay inside their pulse
  EXPECT_TRUE(measurement.value.has_value());
}

// Noise or a CW signal carries the reason and no number: every point on leaves no off-point, and a flat window has no
// burst above the threshold.
TEST(Measure, ANoiseOrACWWindowCarriesNoBurst) {
  auto const check = [](std::vector<float> const &levels) {
    Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
    auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    EXPECT_FALSE(result->measurement->value.has_value());
    EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no burst above the threshold"}));
  };
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's noise reproducible
  std::mt19937 gen(11);
  std::uniform_real_distribution<double> noise(-0.5, 0.5);
  std::vector<float> noisy;
  noisy.reserve(200);
  for(int i = 0; i < 200; ++i) {
    noisy.push_back(dbm_of(1e-4) + static_cast<float>(noise(gen)));
  }
  check(noisy);
  check(std::vector<float>(200, dbm_of(1e-4)));
}

// A burst whose rise is faster than about 1/RBW carries the caveat after the reasons.
TEST(Measure, ABurstWithAFastRiseCarriesTheCaveatAfterTheReasons) {
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, 0.029), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.rise_time.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"needs two bursts", zero_span_caveat}));
}

// A burst whose last on-point already sits below the 90 % point searches the fall backwards inside it, so the 90 %
// point never leaves the burst.
TEST(Measure, ABurstWhoseLastOnPointSitsBelowTheNinetyPercentPointSearchesTheFallBackwards) {
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.push_back(dbm_of(1e-2 * 0.5)); // the ramp up's first interval, below the threshold
  levels.insert(levels.end(), {dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2),
                               dbm_of(1e-2), dbm_of(1e-2)}); // the flat top
  levels.push_back(dbm_of(1e-2 * 0.5));                      // the ramp down's last interval, the burst's last on-point
  levels.insert(levels.end(), 10, dbm_of(1e-3));             // the gap after the burst, below the 10 % point
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.rise_time.has_value());
  EXPECT_NEAR(measurement.rise_time.value(), 1.4130, 1e-3);
  ASSERT_TRUE(measurement.fall_time.has_value());
  EXPECT_NEAR(measurement.fall_time.value(), 1.5830, 1e-3);
  ASSERT_EQ(measurement.fall_points.size(), 2U);
  EXPECT_LT(measurement.fall_points[0].x, measurement.on_periods[0].end); // the 90 % point inside the burst
  EXPECT_GT(measurement.fall_points[1].x, measurement.on_periods[0].end); // the 10 % point in the gap after it
}

TEST(Measure, ASpectrumMeasurementOnAZeroSpanFrameCarriesNotASpectrum) {
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 0.0, .stop = 1.0})};
  auto const result = processor.process(zero_span({-10.0F, -20.0F, -30.0F}, 2.0), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a spectrum"});
}

TEST(Measure, AZeroSpanMeasurementOnASpectrumFrameCarriesNotAZeroSpan) {
  // The burst measurement reads a zero-span frame; an Hz frame carries the reason and no result.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst"})};
  auto const result = processor.process(measured({-10.0F, -20.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a zero span"});
}

TEST(Measure, AZeroSpanMeasurementOnAPlainUnitCarriesNotAPowerUnit) {
  // The AM measurement needs a power unit; a plain one carries the reason and no result.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
  auto const result = processor.process(zero_span({-10.0F, -20.0F, -30.0F}, 2, ""), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a power unit"});
}

TEST(Measure, ABurstWithNoPointAboveTheThresholdCarriesNoValue) {
  // An absolute threshold above every point leaves no on-period, so the burst carries the reason and no value.
  std::vector<float> const levels(20, dbm_of(1e-6));                                                                   // −60 dBm flat
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst", .threshold = dbm_of(1e-2)})}; // −20 dBm absolute
  auto const result = processor.process(zero_span(levels, 19), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no burst above the threshold"}));
}

TEST(Measure, TheBurstSettingsAreChecked) {
  // The burst's db is a number of at least 0.
  Settings settings = mode(TraceMode::clear_write);
  auto const refused = [&settings](rfbench::measure::MeasurementSpec spec) {
    settings.measurement = std::move(spec);
    return rfbench::measure::check(settings, {"trace[1]"}).value_or("");
  };
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "burst", .db = -1}), "measurement: db is not a number of at least 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "burst", .db = std::numeric_limits<double>::infinity()}),
            "measurement: db is not a number of at least 0");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "burst", .db = 3}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "gate"}), "");
  // The gate's missing stop reads as the window's end, so a start alone is valid.
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "gate", .gate_start = 2}), "");
  EXPECT_EQ(refused(rfbench::measure::MeasurementSpec{.id = "am"}), "");
}

TEST(Measure, AChannelWindowWithOnlyAStartIsRefused) {
  // A missing edge reads as 0 for the channel kinds, so a start without a stop inverts the window and the measurement
  // answers the reason.
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 2};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the channel's start is above its stop");
}

TEST(Measure, AGateWithOnlyAStartCoversTheRestOfTheWindow) {
  // The gate's missing edge reads as the whole window: the gate from 2 s to the end holds the three last points of the
  // 0…4 s frame.
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "gate", .gate_start = 2})};
  auto const result = processor.process(zero_span({dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-5), dbm_of(1e-4), dbm_of(1e-3)}, 4), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(result->measurement->value.value(), 10.0 * std::log10((1e-5 + 1e-4 + 1e-3) / 3), 1e-9);
  EXPECT_TRUE(result->measurement->warnings.empty());
}

TEST(Measure, ABurstWhoseFirstOnPointSitsBelowTheTenPercentPointReadsTheLaterCrossing) {
  // A rise whose first two on-points stay below the 10 % point: the crossing sits between the second and the third, not
  // between the first on-points.
  std::vector<float> const levels{dbm_of(1e-6),   dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6), dbm_of(6e-4), dbm_of(8e-4),
                                  dbm_of(1.2e-3), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2),
                                  dbm_of(1e-2),   dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-6),
                                  dbm_of(1e-6),   dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6)};
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "burst", .db = 20})};
  auto const result = processor.process(zero_span(levels, 24), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_EQ(measurement.rise_points.size(), 2U);
  // The upward scan reads the crossing between the second and the third on-point, further up the rise than the first
  // on-point pair.
  EXPECT_NEAR(measurement.rise_points[0].x, 6.0456, 1e-3);
}

TEST(Measure, AnAMEnvelopeWithOneInteriorPeakCarriesNoFrequency) {
  // The envelope rises into the window's end, so it holds a single rising crossing of the mid level: with fewer than
  // two crossings the frequency is not guessed.
  std::vector<float> levels;
  for(int k = 0; k <= 100; ++k) {
    double const time = 0.00012 * k;
    double const voltage = 1.0 + (0.3 * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * (time - 0.005)));
    levels.push_back(dbm_of(voltage * voltage));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
  auto const result = processor.process(zero_span(levels, 0.012), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->frequency.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"the envelope holds no two peaks"}));
}

TEST(Measure, AnAMFrequencyIgnoresAMonotonicWindowEdge) {
  // The envelope's peak sits before the window, so its falling first point is not a crossing: the period reads the
  // three rising crossings of the mid level.
  std::vector<float> levels;
  for(int k = 0; k <= 300; ++k) {
    double const time = 0.0001 * k;
    double const voltage = 1.0 + (0.3 * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * (time + 0.002)));
    levels.push_back(dbm_of(voltage * voltage));
  }
  Processor processor{measured_settings(rfbench::measure::MeasurementSpec{.id = "am"})};
  auto const result = processor.process(zero_span(levels, 0.03), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_TRUE(result->measurement->frequency.has_value());
  EXPECT_NEAR(result->measurement->frequency.value(), 100.0, 1.0);
}

// The schema of a device that carries the maximum safe input and the value of `max_input_level`.
device::Schema max_schema(bool tagged = true) {
  device::Schema out;
  if(tagged) {
    device::Parameter parameter;
    parameter.id = "max_input_level";
    parameter.type = device::Type::real;
    parameter.tag = "device.max_input_level";
    out.parameters = {parameter};
  }
  return out;
}

device::Values max_values(std::optional<double> max = 20.0) {
  device::Values values;
  if(max.has_value()) {
    values.emplace_back("max_input_level", device::Value{max.value()});
  }
  return values;
}

TEST(Measure, TheInputWarningIsNearWithinTenDbAndOverAtOrAboveTheMaximum) {
  // `over` at or above the maximum, `near` within 10 dB below it, none below.
  struct Case {
    double level;
    std::optional<rfbench::measure::InputState> state;
  };
  for(Case const test_case : {Case{.level = 25.0, .state = rfbench::measure::InputState::over},
                              Case{.level = 20.0, .state = rfbench::measure::InputState::over}, // at the maximum is over
                              Case{.level = 15.0, .state = rfbench::measure::InputState::near},
                              Case{.level = 10.0, .state = rfbench::measure::InputState::near}, // 10 dB below is still near
                              Case{.level = 9.9, .state = std::nullopt}, Case{.level = -40.0, .state = std::nullopt}}) {
    auto const warning = rfbench::measure::input_warning(*frame({static_cast<float>(test_case.level)}), max_schema(), max_values());
    if(test_case.state.has_value()) {
      ASSERT_TRUE(warning.has_value()) << test_case.level;
      EXPECT_EQ(warning->state, test_case.state.value()) << test_case.level;
      EXPECT_DOUBLE_EQ(warning->level, test_case.level) << test_case.level;
      EXPECT_DOUBLE_EQ(warning->max, 20.0) << test_case.level;
    } else {
      EXPECT_FALSE(warning.has_value()) << test_case.level;
    }
  }
}

TEST(Measure, TheInputWarningReadsTheHighestOfEveryDbmChannel) {
  // The comparison takes the frame's highest `dBm` level whatever channel it stands on.
  auto wide = std::make_shared<Frame>(*frame({-40.0F, 25.0F}));
  wide->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>{-30.0F, -35.0F}});
  auto const warning = rfbench::measure::input_warning(*wide, max_schema(), max_values());
  ASSERT_TRUE(warning.has_value());
  EXPECT_EQ(warning->state, rfbench::measure::InputState::over);
  EXPECT_DOUBLE_EQ(warning->level, 25.0);
}

TEST(Measure, TheInputWarningIgnoresTheAnalyzersOwnLeakageAtZeroHertz) {
  auto limits = max_schema();
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.type = device::Type::real;
  rbw.tag = "spectrum.rbw";
  limits.parameters.push_back(rbw);
  device::Values const swept{{"rbw", device::Value{1.0}}};
  // points at 0, 1, 2 and 3 Hz with an RBW of 1 Hz
  EXPECT_FALSE(rfbench::measure::input_warning(*frame({25.0F, 22.0F, -40.0F, -40.0F}, "dBm", 1, 0, 0, swept), limits, max_values()).has_value());
  EXPECT_TRUE(rfbench::measure::input_warning(*frame({25.0F, 22.0F, 21.0F, -40.0F}, "dBm", 1, 0, 0, swept), limits, max_values()).has_value());
}

TEST(Measure, TheInputWarningIsNoneWithoutAMaximumOrADbmChannel) {
  // No maximum known: the schema carries no tag, or the value has not arrived or is no number; and the level is
  // compared only in `dBm` — another unit is skipped, not converted.
  auto const high = frame({25.0F});
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(false), max_values()).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(), device::Values{}).has_value());
  device::Values const text{{"max_input_level", device::Value{std::string{"20"}}}};
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(), text).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*frame({25.0F}, "dBFS"), max_schema(), max_values()).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*complex_frame({{1, 1}, {2, 0}}), max_schema(), max_values()).has_value());
  auto mixed = std::make_shared<Frame>(*frame({25.0F}, "dBFS"));
  mixed->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>{15.0F}});
  auto const warning = rfbench::measure::input_warning(*mixed, max_schema(), max_values());
  ASSERT_TRUE(warning.has_value()); // the `dBm` channel takes part although a `dBFS` one stands beside it
  EXPECT_DOUBLE_EQ(warning->level, 15.0);
}

// The limit lines: the evaluation runs on the processor's frames.

rfbench::measure::LimitSpec limit_line(std::string id, std::vector<rfbench::measure::LimitPoint> points, std::string unit = "dBm") {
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

Settings with_limits(std::vector<rfbench::measure::LimitSpec> limits) {
  Settings settings;
  settings.limits = std::move(limits);
  return settings;
}

// The single line's result of a one-line report, or nullptr when the frame carries no such result.
rfbench::measure::LimitResult const *only_line(rfbench::measure::Result const &result) {
  if(!result.limits.has_value() || result.limits->lines.size() != 1U) {
    return nullptr;
  }
  return result.limits->lines.data();
}

TEST(Measure, AnUpperLineFailsWhereTheLevelIsAboveIt) {
  // The flat −50 line under the −40 trace: every point fails by 10 dB, and the worst margin is the first one.
  Processor processor{with_limits({limit_line("L1", {{0, -50}, {4, -50}})})};
  auto const result = processor.process(frame({-40, -40, -40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -10.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 0.0);
  EXPECT_EQ(line->unit, "dBm");
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 0.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 4.0);
  EXPECT_FALSE(result->limits->passed);
}

TEST(Measure, ALowerLineFailsWhereTheLevelIsBelowIt) {
  // The −50 lower line over the −40 trace passes with a 10 dB margin; the −30 line fails every point.
  Settings lower = with_limits({limit_line("L1", {{0, -50}, {4, -50}})});
  lower.limits[0].kind = rfbench::measure::LimitKind::lower;
  Processor processor{std::move(lower)};
  auto const result = processor.process(frame({-40, -40, -40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, 10.0);
  EXPECT_TRUE(line->ranges.empty());
  EXPECT_TRUE(result->limits->passed);
  Settings above = with_limits({limit_line("L1", {{0, -30}, {4, -30}})});
  above.limits[0].kind = rfbench::measure::LimitKind::lower;
  processor.configure(std::move(above));
  auto const failed = processor.process(frame({-40, -40, -40, -40, -40}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(failed.has_value());
  auto const *const second = only_line(*failed);
  ASSERT_TRUE(second != nullptr);
  EXPECT_FALSE(second->passed);
  ASSERT_TRUE(second->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*second->worst_margin, -10.0);
}

TEST(Measure, TheWorstMarginIsTheSmallestOneWithItsX) {
  // The line falls from −30 to −50 over the flat −40 trace: the margin falls from 10 to −10, and the failures are
  // where the margin goes negative — x 3 and 4, one range.
  Processor processor{with_limits({limit_line("L1", {{0, -30}, {4, -50}})})};
  auto const result = processor.process(frame({-40, -40, -40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -10.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 4.0);
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 3.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 4.0);
}

TEST(Measure, LogInterpolationFollowsTheLogOfX) {
  // The grid 1…1001 with the line (1, −40)…(1001, −60): at x 251 the log line stands at
  // −40 − 20·log(251)/log(1001) ≈ −56 and the linear one at −45; the trace's −45 fails the log line by 11 dB and
  // passes the linear one, so the worst margin tells the two interpolations apart.
  std::vector<float> const values{-100, -45, -59, -50, -100};
  Settings log_settings = with_limits({limit_line("L1", {{1, -40}, {1001, -60}})});
  log_settings.limits[0].interp = rfbench::measure::LimitInterp::log;
  Processor log_processor{std::move(log_settings)};
  auto const log_result = log_processor.process(frame(values, "dBm", 1, 1, 1001), schema(), 1);
  ASSERT_TRUE(log_result.has_value());
  auto const *const log_line = only_line(*log_result);
  ASSERT_TRUE(log_line != nullptr);
  double const expected = -40.0 - (20.0 * (std::log(251.0) / std::log(1001.0))) + 45.0;
  ASSERT_TRUE(log_line->worst_margin.has_value());
  EXPECT_NEAR(*log_line->worst_margin, expected, 1e-9);
  EXPECT_DOUBLE_EQ(log_line->worst_x, 251.0);
  Processor lin_processor{with_limits({limit_line("L1", {{1, -40}, {1001, -60}})})};
  auto const lin_result = lin_processor.process(frame(values, "dBm", 1, 1, 1001), schema(), 1);
  ASSERT_TRUE(lin_result.has_value());
  auto const *const lin = only_line(*lin_result);
  ASSERT_TRUE(lin != nullptr);
  ASSERT_TRUE(lin->worst_margin.has_value());
  EXPECT_NEAR(*lin->worst_margin, -5.0, 1e-9); // the linear line at x 751: −55 over the −50
}

TEST(Measure, FailingRangesMergeAndCapAt32) {
  // The failures at x 2–4 and 7 merge into two ranges; 100 points failing on two of every three cap the list at 32.
  Processor processor{with_limits({limit_line("L1", {{0, 0}, {9, 0}})})};
  auto const result = processor.process(frame({-1, -1, 1, 1, 1, -1, -1, 1, -1, -1}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  ASSERT_EQ(line->ranges.size(), 2U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 2.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 4.0);
  EXPECT_DOUBLE_EQ(line->ranges[1].start, 7.0);
  EXPECT_DOUBLE_EQ(line->ranges[1].end, 7.0);
  std::vector<float> many(100, -1.0F);
  for(std::size_t index = 0; index < many.size(); ++index) {
    many[index] = index % 3 == 0 ? -1.0F : 1.0F;
  }
  Processor wide{with_limits({limit_line("L1", {{0, 0}, {99, 0}})})};
  auto const capped = wide.process(frame(many), schema(), 1);
  ASSERT_TRUE(capped.has_value());
  auto const *const capped_line = only_line(*capped);
  ASSERT_TRUE(capped_line != nullptr);
  EXPECT_EQ(capped_line->ranges.size(), 32U);
}

TEST(Measure, ARelativeLineFollowsTheReferenceLevel) {
  // The −10 dB relative line over the −30 reference level stands at −40: the −35 point fails by 5 dB, the −45 and
  // −55 ones pass. Without the reference level in the provenance the line is skipped with a reason and the verdict
  // stays pass.
  device::Schema tags;
  device::Parameter ref;
  ref.id = "ref_level";
  ref.type = device::Type::real;
  ref.tag = "spectrum.ref_level";
  tags.parameters = {ref};
  auto const provenance = device::Values{{"ref_level", device::Value{-30.0}}};
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "ref_level";
    return line;
  }(limit_line("L1", {{0, -10}, {2, -10}}))});
  Processor processor{std::move(settings)};
  auto const result = processor.process(frame({-35, -45, -55}, "dBm", 1, 0, 2, provenance), tags, 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -5.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 0.0);
  EXPECT_EQ(line->unit, "dBm");
  Processor without{processor.settings()};
  auto const skipped = without.process(frame({-35, -45, -55}), tags, 1);
  ASSERT_TRUE(skipped.has_value());
  auto const *const second = only_line(*skipped);
  ASSERT_TRUE(second != nullptr);
  EXPECT_FALSE(second->evaluated);
  EXPECT_EQ(second->reason, "no reference level in the provenance");
  EXPECT_TRUE(skipped->limits->passed);
}

TEST(Measure, ARelativeLineIgnoresItsFormat) {
  // A relative line compares in log mag dB whatever its format field says: the −10 dB offsets over the −30 reference
  // level stand at −40, and the phase format changes neither the margins nor the unit.
  device::Schema tags;
  device::Parameter ref;
  ref.id = "ref_level";
  ref.type = device::Type::real;
  ref.tag = "spectrum.ref_level";
  tags.parameters = {ref};
  auto const provenance = device::Values{{"ref_level", device::Value{-30.0}}};
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "ref_level";
    line.format = rfbench::measure::SFormat::phase;
    return line;
  }(limit_line("L1", {{0, -10}, {2, -10}}))});
  Processor processor{std::move(settings)};
  auto const result = processor.process(complex_frame({{0.5F, 0}, {0.0056234F, 0}}, 1, provenance), tags, 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_NEAR(*line->worst_margin, -40.0 - (10.0 * std::log10(0.25)), 1e-3);
  EXPECT_EQ(line->unit, "dB");
}

TEST(Measure, ARelativeLineOnALinearUnitChannelIsSkipped) {
  // The relative line offsets dB from its reference; a channel in watts carries no dB scale, so the line is skipped
  // with a reason and the verdict stays pass.
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "ref_level";
    return line;
  }(limit_line("L1", {{0, -10}, {2, -10}}))});
  Processor processor{std::move(settings)};
  auto const result = processor.process(frame({0.001F, 0.002F, 0.003F}, "W", 1, 0, 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "a relative line needs a dB-scale channel");
  EXPECT_TRUE(result->limits->passed);
}

TEST(Measure, ARelativeLineFollowsAMarkerAndShiftsWithIt) {
  // The −10 dB relative upper line referenced to marker m1: its points are offsets from the marker's point, so the
  // line stands at the marker's x + 0…2 and 10 dB below it. When the tone moves to x 3 the marker and the line move.
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "m1";
    return line;
  }(limit_line("L1", {{0, -10}, {2, -10}}))});
  settings.markers = {marker("m1", MarkerKind::peak)};
  Processor processor{std::move(settings)};
  auto const first = processor.process(frame({-60, -60, -40, -60, -60}), schema(), 1);
  ASSERT_TRUE(first.has_value());
  auto const *const first_line = only_line(*first);
  ASSERT_TRUE(first_line != nullptr);
  EXPECT_TRUE(first_line->evaluated);
  ASSERT_TRUE(first_line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*first_line->worst_margin, -10.0); // the tone's point, 10 dB above the line
  EXPECT_DOUBLE_EQ(first_line->worst_x, 2.0);
  ASSERT_EQ(first_line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(first_line->ranges[0].start, 2.0);
  EXPECT_DOUBLE_EQ(first_line->ranges[0].end, 2.0);
  auto const second = processor.process(frame({-60, -60, -60, -40, -60}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(second.has_value());
  auto const *const second_line = only_line(*second);
  ASSERT_TRUE(second_line != nullptr);
  EXPECT_DOUBLE_EQ(second_line->worst_x, 3.0); // the line shifted with the marker
  ASSERT_EQ(second_line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(second_line->ranges[0].start, 3.0);
}

TEST(Measure, ARelativeLineSkipsAMarkerOnAnotherChannel) {
  // The marker sits on trace[2]; the line's target is trace[1], so the marker's point is no reference for it and the
  // line is skipped with a reason.
  auto both = std::make_shared<Frame>(*frame({-60, -60, -40, -60, -60}));
  both->channels.push_back(device::Channel{.id = "trace[2]", .unit = "V", .data = std::vector<float>{0.1F, 0.2F, 0.3F, 0.4F, 0.5F}});
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "m1";
    return line;
  }(limit_line("L1", {{0, -10}, {2, -10}}))});
  settings.markers = {[](rfbench::measure::MarkerSpec one) {
    one.channel = "trace[2]";
    return one;
  }(marker("m1", MarkerKind::peak))};
  Processor processor{std::move(settings)};
  auto const result = processor.process(both, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "the reference marker is on another channel");
  EXPECT_TRUE(result->limits->passed);
}

TEST(Measure, ALineWithAnotherUnitIsSkippedWithAReason) {
  // The line's unit is not the trace's unit: skipped with a reason, never compared.
  Processor processor{with_limits({limit_line("L1", {{0, -50}, {4, -50}}, "dBµV")})};
  auto const result = processor.process(frame({-40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "the line's unit is not the trace's unit");
  EXPECT_TRUE(result->limits->passed);
}

TEST(Measure, AComplexChannelIsComparedAtItsDbMagnitude) {
  // The S-parameter's magnitude in dB (10·log10(re² + im²)) against the −10 dB line: the 0 dB point fails, the
  // −20 and −40 ones pass; a line whose unit is no the format's unit is skipped there with a reason.
  auto const input = complex_frame({{0.1F, 0}, {1, 0}, {0.01F, 0}});
  Processor processor{with_limits({limit_line("L1", {{0, -10}, {2, -10}}, "dB")})};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -10.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 1.0);
  EXPECT_EQ(line->unit, "dB");
  Processor other{with_limits({limit_line("L1", {{0, -10}, {2, -10}}, "dBm")})};
  auto const skipped = other.process(input, schema(), 1);
  ASSERT_TRUE(skipped.has_value());
  auto const *const second = only_line(*skipped);
  ASSERT_TRUE(second != nullptr);
  EXPECT_FALSE(second->evaluated);
  EXPECT_EQ(second->reason, "the line's unit is not the format's unit");
}

TEST(Measure, PointsOutsideTheLineAreNotEvaluatedAndALineOutsideTheTraceCarriesNoVerdict) {
  // The line covers x 0…1 of the 0…4 trace: only those two points count — extrapolating it to x 4 would fail them;
  // a line beyond the trace's x range evaluates nothing and carries the reason.
  Processor processor{with_limits({limit_line("L1", {{0, -30}, {1, -50}}), limit_line("L2", {{100, -10}, {101, -10}})})};
  auto const result = processor.process(frame({-40, -40, -40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->limits.has_value());
  ASSERT_EQ(result->limits->lines.size(), 2U);
  auto const &line = result->limits->lines[0];
  EXPECT_TRUE(line.evaluated);
  ASSERT_TRUE(line.worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line.worst_margin, -10.0);
  EXPECT_DOUBLE_EQ(line.worst_x, 1.0);
  ASSERT_EQ(line.ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line.ranges[0].end, 1.0);
  auto const &outside = result->limits->lines[1];
  EXPECT_FALSE(outside.evaluated);
  EXPECT_EQ(outside.reason, "the line's x range holds no trace point");
  EXPECT_FALSE(result->limits->passed); // the first line fails, the second takes no part
}

TEST(Measure, TheLimitLinesAreChecked) {
  // The limit lines' own rules are refused with their reasons.
  std::vector<device::Id> const channels{"trace[1]"};
  EXPECT_FALSE(rfbench::measure::check(with_limits({limit_line("L1", {{0, 0}, {1, 0}})}), channels).has_value());
  Settings many = with_limits({});
  for(std::size_t index = 0; index < 9; ++index) {
    many.limits.push_back(limit_line("L" + std::to_string(index), {{0, 0}, {1, 0}}));
  }
  EXPECT_EQ(rfbench::measure::check(many, channels).value_or(""), "more than 8 limit lines");
  Settings const twice = with_limits({limit_line("L1", {{0, 0}, {1, 0}}), limit_line("L1", {{0, 0}, {1, 0}})});
  EXPECT_EQ(rfbench::measure::check(twice, channels).value_or(""), "a limit id is empty or used twice");
  Settings const few = with_limits({limit_line("L1", {{0, 0}})});
  EXPECT_EQ(rfbench::measure::check(few, channels).value_or(""), "limit L1: a line needs at least 2 points");
  Settings const backward = with_limits({limit_line("L1", {{1, 0}, {0, 0}})});
  EXPECT_EQ(rfbench::measure::check(backward, channels).value_or(""), "limit L1: the points are not ascending in x");
  Settings const not_finite = with_limits({limit_line("L1", {{0, 0}, {1, std::numeric_limits<double>::quiet_NaN()}})});
  EXPECT_EQ(rfbench::measure::check(not_finite, channels).value_or(""), "limit L1: points are not {x, y} numbers");
  Settings const log_zero = with_limits({[](rfbench::measure::LimitSpec line) {
    line.interp = rfbench::measure::LimitInterp::log;
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(log_zero, channels).value_or(""), "limit L1: log interpolation needs points above 0");
  Settings const bad_trace = with_limits({[](rfbench::measure::LimitSpec line) {
    line.trace_no = 7;
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(bad_trace, channels).value_or(""), "limit L1: trace_no is not within 1-6");
  Settings const bad_channel = with_limits({[](rfbench::measure::LimitSpec line) {
    line.channel = "trace[9]";
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(bad_channel, channels).value_or(""), "limit L1: the stream has no channel trace[9]");
  Settings relative = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(relative, channels).value_or(""), "limit L1: a relative line's unit is dB");
  relative.limits[0].unit = "dB";
  EXPECT_EQ(rfbench::measure::check(relative, channels).value_or(""), "limit L1: a relative line needs a reference");
  relative.limits[0].reference = "m9";
  EXPECT_EQ(rfbench::measure::check(relative, channels).value_or(""), "limit L1: reference names no marker");
  relative.limits[0].reference = "m1";
  relative.markers = {marker("m1", MarkerKind::peak)};
  EXPECT_FALSE(rfbench::measure::check(relative, channels).has_value());
  relative.limits[0].reference = "ref_level"; // the reference level is a reference too, without a marker
  EXPECT_FALSE(rfbench::measure::check(relative, channels).has_value());
  Settings const absolute_reference = with_limits({[](rfbench::measure::LimitSpec line) {
    line.reference = "ref_level";
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(absolute_reference, channels).value_or(""), "limit L1: an absolute line carries no reference");
  // A limit line alone asks layer 2 for work.
  EXPECT_TRUE(rfbench::measure::active(with_limits({limit_line("L1", {{0, 0}, {1, 0}})})));
}

// The VNA formats, the group delay, the smoothing, the limit lines in their formats and the ripple tables.

TEST(Measure, AFormatOfAGammaIsTheTextbookValue) {
  // Γ = 0, the 50 Ω match: log mag −inf, SWR 1, Z 50 Ω, Y 0.02 S.
  auto const matched = rfbench::measure::point_formats({0, 0}, 50);
  EXPECT_TRUE(std::isinf(matched.logmag) && matched.logmag < 0);
  EXPECT_DOUBLE_EQ(matched.mag, 0);
  EXPECT_DOUBLE_EQ(matched.phase, 0);
  EXPECT_DOUBLE_EQ(matched.swr, 1);
  EXPECT_TRUE(std::isinf(matched.rl) && matched.rl > 0);
  EXPECT_DOUBLE_EQ(matched.z_r, 50);
  EXPECT_DOUBLE_EQ(matched.z_x, 0);
  EXPECT_DOUBLE_EQ(matched.z_mag, 50);
  EXPECT_DOUBLE_EQ(matched.g, 0.02);
  EXPECT_DOUBLE_EQ(matched.b, 0);
  EXPECT_DOUBLE_EQ(matched.y_mag, 0.02);
  // Γ = 1, the open: log mag 0 dB, SWR inf, Z inf, Y 0.
  auto const open = rfbench::measure::point_formats({1, 0}, 50);
  EXPECT_DOUBLE_EQ(open.logmag, 0);
  EXPECT_DOUBLE_EQ(open.rl, 0);
  EXPECT_TRUE(std::isinf(open.swr));
  EXPECT_TRUE(std::isinf(open.z_r) && std::isinf(open.z_x) && std::isinf(open.z_mag));
  EXPECT_DOUBLE_EQ(open.g, 0);
  EXPECT_DOUBLE_EQ(open.b, 0);
  EXPECT_DOUBLE_EQ(open.y_mag, 0);
  // Γ = −1, the short: phase 180°, Z 0, Y inf.
  auto const shorted = rfbench::measure::point_formats({-1, 0}, 50);
  EXPECT_DOUBLE_EQ(shorted.phase, 180);
  EXPECT_DOUBLE_EQ(shorted.z_r, 0);
  EXPECT_DOUBLE_EQ(shorted.z_x, 0);
  EXPECT_DOUBLE_EQ(shorted.z_mag, 0);
  EXPECT_TRUE(std::isinf(shorted.g) && std::isinf(shorted.y_mag));
  // Γ = −1/3, the 25 Ω load: log mag −9.54 dB, SWR 2, Z 25 Ω, Y 0.04 S.
  auto const load = rfbench::measure::point_formats({-1.0 / 3.0, 0}, 50);
  EXPECT_NEAR(load.logmag, -9.5424250943968, 1e-9);
  EXPECT_NEAR(load.rl, 9.5424250943968, 1e-9);
  EXPECT_NEAR(load.swr, 2.0, 1e-12);
  EXPECT_NEAR(load.z_r, 25.0, 1e-12);
  EXPECT_NEAR(load.z_x, 0.0, 1e-12);
  EXPECT_NEAR(load.z_mag, 25.0, 1e-12);
  EXPECT_NEAR(load.g, 0.04, 1e-12);
  EXPECT_NEAR(load.b, 0.0, 1e-12);
  EXPECT_NEAR(load.y_mag, 0.04, 1e-12);
  // Γ = 0.5j, a pure reactance: Z 30 + j40 Ω, |Z| 50, SWR 3.
  auto const reactance = rfbench::measure::point_formats({0, 0.5}, 50);
  EXPECT_NEAR(reactance.logmag, -6.0205999132796, 1e-9);
  EXPECT_NEAR(reactance.phase, 90.0, 1e-12);
  EXPECT_NEAR(reactance.swr, 3.0, 1e-12);
  EXPECT_NEAR(reactance.z_r, 30.0, 1e-12);
  EXPECT_NEAR(reactance.z_x, 40.0, 1e-12);
  EXPECT_NEAR(reactance.z_mag, 50.0, 1e-12);
  EXPECT_NEAR(reactance.g, 0.012, 1e-12);
  EXPECT_NEAR(reactance.b, -0.016, 1e-12);
  EXPECT_NEAR(reactance.y_mag, 0.02, 1e-12);
  // The delay travels through untouched.
  EXPECT_DOUBLE_EQ(rfbench::measure::point_formats({0, 0}, 50, 1.2e-9).delay, 1.2e-9);
}

TEST(Measure, AComplexReadoutCarriesTheFormatsOfItsPoint) {
  // The marker at the 0.5j point reads every format of it: log mag −6.02 dB, SWR 3, Z 30 + j40 Ω — and the delay
  // of the constant phase, 0 s over the default ±2-point aperture.
  auto const input = complex_frame({{0, 0.5F}, {0, 0.5F}});
  auto spec = marker("m1", MarkerKind::x);
  spec.x = 1;
  auto const readouts = markers(input, {spec});
  ASSERT_EQ(readouts.size(), 1U);
  ASSERT_TRUE(readouts[0].formats.has_value());
  auto const &formats = *readouts[0].formats;
  EXPECT_NEAR(formats.logmag, -6.0205999132796, 1e-6);
  EXPECT_NEAR(formats.mag, 0.5, 1e-6);
  EXPECT_NEAR(formats.phase, 90.0, 1e-6);
  EXPECT_NEAR(formats.swr, 3.0, 1e-6);
  EXPECT_NEAR(formats.rl, 6.0205999132796, 1e-6);
  EXPECT_NEAR(formats.z_r, 30.0, 1e-3);
  EXPECT_NEAR(formats.z_x, 40.0, 1e-3);
  EXPECT_NEAR(formats.z_mag, 50.0, 1e-3);
  EXPECT_NEAR(formats.g, 0.012, 1e-6);
  EXPECT_NEAR(formats.b, -0.016, 1e-6);
  EXPECT_NEAR(formats.y_mag, 0.02, 1e-6);
  EXPECT_DOUBLE_EQ(formats.delay, 0);
}

TEST(Measure, TheGroupDelayOfADelayLineIsItsDelayForAnyAperture) {
  // The line of 1 ns runs its phase −360·f·τ degrees, so the slope over any aperture is its delay; the float32
  // re/im keep every point within a picosecond of it.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 501U)) {
    double const frequency = 1.5e9 + (static_cast<double>(index) * 4e6);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  for(rfbench::measure::DelayAperture const aperture : {rfbench::measure::DelayAperture{.value = 2}, rfbench::measure::DelayAperture{.value = 10},
                                                        rfbench::measure::DelayAperture{.value = 4e7, .hz = true}}) {
    auto const delays = rfbench::measure::group_delay(line, freqs, aperture);
    ASSERT_EQ(delays.size(), 501U);
    for(auto const delay : delays) {
      EXPECT_NEAR(delay, 1e-9, 1e-11);
    }
  }
  // A real channel has no phase to slope, and a single point holds no frequency step.
  device::Channel const real{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{-40, -40}};
  EXPECT_TRUE(rfbench::measure::group_delay(real, {0, 1}, {}).empty());
  device::Channel const one{.id = "s21", .unit = "", .data = std::vector<std::complex<float>>{{1, 0}}};
  auto const single = rfbench::measure::group_delay(one, {0}, {});
  ASSERT_EQ(single.size(), 1U);
  EXPECT_TRUE(std::isnan(single[0]));
}

TEST(Measure, SmoothingAveragesTheComplexPointsOverItsWindow) {
  // h = round(percent/100·(count−1)/2) points either side, clipped to the trace: [0,0,4,0,0] at 40 % (h = 1)
  // averages to [0, 4/3, 4/3, 4/3, 0], at 100 % (h = 2) to [4/3, 1, 0.8, 1, 4/3], and 0 leaves it as it is.
  auto const input = complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}});
  Settings settings;
  settings.smoothing = 40;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0].real(), 0.0, 1e-6);
  EXPECT_NEAR(values[1].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[2].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[3].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[4].real(), 0.0, 1e-6);
  Settings whole;
  whole.smoothing = 100;
  Processor full{std::move(whole)};
  auto const averaged = full.process(complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}}, 2), schema(), 1);
  ASSERT_TRUE(averaged.has_value());
  auto const &flat = std::get<std::vector<std::complex<float>>>(averaged->frame->channels.front().data);
  auto const expected = std::to_array<double>({4.0 / 3.0, 1.0, 0.8, 1.0, 4.0 / 3.0});
  for(auto [index, value] : std::views::enumerate(flat)) {
    EXPECT_NEAR(value.real(), expected[static_cast<std::size_t>(index)], 1e-6);
  }
  Processor off{Settings{}};
  auto const kept = off.process(complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}}, 3), schema(), 1);
  ASSERT_TRUE(kept.has_value());
  auto const &untouched = std::get<std::vector<std::complex<float>>>(kept->frame->channels.front().data);
  EXPECT_DOUBLE_EQ(untouched[2].real(), 4.0);
}

// A frame of one complex channel on a harmonic grid f_k = (k+1)·Δf (k = 0..count−1), for the time domain's low-pass.
std::shared_ptr<Frame const> harmonic_frame(std::vector<std::complex<float>> values, double delta_f, std::string id = "s21") {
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
std::vector<std::complex<float>> delay_line(double delta_f, double mult, double tau, double rho, std::size_t count) {
  std::vector<std::complex<float>> values;
  for(auto index : std::views::iota(0U, static_cast<std::uint32_t>(count))) {
    double const freq = static_cast<double>(index + 1) * delta_f;
    double const phase = -2.0 * std::numbers::pi * mult * freq * tau;
    values.emplace_back(static_cast<float>(rho * std::cos(phase)), static_cast<float>(rho * std::sin(phase)));
  }
  return values;
}

// The Processor's result on a harmonic frame under a time domain setting.
std::optional<rfbench::measure::Result> run_time_domain(rfbench::measure::TimeDomainSpec spec, std::shared_ptr<Frame const> const &input) {
  Settings settings;
  settings.time_domain = std::move(spec);
  Processor processor{std::move(settings)};
  return processor.process(input, schema(), 1);
}

TEST(Measure, ABandpassTransformOfADelayLinePeaksAtItsDelayWithBothDistances) {
  // S21 = e^(−jωτ), τ = 25 ns on a 10 MHz harmonic grid: the band-pass impulse peaks at t = τ (output index 250
  // of the 0…100 ns grid) with height 1, and the distance grid carries τ·c for the transmission and τ·c/2 for the
  // reflection at that peak.
  auto const delta_f = 1e7;
  auto const tau = 25e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->time_domain.has_value());
  auto const &values = result->time_domain->values.at("s21");
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 250U);
  EXPECT_NEAR(time[argmax], tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 1e-3);
  EXPECT_NEAR(result->time_domain->distance.at("transmission")[argmax], tau * speed_of_light, 1e-6);
  EXPECT_NEAR(result->time_domain->distance.at("reflection")[argmax], tau * speed_of_light / 2.0, 1e-6);
}

TEST(Measure, ABandpassPeakOfADelayBetweenTwoBinsReadsItsDelayAndLevel) {
  // S21 = e^(−jωτ), τ = 20.1 ns: the transform's grid step is 12.2 ps, so the peak sits 0.6 of a bin past a sample.
  // The displayed peak reads τ within one output point and its height within the half percent the quadratic
  // interpolation states for a reflection between two bins.
  auto const delta_f = 1e7;
  auto const tau = 20.1e-9;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at("s21");
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 201U);
  EXPECT_NEAR(time[argmax], tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 5e-3);
}

TEST(Measure, AMismatchOnAMatchedLinePeaksInBandpassAtTheRoundTrip) {
  // S11 = Γ·e^(−j2ωτ) with Γ = 0.3 and the round trip 2τ = 2 ns, which falls 163.84 points into the transform's grid:
  // the band-pass magnitude peaks at 2τ with height Γ and the distance grid carries 2τ·c/2 there. (The low-pass step
  // settling at Γ is ALowpassStepOfAnOpenShortAndMismatchSettlesAtTheReflection.)
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 0.3, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at("s11");
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 20U);
  EXPECT_NEAR(values[argmax], 0.3, 1.5e-3);
  EXPECT_NEAR(result->time_domain->distance.at("reflection")[argmax], 2.0 * tau * speed_of_light / 2.0, 0.01);
}

TEST(Measure, AVelocityFactorScalesTheDistanceGrid) {
  // With vf = 0.66 the transmission distance is τ·0.66·c and the reflection distance τ·0.66·c/2 — the factor 2
  // between them the brief's S11/S21 distance rule.
  auto const delta_f = 1e7;
  auto const tau = 25e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.velocity_factor = 0.66;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const argmax = 250U;
  EXPECT_NEAR(result->time_domain->distance.at("transmission")[argmax], tau * 0.66 * speed_of_light, 1e-6);
  EXPECT_NEAR(result->time_domain->distance.at("reflection")[argmax], tau * 0.66 * speed_of_light / 2.0, 1e-6);
}

TEST(Measure, ALowpassImpulseOfAnOpenLinePeaksAtTheRoundTripDelay) {
  // S11 = e^(−j2ωτ), τ = 1 ns: the low-pass impulse peaks at the round trip 2τ = 2 ns (output index 20) with height 1,
  // the normalisation the transform applies.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "lowpass_impulse";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at("s11");
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 20U);
  EXPECT_NEAR(time[argmax], 2.0 * tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 1e-2);
}

TEST(Measure, ALowpassStepOfAnOpenShortAndMismatchSettlesAtTheReflection) {
  // S11 = ρ·e^(−j2ωτ), τ = 1 ns: the step response settles at ρ — +1 for an open, −1 for a short, Γ for a
  // mismatch. The linear DC extrapolation leaves it within a few percent for so small a Δf·τ.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  for(auto [rho, expected] : {std::pair{1.0, 1.0}, {-1.0, -1.0}, {0.3, 0.3}}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "lowpass_step";
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, rho, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at("s11");
    EXPECT_NEAR(values.back(), expected, 0.05);
  }
}

TEST(Measure, ALowpassStepSettlesAtTheReflectionForEveryWindow) {
  // The step's final value is the DC reflection ρ for every window: window[0] = 1 makes the un-normalised response's
  // sum the DC point, so the window scales the impulse's peak but not where the step settles.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "lowpass_step";
    spec.window = window;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 0.3, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at("s11");
    EXPECT_NEAR(values.back(), 0.3, 0.05);
  }
}

TEST(Measure, AWindowKeepsThePeakAndRectLeaksMoreThanHannOrKaiser) {
  // A delay line in band-pass with each window: the peak stays at its delay with height 1, and the rectangular
  // window's sidelobe skirt far from the peak stands above Hann's and Kaiser's. 25 ns falls on a point of the
  // transform's grid and 20.1 ns between two of them, so every window is read between bins too.
  auto const delta_f = 1e7;
  auto sidelobe = [&](std::string window, double tau, std::size_t index, double height_tol) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "bandpass";
    spec.window = std::move(window);
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
    EXPECT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at("s21");
    auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
    EXPECT_EQ(argmax, index);
    EXPECT_NEAR(values[argmax], 1.0, height_tol);
    double max_side = 0; // the skirt beyond the main lobe, in the far half of the range
    for(std::size_t j = 500; j < values.size(); ++j) {
      max_side = std::max(max_side, values[j]);
    }
    return max_side;
  };
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    sidelobe(window, 25e-9, 250U, 1e-3);   // the delay on a point of the transform's grid
    sidelobe(window, 20.1e-9, 201U, 5e-3); // the delay between two of them
  }
  EXPECT_GT(sidelobe("rect", 25e-9, 250U, 1e-3), sidelobe("hann", 25e-9, 250U, 1e-3));
  EXPECT_GT(sidelobe("rect", 25e-9, 250U, 1e-3), sidelobe("kaiser", 25e-9, 250U, 1e-3));
}

TEST(Measure, ANonHarmonicGridIsRefusedForLowpassButAcceptedForBandpass) {
  // A grid whose start is not the step is refused for low-pass with its reason, and computed for band-pass.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 25e-9, 1.0, 2000);
  auto const non_harmonic = [&](std::string id) {
    auto out = std::make_shared<Frame>();
    out->stream = "spectrum";
    out->sequence = 1;
    out->settings_sequence = 1;
    auto const count = static_cast<std::uint32_t>(values.size());
    out->x = device::Axis{.points = device::Grid{.start = 5e7, .stop = 5e7 + (delta_f * (count - 1)), .count = count}, .unit = "Hz"};
    out->channels.push_back(device::Channel{.id = std::move(id), .unit = "", .data = values});
    return out;
  };
  rfbench::measure::TimeDomainSpec lowpass;
  lowpass.mode = "lowpass_impulse";
  auto refused = run_time_domain(lowpass, non_harmonic("s11"));
  ASSERT_TRUE(refused.has_value() && refused->time_domain.has_value());
  EXPECT_EQ(refused->time_domain->reason, "low-pass needs start equal to the frequency step");
  EXPECT_TRUE(refused->time_domain->values.empty());
  rfbench::measure::TimeDomainSpec bandpass;
  bandpass.mode = "bandpass";
  auto accepted = run_time_domain(bandpass, non_harmonic("s21"));
  ASSERT_TRUE(accepted.has_value() && accepted->time_domain.has_value());
  EXPECT_EQ(accepted->time_domain->reason, "");
  EXPECT_FALSE(accepted->time_domain->values.empty());
}

TEST(Measure, ATimeBeyondTheAliasFreeRangeIsRefused) {
  // A time grid whose stop is past the alias-free range 1/Δf = 100 ns is refused with its reason.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.stop = 2e-7;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "time outside the alias-free range");
  EXPECT_TRUE(result->time_domain->values.empty());
}

TEST(Measure, ATimeGridPastTheRangeOrDescendingIsRefused) {
  // A start past the alias-free range 1/Δf = 100 ns is refused as out of range; a start above its stop with both inside
  // the range is refused as an invalid interval.
  auto const delta_f = 1e7;
  auto const frame = harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.0, 2000), delta_f, "s21");
  rfbench::measure::TimeDomainSpec past;
  past.mode = "bandpass";
  past.start = 2e-7; // past the 100 ns range, the stop defaults to it
  auto first = run_time_domain(past, frame);
  ASSERT_TRUE(first.has_value() && first->time_domain.has_value());
  EXPECT_EQ(first->time_domain->reason, "time outside the alias-free range");
  rfbench::measure::TimeDomainSpec descending;
  descending.mode = "bandpass";
  descending.start = 8e-8;
  descending.stop = 2e-8; // both inside the range, but the start is above the stop
  auto second = run_time_domain(descending, frame);
  ASSERT_TRUE(second.has_value() && second->time_domain.has_value());
  EXPECT_EQ(second->time_domain->reason, "the time stop is below its start");
}

TEST(Measure, ACableLossOfAHalfReflectionIsThreeDbAndPerMetreWithALength) {
  // |S11| = 0.5 at every point: the one-way loss is −10·log10(0.5) = 3.01 dB over the whole span, and with a
  // length the mean loss per metre.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 10e-9, 0.5, 2000);
  Settings settings;
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "cable_loss", .start = 0, .stop = 0};
  Processor processor{std::move(settings)};
  auto result = processor.process(harmonic_frame(values, delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, 3.0103, 1e-3);
  EXPECT_NEAR(*result->measurement->start_loss, 3.0103, 1e-3);
  EXPECT_NEAR(*result->measurement->stop_loss, 3.0103, 1e-3);
  EXPECT_FALSE(result->measurement->per_metre.has_value());
  Settings with_length;
  with_length.measurement = rfbench::measure::MeasurementSpec{.id = "cable_loss", .start = 0, .stop = 0, .length = 2.0};
  Processor lengthened{std::move(with_length)};
  auto per = lengthened.process(harmonic_frame(delay_line(delta_f, 1.0, 10e-9, 0.5, 2000), delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(per.has_value() && per->measurement.has_value());
  ASSERT_TRUE(per->measurement->per_metre.has_value());
  EXPECT_NEAR(*per->measurement->per_metre, 1.50515, 1e-3);
}

TEST(Measure, ACableLossOnATransmissionOrOutsideWindowCarriesAReason) {
  // A transmission channel is not a reflection, and a window past the span holds no point: each carries its reason
  // and no value.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 10e-9, 0.5, 2000);
  Settings settings;
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "cable_loss", .start = 0, .stop = 0};
  Processor processor{std::move(settings)};
  auto result = processor.process(harmonic_frame(values, delta_f, "s21"), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  ASSERT_FALSE(result->measurement->warnings.empty());
  EXPECT_EQ(result->measurement->warnings.front(), "not a reflection");
  Settings outside;
  outside.measurement = rfbench::measure::MeasurementSpec{.id = "cable_loss", .start = 1e12, .stop = 2e12};
  Processor outside_proc{std::move(outside)};
  auto out = outside_proc.process(harmonic_frame(values, delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(out.has_value() && out->measurement.has_value());
  EXPECT_FALSE(out->measurement->value.has_value());
  ASSERT_FALSE(out->measurement->warnings.empty());
  EXPECT_EQ(out->measurement->warnings.front(), "the window is outside the span");
}

TEST(Measure, ACableLossLengthIsRefusedWhenNotAboveZero) {
  Settings settings;
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "cable_loss", .start = 0, .stop = 0, .length = 0};
  auto const why = rfbench::measure::check(settings, {"s11"});
  ASSERT_TRUE(why.has_value());
  EXPECT_EQ(*why, "measurement: length is not above 0");
}

TEST(Measure, TheTimeDomainFieldsAreChecked) {
  // The settings check's refusal for each time_domain field; a band-pass with the default fields is valid.
  Settings settings;
  auto const refuse = [&](rfbench::measure::TimeDomainSpec const &time_domain) {
    settings.time_domain = time_domain;
    return rfbench::measure::check(settings, {"s11"}).value_or("");
  };
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass"}), "");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bogus"}), "time_domain mode is not off, lowpass_impulse, lowpass_step or bandpass");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .window = "bogus"}),
            "time_domain window is not rect, hamming, hann or kaiser");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .kaiser_beta = -1}), "time_domain kaiser_beta is not a number of at least 0");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .points = 1}), "time_domain points is not within 2-10001");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .points = 10002}), "time_domain points is not within 2-10001");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .velocity_factor = 0}),
            "time_domain velocity_factor is not above 0 and at most 1");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .velocity_factor = 2}),
            "time_domain velocity_factor is not above 0 and at most 1");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = "bandpass", .dtf_threshold = std::numeric_limits<double>::quiet_NaN()}),
            "time_domain dtf_threshold is not a number");
  auto gated = rfbench::measure::TimeDomainSpec{.mode = "bandpass"};
  gated.gate = rfbench::measure::TimeGateSpec{.shape = "bogus"};
  EXPECT_EQ(refuse(gated), "time_domain gate shape is not rect, normal or wide");
  gated.gate = rfbench::measure::TimeGateSpec{.type = "bogus"};
  EXPECT_EQ(refuse(gated), "time_domain gate type is not bandpass or notch");
}

TEST(Measure, TwoFaultsAreListedByDistanceAndLevel) {
  // S11 = 0.5·e^(−j2ωτ1) + 0.25·e^(−j2ωτ2) with the round trips 2τ1 = 20 ns and 2τ2 = 60 ns, both between two points
  // of the transform's grid: the band-pass distance-to-fault lists the two impulses, highest level first, at their
  // reflection distance 2τ·c/2 and level 20·log10|Γ|, each refined by the parabola through its peak.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto first = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000);
  auto second = delay_line(delta_f, 2.0, 30e-9, 0.25, 2000);
  for(std::size_t k = 0; k < first.size(); ++k) {
    first[k] += second[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.dtf_threshold = -13;
  auto result = run_time_domain(spec, harmonic_frame(first, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const found = result->time_domain->faults.find("s11");
  ASSERT_TRUE(found != result->time_domain->faults.end());
  ASSERT_EQ(found->second.size(), 2U);
  EXPECT_GT(found->second[0].level_db, found->second[1].level_db);
  EXPECT_NEAR(found->second[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[1].distance, 60e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[0].level_db, 20.0 * std::log10(0.5), 0.05);
  EXPECT_NEAR(found->second[1].level_db, 20.0 * std::log10(0.25), 0.05);
}

TEST(Measure, ANanPointIsTreatedAsZeroAndWarned) {
  // A NaN point does not poison the transform: it is 0 after the window, the result warns, and no NaN reaches the
  // response.
  auto const delta_f = 1e7;
  auto values = delay_line(delta_f, 1.0, 25e-9, 1.0, 2000);
  values[1000] = {std::numeric_limits<float>::quiet_NaN(), 0.0F};
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(values, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  bool warned = false;
  for(auto const &warning : result->time_domain->warnings) {
    warned = warned || warning.find("NaN") != std::string::npos;
  }
  EXPECT_TRUE(warned);
  auto const &values_out = result->time_domain->values.at("s11");
  for(auto const value : values_out) {
    EXPECT_TRUE(std::isfinite(value));
  }
}

TEST(Measure, AnOverOneReflectionIsCarriedAsItIs) {
  // The LibreVNA's noise can put |S11| slightly above 1; the transform carries it, not clamps it: the impulse of
  // |S11| = 1.2 peaks at 1.2.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.2, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at("s11");
  auto const peak = *std::ranges::max_element(values);
  EXPECT_NEAR(peak, 1.2, 1e-2);
}

TEST(Measure, ABandpassGateKeepsOneReflectionAndANotchRemovesIt) {
  // S11 = e^(−j2ωτ1) + e^(−j2ωτ2) with the round trips 2τ1 = 20 ns and 2τ2 = 60 ns, both between two points of the
  // transform's grid: a band-pass gate on the first reflection leaves, back in frequency, the S of the first alone
  // away from the band edges, and a notch gate removes the first, leaving the second's magnitude. The gate's edges,
  // not the bins, decide what it keeps.
  auto const delta_f = 1e7;
  auto const first_reflection = delay_line(delta_f, 2.0, 10e-9, 1.0, 2000);  // the first reflection alone
  auto const second_reflection = delay_line(delta_f, 2.0, 30e-9, 1.0, 2000); // the second
  auto input = first_reflection;
  for(std::size_t k = 0; k < input.size(); ++k) {
    input[k] += second_reflection[k];
  }
  auto const kept = [&input, delta_f](bool notch) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "bandpass";
    spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = "wide", .type = notch ? "notch" : "bandpass"};
    Settings settings;
    settings.time_domain = spec;
    Processor processor{std::move(settings)};
    return processor.process(harmonic_frame(input, delta_f, "s11"), schema(), 1);
  };
  auto const bandpass_gated = kept(false);
  ASSERT_TRUE(bandpass_gated.has_value());
  auto const &bandpass_s = std::get<std::vector<std::complex<float>>>(bandpass_gated->frame->channels.front().data);
  // Away from the band edges (the middle of the span), the gated S is the first reflection alone.
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(bandpass_s[k].real(), first_reflection[k].real(), 0.01);
    EXPECT_NEAR(bandpass_s[k].imag(), first_reflection[k].imag(), 0.01);
  }
  auto const notch_gated = kept(true);
  ASSERT_TRUE(notch_gated.has_value());
  auto const &notch_s = std::get<std::vector<std::complex<float>>>(notch_gated->frame->channels.front().data);
  // The notch removed the first reflection: what is left is the second, |notch_s| ≈ |second_reflection| = 1.
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(std::abs(notch_s[k]), 1.0, 0.05);
  }
}

TEST(Measure, ALowpassStepOfAnOpenAndAShortHoldsAtTheReflectionForEveryWindow) {
  // The low-pass step of an open (+1) and a short (−1) whose round trip is 20.3 ns — between two points of the
  // transform's grid — holds the reflection for every window: within 5 % of ±1 from one point after the edge to the end
  // of the range, and near 0 before it. Reading only the last sample cannot fail for a wrong window or DC
  // extrapolation, so the whole trace is read.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    for(auto [rho, expected] : {std::pair{1.0, 1.0}, {-1.0, -1.0}}) {
      rfbench::measure::TimeDomainSpec spec;
      spec.mode = "lowpass_step";
      spec.window = window;
      auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 10.15e-9, rho, 2000), delta_f, "s11"));
      ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
      auto const &values = result->time_domain->values.at("s11");
      // The round trip 20.3 ns is output index 203 of the 0.1 ns grid; index 204 is one point past the edge.
      for(std::size_t index = 0; index <= 202; ++index) {
        EXPECT_NEAR(values[index], 0.0, 0.05) << window << " rho=" << rho << " index=" << index;
      }
      for(std::size_t index = 204; index < values.size(); ++index) {
        EXPECT_NEAR(values[index], expected, 0.05) << window << " rho=" << rho << " index=" << index;
      }
    }
  }
}

TEST(Measure, ALowpassImpulseBetweenTwoBinsReadsItsLevel) {
  // A low-pass impulse whose round trip 2.0125 ns falls between two points of the transform's grid reads its level
  // within 2 % for every window: the mirrored spectrum is zero-padded to four times its bins, as the band-pass is, so
  // the quadratic interpolation reads a between-bin peak. With two-times padding the low-pass read a half-bin
  // reflection up to 26 % low.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "lowpass_impulse";
    spec.window = window;
    spec.points = 10001;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 1.00625e-9, 1.0, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at("s11");
    auto const peak = *std::ranges::max_element(values);
    EXPECT_NEAR(peak, 1.0, 0.02) << window;
  }
}

TEST(Measure, ABandpassGateKeepsOneReflectionForEveryWindowAndShape) {
  // The gate acts on the unwindowed response, so a band-pass gate around one reflection leaves, back in frequency, the
  // S of that reflection alone for every window and every gate shape, within 0.2 dB over the middle 80 % of the band.
  // With the transform window left in the gated S, a Hann or Kaiser window distorted it down to −32 dB at the band
  // edges.
  auto const delta_f = 1e7;
  auto const first_reflection = delay_line(delta_f, 2.0, 10e-9, 1.0, 2000); // the round trip 20 ns, |S| = 1
  auto input = first_reflection;
  auto const second_reflection = delay_line(delta_f, 2.0, 30e-9, 1.0, 2000); // the round trip 60 ns
  for(std::size_t k = 0; k < input.size(); ++k) {
    input[k] += second_reflection[k];
  }
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    for(auto const *const shape : {"rect", "normal", "wide"}) {
      rfbench::measure::TimeDomainSpec spec;
      spec.mode = "bandpass";
      spec.window = window;
      spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = shape, .type = "bandpass"};
      auto result = run_time_domain(spec, harmonic_frame(input, delta_f, "s11"));
      ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
      ASSERT_TRUE(result->time_domain->gate.has_value()) << window << " " << shape; // the gate validated and applied
      auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
      for(std::size_t k = 200; k < 1800; ++k) {
        double const gated_db = 20.0 * std::log10(static_cast<double>(std::abs(gated_s[k])));
        double const alone_db = 20.0 * std::log10(static_cast<double>(std::abs(first_reflection[k])));
        EXPECT_NEAR(gated_db, alone_db, 0.2) << window << " " << shape << " k=" << k;
      }
    }
  }
}

TEST(Measure, ANormalGateKeepsAReflectionOneNsOffCentre) {
  // The `normal` gate shape is flat over its interval with Kaiser half-window edges beyond it, so a reflection 1 ns
  // off-centre inside a 4 ns gate loses under 0.1 dB; a full Kaiser bell attenuated it 6.3 dB.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = "normal", .type = "bandpass"};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 9.5e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 200; k < 1800; ++k) {
    EXPECT_GE(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), -0.1) << "k=" << k;
  }
}

TEST(Measure, ATimeDomainListsOneFaultPerReflectionForEveryWindow) {
  // The distance-to-fault list shows real reflections only — no window sidelobe of a stronger peak and nothing from the
  // wrapped t < 0 response. One reflection at the default -30 dB threshold lists one fault for every window.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "bandpass";
    spec.window = window;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 10.15e-9, 0.5, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const found = result->time_domain->faults.find("s11");
    ASSERT_TRUE(found != result->time_domain->faults.end()) << window;
    ASSERT_EQ(found->second.size(), 1U) << window;
    EXPECT_NEAR(found->second[0].distance, 20.3e-9 * speed_of_light / 2.0, 0.01) << window;
    EXPECT_NEAR(found->second[0].level_db, 20.0 * std::log10(0.5), 0.05) << window;
  }
}

TEST(Measure, ATimeDomainListsBothFaultsTwentyDbApart) {
  // Two reflections 20 dB apart and 1 m apart at the default threshold: both are listed (the second sits above the
  // first's sidelobe floor plus the 0.5 dB tolerance), highest level first.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto first = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000);       // the round trip 20 ns
  auto second = delay_line(delta_f, 2.0, 13.335e-9, 0.05, 2000); // the round trip 26.67 ns, 1 m further
  for(std::size_t k = 0; k < first.size(); ++k) {
    first[k] += second[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(first, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const found = result->time_domain->faults.find("s11");
  ASSERT_TRUE(found != result->time_domain->faults.end());
  ASSERT_EQ(found->second.size(), 2U);
  EXPECT_GT(found->second[0].level_db, found->second[1].level_db);
  EXPECT_NEAR(found->second[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[1].distance, 26.67e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[0].level_db, 20.0 * std::log10(0.5), 0.05);
  EXPECT_NEAR(found->second[1].level_db, 20.0 * std::log10(0.05), 0.15);
}

TEST(Measure, ATimeDomainMasksTheWrappedSideOfTheTZeroResponse) {
  // The band-pass impulse of a reflection at t ≈ 0 — a connector, the sim's stopband — rings across the band edges, and
  // its negative-time side wraps to the cells before 1/Δf. The skirt rule measures the distance across the grid's wrap,
  // so those wrapped sidelobes stay masked by the t ≈ 0 peak: the list holds the reflection and nothing from its wrap.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 0.025e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const found = result->time_domain->faults.find("s11");
  ASSERT_TRUE(found != result->time_domain->faults.end());
  ASSERT_EQ(found->second.size(), 1U);
  EXPECT_NEAR(found->second[0].distance, 0.05e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[0].level_db, 0.0, 0.05);
}

TEST(Measure, ATimeDomainListsTheTZeroReflectionItselfAndNoneOfItsWrap) {
  // A reflection at exactly t = 0 — an open at the port plane, |S| = 1 over the band — peaks at the transform's first
  // grid point. The candidate search admits it with the grid's wrap as its left neighbour, so the skirt rule masks the
  // lobe's sidelobes, positive side and wrapped, and the list holds the reflection alone for every window.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = "bandpass";
    spec.window = window;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 0.0, 1.0, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const found = result->time_domain->faults.find("s11");
    ASSERT_TRUE(found != result->time_domain->faults.end()) << window;
    ASSERT_EQ(found->second.size(), 1U) << window;
    EXPECT_NEAR(found->second[0].distance, 0.0, 0.01);
    EXPECT_NEAR(found->second[0].level_db, 0.0, 0.05);
  }
}

TEST(Measure, AGateAcrossZeroKeepsAReflectionAtZeroWhole) {
  // The gate may start below 0, down to -1/(2 Δf), and the bins past the middle of the transform map to negative time,
  // so a gate from -1 ns to +1 ns keeps a reflection at t = 0 whole.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = -1e-9, .stop = 1e-9, .shape = "rect", .type = "bandpass"};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 0.0, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  ASSERT_TRUE(result->time_domain->gate.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 200; k < 1800; ++k) {
    EXPECT_NEAR(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), 0.0, 0.3) << "k=" << k;
  }
}

TEST(Measure, ATimeDomainMasksTheWrappedSkirtWhenTheSearchStartsPastTheTZeroLobe) {
  // The skirt rule masks a candidate against every stronger local maximum of the grid, in range or not: with the search
  // starting at 1 ns the t≈0 lobe's own peak — the grid's first point — is out of range, yet its wrapped skirt, the
  // cells before 1/Δf, stays masked by it.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto values = delay_line(delta_f, 1.0, 0.0, 1.0, 2000);  // a full reflection at t = 0, the port plane
  auto fault = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000); // a 0.5 reflection at the 20 ns round trip
  for(std::size_t k = 0; k < values.size(); ++k) {
    values[k] += fault[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.start = 1e-9;
  auto result = run_time_domain(spec, harmonic_frame(values, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  auto const found = result->time_domain->faults.find("s11");
  ASSERT_TRUE(found != result->time_domain->faults.end());
  ASSERT_EQ(found->second.size(), 1U);
  EXPECT_NEAR(found->second[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found->second[0].level_db, 20.0 * std::log10(0.5), 0.05);
}

TEST(Measure, ATaperedGateWithANegativeStartKeepsTheNegativeTimeRepresentative) {
  // A gate that starts below 0 keeps the bins past the middle of the grid at their negative times, and the weight is
  // the max of both windows: a wide gate's taper reaches past the middle with a small non-zero positive-time weight,
  // and that weight alone would lose the negative-time representative inside the gate. A reflection at the 52 ns round
  // trip — its negative-time representative −48 ns sits inside the wide gate [−49, +2] ns — comes back whole.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = "bandpass";
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = -49e-9, .stop = 2e-9, .shape = "wide", .type = "bandpass"};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 26e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  ASSERT_TRUE(result->time_domain->gate.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), 0.0, 0.3) << "k=" << k;
  }
}

TEST(Measure, ALimitLineInMagReOrImComparesThatPartOfTheValue) {
  // The points 0.5 + 0.25j against an upper line at 1: the margin is what each format leaves below it.
  for(auto const &[format, margin] : {std::pair{rfbench::measure::SFormat::mag, 1.0 - std::sqrt(0.3125)},
                                      std::pair{rfbench::measure::SFormat::re, 0.5}, std::pair{rfbench::measure::SFormat::im, 0.75}}) {
    Settings settings = with_limits({limit_line("L1", {{0, 1}, {2, 1}}, "")});
    settings.limits[0].format = format;
    Processor processor{std::move(settings)};
    auto const result = processor.process(complex_frame({{0.5F, 0.25F}, {0.5F, 0.25F}, {0.5F, 0.25F}}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    auto const *const line = only_line(*result);
    ASSERT_TRUE(line != nullptr && line->worst_margin.has_value());
    EXPECT_NEAR(*line->worst_margin, margin, 1e-6) << static_cast<int>(format);
  }
}

TEST(Measure, ARelativeLineFollowsAMarkerOnAComplexChannelByItsMagnitudeInDb) {
  // The marker sits on the peak |Γ| = 0.5 (−6.02 dB); the line 3 dB above it passes by 3 dB.
  Settings settings = with_limits({[](rfbench::measure::LimitSpec line) {
    line.relative = true;
    line.unit = "dB";
    line.reference = "m1";
    return line;
  }(limit_line("L1", {{-1, 3}, {1, 3}}))});
  settings.markers = {marker("m1", MarkerKind::peak)};
  Processor processor{std::move(settings)};
  auto const result = processor.process(complex_frame({{0.1F, 0}, {0, 0.5F}, {0.1F, 0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr && line->worst_margin.has_value()) << (line != nullptr ? line->reason : "");
  EXPECT_NEAR(*line->worst_margin, 3.0, 1e-3);
  EXPECT_DOUBLE_EQ(line->worst_x, 1.0);
}

TEST(Measure, APhaseLimitLineFailsWhereThePhaseIsAboveIt) {
  // The phases 0°, 90° and 180° against the upper 45° line: the 90° and 180° points fail, the worst margin is
  // −135° at x 2, and the result's unit is the format's, °.
  auto const input = complex_frame({{1, 0}, {0, 1}, {-1, 0}});
  Settings settings = with_limits({limit_line("L1", {{0, 45}, {2, 45}}, "°")});
  settings.limits[0].format = rfbench::measure::SFormat::phase;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -135.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 2.0);
  EXPECT_EQ(line->unit, "°");
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 1.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 2.0);
  EXPECT_FALSE(result->limits->passed);
}

TEST(Measure, AFormatOnARealChannelIsSkippedWithAReason) {
  // The phase format needs a complex channel: the line on the −40 dBm trace skips with its reason and no verdict.
  Settings settings = with_limits({limit_line("L1", {{0, 45}, {2, 45}}, "°")});
  settings.limits[0].format = rfbench::measure::SFormat::phase;
  Processor processor{std::move(settings)};
  auto const result = processor.process(frame({-40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "the format needs a complex channel");
  EXPECT_TRUE(result->limits->passed);
}

TEST(Measure, ADelayLimitLineComparesTheGroupDelay) {
  // The phase runs −360·x·1 ns per x step of the frame's 0…4 grid, so every point's delay is 1 ns: the upper 0.5 ns
  // line fails everywhere with the worst margin −0.5 ns in s, the lower 0.5 ns one passes.
  std::vector<std::complex<float>> values;
  for(auto index = 0U; index < 5U; ++index) {
    double const phase = (-360.0 * static_cast<double>(index) * 1e-9) * std::numbers::pi / 180.0;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  auto const input = complex_frame(values);
  Settings settings = with_limits({limit_line("L1", {{0, 0.5e-9}, {4, 0.5e-9}}, "s")});
  settings.limits[0].format = rfbench::measure::SFormat::delay;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_NEAR(*line->worst_margin, -0.5e-9, 1e-13);
  EXPECT_EQ(line->unit, "s");
  Settings lower = with_limits({limit_line("L1", {{0, 0.5e-9}, {4, 0.5e-9}}, "s")});
  lower.limits[0].format = rfbench::measure::SFormat::delay;
  lower.limits[0].kind = rfbench::measure::LimitKind::lower;
  Processor passing{std::move(lower)};
  auto const below = passing.process(complex_frame(std::move(values), 2), schema(), 1);
  ASSERT_TRUE(below.has_value());
  auto const *const second = only_line(*below);
  ASSERT_TRUE(second != nullptr);
  EXPECT_TRUE(second->passed);
}

TEST(Measure, ARippleBandMeasuresThePeakToPeakAndFailsAboveItsMax) {
  // The log mags of |Γ| 1, 0.1 and 0.5 are 0, −20 and −6.02 dB: the band 0…1 measures 20 dB and fails its 19, the
  // band 0…2 measures the same 20 and passes its 21, and a band beyond the trace holds no points.
  auto const input = complex_frame({{1, 0}, {0.1F, 0}, {0.5F, 0}});
  Settings settings;
  settings.ripple = {rfbench::measure::RippleTableSpec{
      .id = "R1", .name = "test", .trace_no = 1, .format = rfbench::measure::SFormat::logmag, .bands = {{0, 1, 19}, {0, 2, 21}, {5, 6, 0}}}};
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->ripple.has_value());
  EXPECT_FALSE(result->ripple->passed);
  ASSERT_EQ(result->ripple->tables.size(), 1U);
  auto const &table = result->ripple->tables[0];
  EXPECT_EQ(table.id, "R1");
  EXPECT_EQ(table.name, "test");
  EXPECT_TRUE(table.evaluated);
  EXPECT_FALSE(table.passed);
  EXPECT_EQ(table.unit, "dB");
  ASSERT_EQ(table.bands.size(), 3U);
  ASSERT_TRUE(table.bands[0].measured.has_value());
  EXPECT_NEAR(table.bands[0].measured.value(), 20.0, 1e-4);
  EXPECT_FALSE(table.bands[0].passed);
  ASSERT_TRUE(table.bands[1].measured.has_value());
  EXPECT_NEAR(table.bands[1].measured.value(), 20.0, 1e-4);
  EXPECT_TRUE(table.bands[1].passed);
  EXPECT_FALSE(table.bands[2].measured.has_value());
  EXPECT_EQ(table.bands[2].reason, "the band holds no points");
}

TEST(Measure, TheGroupDelayOfAQuadraticPhaseIsItsDelayForEveryAperture) {
  // The phase runs −360·c·f², so the delay at each point is 2·c·f; the slope over the ±N points or the Hz span
  // around a point reaches it at every interior point — a window of N points instead of ±N would not.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  constexpr double curvature = 1e-17;
  for(auto index : std::views::iota(0U, 201U)) {
    double const frequency = 1.5e9 + (static_cast<double>(index) * 4e6);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * curvature * frequency * frequency;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const curved{.id = "s21", .unit = "", .data = values};
  for(rfbench::measure::DelayAperture const aperture : {rfbench::measure::DelayAperture{.value = 2}, rfbench::measure::DelayAperture{.value = 10},
                                                        rfbench::measure::DelayAperture{.value = 4e7, .hz = true}}) {
    auto const delays = rfbench::measure::group_delay(curved, freqs, aperture);
    ASSERT_EQ(delays.size(), 201U);
    std::size_t const margin = aperture.hz ? 5U : static_cast<std::size_t>(aperture.value);
    for(auto index : std::views::iota(margin, 201U - margin)) {
      EXPECT_NEAR(delays[static_cast<std::size_t>(index)], 2.0 * curvature * freqs[static_cast<std::size_t>(index)], 1e-11) << "point " << index;
    }
  }
}

TEST(Measure, ANonFinitePointIsNaNAtItselfAndTheDelayStaysFiniteAfterIt) {
  // The 1 ns delay line with a NaN at point 3: the unwrapped phase is NaN at that point only and continues from
  // the last finite one. The delay reads the window's two ends, so only the windows that end at point 3 give NaN;
  // the delay after the point stays the line's 1 ns.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 7U)) {
    double const frequency = static_cast<double>(index) * 1e6;
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  values[3] = std::complex<float>{std::numeric_limits<float>::quiet_NaN(), 0};
  device::Channel const channel{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(channel, freqs, rfbench::measure::DelayAperture{.value = 2});
  ASSERT_EQ(delays.size(), 7U);
  for(auto const index : {0U, 2U, 3U, 4U, 6U}) {
    EXPECT_NEAR(delays[index], 1e-9, 1e-13) << index;
  }
  for(auto const index : {1U, 5U}) {
    EXPECT_TRUE(std::isnan(delays[index])) << index; // the window ends at the NaN point
  }
}

TEST(Measure, AHertzApertureNarrowerThanOnePointStepIsClampedToOnePoint) {
  // The 1 ns delay line with a 1 MHz point step and a 100 kHz aperture: the window would hold a single point, so
  // group_delay clamps it to ±1 point and every delay stays the line's 1 ns instead of NaN everywhere.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 5U)) {
    double const frequency = static_cast<double>(index) * 1e6;
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(line, freqs, rfbench::measure::DelayAperture{.value = 1e5, .hz = true});
  ASSERT_EQ(delays.size(), 5U);
  for(auto const delay : delays) {
    EXPECT_NEAR(delay, 1e-9, 1e-13);
  }
}

TEST(Measure, TheDelayOfADelayLineHoldsAcrossThePhaseWrap) {
  // The line's phase steps 90° per point and crosses ±180° ten times within the span: the unwrapped phase carries
  // the 25 ns delay through every crossing, where the wrapped phase would give a wrong slope.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 101U)) {
    double const frequency = 1e9 + (static_cast<double>(index) * 1e7);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 25e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(line, freqs, rfbench::measure::DelayAperture{.value = 2});
  ASSERT_EQ(delays.size(), 101U);
  for(auto const delay : delays) {
    EXPECT_NEAR(delay, 25e-9, 1e-11);
  }
}

TEST(Measure, AnUnwrappedPhaseLimitLineComparesTheUnwrappedPhase) {
  // The phase runs −90° per x step, so the unwrapped phase reaches −360°: the upper −100° line fails at the two
  // points above it and passes at the three below it — the wrapped phase would fail all five.
  std::vector<std::complex<float>> values;
  for(auto index = 0U; index < 5U; ++index) {
    double const phase = (-90.0 * static_cast<double>(index)) * std::numbers::pi / 180.0;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  auto const input = complex_frame(values);
  Settings settings = with_limits({limit_line("L1", {{0, -100}, {4, -100}}, "°")});
  settings.limits[0].format = rfbench::measure::SFormat::unwrap;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated);
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_DOUBLE_EQ(*line->worst_margin, -100.0);
  EXPECT_DOUBLE_EQ(line->worst_x, 0.0);
  EXPECT_EQ(line->unit, "°");
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 0.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 1.0);
}

TEST(Measure, AnSwrPointAtOrAboveOneFailsAnUpperLine) {
  // |Γ| = 1.2 is SWR +∞, a level that takes part: the upper 3 line fails at that point with a −inf margin and the
  // failing range holds it; the |Γ| = 0.5 point at SWR 3 passes.
  auto const input = complex_frame({{1.2F, 0}, {0.5F, 0}});
  Settings settings = with_limits({limit_line("L1", {{0, 3}, {1, 3}}, "")});
  settings.limits[0].format = rfbench::measure::SFormat::swr;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated); // the +∞ point takes part; the line holds a trace point
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_TRUE(std::isinf(line->worst_margin.value()) && line->worst_margin.value() < 0);
  EXPECT_DOUBLE_EQ(line->worst_x, 0.0);
  EXPECT_EQ(line->unit, "");
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 0.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 0.0);
  EXPECT_FALSE(result->limits->passed);
}

TEST(Measure, ARippleBandHoldingSwrAtOrAboveOneMeasuresInfinity) {
  // Every point at |Γ| ≥ 1: the band measures an infinite ripple and fails it — it does not hold no point.
  auto const input = complex_frame({{1.0F, 0}, {1.2F, 0}});
  Settings settings;
  settings.ripple = {
      rfbench::measure::RippleTableSpec{.id = "R1", .name = "", .trace_no = 1, .format = rfbench::measure::SFormat::swr, .bands = {{0, 1, 0.5}}}};
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->ripple.has_value());
  EXPECT_FALSE(result->ripple->passed);
  ASSERT_EQ(result->ripple->tables.size(), 1U);
  auto const &table = result->ripple->tables[0];
  EXPECT_TRUE(table.evaluated);
  EXPECT_FALSE(table.passed);
  EXPECT_EQ(table.unit, "");
  ASSERT_EQ(table.bands.size(), 1U);
  ASSERT_TRUE(table.bands[0].measured.has_value());
  EXPECT_TRUE(std::isinf(table.bands[0].measured.value()) && table.bands[0].measured.value() > 0);
  EXPECT_FALSE(table.bands[0].passed);
  EXPECT_EQ(table.bands[0].reason, "");
}

TEST(Measure, TheVnaSettingsAreChecked) {
  std::vector<device::Id> const channels{"s21"};
  Settings const base; // the default settings: smoothing 0, the ±2-point aperture, no ripple
  EXPECT_FALSE(rfbench::measure::check(base, channels).has_value());
  Settings smoothing = base;
  smoothing.smoothing = 101;
  EXPECT_EQ(rfbench::measure::check(smoothing, channels).value_or(""), "smoothing is not within 0-100");
  smoothing.smoothing = -1;
  EXPECT_EQ(rfbench::measure::check(smoothing, channels).value_or(""), "smoothing is not within 0-100");
  smoothing.smoothing = 5;
  EXPECT_FALSE(rfbench::measure::check(smoothing, channels).has_value());
  std::optional<std::pair<double, double>> const window = std::pair{1.5e9, 3.5e9};
  std::optional<std::pair<double, double>> const wide = std::pair{1.0e9, 5.0e9};
  Settings aperture = base;
  aperture.delay_aperture.value = 0;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not above 0");
  // The Hz aperture is refused wider than the device's last frame's span, when that frame is known.
  aperture.delay_aperture.value = 4e9;
  aperture.delay_aperture.hz = true;
  EXPECT_FALSE(rfbench::measure::check(aperture, channels).has_value()); // no frame: no span to check against
  EXPECT_EQ(rfbench::measure::check(aperture, channels, window).value_or(""), "delay aperture is wider than the span");
  EXPECT_FALSE(rfbench::measure::check(aperture, channels, wide).has_value()); // 4 GHz fits the 4 GHz span
  // A point aperture counts whole points either side of each point.
  aperture.delay_aperture.hz = false;
  aperture.delay_aperture.value = 2.5;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not an integer of at least 1");
  aperture.delay_aperture.value = 0.5;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not an integer of at least 1");
  // The ripple tables' rules.
  auto table = [](std::string id) {
    return rfbench::measure::RippleTableSpec{
        .id = std::move(id), .name = "", .trace_no = 1, .format = rfbench::measure::SFormat::logmag, .bands = {{1.6e9, 1.7e9, 0.5}}};
  };
  Settings ripple = base;
  ripple.ripple = {table("")};
  EXPECT_EQ(rfbench::measure::check(ripple, channels).value_or(""), "a ripple id is empty or used twice");
  ripple.ripple = {table("R1"), table("R1")};
  EXPECT_EQ(rfbench::measure::check(ripple, channels).value_or(""), "a ripple id is empty or used twice");
  Settings many = base;
  for(auto index : std::views::iota(0, 9)) {
    many.ripple.push_back(table("R" + std::to_string(index)));
  }
  EXPECT_EQ(rfbench::measure::check(many, channels).value_or(""), "more than 8 ripple tables");
  Settings no_bands = base;
  no_bands.ripple = {rfbench::measure::RippleTableSpec{.id = "R1", .name = "", .bands = {}}};
  EXPECT_EQ(rfbench::measure::check(no_bands, channels).value_or(""), "ripple R1: a table needs at least one band");
  Settings band = base;
  band.ripple = {table("R1")};
  band.ripple[0].bands[0].f2 = 1.5e9;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: a band needs f1 below f2");
  band.ripple[0].bands[0].f2 = 1.7e9;
  band.ripple[0].bands[0].max = -1;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: the max ripple is not a number of at least 0");
  band.ripple[0].bands[0].max = 0.5;
  band.ripple[0].trace_no = 7;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: trace_no is not within 1-6");
  band.ripple[0].trace_no = 1;
  band.ripple[0].bands[0] = {.f1 = 9e9, .f2 = 1e10, .max = 0.5};
  EXPECT_FALSE(rfbench::measure::check(band, channels).has_value()); // no frame: no span to check against
  EXPECT_EQ(rfbench::measure::check(band, channels, window).value_or(""), "ripple R1: band 1 is outside the span");
  band.ripple[0].bands[0] = {.f1 = 3.4e9, .f2 = 3.6e9, .max = 0.5};
  EXPECT_FALSE(rfbench::measure::check(band, channels, window).has_value()); // a band touching the edge is in it
  // A smoothing, a ripple table or a non-default aperture alone asks layer 2 for work.
  Settings only_smoothing = base;
  only_smoothing.smoothing = 5;
  EXPECT_TRUE(rfbench::measure::active(only_smoothing));
  Settings only_ripple = base;
  only_ripple.ripple = {table("R1")};
  EXPECT_TRUE(rfbench::measure::active(only_ripple));
  Settings only_aperture = base;
  only_aperture.delay_aperture.value = 10;
  EXPECT_TRUE(rfbench::measure::active(only_aperture));
  EXPECT_FALSE(rfbench::measure::active(base));
}

using rfbench::measure::TransducerKind;
using rfbench::measure::TransducerSpec;

// A frame of one real channel at the given x values.
std::shared_ptr<Frame const> points_frame(std::vector<double> freqs, std::vector<float> values, std::string unit = "dBm", std::string x_unit = "Hz",
                                          std::uint64_t sequence = 1) {
  auto out = std::make_shared<Frame>(*frame(std::move(values), std::move(unit), sequence));
  out->x = device::Axis{.points = std::move(freqs), .unit = std::move(x_unit)};
  return out;
}

TransducerSpec factor(std::string name, TransducerKind kind, std::vector<rfbench::measure::TransducerPoint> points) {
  return TransducerSpec{.name = std::move(name), .enabled = true, .kind = kind, .points = std::move(points)};
}

// Two losses on different grids and a gain: cable at 100/1k/10k is 1/2/3 dB (log midpoint), pad 2/4/6 dB, preamp 10 dB.
std::vector<TransducerSpec> three_factors() {
  return {factor("cable", TransducerKind::loss, {{100, 1}, {10000, 3}}), factor("pad", TransducerKind::loss, {{10, 0}, {1000, 4}, {100000, 8}}),
          factor("preamp", TransducerKind::gain, {{100, 10}, {10000, 10}})};
}

std::vector<float> corrected_values(std::shared_ptr<Frame const> const &input, std::vector<TransducerSpec> const &chain) {
  auto const out = rfbench::measure::apply_transducers(input, schema(), chain);
  return std::get<std::vector<float>>(out.frame->channels.front().data);
}

TEST(Transducers, ChainedFactorsInterpolateInDbOverLogFrequencyWithValuesAtTheEdgesOnly) {
  auto const input = points_frame({99, 100, 1000, 10000, 20000}, {0, 0, 0, 0, 0});
  auto const out = rfbench::measure::apply_transducers(input, schema(), three_factors());
  auto const &values = std::get<std::vector<float>>(out.frame->channels.front().data);
  EXPECT_TRUE(std::isnan(values[0]));
  EXPECT_NEAR(values[1], 1 + 2 - 10, 1e-5);
  EXPECT_NEAR(values[2], 2 + 4 - 10, 1e-5);
  EXPECT_NEAR(values[3], 3 + 6 - 10, 1e-5);
  EXPECT_TRUE(std::isnan(values[4]));
  EXPECT_EQ(out.frame->channels.front().unit, "dBm");
  ASSERT_EQ(out.warnings.size(), 1U);
  EXPECT_EQ(out.warnings[0], "points outside the transducer tables have no value");
  ASSERT_EQ(out.frame->provenance.size(), 1U);
  EXPECT_EQ(std::get<std::string>(out.frame->provenance[0].second), "cable (loss), pad (loss), preamp (gain)");
}

TEST(Transducers, ADisabledChainLeavesTheFrame) {
  auto chain = three_factors();
  for(auto &one : chain) {
    one.enabled = false;
  }
  auto const input = points_frame({1000}, {0});
  EXPECT_EQ(rfbench::measure::apply_transducers(input, schema(), chain).frame, input);
}

TEST(Transducers, AnAntennaFactorTurnsDbmAndDbvIntoFieldStrength) {
  auto const antenna = std::vector{factor("horn", TransducerKind::antenna, {{100, 10}, {10000, 20}})};
  // -50 dBm is 56.99 dBµV across 50 ohm; the factor at 1 kHz is 15 dB/m.
  auto const out = rfbench::measure::apply_transducers(points_frame({1000}, {-50}), schema(), antenna);
  EXPECT_EQ(out.frame->channels.front().unit, "dBµV/m");
  EXPECT_NEAR(corrected_values(points_frame({1000}, {-50}), antenna)[0], 71.99, 1e-4);
  EXPECT_NEAR(corrected_values(points_frame({1000}, {-60}, "dBV"), antenna)[0], 75, 1e-4);
  EXPECT_NEAR(corrected_values(points_frame({1000}, {40}, "dBµV"), antenna)[0], 55, 1e-4);
  EXPECT_NEAR(corrected_values(points_frame({1000}, {0.001F}, "V"), antenna)[0], 75, 1e-4);
  auto const full_scale = rfbench::measure::apply_transducers(points_frame({1000}, {-20}, "dBFS"), schema(), antenna);
  EXPECT_TRUE(std::isnan(std::get<std::vector<float>>(full_scale.frame->channels.front().data)[0]));
  ASSERT_EQ(full_scale.warnings.size(), 1U);
  EXPECT_EQ(full_scale.warnings[0], "the transducers do not apply to the unit dBFS");
}

TEST(Transducers, AZeroSpanTraceTakesTheFactorAtTheCenterFrequency) {
  auto tags = schema();
  device::Parameter centre;
  centre.id = "center";
  centre.tag = "spectrum.center";
  tags.parameters.push_back(centre);
  auto input = std::make_shared<Frame>(*points_frame({0, 1, 2}, {-10, -20, -30}, "dBm", "s"));
  input->provenance = {{"center", 1000.0}};
  auto const out = rfbench::measure::apply_transducers(input, tags, three_factors());
  auto const &values = std::get<std::vector<float>>(out.frame->channels.front().data);
  EXPECT_NEAR(values[0], -14, 1e-5);
  EXPECT_NEAR(values[2], -34, 1e-5);
  auto const without = rfbench::measure::apply_transducers(points_frame({0}, {-10}, "dBm", "s"), tags, three_factors());
  EXPECT_TRUE(std::isnan(std::get<std::vector<float>>(without.frame->channels.front().data)[0]));
  EXPECT_EQ(without.warnings.at(0), "no center frequency in the provenance");
}

TEST(Transducers, MarkersSkipPointsWithoutAValueAndAPeakBesideAGapIsStillFound) {
  Settings settings;
  settings.transducers = three_factors();
  settings.markers = {marker("M1", MarkerKind::peak), marker("M2", MarkerKind::min), marker("M3", MarkerKind::x)};
  settings.markers[2].x = 20000;
  Processor processor{settings};
  // The trace rises up to the table's end, where the gap starts: 100, 1000, 10000, then nothing.
  auto const result = processor.process(points_frame({100, 1000, 10000, 20000}, {0, 0, 10, 50}), schema(), 1, nullptr);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_DOUBLE_EQ(result->markers[0].x, 10000);
  EXPECT_NEAR(result->markers[0].y.value(), 9, 1e-5);
  EXPECT_TRUE(result->markers[1].found);
  EXPECT_DOUBLE_EQ(result->markers[1].x, 100);
  EXPECT_FALSE(result->markers[2].found);
  EXPECT_EQ(result->markers[2].warnings.at(0), "the trace has no value here");
}

TEST(Transducers, ALineOverAGapGivesNoPassAndAFailureStaysAFailure) {
  Settings settings;
  settings.transducers = three_factors();
  settings.limits = {{.id = "L1", .name = "", .unit = "dBm", .channel = "", .reference = "", .points = {{.x = 100, .y = 0}, {.x = 20000, .y = 0}}}};
  Processor processor{settings};
  auto const quiet = processor.process(points_frame({100, 1000, 20000}, {0, 0, 0}), schema(), 1, nullptr);
  ASSERT_TRUE(quiet.has_value());
  EXPECT_FALSE(quiet->limits->lines[0].evaluated);
  EXPECT_EQ(quiet->limits->lines[0].reason, "the trace has no value at points of the line");
  auto const loud = processor.process(points_frame({100, 1000, 20000}, {20, 0, 0}), schema(), 1, nullptr);
  EXPECT_TRUE(loud->limits->lines[0].evaluated);
  EXPECT_FALSE(loud->limits->passed);
}

TEST(Transducers, AChangedChainRestartsAHoldAndAFactorThatIsOffDoesNot) {
  Settings settings = mode(TraceMode::max_hold);
  settings.transducers = {three_factors()[0]};
  Processor processor{settings};
  auto const input = [](std::uint64_t sequence) { return points_frame({100, 1000}, {0, 0}, "dBm", "Hz", sequence); };
  (void)processor.process(input(1), schema(), 1, nullptr);
  settings.transducers.push_back(three_factors()[1]);
  settings.transducers.back().enabled = false;
  processor.configure(settings);
  EXPECT_EQ(processor.process(input(2), schema(), 1, nullptr)->traces[0].count, 2U);
  settings.transducers[0].points = {{100, 0}, {10000, 0}};
  processor.configure(settings);
  auto const after = processor.process(input(3), schema(), 1, nullptr);
  EXPECT_EQ(after->traces[0].count, 1U);
  EXPECT_NEAR(values_of(*after)[1], 0, 1e-5); // not the 2 dB held from the old chain
}

TEST(Transducers, APowerMeasurementIsRefusedForAFieldStrength) {
  Settings settings;
  settings.transducers = {factor("horn", TransducerKind::antenna, {{1, 10}, {10000, 10}})};
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "channel_power", .start = 100, .stop = 1000};
  Processor processor{settings};
  auto const result = processor.process(points_frame({100, 1000}, {0, 0}), schema(), 1, nullptr);
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings.at(0), "a power in 50 ohm is not defined for a field strength in dBµV/m");
  settings.transducers[0].kind = TransducerKind::loss;
  settings.transducers[0].points = {{100, 0}, {500, 0}};
  processor.configure(settings);
  auto const gap = processor.process(points_frame({100, 1000}, {0, 0}), schema(), 1, nullptr);
  EXPECT_EQ(gap->measurement->warnings.at(0), "the trace has points without a value");
}

TEST(Transducers, ChainsThatBreakARuleAreRefused) {
  Settings settings;
  auto const refusal = [&settings](std::vector<TransducerSpec> chain) {
    settings.transducers = std::move(chain);
    return rfbench::measure::check(settings, {"trace[1]"}, std::nullopt).value_or("");
  };
  auto const good = three_factors()[0];
  EXPECT_EQ(refusal({good}), "");
  EXPECT_EQ(refusal({good, good}), "a transducer name is empty or used twice");
  EXPECT_EQ(refusal({factor("a", TransducerKind::loss, {{100, 0}})}), "transducer a: a factor holds 2-1024 points");
  EXPECT_EQ(refusal({factor("a", TransducerKind::loss, {{100, 0}, {100, 1}})}),
            "transducer a: the points are not ascending frequencies above 0 with a number each");
  EXPECT_EQ(refusal({factor("a", TransducerKind::antenna, {{1, 0}, {2, 0}}), factor("b", TransducerKind::antenna, {{1, 0}, {2, 0}})}),
            "more than one antenna factor is enabled");
  EXPECT_EQ(refusal(std::vector<TransducerSpec>(9, good)), "more than 8 transducer factors");
}

// A frame of points at frequencies with an RBW, as the measurements need.
std::shared_ptr<Frame const> measured_frame(std::vector<double> freqs, std::vector<float> values) {
  auto out = std::make_shared<Frame>(*points_frame(std::move(freqs), std::move(values)));
  out->provenance = {{"rbw", 1.0}};
  return out;
}

// A 0 dB loss from 100 Hz to 1 kHz: every point above has no value.
std::vector<TransducerSpec> ends_at_1khz() { return {factor("cable", TransducerKind::loss, {{100, 0}, {1000, 0}})}; }

TEST(Transducers, APointAt0HzHasNoValueAndTheRestAreCorrected) {
  auto const values = corrected_values(points_frame({0, 100, 1000}, {0, 0, 0}), {three_factors()[0]});
  EXPECT_TRUE(std::isnan(values[0]));
  EXPECT_NEAR(values[1], 1, 1e-5);
  EXPECT_NEAR(values[2], 2, 1e-5);
}

TEST(Transducers, AnotherAxisTakesItsOwnSum) {
  Settings settings;
  settings.transducers = {three_factors()[0]};
  Processor processor{settings};
  auto const first = processor.process(points_frame({100, 1000}, {0, 0}), schema(), 1, nullptr);
  auto const second = processor.process(points_frame({1000, 10000}, {0, 0}), schema(), 1, nullptr);
  EXPECT_NEAR(values_of(*first)[0], 1, 1e-5);
  EXPECT_NEAR(values_of(*second)[0], 2, 1e-5);
}

TEST(Transducers, RenamingAFactorKeepsAHold) {
  Settings settings = mode(TraceMode::max_hold);
  settings.transducers = {three_factors()[0]};
  Processor processor{settings};
  (void)processor.process(points_frame({100, 1000}, {0, 0}, "dBm", "Hz", 1), schema(), 1, nullptr);
  settings.transducers[0].name = "renamed";
  processor.configure(settings);
  auto const after = processor.process(points_frame({100, 1000}, {0, 0}, "dBm", "Hz", 2), schema(), 1, nullptr);
  EXPECT_EQ(after->traces[0].count, 2U);
}

TEST(Transducers, AViewFrozenBeforeTheChainKeepsItsUnitAndTheMathAgainstItIsRefused) {
  Settings settings;
  settings.traces[1].mode = TraceMode::clear_write;
  Processor processor{settings};
  auto const input = points_frame({100, 1000}, {-50, -50});
  Memory memory;
  (void)processor.process(input, schema(), 1, &memory);
  memory.slots[0] = Memory::Slot{.frame = processor.last_processed()};
  settings.traces[1].mode = TraceMode::view;
  processor.configure(settings);
  (void)processor.process(input, schema(), 1, &memory);
  settings.transducers = {factor("horn", TransducerKind::antenna, {{1, 10}, {10000, 10}})};
  for(std::string const math : {"T2", "+T2"}) {
    settings.traces[0].math = math;
    processor.configure(settings);
    auto const result = processor.process(input, schema(), 1, &memory);
    EXPECT_EQ(result->frame->channels[0].unit, "dBµV/m");
    EXPECT_EQ(result->frame->channels[1].unit, "dBm");
    EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -50, 1e-5);
    EXPECT_EQ(result->traces[0].math_reason, "the units of the two traces differ") << math;
    EXPECT_NEAR(values_of(*result)[0], 66.99, 1e-4);
  }
  settings.traces[0].math = "MEM1";
  settings.traces[1].mode = TraceMode::blank;
  processor.configure(settings);
  auto const stored = processor.process(input, schema(), 1, &memory);
  EXPECT_EQ(stored->traces[0].math_reason, "the units of the two traces differ");
}

TEST(Transducers, ARippleBandOverAGapGivesNoPassAndAFailureStaysAFailure) {
  Settings settings;
  settings.transducers = ends_at_1khz();
  settings.ripple = {rfbench::measure::RippleTableSpec{.id = "R1", .name = "", .bands = {{.f1 = 100, .f2 = 2000, .max = 1}}}};
  Processor processor{settings};
  auto const quiet = processor.process(points_frame({100, 1000, 2000}, {0, 0, 0}), schema(), 1, nullptr);
  EXPECT_FALSE(quiet->ripple->tables[0].evaluated);
  EXPECT_EQ(quiet->ripple->tables[0].reason, "the trace has no value at points of the table");
  auto const loud = processor.process(points_frame({100, 1000, 2000}, {0, 5, 0}), schema(), 1, nullptr);
  EXPECT_TRUE(loud->ripple->tables[0].evaluated);
  EXPECT_FALSE(loud->ripple->passed);
}

TEST(Transducers, AGapEndsAPeaksSideLikeTheEndOfTheTrace) {
  Settings settings;
  settings.transducers = ends_at_1khz();
  settings.markers = {marker("M1", MarkerKind::peak), marker("M2", MarkerKind::next_peak)};
  settings.markers[1].of = "M1";
  settings.measurement = rfbench::measure::MeasurementSpec{.id = "peak_table"};
  Processor processor{settings};
  auto const result = processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr);
  EXPECT_FALSE(result->markers[1].found);
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_EQ(result->measurement->peaks.size(), 1U);
  EXPECT_EQ(result->measurement->warnings.at(0), "points without a value are skipped");
}

TEST(Transducers, AMeasurementIsRefusedOnlyForAGapItReads) {
  Settings settings;
  settings.transducers = ends_at_1khz();
  auto const run = [&settings](rfbench::measure::MeasurementSpec spec) {
    settings.measurement = std::move(spec);
    Processor processor{settings};
    auto const result = processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr);
    return result->measurement.value();
  };
  std::string const refused = "the trace has points without a value";
  EXPECT_TRUE(run({.id = "channel_power", .start = 100, .stop = 400}).value.has_value());
  EXPECT_EQ(run({.id = "channel_power", .start = 100, .stop = 2000}).warnings.at(0), refused);
  EXPECT_TRUE(run({.id = "aclr", .start = 200, .stop = 300, .adjacent = {{.offset = 100, .bandwidth = 100}}}).value.has_value());
  EXPECT_EQ(run({.id = "aclr", .start = 200, .stop = 300, .adjacent = {{.offset = 1750, .bandwidth = 100}}}).warnings.at(0), refused);
  EXPECT_EQ(run({.id = "cnr", .start = 100, .stop = 200, .noise_offset = 1850, .noise_bandwidth = 100}).warnings.at(0), refused);
  EXPECT_EQ(run({.id = "obw"}).warnings.at(0), refused);
  auto const harmonics = run({.id = "harmonics", .fundamental = 1000, .count = 2, .window = 1});
  EXPECT_EQ(harmonics.harmonics.at(0).reason, "no value");
  auto const toi = run({.id = "toi", .window = 1, .tone1 = 100, .tone2 = 2000});
  EXPECT_FALSE(toi.value.has_value());
  EXPECT_EQ(toi.warnings.at(1), "the trace has no value at the tone at 2000");
}
} // namespace

// Every documented count and range is inclusive: the settings at the limit are accepted.
TEST(Measure, SettingsAtTheDocumentedLimitsAreAccepted) {
  using rfbench::measure::MeasurementSpec;
  std::vector<device::Id> const channels{"s21"};
  auto const refusal = [&channels](Settings const &settings) { return rfbench::measure::check(settings, channels).value_or(""); };
  for(auto const &spec : {
          MeasurementSpec{.id = "aclr", .adjacent = std::vector<rfbench::measure::AclrBandSpec>(4, {.offset = 1, .bandwidth = 1})},
          MeasurementSpec{.id = "obw", .percent = 0},
          MeasurementSpec{.id = "obw", .percent = 100},
          MeasurementSpec{.id = "cnr", .stop = 10, .noise_offset = 7, .noise_bandwidth = 4},  // the noise band starts where the carrier ends
          MeasurementSpec{.id = "cnr", .stop = 10, .noise_offset = -7, .noise_bandwidth = 4}, // and ends where it starts
          MeasurementSpec{.id = "harmonics", .count = 2},
          MeasurementSpec{.id = "peak_table", .peaks = 1},
          MeasurementSpec{.id = "burst", .db = 0},
      }) {
    Settings settings;
    settings.measurement = spec;
    EXPECT_EQ(refusal(settings), "") << spec.id;
  }

  Settings settings;
  settings.smoothing = 100;
  settings.excursion = 0;
  settings.traces[0].count = 2;
  settings.traces[1].count = 10000;
  settings.traces[0].math = "T6";
  settings.markers = {marker("m", MarkerKind::peak)};
  settings.markers[0].trace_no = 6;
  for(int i = 0; i < 8; ++i) {
    std::string const name = std::to_string(i);
    std::vector<rfbench::measure::LimitPoint> points(256);
    for(auto [at_x, point] : std::views::enumerate(points)) {
      point.x = static_cast<double>(at_x);
    }
    settings.limits.push_back(limit_line("L" + name, std::move(points)));
    settings.limits.back().trace_no = 6;
    settings.ripple.push_back({.id = "R" + name,
                               .name = "",
                               .trace_no = 6,
                               .format = rfbench::measure::SFormat::logmag,
                               .bands = std::vector<rfbench::measure::RippleBandSpec>(64, {.f1 = 1, .f2 = 2, .max = 0})});
    std::vector<rfbench::measure::TransducerPoint> factor_points;
    for(int f = 1; f <= 1024; ++f) {
      factor_points.push_back({.f = static_cast<double>(f), .db = 0});
    }
    settings.transducers.push_back(factor("T" + name, TransducerKind::loss, std::move(factor_points)));
    rfbench::measure::FixtureSpec fixture;
    fixture.name = "F" + name;
    fixture.port = 2;
    fixture.vna_side = 2;
    for(int f = 0; f < 2001; ++f) { // a file may start at 0 Hz
      fixture.points.push_back({.f = static_cast<double>(f)});
    }
    settings.fixtures.push_back(std::move(fixture));
  }
  settings.limits[0].points[1].x = settings.limits[0].points[0].x; // a vertical step
  // One antenna factor may be enabled beside a disabled one.
  settings.transducers[0].kind = TransducerKind::antenna;
  settings.transducers[1].kind = TransducerKind::antenna;
  settings.transducers[1].enabled = false;
  for(std::uint32_t const points : {2U, 10001U}) {
    settings.time_domain = rfbench::measure::TimeDomainSpec{.mode = "bandpass", .kaiser_beta = 0, .points = points, .velocity_factor = 1};
    EXPECT_EQ(refusal(settings), "") << points;
  }
}

namespace {

// The burst measurement of a zero-span frame with one point per second.
rfbench::measure::MeasurementResult burst_of(std::vector<float> const &levels, rfbench::measure::MeasurementSpec const &spec = {.id = "burst"}) {
  Processor processor{measured_settings(spec)};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  return result.value().measurement.value();
}

// `count` points at `level` dBm appended to the levels.
void then(std::vector<float> &levels, int count, float level) { levels.insert(levels.end(), static_cast<std::size_t>(count), level); }

} // namespace

TEST(Measure, ABurstOneOffPointFromEitherEdgeReadsItsEdges) {
  // A step between two points, linear in power: 10 % to 90 % of it is 0.8 of the point distance.
  std::vector<float> levels{-60.0F};
  then(levels, 10, -20.0F);
  then(levels, 1, -60.0F);
  auto const burst = burst_of(levels);
  EXPECT_NEAR(burst.rise_time.value(), 0.8, 1e-6);
  EXPECT_NEAR(burst.fall_time.value(), 0.8, 1e-6);
  EXPECT_NEAR(burst.rise_points.at(0).x, 0.1, 1e-6);
  EXPECT_NEAR(burst.fall_points.at(1).x, 10.9, 1e-6);
}

TEST(Measure, ADipOnABurstsTopBeforeItsEndIsNotTheFall) {
  std::vector<float> levels{-60.0F};
  then(levels, 8, -20.0F);
  then(levels, 1, -22.0F); // below the 90 % point, at or above the threshold of -23 dBm
  then(levels, 1, -20.0F);
  then(levels, 5, -60.0F);
  auto const burst = burst_of(levels);
  ASSERT_EQ(burst.on_periods.size(), 1U);
  EXPECT_GT(burst.fall_points.at(0).x, burst.on_periods[0].end);
  EXPECT_LT(burst.fall_time.value(), 1.0);
}

TEST(Measure, AnEdgeThatNeverReachesItsTenPercentPointIsNotInsideTheWindow) {
  // -26 dBm is off (the threshold is -23 dBm) but above 10 % of the step from the mean off level.
  std::vector<float> slow_rise;
  then(slow_rise, 3, -26.0F);
  then(slow_rise, 10, -20.0F);
  then(slow_rise, 50, -60.0F);
  auto const rise = burst_of(slow_rise);
  EXPECT_FALSE(rise.rise_time.has_value());
  EXPECT_TRUE(rise.fall_time.has_value());
  EXPECT_EQ(rise.warnings.at(0), "the first burst's rise is not inside the window");

  std::vector<float> const slow_fall(slow_rise.rbegin(), slow_rise.rend());
  auto const fall = burst_of(slow_fall);
  EXPECT_TRUE(fall.rise_time.has_value());
  EXPECT_FALSE(fall.fall_time.has_value());
  EXPECT_EQ(fall.warnings.at(0), "the first burst's fall is not inside the window");
}

TEST(Measure, APointAtTheAbsoluteThresholdIsOn) {
  std::vector<float> levels(5, -60.0F);
  then(levels, 10, -20.0F);
  then(levels, 5, -60.0F);
  auto const burst = burst_of(levels, {.id = "burst", .threshold = -20.0});
  ASSERT_EQ(burst.on_periods.size(), 1U);
  EXPECT_EQ(burst.on_periods[0].start, 5.0);
  EXPECT_EQ(burst.on_periods[0].end, 14.0);
  EXPECT_NEAR(burst.width.value(), 9.0, 1e-6); // the threshold crosses at the first and the last on-point
}

TEST(Measure, ABurstMustStandItsDbAboveTheOffLevel) {
  std::vector<float> levels(10, -31.5F);
  then(levels, 10, -29.5F);
  then(levels, 10, -31.5F);
  auto const weak = burst_of(levels, {.id = "burst", .db = 3, .threshold = -30.0});
  EXPECT_FALSE(weak.value.has_value());
  EXPECT_EQ(weak.warnings, std::vector<std::string>{"no burst above the threshold"});
  auto const enough = burst_of(levels, {.id = "burst", .db = 1.5, .threshold = -30.0});
  EXPECT_NEAR(enough.value.value(), -29.5, 1e-6);
}

TEST(Measure, TheAMFrequencyInterpolatesCrossingsThatFallBetweenThePoints) {
  // A triangle envelope of 1 ± 0.2 V whose period is 40.25 points, with two rising crossings of the mid level: each
  // sits elsewhere between its two points, and on a straight edge the interpolation is exact.
  constexpr double period = 40.25;
  std::vector<float> levels;
  for(int k = 0; k <= 75; ++k) {
    double const turn = std::fmod((k / period) + 0.5, 1.0);
    double const voltage = 0.8 + (0.8 * (turn < 0.5 ? turn : 1.0 - turn));
    levels.push_back(static_cast<float>(20.0 * std::log10(voltage)));
  }
  auto const out = burst_of(levels, {.id = "am"});
  EXPECT_NEAR(out.frequency.value(), 1.0 / period, 1e-6 / period);
  EXPECT_NEAR(out.vmax.value(), 20.0 * std::log10(1.2), 0.1);
  EXPECT_NEAR(out.vmin.value(), 20.0 * std::log10(0.8), 0.1);
  EXPECT_NEAR(out.value.value(), 20.0, 0.5);
}

namespace {

// The time domain's transform, window and gate against their direct Fourier sums: eight points 10 MHz apart, padded to
// 64 bins, so a time grid on whole bins reads the sums themselves.
constexpr std::size_t bins = 64;
constexpr double bin_step = 1e7; // Hz
constexpr std::array<double, 8> sweep{0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2};
constexpr double sweep_dc = 1.0; // the low-pass DC point: the first two samples extrapolated

double seconds_of(double bin) { return bin / (bins * bin_step); }

std::shared_ptr<Frame const> sweep_frame() {
  std::vector<std::complex<float>> values;
  values.reserve(sweep.size());
  for(double const value : sweep) {
    values.emplace_back(static_cast<float>(value), 0.0F);
  }
  return harmonic_frame(values, bin_step);
}

// The symmetric window at x in 0…1.
double window_at(std::string const &name, double place) {
  double const turn = std::cos(2.0 * std::numbers::pi * place);
  if(name == "hann") {
    return 0.5 - (0.5 * turn);
  }
  if(name == "hamming") {
    return 0.54 - (0.46 * turn);
  }
  double const offset = (2.0 * place) - 1.0;
  return name == "kaiser" ? std::cyl_bessel_i(0.0, 6.0 * std::sqrt(std::max(0.0, 1.0 - (offset * offset)))) / std::cyl_bessel_i(0.0, 6.0) : 1.0;
}

// The spectrum on the 64 bins: the band-pass's measured points, or the low-pass's DC point, harmonics and mirrors.
std::array<double, bins> spectrum_of(bool lowpass) {
  std::array<double, bins> out{};
  for(std::size_t k = 0; k < sweep.size(); ++k) {
    if(lowpass) {
      out.at(k + 1) = out.at(bins - k - 1) = sweep.at(k);
    } else {
      out.at(k) = sweep.at(k);
    }
  }
  out[0] = lowpass ? sweep_dc : out[0];
  return out;
}

std::complex<double> rotor(int turns) { return std::polar(1.0, 2.0 * std::numbers::pi * turns / static_cast<double>(bins)); }

class TimeWindow : public ::testing::TestWithParam<std::tuple<std::string, std::string>> {};
class TimeGate : public ::testing::TestWithParam<std::tuple<std::string, std::string, std::string, double, double>> {};

} // namespace

TEST_P(TimeWindow, TheImpulseResponseIsTheWindowedSpectrumsSumOverTheWindowsSum) {
  auto const &[mode, window] = GetParam();
  bool const lowpass = mode == "lowpass_impulse";
  auto const result =
      run_time_domain({.mode = mode, .window = window, .start = seconds_of(-8), .stop = seconds_of(55), .points = bins}, sweep_frame());
  auto const &out = result.value().time_domain.value();
  auto const spectrum = spectrum_of(lowpass);
  std::array<double, bins> weights{};
  for(std::size_t k = 0; k < sweep.size(); ++k) {
    if(lowpass) { // the right half of the window over 0…f_max, mirrored
      for(std::size_t const harmonic : {k + 1, bins - k - 1}) {
        weights.at(harmonic) = window_at(window, 0.5 + (0.5 * static_cast<double>(k + 1) / static_cast<double>(sweep.size())));
      }
    } else {
      weights.at(k) = window_at(window, static_cast<double>(k) / static_cast<double>(sweep.size() - 1));
    }
  }
  weights[0] = lowpass ? window_at(window, 0.5) : weights[0];
  double sum = 0;
  for(double const weight : weights) {
    sum += weight;
  }
  for(std::size_t point = 0; point < bins; ++point) {
    int const bin = static_cast<int>(point) - 8;
    std::complex<double> response;
    for(std::size_t k = 0; k < bins; ++k) {
      response += weights.at(k) * spectrum.at(k) * rotor(static_cast<int>(k) * bin);
    }
    EXPECT_NEAR(out.time.at(point), seconds_of(bin), 1e-15);
    EXPECT_NEAR(out.values.at("s21").at(point), (lowpass ? response.real() : std::abs(response)) / sum, 1e-6) << point;
  }
}

INSTANTIATE_TEST_SUITE_P(Transforms, TimeWindow,
                         ::testing::Combine(::testing::Values("bandpass", "lowpass_impulse"),
                                            ::testing::Values("rect", "hamming", "hann", "kaiser")));

TEST_P(TimeGate, TheGatedSweepIsTheGatedImpulseResponseTransformedBack) {
  auto const &[mode, shape, type, first, last] = GetParam();
  bool const lowpass = mode == "lowpass_impulse";
  auto const result = run_time_domain(
      {.mode = mode,
       .points = bins,
       .gate = rfbench::measure::TimeGateSpec{.on = true, .start = seconds_of(first), .stop = seconds_of(last), .shape = shape, .type = type}},
      sweep_frame());
  ASSERT_EQ(result.value().time_domain.value().reason, "");
  auto const &gated = std::get<std::vector<std::complex<float>>>(result.value().frame->channels.front().data);
  // 1 inside the gate; `normal` and `wide` taper beyond each edge over half and the whole of its width.
  auto const gate = [&](double bin) {
    if(bin >= first && bin <= last) {
      return 1.0;
    }
    double const width = shape == "rect" ? 0.0 : (shape == "wide" ? 1.0 : 0.5) * (last - first);
    double const part = (bin < first ? first - bin : bin - last) / width;
    return part < 1.0 ? (std::cyl_bessel_i(0.0, 6.0 * std::sqrt(1.0 - (part * part))) - 1.0) / (std::cyl_bessel_i(0.0, 6.0) - 1.0) : 0.0;
  };
  auto const spectrum = spectrum_of(lowpass);
  std::array<std::complex<double>, bins> impulse{};
  for(std::size_t n = 0; n < bins; ++n) {
    for(std::size_t k = 0; k < bins; ++k) {
      impulse.at(n) += spectrum.at(k) * rotor(static_cast<int>(k * n)) / static_cast<double>(bins);
    }
    auto const at_bin = static_cast<double>(n);
    // The bins past the middle also stand at their negative times when the gate starts below 0.
    double const weight = first < 0 && n >= bins / 2 ? std::max(gate(at_bin), gate(at_bin - static_cast<double>(bins))) : gate(at_bin);
    impulse.at(n) *= type == "notch" ? 1.0 - weight : weight;
  }
  for(std::size_t point = 0; point < sweep.size(); ++point) {
    std::complex<double> expected;
    for(std::size_t n = 0; n < bins; ++n) {
      expected += impulse.at(n) * rotor(-static_cast<int>((point + (lowpass ? 1 : 0)) * n));
    }
    EXPECT_NEAR(gated.at(point).real(), expected.real(), 1e-6) << point;
    EXPECT_NEAR(gated.at(point).imag(), expected.imag(), 1e-6) << point;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Transforms, TimeGate,
    ::testing::Values(std::tuple{"bandpass", "rect", "bandpass", 4.0, 12.0}, std::tuple{"bandpass", "normal", "bandpass", 4.0, 12.0},
                      std::tuple{"bandpass", "wide", "notch", 9.5, 15.5}, std::tuple{"bandpass", "normal", "bandpass", -6.5, 5.5},
                      std::tuple{"lowpass_impulse", "wide", "bandpass", 4.5, 12.5}, std::tuple{"lowpass_impulse", "rect", "notch", -6.5, 5.5}));

TEST(Measure, ALowpassStepOfTwoPointsSettlesAtTheExtrapolatedDcPoint) {
  auto const result = run_time_domain({.mode = "lowpass_step"}, harmonic_frame({{0.5F, 0.0F}, {0.3F, 0.0F}}, bin_step));
  EXPECT_NEAR(result.value().time_domain.value().values.at("s21").back(), 0.7, 1e-6);
}

TEST(Measure, TheTimeGridAndTheGateReachBothEndsOfTheAliasFreeRange) {
  // Eight points 10 MHz apart: the alias-free range is 100 ns, and both may start at −50 ns and stop at 100 ns.
  double const range = 1.0 / bin_step;
  auto const reason = [](rfbench::measure::TimeDomainSpec spec, std::shared_ptr<Frame const> const &frame) {
    return run_time_domain(std::move(spec), frame).value().time_domain.value().reason;
  };
  auto const gate = [](double start, double stop) {
    return rfbench::measure::TimeDomainSpec{.mode = "bandpass", .gate = rfbench::measure::TimeGateSpec{.on = true, .start = start, .stop = stop}};
  };
  auto const frame = sweep_frame();
  EXPECT_EQ(reason({.mode = "bandpass", .start = -0.5 * range, .stop = range}, frame), "");
  EXPECT_EQ(reason(gate(-0.5 * range, range), frame), "");
  EXPECT_EQ(reason({.mode = "bandpass", .start = -0.5 * range, .stop = -0.5 * range}, frame), "");
  EXPECT_EQ(reason({.mode = "bandpass", .start = range, .stop = range}, frame), "");
  EXPECT_EQ(reason({.mode = "bandpass", .start = -0.6 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason({.mode = "bandpass", .stop = -0.6 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason({.mode = "bandpass", .stop = 1.1 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason(gate(1e-9, 1e-9), frame), "the gate's stop is not above its start");
  EXPECT_EQ(reason(gate(-0.6 * range, 0), frame), "the gate is outside the time range");
  EXPECT_EQ(reason(gate(0, 1.1 * range), frame), "the gate is outside the time range");

  // The low-pass takes a start within 1 % of the step of the step itself.
  auto const off_by = [&reason](double share) {
    auto frame_off = std::make_shared<Frame>(*sweep_frame());
    frame_off->x.points = device::Grid{.start = bin_step * (1 + share), .stop = bin_step * (8 + share), .count = 8};
    return reason({.mode = "lowpass_impulse"}, frame_off);
  };
  EXPECT_EQ(off_by(0.005), "");
  EXPECT_EQ(off_by(-0.005), "");
  EXPECT_EQ(off_by(0.02), "low-pass needs start equal to the frequency step");
}

TEST(Measure, AFaultAtTheSearchsEdgeIsListedWithItsDistanceInTheCable) {
  // A reflection on bin 256 of the transform's 8192, searched from and to that very time, on a cable of 0.66.
  double const echo = 256.0 / (8192.0 * bin_step);
  auto const result = run_time_domain({.mode = "bandpass", .start = echo, .stop = echo, .velocity_factor = 0.66},
                                      harmonic_frame(delay_line(bin_step, 2.0, echo / 2, 0.5, 2000), bin_step, "s11"));
  auto const &faults = result.value().time_domain.value().faults.at("s11");
  ASSERT_EQ(faults.size(), 1U);
  EXPECT_NEAR(faults[0].distance, echo * 0.66 * 299792458.0 / 2.0, 1e-3);
}

TEST(Measure, ASweepFarFromZeroListsOneFaultForOneReflection) {
  // 1 GHz to 1.2 GHz: the resolution is that of the 200 MHz span, not of the highest frequency.
  auto frame = std::make_shared<Frame>(*harmonic_frame(delay_line(1e6, 2.0, 100e-9, 0.5, 201), 1e6, "s11"));
  frame->x.points = device::Grid{.start = 1e9, .stop = 1.2e9, .count = 201};
  auto const result = run_time_domain({.mode = "bandpass"}, frame);
  EXPECT_EQ(result.value().time_domain.value().faults.at("s11").size(), 1U);
}

// Markers at the ends of a trace, beside points without a value and between equal points.
TEST(Measure, NDbDownEndsAtTheFirstPointAtOrBelowItsLevelAndReadsTheMiddle) {
  // The level is exactly −3 dB at x 2 and x 4, and the trace rises above it again beyond both.
  MarkerSpec at_peak = marker("m1", MarkerKind::x);
  at_peak.x = 3;
  auto const width = markers(frame({-10, -1, -3, 0, -3, -1, -10}), {at_peak, marker("m2", MarkerKind::ndb, "m1", 3)});
  ASSERT_TRUE(width[1].found);
  EXPECT_DOUBLE_EQ(width[1].left.value(), 2.0);
  EXPECT_DOUBLE_EQ(width[1].right.value(), 4.0);
  EXPECT_DOUBLE_EQ(width[1].x, 3.0);
}

TEST(Measure, NDbDownIsNotFoundTowardsAnEndOrAPointWithoutALevel) {
  float const none = -std::numeric_limits<float>::infinity();
  for(auto const &levels : {std::vector<float>{-9, -1, 0, -1, -2}, std::vector<float>{-2, -1, 0, -1, -9}, std::vector<float>{-9, none, -1, 0, -1, -9},
                            std::vector<float>{-9, -1, 0, -1, none, -9}}) {
    auto const readouts = markers(frame(levels), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::ndb, "m1", 3)});
    EXPECT_FALSE(readouts[1].found) << testing::PrintToString(levels);
  }
}

TEST(Measure, APeakBetweenUnevenlySpacedPointsIsRefinedTowardsItsHigherNeighbour) {
  // The parabola's vertex is a sixth of a point towards the higher side, on that side's spacing.
  auto const right = markers(points_frame({0, 1, 2, 4, 8}, {-10, -2, 0, -1, -10}), {marker("m1", MarkerKind::peak)});
  EXPECT_NEAR(right[0].x, 2.0 + (2.0 / 6.0), 1e-9);
  auto const left = markers(points_frame({0, 1, 2, 4, 8}, {-10, -1, 0, -2, -10}), {marker("m1", MarkerKind::peak)});
  EXPECT_NEAR(left[0].x, 2.0 - (1.0 / 6.0), 1e-9);
}

TEST(Measure, TheMinimumIsTheMiddleOfTheFirstLowestRun) {
  auto const x_of = [](std::vector<float> const &levels) { return markers(frame(levels), {marker("m1", MarkerKind::min)})[0].x; };
  EXPECT_DOUBLE_EQ(x_of({0, -5, -5, -5, 0, -5, 0}), 2.0);
  EXPECT_DOUBLE_EQ(x_of({-5, -5, -5, 0, 0}), 1.0);
  EXPECT_DOUBLE_EQ(x_of({0, 0, -5, -5, -5}), 3.0);
}

TEST(Measure, ThePointSpacingWarningComesFromTheSpacingNotTheFrequency) {
  auto const input = frame({-30, -10, -30}, "dBm", 1, 1e6, 1.002e6);
  EXPECT_TRUE(markers(input, {marker("m1", MarkerKind::peak)}, 3000.0)[0].warnings.empty());
}

TEST(Measure, ANextPeakStepsThroughEqualPeaksButNotToAPeakAsHighAsAPointThatIsNone) {
  auto const twins = markers(frame({-20, 0, -20, 0, -20}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")});
  ASSERT_TRUE(twins[1].found);
  EXPECT_DOUBLE_EQ(twins[1].x, 3.0);
  MarkerSpec on_slope = marker("m1", MarkerKind::x);
  on_slope.x = 2;
  auto const slope = markers(frame({-30, 0, -10, -30, -10, -30}), {on_slope, marker("m2", MarkerKind::next_peak, "m1")});
  EXPECT_FALSE(slope[1].found);
}

TEST(Measure, AMarkerOnAPointWithoutAValueCarriesNoLevel) {
  MarkerSpec at_gap = marker("m1", MarkerKind::x);
  at_gap.x = 1;
  auto const readouts = markers(frame({0, std::numeric_limits<float>::quiet_NaN(), 0}), {at_gap});
  EXPECT_FALSE(readouts[0].found);
  EXPECT_FALSE(readouts[0].y.has_value());
}

TEST(Measure, APeakCountsWhenItFallsByExactlyTheExcursionAndAnEqualPeakDoesNotEndItsSide) {
  auto const peaks = [](std::vector<float> const &levels) {
    Settings settings = measured_settings({.id = "peak_table", .threshold = 0.0}); // a peak at the threshold counts
    settings.excursion = 6;
    Processor processor{std::move(settings)};
    std::vector<double> places;
    for(auto const &peak : processor.process(measured(levels), schema(), 1).value().measurement.value().peaks) {
      places.push_back(peak.x);
    }
    return places;
  };
  EXPECT_EQ(peaks({-6, 0, -6}), std::vector<double>{1});
  EXPECT_EQ(peaks({-20, 0, -3, 0, -20}), (std::vector<double>{1, 3}));
}

// Band measurements away from 0 Hz and at the edges of what they read.
TEST(Measure, AChannelPowersDensityIsOverItsWidthWhereverItSits) {
  Processor processor{measured_settings({.id = "channel_power", .start = 100, .stop = 102})};
  auto const out = processor.process(measured({-10, -20, -10}, 100, 102), schema(), 1).value().measurement.value();
  EXPECT_NEAR(out.density.value(), out.value.value() - (10.0 * std::log10(2.0)), 1e-6);
}

TEST(Measure, ACnrCorrectsTheNoiseByTheDetectorAndTheNoiseBandwidth) {
  // Five carrier points at −30 dBm from 1000 Hz, five noise points at −60 dBm around 1012 Hz, RBW 1 kHz, ENBW ratio
  // 1.5 and a sample detector, whose mean over points needs no correction.
  std::vector<float> levels(18, -90.0F);
  std::ranges::fill(levels.begin(), levels.begin() + 5, -30.0F);
  std::ranges::fill(levels.begin() + 10, levels.begin() + 15, -60.0F);
  auto const [tags, input] =
      with_prov(frame(levels, "dBm", 1, 1000, 1017), {.rbw = 1000.0, .enbw_ratio = 1.5, .detector = "sample", .device_trace_mode = ""});
  Processor processor{measured_settings({.id = "cnr", .start = 1000, .stop = 1004, .noise_offset = 10, .noise_bandwidth = 4})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  double const density = -60.0 - (10.0 * std::log10(1500.0));
  double const cn0 = (-30.0 + (10.0 * std::log10(5.0 / 1500.0))) - density;
  EXPECT_NEAR(out.density.value(), density, 1e-2);
  EXPECT_NEAR(out.cn0.value(), cn0, 1e-2);
  EXPECT_NEAR(out.value.value(), cn0 - (10.0 * std::log10(4.0)), 1e-2);
}

TEST(Measure, ABandsPowerDoesNotDependOnHowCloseThePointsAre) {
  // −100 dBm in 1 kHz · 1.5: over 100 kHz that is −100 + 10·log10(100 / 1.5) = −81.76 dBm, whatever the spacing is.
  for(double const spacing : {1000.0, 500.0, 125.0}) {
    auto const count = static_cast<std::size_t>(300e3 / spacing) + 1;
    auto const [tags, input] = with_prov(frame(std::vector<float>(count, -100.0F), "dBm", 1, 0, 300e3),
                                         {.rbw = 1000.0, .enbw_ratio = 1.5, .detector = "rms", .device_trace_mode = ""});
    Processor processor{measured_settings({.id = "channel_power", .start = 100e3 + (spacing / 2), .stop = 200e3 + (spacing / 2)})};
    auto const out = processor.process(input, tags, 1).value().measurement.value();
    EXPECT_NEAR(out.value.value(), -100.0 + (10.0 * std::log10(100.0 / 1.5)), 1e-4) << spacing;
    EXPECT_TRUE(out.warnings.empty()) << spacing;
  }
}

TEST(Measure, ABandPowerSaysThatPointsWiderThanTheRbwMissSignals) {
  auto const [tags, input] = with_prov(frame(std::vector<float>(11, -100.0F), "dBm", 1, 0, 100e3),
                                       {.rbw = 1000.0, .enbw_ratio = 1.0, .detector = "rms", .device_trace_mode = ""});
  Processor processor{measured_settings({.id = "channel_power", .start = 0, .stop = 50e3})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  EXPECT_EQ(out.warnings, std::vector<std::string>{"point spacing above RBW: a narrow signal between the points is missed"});
}

TEST(Measure, ACnrNoiseBandIsPlacedFromTheCarriersCentre) {
  Settings settings;
  settings.measurement = {.id = "cnr", .start = 100, .stop = 200, .noise_offset = 100, .noise_bandwidth = 50};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "");
  for(double const offset : {60.0, -60.0}) {
    settings.measurement->noise_offset = offset;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the noise band overlaps the carrier") << offset;
  }
}

TEST(Measure, AHarmonicIsSearchedUpToTheWindowsEdge) {
  Processor processor{measured_settings({.id = "harmonics", .fundamental = 100, .count = 2, .window = 10})};
  auto const input = std::make_shared<Frame>(*points_frame({100, 190, 200, 210, 300}, {0, -60, -50, -20, -60}));
  input->provenance = {{"rbw", 1000.0}};
  auto const out = processor.process(input, schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(out.harmonics.at(0).x.value(), 210.0);
  EXPECT_NEAR(out.harmonics.at(0).level.value(), -20.0, 1e-6);
}

TEST(Measure, ATraceWithExactlyTwoPeaksGivesBothTones) {
  Processor processor{measured_settings({.id = "toi"})};
  auto const out = processor.process(measured({-60, -10, -60, -10, -60}), schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(out.tone1_x.value(), 1.0);
  EXPECT_DOUBLE_EQ(out.tone2_x.value(), 3.0);
}

TEST(Measure, AnObwEdgeIsTheFirstPointAtTheDbDownLevel) {
  auto const obw = [](std::vector<float> const &levels, rfbench::measure::MeasurementSpec const &spec) {
    Processor processor{measured_settings(spec)};
    return processor.process(measured(levels), schema(), 1).value().measurement.value();
  };
  auto const edges = obw({-30, -1, -3, 0, -3, -1, -30}, {.id = "obw", .mode = "db_down"});
  EXPECT_DOUBLE_EQ(edges.lower.value(), 2.0);
  EXPECT_DOUBLE_EQ(edges.upper.value(), 4.0);
  auto const open = obw({-30, 0, -1}, {.id = "obw", .mode = "db_down"});
  EXPECT_FALSE(open.value.has_value());
  EXPECT_EQ(open.warnings.size(), 1U);
  // The share of the power mode is a share of the total, whatever the total is.
  auto const faint = obw({-100, -50, -50, -50, -100}, {.id = "obw"});
  EXPECT_DOUBLE_EQ(faint.lower.value(), 1.0);
  EXPECT_DOUBLE_EQ(faint.upper.value(), 3.0);
}

TEST(Measure, ACableLossReadsItsWindowToTheSpansEndsAndSkipsAPointWithoutReflection) {
  auto const input = harmonic_frame({{0.5F, 0}, {0, 0}, {0.25F, 0}}, 1e6, "s11");
  auto const loss = [&input](double start, double stop) {
    Processor processor{measured_settings({.id = "cable_loss", .start = start, .stop = stop})};
    return processor.process(input, schema(), 1).value().measurement.value();
  };
  double const half = -10.0 * std::log10(0.5);
  EXPECT_NEAR(loss(0, 0).value.value(), 1.5 * half, 1e-6); // the mean of 3.01 and 6.02 dB
  EXPECT_NEAR(loss(1e6, 1e6).value.value(), half, 1e-6);
  EXPECT_NEAR(loss(3e6, 3e6).value.value(), 2 * half, 1e-6);
}

TEST(Transducers, AGapIsRefusedOnlyInsideTheBandsAMeasurementReads) {
  Settings settings;
  settings.transducers = ends_at_1khz(); // the point at 2000 Hz has no value
  auto const run = [&settings](rfbench::measure::MeasurementSpec spec) {
    settings.measurement = std::move(spec);
    Processor processor{settings};
    return processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr)->measurement.value();
  };
  std::string const refused = "the trace has points without a value";
  EXPECT_EQ(run({.id = "channel_power", .start = 2000, .stop = 2100}).warnings.at(0), refused);
  EXPECT_EQ(run({.id = "aclr", .start = 2200, .stop = 2300, .adjacent = {{.offset = 250, .bandwidth = 100}}}).warnings.at(0), refused);
  EXPECT_TRUE(run({.id = "aclr", .start = 200, .stop = 300, .adjacent = {{.offset = 1600, .bandwidth = 100}}}).value.has_value());
  EXPECT_TRUE(run({.id = "aclr", .start = 200, .stop = 300, .adjacent = {{.offset = 1900, .bandwidth = 100}}}).value.has_value());
}

// Sweep counting, the trace a line or table reads, and what a settings change keeps.
TEST(Measure, ASweepCounterThatStandsStillCountsFramesBySequence) {
  Processor processor{mode(TraceMode::max_hold)};
  for(std::uint64_t const sequence : {1U, 2U}) {
    auto input = std::make_shared<Frame>(*frame({-10}, "dBm", sequence));
    input->device_sweep_count = 100;
    auto const out = processor.process(input, schema(), 1);
    EXPECT_EQ(out.value().traces.front().sweeps, sequence);
  }
}

TEST(Measure, ALimitLineAndARippleTableReadTheirOwnTrace) {
  // Trace 1 follows the sweep, trace 2 holds the first one.
  Settings settings = with_limits({limit_line("L1", {{0, -30}, {1, -30}})});
  settings.limits[0].trace_no = 2;
  settings.traces[1].mode = TraceMode::max_hold;
  settings.ripple = {{.id = "R1", .name = "", .trace_no = 2, .bands = {{.f1 = 0, .f2 = 1, .max = 5}}}};
  Processor processor{std::move(settings)};
  std::ignore = processor.process(frame({-10, -20}, "dBm", 1), schema(), 1);
  auto const out = processor.process(frame({-50, -50}, "dBm", 2), schema(), 1).value();
  EXPECT_EQ(out.traces.at(1).id, 2U);
  EXPECT_FALSE(out.limits.value().lines.at(0).passed);
  EXPECT_DOUBLE_EQ(out.ripple.value().tables.at(0).bands.at(0).measured.value(), 10.0);
}

TEST(Measure, RenamingAFixtureKeepsAHold) {
  Settings settings = mode(TraceMode::max_hold);
  settings.fixtures = {{.name = "a", .points = {{.f = 1}, {.f = 2}}}};
  Processor processor{settings};
  (void)processor.process(frame({0}, "dBm", 1), schema(), 1);
  settings.fixtures[0].name = "b";
  processor.configure(settings);
  EXPECT_EQ(processor.process(frame({0}, "dBm", 2), schema(), 1).value().traces.front().count, 2U);
}

TEST(Measure, AnXMarkerThatDoesNotTrackStillReadsItsOwnX) {
  MarkerSpec fixed = marker("m1", MarkerKind::x);
  fixed.x = 1.4;
  fixed.track = false;
  Settings settings;
  settings.markers = {fixed};
  Processor processor{std::move(settings)};
  EXPECT_DOUBLE_EQ(processor.process(frame({0, 0, 0}, "dBm", 1), schema(), 1).value().markers.at(0).x, 1.0);
  EXPECT_DOUBLE_EQ(processor.process(frame({0, 0, 0, 0, 0, 0}, "dBm", 2, 0, 2), schema(), 1).value().markers.at(0).x, 1.2);
}

TEST(Measure, ANoiseMarkerNeedsAFiniteXAndAPeakMarkerNone) {
  Settings settings;
  settings.markers = {marker("m1", MarkerKind::noise)};
  settings.markers[0].x = std::numeric_limits<double>::quiet_NaN();
  EXPECT_NE(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "");
  settings.markers[0].kind = MarkerKind::peak;
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "");
}

TEST(Measure, SmoothingOverTheWholeSpanOfTwoPointsIsTheirMean) {
  Settings settings;
  settings.smoothing = 100;
  Processor processor{std::move(settings)};
  auto const out = processor.process(complex_frame({{1, 2}, {3, 6}}), schema(), 1).value();
  for(auto const value : std::get<std::vector<std::complex<float>>>(out.frame->channels.front().data)) {
    EXPECT_FLOAT_EQ(value.real(), 2.0F);
    EXPECT_FLOAT_EQ(value.imag(), 4.0F);
  }
}

TEST(Measure, ARippleBandPassesAtItsMaxAndItsEdgesMayBeTheSpansEnds) {
  auto const run = [](std::vector<float> const &levels, double max) {
    Settings settings;
    settings.ripple = {{.id = "R1", .name = "", .bands = {{.f1 = 0, .f2 = 2, .max = max}}}};
    Processor processor{std::move(settings)};
    return processor.process(frame(levels), schema(), 1).value().ripple.value().tables.at(0).bands.at(0);
  };
  EXPECT_TRUE(run({-10, -12, -11}, 2).passed);
  EXPECT_FALSE(run({-10, -12, -11}, 1.9).passed);
  // A point without a value leaves no PASS, but a ripple already above the max stays a failure.
  float const none = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(run({-10, -12, none}, 2).reason.empty());
  EXPECT_TRUE(run({-10, -12, none}, 1.9).reason.empty());

  Settings settings;
  settings.ripple = {{.id = "R1", .name = "", .bands = {{.f1 = 0, .f2 = 100, .max = 1}, {.f1 = 200, .f2 = 300, .max = 1}}}};
  std::vector<device::Id> const channels{"trace[1]"};
  EXPECT_EQ(rfbench::measure::check(settings, channels, std::pair{100.0, 200.0}).value_or(""), "");
  settings.ripple[0].bands = {{.f1 = 5, .f2 = 5, .max = 1}};
  EXPECT_EQ(rfbench::measure::check(settings, channels).value_or(""), "ripple R1: a band needs f1 below f2");
}

TEST(Measure, AnUnwrapOrDelayRippleTableMeasuresThatFormat) {
  // A 100 ns delay on 1…9 MHz: the unwrapped phase falls 36° per MHz and the delay is flat.
  auto const run = [](rfbench::measure::SFormat format) {
    Settings settings;
    settings.ripple = {{.id = "R1", .name = "", .format = format, .bands = {{.f1 = 1e6, .f2 = 9e6, .max = 1000}}}};
    Processor processor{std::move(settings)};
    return processor.process(harmonic_frame(delay_line(1e6, 1.0, 100e-9, 1.0, 9), 1e6), schema(), 1)
        .value()
        .ripple.value()
        .tables.at(0)
        .bands.at(0)
        .measured.value();
  };
  EXPECT_NEAR(run(rfbench::measure::SFormat::unwrap), 8 * 36.0, 1e-3);
  EXPECT_NEAR(run(rfbench::measure::SFormat::delay), 0.0, 1e-12);
}

TEST(Measure, ALogLineIsLinearInTheLogOfXAndARelativeLinesGapMovesWithItsMarker) {
  Settings log_line = with_limits({limit_line("L1", {{10, -40}, {1000, -60}})});
  log_line.limits[0].interp = rfbench::measure::LimitInterp::log;
  Processor log_processor{std::move(log_line)};
  auto const at_100 = log_processor.process(points_frame({100}, {-45}), schema(), 1).value();
  EXPECT_NEAR(at_100.limits.value().lines.at(0).worst_margin.value(), -5.0, 1e-9); // the line stands at −50

  // The line spans one point either side of the marker at x 3; the point at x 2 has no value.
  Settings relative = with_limits({limit_line("L1", {{-1, 0}, {1, 0}}, "dB")});
  relative.limits[0].relative = true;
  relative.limits[0].reference = "m1";
  relative.markers = {marker("m1", MarkerKind::x)};
  relative.markers[0].x = 3;
  Processor processor{std::move(relative)};
  auto const out = processor.process(frame({0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0}), schema(), 1).value();
  EXPECT_FALSE(out.limits.value().lines.at(0).evaluated);
}

TEST(Measure, ACnrOverACarrierWindowOfNoWidthHasADensityAndNoRatio) {
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{measured_settings({.id = "cnr", .start = 2, .stop = 2, .noise_offset = 8, .noise_bandwidth = 4})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  EXPECT_TRUE(out.density.has_value());
  EXPECT_FALSE(out.value.has_value());
}

TEST(Measure, TheChainLeavesAMarkerThatIsNoPeakAlone) {
  Settings settings;
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::min), marker("m3", MarkerKind::peak)};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::min);
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[2].of, "m1");
}

namespace {

// A 4 MHz trace of 1 kHz points around a 0 dBm carrier at 1 GHz whose L(f) is 1/f^2 from -60 dBc/Hz at 1 kHz, plus an
// optional flat floor in dBm per point and a factor on the lower sideband.
std::shared_ptr<Frame const> noisy_carrier(double floor_dbm = -300, double lower_factor = 1, std::optional<int> spur = std::nullopt) {
  std::vector<float> levels(4001);
  for(int index = 0; index < 4001; ++index) {
    int const offset = index - 2000;
    double power = 1;
    if(offset != 0) {
      power = (1e-3 / (static_cast<double>(offset) * offset) * (offset < -1 ? lower_factor : 1.0)) + std::pow(10.0, floor_dbm / 10.0);
    }
    levels[static_cast<std::size_t>(index)] = spur == offset ? -40.0F : static_cast<float>(10.0 * std::log10(power));
  }
  return frame(std::move(levels), "dBm", 1, 1e9 - 2e6, 1e9 + 2e6, {{"rbw", 1000.0}, {"detector", "rms"}});
}

rfbench::measure::MeasurementResult measurement_of(std::shared_ptr<Frame const> const &input, rfbench::measure::MeasurementSpec spec) {
  Processor processor{measured_settings(std::move(spec))};
  auto const result = processor.process(input, cnr_case({}, "rms").first, 1);
  return result.has_value() && result->measurement.has_value() ? *result->measurement : rfbench::measure::MeasurementResult{};
}

// A dBm trace at -80 dBm over 0...100 Hz in 1 Hz points and 1 Hz RBW, with the named points set.
std::shared_ptr<Frame const> mask_trace(std::vector<std::pair<std::size_t, float>> const &points) {
  std::vector<float> levels(101, -80.0F);
  for(auto const &[point, level] : points) {
    levels[point] = level;
  }
  return frame(std::move(levels), "dBm", 1, 0, 100, {{"rbw", 1.0}, {"detector", "rms"}});
}

} // namespace

TEST(Measure, PhaseNoiseReadsAKnownSlopeAndItsJitter) {
  auto const result = measurement_of(noisy_carrier(), {.id = "phase_noise", .int_start = 1e4, .int_stop = 1e5});
  EXPECT_NEAR(result.fundamental_x.value_or(0), 1e9, 1e-3);
  EXPECT_NEAR(result.carrier.value_or(-99), 0.0, 1e-5);
  ASSERT_EQ(result.noise_points.size(), 4U);
  EXPECT_EQ(result.noise_points[0].reason, "below 3 RBW");
  // The window of +-10 % averages 1/f^2 a little high: over 9, 10 and 11 kHz by 0.087 dB, over 90...110 kHz by 0.04 dB.
  EXPECT_NEAR(result.noise_points[1].level.value_or(0), -79.913, 0.02);
  EXPECT_NEAR(result.noise_points[2].level.value_or(0), -99.956, 0.02);
  EXPECT_NEAR(result.noise_points[3].level.value_or(0), -119.956, 0.02);
  EXPECT_NEAR(result.value.value_or(0), -79.913, 0.02);
  EXPECT_EQ(result.warnings, std::vector<std::string>{"no ENBW ratio, using 1"}); // 1 kHz points, 1 kHz RBW
  auto const coarse =
      measurement_of(frame({-90, -90, 0, -90, -90}, "dBm", 1, 0, 8000, {{"rbw", 1000.0}, {"detector", "rms"}}), {.id = "phase_noise"});
  EXPECT_EQ(coarse.warnings.front(), "point spacing above RBW: the carrier may read low");
  // 2 * (mean of 1/f^2 over the points 10...100 kHz) * 90 kHz = 1.883e-4 rad^2.
  EXPECT_NEAR(result.jitter_deg.value_or(0), 0.7863, 0.001);
  EXPECT_NEAR(result.jitter_s.value_or(0), 2.184e-12, 0.005e-12);
  EXPECT_FALSE(result.jitter_at_most);
  ASSERT_FALSE(result.curve.empty());
  EXPECT_GE(result.curve.front().x, 3000.0);
  EXPECT_LE(result.curve.back().x, 2e6);
}

TEST(Measure, PhaseNoiseNearTheFloorIsAnUpperBound) {
  auto const result = measurement_of(noisy_carrier(-89), {.id = "phase_noise"});
  ASSERT_EQ(result.noise_points.size(), 4U);
  EXPECT_FALSE(result.noise_points[1].at_most);
  EXPECT_TRUE(result.noise_points[3].at_most);
}

TEST(Measure, PhaseNoiseTakesBothSidebandsOrTheBetterOne) {
  auto const both = measurement_of(noisy_carrier(-300, 10), {.id = "phase_noise", .offsets = {1e4, 3e6}});
  auto const better = measurement_of(noisy_carrier(-300, 10), {.id = "phase_noise", .offsets = {1e4}, .sides = "better"});
  ASSERT_EQ(both.noise_points.size(), 2U);
  ASSERT_EQ(better.noise_points.size(), 1U);
  EXPECT_NEAR(both.noise_points[0].level.value_or(0), -79.913 + 7.404, 0.02); // the mean of 1 and 10
  EXPECT_NEAR(better.noise_points[0].level.value_or(0), -79.913, 0.02);
  EXPECT_EQ(both.noise_points[1].reason, "outside span");
}

TEST(Measure, PhaseNoiseUnderItsLimitLinePasses) {
  auto const result = measurement_of(noisy_carrier(), {.id = "phase_noise", .offsets = {1e6, 1e4}, .offset_limits = {-110, -70}});
  EXPECT_EQ(result.passed, std::optional{true});
  EXPECT_NEAR(result.noise_points[1].margin.value_or(0), -70 + 79.913, 0.02);
  EXPECT_EQ(result.noise_points[1].passed, std::optional{true});
  EXPECT_NEAR(result.worst_margin.value_or(0), 9.8, 0.1); // a curve step reads 1/f^2 a little high
  auto const open = measurement_of(noisy_carrier(), {.id = "phase_noise", .offsets = {1e4}});
  EXPECT_FALSE(open.passed.has_value());
  EXPECT_FALSE(open.worst_margin.has_value());
  EXPECT_FALSE(open.noise_points[0].limit.has_value());
}

TEST(Measure, PhaseNoiseAboveALimitAtAnOffsetFails) {
  auto const result = measurement_of(noisy_carrier(), {.id = "phase_noise", .offsets = {1e5}, .offset_limits = {-105}});
  EXPECT_EQ(result.passed, std::optional{false});
  EXPECT_EQ(result.noise_points[0].passed, std::optional{false});
  EXPECT_NEAR(result.worst_margin.value_or(0), -105 + 99.956, 0.02);
  EXPECT_EQ(result.worst_offset, std::optional{1e5});
}

TEST(Measure, PhaseNoiseSpurBetweenTheOffsetsFails) {
  auto const result = measurement_of(noisy_carrier(-300, 1, 200), {.id = "phase_noise", .offsets = {1e4, 1e6}, .offset_limits = {-70, -110}});
  EXPECT_EQ(result.noise_points[0].passed, std::optional{true});
  EXPECT_EQ(result.noise_points[1].passed, std::optional{true});
  EXPECT_EQ(result.passed, std::optional{false});
  EXPECT_LT(result.worst_margin.value_or(0), -5);
  EXPECT_NEAR(result.worst_offset.value_or(0), 2e5, 2e4);
  // Outside the limited offsets the line does not go on: the spur does not count.
  auto const beside = measurement_of(noisy_carrier(-300, 1, 200), {.id = "phase_noise", .offsets = {1e4, 1e5}, .offset_limits = {-70, -90}});
  EXPECT_EQ(beside.passed, std::optional{true});
}

TEST(Measure, PhaseNoiseUpperBoundPassesUnderItsLimitAndDecidesNothingAbove) {
  auto const under = measurement_of(noisy_carrier(-89), {.id = "phase_noise", .offsets = {1e6}, .offset_limits = {-100}});
  ASSERT_TRUE(under.noise_points[0].at_most);
  EXPECT_EQ(under.passed, std::optional{true});
  auto const above = measurement_of(noisy_carrier(-89), {.id = "phase_noise", .offsets = {1e6}, .offset_limits = {-130}});
  EXPECT_FALSE(above.passed.has_value());
  EXPECT_FALSE(above.noise_points[0].passed.has_value());
  EXPECT_LT(above.noise_points[0].margin.value_or(0), 0);
  // A failure elsewhere beats the undecided offset.
  auto const failing = measurement_of(noisy_carrier(-89), {.id = "phase_noise", .offsets = {1e4, 1e6}, .offset_limits = {-90, -130}});
  EXPECT_EQ(failing.passed, std::optional{false});
}

TEST(Measure, PhaseNoiseLimitWithoutAValueLeavesNoPass) {
  auto const near = measurement_of(noisy_carrier(), {.id = "phase_noise", .offsets = {1e3, 1e4}, .offset_limits = {-50, -50}});
  EXPECT_EQ(near.noise_points[1].passed, std::optional{true});
  EXPECT_FALSE(near.passed.has_value());
  EXPECT_EQ(near.noise_points[0].limit, std::optional{-50.0});
  auto const far = measurement_of(noisy_carrier(), {.id = "phase_noise", .offsets = {1e4, 3e6}, .offset_limits = {std::nullopt, -100}});
  EXPECT_FALSE(far.passed.has_value());
}

TEST(Measure, AMaskGivesEverySegmentItsWorstMargin) {
  // The carrier 40...60 Hz holds 21 points of -20 dBm: -6.778 dBm.
  std::vector<std::pair<std::size_t, float>> points{{30, -30.0F}, {70, -40.0F}, {85, -55.0F}, {86, -55.0F}, {87, -55.0F}};
  for(std::size_t at = 40; at <= 60; ++at) {
    points.emplace_back(at, -20.0F);
  }
  rfbench::measure::MeasurementSpec spec{.id = "sem", .start = 40, .stop = 60};
  spec.segments = {
      {.start = 15, .stop = 25, .dbc = -30}, {.start = 30, .stop = 45, .side = "upper", .dbm = -50, .ibw = 3}, {.start = 60, .stop = 70, .dbm = 0}};
  auto const result = measurement_of(mask_trace(points), spec);
  ASSERT_EQ(result.segments.size(), 3U);
  EXPECT_NEAR(result.carrier.value_or(0), -6.778, 0.001);
  EXPECT_NEAR(result.segments[0].limit.value_or(0), -36.778, 0.001);
  EXPECT_NEAR(result.segments[0].x.value_or(0), 30.0, 1e-9);
  EXPECT_NEAR(result.segments[0].margin.value_or(0), -6.778, 0.001);
  EXPECT_EQ(result.segments[0].passed, false);
  // Three points of -55 dBm in 3 Hz: -50.229 dBm.
  EXPECT_NEAR(result.segments[1].x.value_or(0), 86.0, 1e-9);
  EXPECT_NEAR(result.segments[1].margin.value_or(0), 0.229, 0.001);
  EXPECT_EQ(result.segments[1].passed, true);
  EXPECT_EQ(result.segments[2].reason, "outside span");
  EXPECT_FALSE(result.segments[2].margin.has_value());
  EXPECT_EQ(result.passed, false);
  EXPECT_NEAR(result.value.value_or(0), -6.778, 0.001);

  // Against the peak (-20 dBm) the first limit is -50 dBm; without the failing segment the unseen one leaves no verdict.
  spec.reference = "peak";
  EXPECT_NEAR(measurement_of(mask_trace(points), spec).segments[0].limit.value_or(0), -50.0, 0.001);
  spec.segments.erase(spec.segments.begin());
  EXPECT_FALSE(measurement_of(mask_trace(points), spec).passed.has_value());
  spec.segments.pop_back();
  EXPECT_EQ(measurement_of(mask_trace(points), spec).passed, true);
}

TEST(Measure, ASpuriousSearchListsThePeaksByMargin) {
  auto const input = mask_trace({{20, 0.0F}, {40, -40.0F}, {55, -62.0F}, {70, -45.0F}});
  rfbench::measure::MeasurementSpec spec{.id = "spurious"};
  spec.ranges = {{.start = 0, .stop = 60, .limit = -50}, {.start = 60, .stop = 100, .limit = -40}};
  spec.margin = 10;
  spec.exclude = 2;
  auto const result = measurement_of(input, spec);
  ASSERT_EQ(result.spurs.size(), 2U);
  EXPECT_NEAR(result.spurs[0].x, 40.0, 1e-9);
  EXPECT_NEAR(result.spurs[0].margin, -10.0, 1e-5);
  EXPECT_EQ(result.spurs[0].harmonic, 2U);
  EXPECT_EQ(result.spurs[0].range, 1U);
  EXPECT_NEAR(result.spurs[1].x, 70.0, 1e-9);
  EXPECT_NEAR(result.spurs[1].margin, 5.0, 1e-5);
  EXPECT_EQ(result.spurs[1].harmonic, 0U);
  EXPECT_EQ(result.spurs[1].range, 2U);
  EXPECT_EQ(result.passed, false);
  EXPECT_NEAR(result.value.value_or(0), -10.0, 1e-5);
  spec.peaks = 1;
  auto const first = measurement_of(input, spec);
  EXPECT_EQ(first.spurs.size(), 1U);
  EXPECT_EQ(first.found, 2U);
  // A range the span does not cover leaves no pass.
  spec.ranges = {{.start = 60, .stop = 200, .limit = -40}};
  auto const partly = measurement_of(input, spec);
  EXPECT_FALSE(partly.passed.has_value());
  EXPECT_EQ(partly.warnings, std::vector<std::string>{"range 1 is partly outside span"});
}
