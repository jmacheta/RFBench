// Unit tests of layer 2 (doc/measurement.md): the power average, the max/min hold with its restart and sweep counter, the
// markers on synthetic traces, and the settings check.

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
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
  mode.choices = {{.id = "clear", .label = "Clear/write", .tag_value = "clear_write"},
                  {.id = "avg", .label = "Average", .tag_value = "average"}};
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  out.parameters = {mode, rbw};
  return out;
}

// A frame of one real channel on a grid from start to stop.
std::shared_ptr<Frame const> frame(std::vector<float> values, std::string unit = "dBm", std::uint64_t sequence = 1,
                                   double start = 0, double stop = 0, device::Values provenance = {}) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = start, .stop = stop == 0 ? count - 1.0 : stop, .count = count},
                        .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = std::move(unit), .data = std::move(values)});
  out->provenance = std::move(provenance);
  return out;
}

// The first channel's values of a result.
std::vector<float> const &values_of(rfbench::measure::Result const &result) {
  return std::get<std::vector<float>>(result.frame->channels.front().data);
}

Settings mode(TraceMode trace_mode, std::uint32_t average_count = 10) {
  return Settings{.trace_mode = trace_mode, .average_count = average_count, .markers = {}, .excursion = 6,
                  .memory_math = {}};
}

// The readouts of markers on a frame, without processing; the excursion is 0 unless a test sets it.
std::vector<Readout> markers(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                             std::optional<double> rbw = std::nullopt, double excursion = 0) {
  return rfbench::measure::evaluate_markers(*input, specs,
                                            rfbench::measure::Provenance{.rbw = rbw, .enbw_ratio = std::nullopt, .detector = "",
                                                                         .device_trace_mode = "", .average_domain = ""},
                                            excursion, TraceMode::clear_write);
}

// The readouts of markers with a full provenance, for the noise density.
std::vector<Readout> markers_with(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                                  rfbench::measure::Provenance const &prov, double excursion = 0,
                                  TraceMode trace_mode = TraceMode::clear_write) {
  return rfbench::measure::evaluate_markers(*input, specs, prov, excursion, trace_mode);
}

MarkerSpec marker(std::string id, MarkerKind kind, std::string relative = "", double below = 3, std::string reference = "") {
  return MarkerSpec{.id = std::move(id), .channel = "", .trace = "", .kind = kind, .x = 0, .of = std::move(relative),
                    .db = below, .reference = std::move(reference), .track = true};
}

TEST(Measure, AnAverageOfMinus10AndMinus20DbmIsMinus12Point6Dbm) {
  Processor processor{mode(TraceMode::average)};
  auto const tags = schema();
  ASSERT_TRUE(processor.process(frame({-10}), tags, 1).has_value());
  auto const result = processor.process(frame({-20}, "dBm", 2), tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], -12.596, 1e-3);
  EXPECT_EQ(result->count, 2U);
  EXPECT_EQ(result->sweeps, 2U);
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
  std::ignore = processor.process(frame({3.0F}, "W", 2), tags, 1);  // mean 2
  auto const result = processor.process(frame({6.0F}, "W", 3), tags, 1); // 2 + (6 − 2) / 2
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], 4.0, 1e-6);
  EXPECT_EQ(result->count, 3U);
}

