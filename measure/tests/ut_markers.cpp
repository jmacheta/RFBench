#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

// With a full provenance, for the noise density.
std::vector<Readout> markers_with(std::shared_ptr<Frame const> const &input, std::vector<MarkerSpec> const &specs,
                                  rfbench::measure::Provenance const &prov, double excursion = 0, TraceMode trace_mode = TraceMode::clear_write) {
  auto [tags, with_values] = with_prov(input, prov);
  return rfbench::measure::evaluate_markers(*with_values, tags, specs, places_of(specs, *with_values, trace_mode), excursion);
}

TEST(Measure, APeakIsRefinedByTheParabolaThroughItsNeighbours) {
  // −(x − 5.3)² at x = 0 … 10: the parabola's vertex is the true peak.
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
  // The peak at x 3 rises 6.5 dB above the dip at x 2: it counts at 6 dB and not at 7 dB. The bump at x 6 rises at most 4 dB.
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
  // Noise of ±1 dB: next peak finds a noise peak without excursion and nothing at 6 dB.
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
  // The tracking marker follows, the other one stays and reads the level at its x.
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
  // Its search runs again.
  settings.markers[1].track = true;
  processor.configure(settings);
  settings.markers[1].track = false;
  processor.configure(settings);
  EXPECT_DOUBLE_EQ(processor.process(frame({-50, -45, -50, -10, -50}, "dBm", 5), tags, 1)->markers[1].x, 3.0);
}

TEST(Measure, NDbDownInterpolatesBothSidesLinearly) {
  // −3 dB is crossed halfway between x 1 (−2) and x 0 (−4), and a quarter of the way from x 3 (−1) to x 4 (−9).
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
  EXPECT_EQ(readouts[1].dy_unit, "dB");
  // A unit without a power scale: the plain difference, in that unit.
  auto const plain =
      markers(frame({0, 5000, 0, 8000, 0}, "Hz"), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1", 3, "m1")});
  EXPECT_NEAR(plain[1].dy.value(), -3000.0, 1e-9);
  EXPECT_EQ(plain[1].dy_unit, "Hz");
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
  // (x − 3.7)²: the parabola's vertex is the true minimum.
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
  // Peaks at x 1 (−20), 3 (−10) and 5 (−30).
  auto const input = frame({-50, -20, -50, -10, -50, -30, -50});
  auto const readouts =
      markers(input, {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_right, "m1"), marker("m3", MarkerKind::peak_left, "m1")},
              std::nullopt, 0);
  EXPECT_NEAR(readouts[0].x, 3.0, 1e-9);
  EXPECT_NEAR(readouts[1].x, 5.0, 1e-9);
  EXPECT_NEAR(readouts[2].x, 1.0, 1e-9);
}

TEST(Measure, PeakLeftSkipsAPeakThatDoesNotRiseByTheExcursion) {
  // The only peak left of the highest is at x 1; its dip (x 0, −21) is 1 dB below it, so it stands out at 0 dB of excursion and
  // not at 2 dB.
  auto const input = frame({-21, -20, -24, -30, -10, -30});
  std::vector<MarkerSpec> const specs{marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_left, "m1")};
  auto const at_zero = markers(input, specs, std::nullopt, 0);
  ASSERT_TRUE(at_zero[1].found);
  EXPECT_GT(at_zero[1].x, 0.0);
  EXPECT_LT(at_zero[1].x, 4.0);
  EXPECT_FALSE(markers(input, specs, std::nullopt, 2)[1].found);
}