TEST(Measure, MaxHoldKeepsTheLargestAndMinHoldTheSmallestValue) {
  auto const tags = schema();
  Processor max{mode(TraceMode::max_hold)};
  Processor min{mode(TraceMode::min_hold)};
  for (auto const &[sequence, values] : std::vector<std::pair<std::uint64_t, std::vector<float>>>{
           {1, {-50, -10, -30}}, {2, {-20, -40, -35}}, {3, {-60, -15, -5}}}) {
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
  EXPECT_EQ(window->count, 1U);
  auto const unit = processor.process(frame({40, 40}, "dBµV", 3, 0, 200), tags, 1);
  ASSERT_TRUE(unit.has_value());
  EXPECT_EQ(unit->count, 1U);
  auto const same = processor.process(frame({30, 30}, "dBµV", 4, 0, 200), tags, 1);
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->count, 2U);
  EXPECT_EQ(values_of(same.value()), (std::vector<float>{40, 40}));
  auto const rbw = processor.process(frame({30, 30}, "dBµV", 5, 0, 200, {{"rbw", 1000.0}}), tags, 1);
  ASSERT_TRUE(rbw.has_value());
  EXPECT_EQ(rbw->count, 1U);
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
  EXPECT_EQ(counted->count, 2U);
  EXPECT_EQ(counted->sweeps, 5U);
  Processor sequence{mode(TraceMode::min_hold)};
  std::ignore = sequence.process(frame({-10}, "dBm", 1), tags, 1);
  auto const jumped = sequence.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(jumped.has_value());
  EXPECT_EQ(jumped->count, 2U);
  EXPECT_EQ(jumped->sweeps, 4U);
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
  EXPECT_EQ(used->count, 1U);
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
  EXPECT_EQ(kept->count, 2U);
  processor.configure(mode(TraceMode::average, 5));
  auto const restarted = processor.process(frame({-10}, "dBm", 3), tags, 1);
  ASSERT_TRUE(restarted.has_value());
  EXPECT_EQ(restarted->count, 1U);
  processor.reset();
  auto const reset = processor.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(reset.has_value());
  EXPECT_EQ(reset->count, 1U);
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
  Processor markers_only{Settings{.trace_mode = TraceMode::clear_write, .average_count = 10,
                                  .markers = {marker("m1", MarkerKind::peak)}, .excursion = 6, .memory_math = {}}};
  auto const plain = markers_only.process(frame({-10}, "dBm", 1, 0, 0, {{"trace[1].mode", std::string{"avg"}}}), tags, 1);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->device_trace_mode, "");
}

TEST(Measure, APeakIsRefinedByTheParabolaThroughItsNeighbours) {
  // Samples of −(x − 5.3)² at x = 0 … 10: the parabola's vertex is the true peak.
  std::vector<float> values;
  for (int x = 0; x <= 10; ++x) {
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
  auto const readouts = markers(input, {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"),
                                        marker("m3", MarkerKind::next_peak, "m2"), marker("m4", MarkerKind::next_peak, "m3"),
                                        marker("m5", MarkerKind::next_peak, "m4")});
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
  for (auto [index, value] : std::views::enumerate(values)) {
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
  auto const readouts = markers(frame({1e-3F, 1e-2F, 1e-3F, 1e-4F, 1e-3F}, "W"),
                                {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1", 3, "m1")});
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
  for (int x = 0; x <= 8; ++x) {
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
  auto const readouts = markers(input, {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_right, "m1"),
                                        marker("m3", MarkerKind::peak_left, "m1")},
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
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                    .device_trace_mode = "", .average_domain = ""};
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
  rfbench::measure::Provenance const rms{.rbw = 1000.0, .enbw_ratio = 1.065, .detector = "rms", .device_trace_mode = "",
                                   .average_domain = ""};
  auto const readouts = markers_with(input, {noise}, rms);
  ASSERT_TRUE(readouts[0].noise.has_value());
  EXPECT_NEAR(readouts[0].noise.value(), -130.27, 1e-2); // −100 − 10·log10(1065) + 0
  EXPECT_TRUE(readouts[0].warnings.empty());
  rfbench::measure::Provenance const with_enbw{.rbw = 1000.0, .enbw_ratio = 1.065, .detector = "sample", .device_trace_mode = "",
                                         .average_domain = ""};
  auto const density = markers_with(input, {noise}, with_enbw);
  ASSERT_TRUE(density[0].noise.has_value());
  EXPECT_NEAR(density[0].noise.value(), -127.76, 1e-2); // −100 − 10·log10(1065) + 2.51
  EXPECT_TRUE(density[0].warnings.empty());
}

TEST(Measure, ANoiseMarkerSaysSoWhenTheProvenanceLacksATerm) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  // No RBW.
  rfbench::measure::Provenance const no_rbw{.rbw = std::nullopt, .enbw_ratio = std::nullopt, .detector = "sample",
                                      .device_trace_mode = "", .average_domain = ""};
  auto const without = markers_with(input, {noise}, no_rbw);
  EXPECT_FALSE(without[0].noise.has_value());
  EXPECT_EQ(without[0].warnings, std::vector<std::string>{"no RBW in the provenance"});
  // A detector the rule does not correct.
  rfbench::measure::Provenance const peak{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "peak", .device_trace_mode = "",
                                    .average_domain = ""};
  auto const unsupported = markers_with(input, {noise}, peak);
  EXPECT_FALSE(unsupported[0].noise.has_value());
  EXPECT_EQ(unsupported[0].warnings.size(), 1U);
  EXPECT_NE(unsupported[0].warnings[0].find("peak"), std::string::npos);
  // A device average whose domain the provenance lacks.
  rfbench::measure::Provenance const averaged{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                        .device_trace_mode = "average", .average_domain = ""};
  auto const no_domain = markers_with(input, {noise}, averaged);
  EXPECT_FALSE(no_domain[0].noise.has_value());
  EXPECT_EQ(no_domain[0].warnings.size(), 1U);
}

TEST(Measure, ANoiseMarkerFollowsTheAveragingDomainAndTheLayerTwoTraceMode) {
  auto const input = frame({-100, -100, -100}, "dBm", 1, 0, 2);
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  // A device average in the log domain keeps the 2.51 dB correction, in the power domain drops it.
  rfbench::measure::Provenance const logged{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                            .device_trace_mode = "average", .average_domain = "log"};
  auto const with_log = markers_with(input, {noise}, logged);
  ASSERT_TRUE(with_log[0].noise.has_value());
  EXPECT_NEAR(with_log[0].noise.value(), -127.49, 1e-2); // −100 − 10·log10(1000) + 2.51
  rfbench::measure::Provenance const powered{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                             .device_trace_mode = "average", .average_domain = "power"};
  auto const with_power = markers_with(input, {noise}, powered);
  ASSERT_TRUE(with_power[0].noise.has_value());
  EXPECT_NEAR(with_power[0].noise.value(), -130.0, 1e-2); // −100 − 10·log10(1000) + 0
  // A domain the rule does not name carries no density and a warning naming it.
  rfbench::measure::Provenance const voltage{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                             .device_trace_mode = "average", .average_domain = "voltage"};
  auto const unnamed = markers_with(input, {noise}, voltage);
  EXPECT_FALSE(unnamed[0].noise.has_value());
  EXPECT_EQ(unnamed[0].warnings, std::vector<std::string>{"the device average's domain voltage has no noise correction"});
  // The layer-2 average runs in power, so it drops the correction whatever the detector.
  rfbench::measure::Provenance const plain{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                           .device_trace_mode = "", .average_domain = ""};
  auto const layered = markers_with(input, {noise}, plain, 0, TraceMode::average);
  ASSERT_TRUE(layered[0].noise.has_value());
  EXPECT_NEAR(layered[0].noise.value(), -130.0, 1e-2);
}

TEST(Measure, ANoiseMarkerCarriesNoDensityOnAHeldTraceAPlainUnitOrAComplexChannel) {
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                    .device_trace_mode = "", .average_domain = ""};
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
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample",
                                    .device_trace_mode = "", .average_domain = ""};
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
  added.markers = {noise, marker("m2", MarkerKind::min), marker("m3", MarkerKind::peak_left, "m1"),
                   marker("m4", MarkerKind::peak_right, "m1")};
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
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"),
                      marker("m3", MarkerKind::ndb, "m1")};
  settings.memory_math = "MEM1";
  Memory memory;
  Processor processor{settings};
  std::vector<float> values(10001);
  for (auto [index, value] : std::views::enumerate(values)) {
    value = static_cast<float>(-100.0 + (50.0 * std::exp(-std::pow((static_cast<double>(index) - 5000.0) / 50.0, 2))));
  }
  constexpr int frames = 50;
  auto const begin = std::chrono::steady_clock::now();
  for (int sequence = 1; sequence <= frames; ++sequence) {
    ASSERT_TRUE(processor.process(frame(values, "dBm", static_cast<std::uint64_t>(sequence)), tags, 1, &memory)
                    .has_value());
    if (sequence == 1) {
      memory.slots[0] = processor.last_processed(); // the store: the first frame into MEM1
    }
  }
  double const per_frame_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / frames;
  std::cout << "10001 points, average, 3 markers and the math: " << per_frame_ms << " ms per frame\n";
  EXPECT_LT(per_frame_ms, 10.0); // 100 frames/s; the frame building above is counted too
}

// A frame of one complex channel on a grid from 0 to count − 1.
std::shared_ptr<Frame const> complex_frame(std::vector<std::complex<float>> values, std::uint64_t sequence = 1) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(values.size());
  out->x = device::Axis{.points = device::Grid{.start = 0, .stop = static_cast<double>(count - 1), .count = count},
                        .unit = "Hz"};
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
  Settings const old = mode(TraceMode::clear_write); // no memory_math, no marker trace: a settings object saved before Q6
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

} // namespace