TEST(Measure, ANoiseMarkerReportsTheDensityForASampleDetector) {
  // No ENBW ratio reads as 1; a sample detector without averaging: C = 2.51.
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
  // Trace 1 is held by the device: only trace 2 has a noise density.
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
  rfbench::measure::Provenance const no_rbw{.rbw = std::nullopt, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const without = markers_with(input, {noise}, no_rbw);
  EXPECT_FALSE(without[0].noise.has_value());
  EXPECT_EQ(without[0].warnings, std::vector<std::string>{"the device reports no RBW"});
  // 0 is as missing: no result without an RBW, the ratio 1 with a warning.
  rfbench::measure::Provenance const zero_rbw{.rbw = 0.0, .enbw_ratio = 1.0, .detector = "sample", .device_trace_mode = ""};
  auto const nothing = markers_with(input, {noise}, zero_rbw);
  EXPECT_FALSE(nothing[0].noise.has_value());
  EXPECT_EQ(nothing[0].warnings, std::vector<std::string>{"the device reports no RBW"});
  rfbench::measure::Provenance const zero_enbw{.rbw = 1000.0, .enbw_ratio = 0.0, .detector = "sample", .device_trace_mode = ""};
  auto const one = markers_with(input, {noise}, zero_enbw);
  EXPECT_NEAR(one[0].noise.value_or(0), -127.49, 1e-2);
  EXPECT_EQ(one[0].warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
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
  inside.x = 1.4; // the nearest point is x 1
  MarkerSpec outside = marker("m2", MarkerKind::noise);
  outside.x = 9;
  rfbench::measure::Provenance const prov{.rbw = 1000.0, .enbw_ratio = std::nullopt, .detector = "sample", .device_trace_mode = ""};
  auto const readouts = markers_with(input, {inside, outside}, prov);
  EXPECT_NEAR(readouts[0].x, 1.0, 1e-9);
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
  noise_without_x.markers = {marker("m1", MarkerKind::noise)}; // x defaults to 0
  EXPECT_FALSE(rfbench::measure::check(noise_without_x, channels).has_value());
  Settings left_without_of = mode(TraceMode::clear_write);
  left_without_of.markers = {marker("m1", MarkerKind::peak_left)};
  EXPECT_TRUE(rfbench::measure::check(left_without_of, channels).has_value());
}

TEST(Measure, AFrameNoTraceProcessesIsNotCopied) {
  Processor processor{mode(TraceMode::clear_write)};
  auto const raw = frame({-10, -20, -30}, "dBm", 1);
  auto const shown = processor.process(raw, schema(), 1);
  ASSERT_TRUE(shown.has_value());
  EXPECT_EQ(shown->frame, raw);
  EXPECT_EQ(shown->traces.size(), 1);
  // Its view keeps the values.
  processor.configure(mode(TraceMode::view));
  auto const frozen = processor.process(frame({-1, -2, -3}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(frozen.has_value());
  EXPECT_EQ(std::get<std::vector<float>>(frozen->frame->channels.front().data), (std::vector<float>{-10, -20, -30}));
}

TEST(Measure, AReferenceThatNamesNoEarlierMarkerIsRefused) {
  // `reference` must be the id of an earlier marker.
  std::vector<device::Id> const channels{"trace[1]"};
  Settings reference = mode(TraceMode::clear_write);
  reference.markers = {marker("m1", MarkerKind::peak, "", 3, "m9")};
  EXPECT_EQ(rfbench::measure::check(reference, channels).value_or(""), "marker m1: reference names no earlier marker");
}

TEST(Measure, AnXMarkerWithANonFiniteXIsRefused) {
  std::vector<device::Id> const channels{"trace[1]"};
  Settings infinite = mode(TraceMode::clear_write);
  MarkerSpec x_marker = marker("m1", MarkerKind::x);
  x_marker.x = std::numeric_limits<double>::infinity();
  infinite.markers = {x_marker};
  EXPECT_EQ(rfbench::measure::check(infinite, channels).value_or(""), "marker m1: x is not a finite number");
}

TEST(Measure, APeakRightOfTheHighestPeakAndPeakLeftOfTheLowestEdgeAreNotFound) {
  // No peak is left on their side.
  auto const falling = markers(frame({-10, -20, -30}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_right, "m1")});
  EXPECT_TRUE(falling[0].found);
  EXPECT_FALSE(falling[1].found);
  auto const rising = markers(frame({-30, -20, -10}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::peak_left, "m1")});
  EXPECT_TRUE(rising[0].found);
  EXPECT_FALSE(rising[1].found);
}

TEST(Measure, AMarkerOfAMarkerThatIsNotFoundIsNotFound) {
  MarkerSpec outside = marker("m1", MarkerKind::x);
  outside.x = 1e9; // beyond the frame's x range of 0..2 Hz
  // A search from x = 0 would find the peak at x = 2.
  auto const readouts = markers(frame({-30, -20, -10}), {outside, marker("m2", MarkerKind::peak_right, "m1")});
  EXPECT_FALSE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found);
}

TEST(Measure, AMarkerOfAnotherChannelIsNotFound) {
  // An `of` that resolves to another channel is not found.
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
  // A number, whether the device sent an integer or a real.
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
  // When `of` is not a peak, next_peak takes the first peak below its level.
  MarkerSpec at_one = marker("m1", MarkerKind::x);
  at_one.x = 1;
  auto const readouts = markers(frame({-5, -20, -10, -30, -25}), {at_one, marker("m2", MarkerKind::next_peak, "m1")});
  ASSERT_TRUE(readouts[1].found);
  EXPECT_EQ(readouts[1].x, 4.0); // the first of the peaks below -20 (-5 and -10 are above it)
}

TEST(Measure, ANextPeakDoesNotCountAPeakThatRisesAboveItBeforeItFalls) {
  // A side counts only when the level falls E below the peak before it rises above the peak.
  auto const readouts =
      markers(frame({-40, -5, -12, -10, -30}), {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1")}, std::nullopt, 6);
  ASSERT_TRUE(readouts[0].found);
  EXPECT_FALSE(readouts[1].found); // the peak at -10 has -5 above it on its left, before the -40 that would fall 6 dB
}

TEST(Measure, APeakRightIsTheNearestPeakThatStandsOut) {
  MarkerSpec at_zero = marker("m1", MarkerKind::x);
  at_zero.x = 0;
  auto const readouts = markers(frame({-30, -10, -30, -5, -30}), {at_zero, marker("m2", MarkerKind::peak_right, "m1")}, std::nullopt, 6);
  ASSERT_TRUE(readouts[1].found);
  EXPECT_EQ(readouts[1].x, 1.0); // the peak at -5 lies farther, at x = 3
}

TEST(Measure, AMarkerNamingAChannelReadsTheFirstDeliveredChannelWithThatId) {
  // The first delivered channel with that id.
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
  // The first tracking peak stays, each further one becomes a next_peak of the one before it; the chain never touches the delta
  // reference.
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
  // Markers on another trace, channel or memory do not join the chain.
  Settings settings;
  MarkerSpec on_trace_2 = marker("M1", MarkerKind::peak);
  on_trace_2.trace_no = 2;
  MarkerSpec on_memory = marker("M2", MarkerKind::peak);
  on_memory.memory = 1;
  MarkerSpec on_s21 = marker("M4", MarkerKind::peak);
  on_s21.channel = "s21";
  settings.markers = {marker("M0", MarkerKind::peak), on_trace_2, on_memory, marker("M3", MarkerKind::peak), on_s21};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[4].kind, MarkerKind::peak);
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::peak); // the first on trace 2
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::peak); // the first on the memory
  EXPECT_EQ(settings.markers[3].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[3].of, "M0");
}

TEST(Measure, AnOffMarkerCarriesNoReadout) {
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
  // An off marker carries no readout, but a marker placed relative to it still resolves.
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec off = marker("M1", MarkerKind::peak);
  off.enabled = false;
  settings.markers = {off, marker("M2", MarkerKind::next_peak, "M1")};
  Processor processor{settings};
  // Peaks −5 at x 1–3 and −10 at x 5–7 over a −30 valley: a plateau is placed at its middle, x = 2 and x = 6.
  auto const result = processor.process(frame({-30.0F, -5.0F, -5.0F, -5.0F, -30.0F, -10.0F, -10.0F, -10.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U); // only the on marker reads
  EXPECT_EQ(result->markers[0].id, "M2");
  ASSERT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].x, 6.0); // the peak below M1's
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(*result->markers[0].y, -10.0, 1e-3);
}

TEST(Measure, NDbDownEndsAtTheFirstPointAtOrBelowItsLevelAndReadsTheMiddle) {
  // Exactly −3 dB at x 2 and x 4, and the trace rises above it again beyond both.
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
  // The vertex is a sixth of a point towards the higher side, on that side's spacing.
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
    Settings settings = measured_settings({.id = "peak_table", .fields = {{"threshold", 0.0}}}); // a peak at the threshold counts
    settings.excursion = 6;
    Processor processor{std::move(settings)};
    std::vector<double> places;
    for(auto const &one : processor.process(measured(levels), schema(), 1).value().measurement.value().rows) {
      if(one.id != "threshold" && one.x.has_value()) {
        places.push_back(*one.x);
      }
    }
    return places;
  };
  EXPECT_EQ(peaks({-6, 0, -6}), std::vector<double>{1});
  EXPECT_EQ(peaks({-20, 0, -3, 0, -20}), (std::vector<double>{1, 3}));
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

TEST(Measure, ABandwidthBelowTheRbwIsWarnedOf) {
  auto const input = mask_trace({{50, -20.0F}});
  auto const mask = measurement_of(input, spec_of("sem", R"({"start":45,"stop":55,"segments":[{"start":20,"stop":30,"level":0,"bandwidth":0.5}]})"));
  EXPECT_TRUE(std::ranges::contains(mask.warnings, std::string{"segment 1: its bandwidth is below the RBW, the levels are read in the RBW"}));
  auto const spurs = measurement_of(input, spec_of("spurious", R"({"ranges":[{"start":0,"stop":100,"level":0,"bandwidth":0.5}]})"));
  EXPECT_TRUE(std::ranges::contains(spurs.warnings, std::string{"range 1: its bandwidth is below the RBW, the levels are read in the RBW"}));
  auto reflection = std::make_shared<Frame>(*complex_frame({{0.5F, 0}, {0.5F, 0}}));
  reflection->channels.front().id = "s11";
  auto const cable =
      rfbench::measure::evaluate_measurement(*reflection, schema(), spec_of("cable_loss", R"({"start":0,"stop":100})"), TraceMode::clear_write, 6);
  EXPECT_TRUE(std::ranges::contains(cable.warnings, std::string{"the window is partly outside the span"}));
}

} // namespace
