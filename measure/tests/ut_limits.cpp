#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

TEST(Measure, AnUpperLineFailsWhereTheLevelIsAboveIt) {
  // Every point fails by 10 dB, and the worst margin is the first one.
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
  EXPECT_EQ(result->limits->passed, false);
}

TEST(Measure, ALowerLineFailsWhereTheLevelIsBelowIt) {
  // The −50 lower line over the −40 trace passes by 10 dB; the −30 line fails every point.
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
  EXPECT_EQ(result->limits->passed, true);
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
  // The margin falls from 10 to −10 and goes negative at x 3 and 4, one range.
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
  // At x 251 the log line stands at −40 − 20·log(251)/log(1001) ≈ −56 and the linear one at −45: the trace's −45 fails only the
  // log line, by 11 dB.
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
  // The −10 dB line over the −30 reference level stands at −40. Without the reference level the line is skipped with a reason
  // and the verdict stays pass.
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
  ASSERT_TRUE(line->shift.has_value());
  EXPECT_EQ(line->shift->y, -30.0);
  // A level calibration moved the trace to dBm by 20 dB: the reference level moves with it.
  auto calibrated = provenance;
  calibrated.emplace_back("level_calibration.trace[1]", device::Value{20.0});
  Processor moved{processor.settings()};
  auto const over = moved.process(frame({-35, -45, -55}, "dBm", 1, 0, 2, calibrated), tags, 1);
  ASSERT_TRUE(over.has_value() && over->limits.has_value());
  EXPECT_DOUBLE_EQ(over->limits->lines[0].worst_margin.value_or(0), 15.0);
  EXPECT_EQ(over->limits->lines[0].shift.value_or(rfbench::measure::LimitPoint{}).y, -10.0);
  Processor without{processor.settings()};
  auto const skipped = without.process(frame({-35, -45, -55}), tags, 1);
  ASSERT_TRUE(skipped.has_value());
  auto const *const second = only_line(*skipped);
  ASSERT_TRUE(second != nullptr);
  EXPECT_FALSE(second->evaluated);
  EXPECT_EQ(second->reason, "the device reports no reference level");
  EXPECT_FALSE(skipped->limits->passed.has_value());
}

TEST(Measure, AStepOfARelativeLineIsFoundThroughTheRoundingOfItsShift) {
  device::Schema tags;
  device::Parameter ref;
  ref.id = "ref_level";
  ref.type = device::Type::real;
  ref.tag = "spectrum.ref_level";
  tags.parameters = {ref};
  for(int tenths = 1; tenths < 100; ++tenths) {
    double const level = -tenths / 10.0;
    auto line = limit_line("L1", {{0, -0.1}, {1, -0.1}, {1, -20.3}, {2, -20.3}});
    line.relative = true;
    line.unit = "dB";
    line.reference = "ref_level";
    Processor processor{with_limits({line})};
    auto const result = processor.process(frame({-90, -15, -90}, "dBm", 1, 0, 2, {{"ref_level", device::Value{level}}}), tags, 1);
    ASSERT_TRUE(result.has_value() && result->limits.has_value());
    auto const &pieces = result->limits->lines[0].segments;
    EXPECT_GT(pieces[0].margin.value_or(-1), 0) << level;
    EXPECT_LT(pieces[2].margin.value_or(1), 0) << level;
  }
}

TEST(Measure, ARelativeLineIgnoresItsFormat) {
  // A relative line compares in log mag dB whatever its format field says.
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
  // A channel in watts carries no dB scale, so the relative line is skipped with a reason and the verdict stays pass.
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
  EXPECT_FALSE(result->limits->passed.has_value());
}

TEST(Measure, ARelativeLineFollowsAMarkerAndShiftsWithIt) {
  // The line's points are offsets from marker m1, 10 dB below it: when the tone moves to x 3 the line moves too.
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
  // The marker sits on trace[2], the line's target is trace[1]: the line is skipped with a reason.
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
  EXPECT_FALSE(result->limits->passed.has_value());
}

TEST(Measure, ALineWithAnotherUnitIsSkippedWithAReason) {
  // The line's unit is not the trace's: skipped with a reason, never compared.
  Processor processor{with_limits({limit_line("L1", {{0, -50}, {4, -50}}, "dBµV")})};
  auto const result = processor.process(frame({-40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "the line's unit is not the trace's unit");
  EXPECT_FALSE(result->limits->passed.has_value());
}

TEST(Measure, AComplexChannelIsComparedAtItsDbMagnitude) {
  // 10·log10(re² + im²) against the −10 dB line: the 0 dB point fails, the −20 and −40 ones pass.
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
  // The line covers x 0…1 only: extrapolating it to x 4 would fail those points.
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
  EXPECT_EQ(result->limits->passed, false); // the first line fails, the second takes no part
}

TEST(Measure, TheLimitLinesAreChecked) {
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
    line.trace_no = 13;
    return line;
  }(limit_line("L1", {{0, 0}, {1, 0}}))});
  EXPECT_EQ(rfbench::measure::check(bad_trace, channels).value_or(""), "limit L1: trace_no is not within 1-12");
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

TEST(Measure, ALimitLineInMagReOrImComparesThatPartOfTheValue) {
  // 0.5 + 0.25j against an upper line at 1: the margin is what each format leaves below it.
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
  // The marker sits on |Γ| = 0.5 (−6.02 dB), the line 3 dB above it.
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

TEST(Measure, EachPieceOfALimitLineHasItsStateHeldAgainstTheFrameBefore) {
  using rfbench::measure::LineState;
  // The line's pieces hold x 0, 1 and 2; a level of 0 dB stays 10 dB under, at 3 dB under and 2 dB over the middle one.
  Processor processor{with_limits({limit_line("L1", {{-0.5, 10}, {0.5, 10}, {0.5, 3}, {1.5, 3}, {1.5, -2}, {2.5, -2}})})};
  auto const pieces = [&](float middle) {
    auto const result = processor.process(frame({0, middle, 0}), schema(), 1);
    std::vector<std::optional<LineState>> out;
    for(auto const &piece : only_line(*result)->segments) {
      out.push_back(piece.state);
    }
    return out;
  };
  std::optional<LineState> const none;
  EXPECT_EQ(pieces(0), (std::vector{std::optional{LineState::pass}, none, std::optional{LineState::close}, none, std::optional{LineState::fail}}));
  EXPECT_EQ(pieces(4)[2], LineState::fail);
  EXPECT_EQ(pieces(2.5)[2], LineState::fail); // 0.5 dB under again: not enough
  EXPECT_EQ(pieces(1.5)[2], LineState::close);
  processor.reset();
  EXPECT_EQ(pieces(2.5)[2], LineState::close);
}

TEST(Measure, APhaseLimitLineFailsWhereThePhaseIsAboveIt) {
  // 0°, 90° and 180° against the upper 45° line: the worst margin is −135° at x 2.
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
  EXPECT_EQ(result->limits->passed, false);
}

TEST(Measure, AFormatOnARealChannelIsSkippedWithAReason) {
  // The phase format needs a complex channel.
  Settings settings = with_limits({limit_line("L1", {{0, 45}, {2, 45}}, "°")});
  settings.limits[0].format = rfbench::measure::SFormat::phase;
  Processor processor{std::move(settings)};
  auto const result = processor.process(frame({-40, -40, -40}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_FALSE(line->evaluated);
  EXPECT_EQ(line->reason, "the format needs a complex channel");
  EXPECT_FALSE(result->limits->passed.has_value());
}

TEST(Measure, ADelayLimitLineComparesTheGroupDelay) {
  // −360·x·1 ns per x step: every point's delay is 1 ns, so the upper 0.5 ns line fails everywhere and the lower one passes.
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
  // |Γ| 1, 0.1 and 0.5 are 0, −20 and −6.02 dB: both bands measure 20 dB, the first fails its 19, the second passes its 21; a
  // band beyond the trace holds no points.
  auto const input = complex_frame({{1, 0}, {0.1F, 0}, {0.5F, 0}});
  Settings settings;
  settings.ripple = {rfbench::measure::RippleTableSpec{
      .id = "R1", .name = "test", .trace_no = 1, .format = rfbench::measure::SFormat::logmag, .bands = {{0, 1, 19}, {0, 2, 21}, {5, 6, 0}}}};
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->ripple.has_value());
  EXPECT_EQ(result->ripple->passed, false);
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

TEST(Measure, AnUnwrappedPhaseLimitLineComparesTheUnwrappedPhase) {
  // The unwrapped phase reaches −360°: the upper −100° line fails at the two points above it; wrapped it would fail all five.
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
  // |Γ| = 1.2 is SWR +∞, a level that takes part: the upper 3 line fails with a −inf margin; |Γ| = 0.5 is SWR 3 and passes.
  auto const input = complex_frame({{1.2F, 0}, {0.5F, 0}});
  Settings settings = with_limits({limit_line("L1", {{0, 3}, {1, 3}}, "")});
  settings.limits[0].format = rfbench::measure::SFormat::swr;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const *const line = only_line(*result);
  ASSERT_TRUE(line != nullptr);
  EXPECT_TRUE(line->evaluated); // the +∞ point takes part
  EXPECT_FALSE(line->passed);
  ASSERT_TRUE(line->worst_margin.has_value());
  EXPECT_TRUE(std::isinf(line->worst_margin.value()) && line->worst_margin.value() < 0);
  EXPECT_DOUBLE_EQ(line->worst_x, 0.0);
  EXPECT_EQ(line->unit, "");
  ASSERT_EQ(line->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(line->ranges[0].start, 0.0);
  EXPECT_DOUBLE_EQ(line->ranges[0].end, 0.0);
  EXPECT_EQ(result->limits->passed, false);
}

TEST(Measure, ARippleBandHoldingSwrAtOrAboveOneMeasuresInfinity) {
  // Every point at |Γ| ≥ 1: an infinite ripple, not a band without points.
  auto const input = complex_frame({{1.0F, 0}, {1.2F, 0}});
  Settings settings;
  settings.ripple = {
      rfbench::measure::RippleTableSpec{.id = "R1", .name = "", .trace_no = 1, .format = rfbench::measure::SFormat::swr, .bands = {{0, 1, 0.5}}}};
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->ripple.has_value());
  EXPECT_EQ(result->ripple->passed, false);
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
  // A 100 ns delay on 1…9 MHz: the unwrapped phase falls 36° per MHz.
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

TEST(Measure, AComplexPointWithoutAValueGivesNoPassToALineOrABand) {
  float const none = std::numeric_limits<float>::quiet_NaN();
  auto const run = [](std::vector<std::complex<float>> const &values, double line_stop, std::optional<std::uint32_t> swept = std::nullopt) {
    Settings settings = with_limits({limit_line("L1", {{0, -3}, {line_stop, -3}}, "dB")});
    settings.ripple = {{.id = "R1", .name = "", .bands = {{.f1 = 0, .f2 = line_stop, .max = 1}}}};
    Processor processor{std::move(settings)};
    auto input = std::make_shared<Frame>(*complex_frame(values));
    input->swept = swept;
    return processor.process(input, schema(), 1).value();
  };
  // -20 dB everywhere: under the -3 dB line, with no ripple.
  for(std::complex<float> const hole : {std::complex<float>{none, 0}, std::complex<float>{0, none}}) {
    auto const inside = run({{0.1F, 0}, {0.1F, 0}, hole}, 2);
    EXPECT_FALSE(inside.limits.value().lines.at(0).evaluated);
    EXPECT_FALSE(inside.ripple.value().tables.at(0).evaluated);
    auto const outside = run({{0.1F, 0}, {0.1F, 0}, hole}, 1);
    EXPECT_TRUE(outside.limits.value().lines.at(0).evaluated);
    EXPECT_TRUE(outside.ripple.value().tables.at(0).evaluated);
  }
  // A failure beside the gap stands: 0 dB is over the line and 20 dB of ripple.
  auto const failing = run({{1, 0}, {0.1F, 0}, {none, none}}, 2);
  EXPECT_TRUE(failing.limits.value().lines.at(0).evaluated);
  EXPECT_FALSE(failing.limits.value().lines.at(0).passed);
  EXPECT_TRUE(failing.ripple.value().tables.at(0).evaluated);
  EXPECT_FALSE(failing.ripple.value().tables.at(0).passed);
  // A running sweep is not judged as passed before the line was swept.
  auto const running = run({{0.1F, 0}, {none, none}, {none, none}}, 2, 1);
  EXPECT_FALSE(running.limits.value().lines.at(0).evaluated);
  EXPECT_FALSE(running.limits.value().passed.has_value());
}

TEST(Measure, ADelayLineBesideAGapIsNotPassed) {
  // The delay at x 1 reads over the gap at x 2, which lies past the line's end.
  Settings settings = with_limits({limit_line("L1", {{0, 1}, {1, 1}}, "s")});
  settings.limits[0].format = rfbench::measure::SFormat::delay;
  settings.delay_aperture = {.value = 1};
  Processor processor{std::move(settings)};
  float const none = std::numeric_limits<float>::quiet_NaN();
  auto const result = processor.process(complex_frame({{1, 0}, {1, 0}, {none, none}}), schema(), 1).value();
  EXPECT_FALSE(result.limits.value().lines.at(0).evaluated);
}

TEST(Measure, ALogLineIsLinearInTheLogOfXAndARelativeLinesGapMovesWithItsMarker) {
  Settings log_line = with_limits({limit_line("L1", {{10, -40}, {1000, -60}})});
  log_line.limits[0].interp = rfbench::measure::LimitInterp::log;
  Processor log_processor{std::move(log_line)};
  auto const at_100 = log_processor.process(points_frame({100}, {-45}), schema(), 1).value();
  EXPECT_NEAR(at_100.limits.value().lines.at(0).worst_margin.value(), -5.0, 1e-9); // the line stands at −50

  // One point either side of the marker at x 3; the point at x 2 has no value.
  Settings relative = with_limits({limit_line("L1", {{-1, 0}, {1, 0}}, "dB")});
  relative.limits[0].relative = true;
  relative.limits[0].reference = "m1";
  relative.markers = {marker("m1", MarkerKind::x)};
  relative.markers[0].x = 3;
  Processor processor{std::move(relative)};
  auto const out = processor.process(frame({0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0}), schema(), 1).value();
  EXPECT_FALSE(out.limits.value().lines.at(0).evaluated);
}

TEST(Measure, AMaskGivesEverySegmentItsWorstMargin) {
  // The carrier 40...60 Hz is 20 Hz of -20 dBm per Hz: -6.990 dBm.
  std::vector<std::pair<std::size_t, float>> points{{30, -30.0F}, {70, -40.0F}, {85, -55.0F}, {86, -55.0F}, {87, -55.0F}};
  for(std::size_t at = 40; at <= 60; ++at) {
    points.emplace_back(at, -20.0F);
  }
  auto spec = spec_of("sem", R"({"start":40,"stop":60,"segments":[
    {"start":15,"stop":25,"from":"carrier","level":-30,"unit":"dBc"},
    {"start":30,"stop":45,"from":"carrier","side":"upper","level":-50,"unit":"abs","bandwidth":3},
    {"start":60,"stop":70,"from":"carrier","level":0,"unit":"abs"}]})");
  auto const result = measurement_of(mask_trace(points), spec);
  EXPECT_NEAR(row(result, "reference").value.value_or(0), -6.990, 0.001);
  EXPECT_NEAR(row(result, "segment1").limit.value_or(0), -36.990, 0.001);
  EXPECT_NEAR(row(result, "segment1").x.value_or(0), 30.0, 1e-9);
  EXPECT_NEAR(row(result, "segment1").margin.value_or(0), -6.990, 0.001);
  EXPECT_EQ(row(result, "segment1").passed, false);
  // Three points of -55 dBm in 3 Hz: -50.229 dBm.
  EXPECT_NEAR(row(result, "segment2").x.value_or(0), 86.0, 1e-9);
  EXPECT_NEAR(row(result, "segment2").margin.value_or(0), 0.229, 0.001);
  EXPECT_EQ(row(result, "segment2").passed, true);
  EXPECT_EQ(row(result, "segment3").reason, "outside span");
  EXPECT_FALSE(row(result, "segment3").margin.has_value());
  EXPECT_EQ(result.passed, false);
  EXPECT_NEAR(result.value.value_or(0), -6.990, 0.001);

  // Against the peak (-20 dBm) the first limit is -50 dBm; without the failing segment the unseen one leaves no verdict.
  spec.fields["reference"] = "peak";
  EXPECT_NEAR(row(measurement_of(mask_trace(points), spec), "segment1").limit.value_or(0), -50.0, 0.001);
  spec.fields["segments"].erase(0);
  EXPECT_FALSE(measurement_of(mask_trace(points), spec).passed.has_value());
  spec.fields["segments"].erase(1);
  EXPECT_EQ(measurement_of(mask_trace(points), spec).passed, true);
}

TEST(Measure, ASpuriousSearchListsThePeaksByMargin) {
  auto const input = mask_trace({{20, 0.0F}, {40, -40.0F}, {55, -62.0F}, {70, -45.0F}});
  auto spec = spec_of("spurious", R"({"ranges":[{"start":0,"stop":60,"level":-50},{"start":60,"stop":100,"level":-40}],
                                     "margin":10,"exclude":2})");
  auto const result = measurement_of(input, spec);
  EXPECT_NEAR(row(result, "spur1").x.value_or(0), 40.0, 1e-9);
  EXPECT_NEAR(row(result, "spur1").margin.value_or(0), -10.0, 1e-5);
  EXPECT_EQ(row(result, "spur1").label, "Spur 1 R1 H2");
  EXPECT_NEAR(row(result, "spur2").x.value_or(0), 70.0, 1e-9);
  EXPECT_NEAR(row(result, "spur2").margin.value_or(0), 5.0, 1e-5);
  EXPECT_EQ(row(result, "spur2").label, "Spur 2 R2");
  EXPECT_FALSE(row(result, "spur3").value.has_value());
  EXPECT_EQ(result.passed, false);
  EXPECT_NEAR(result.value.value_or(0), -10.0, 1e-5);
  // The limit's line leaves out what is excluded around the carrier.
  ASSERT_EQ(result.art.limits.size(), 3U);
  EXPECT_EQ(result.art.limits[0].to, 18);
  EXPECT_EQ(result.art.limits[1].from, 22);
  EXPECT_EQ(result.art.limits[1].to, 60);
  spec.fields["peaks"] = 1;
  auto const first = measurement_of(input, spec);
  EXPECT_EQ(first.art.marks.size(), 1U);
  EXPECT_EQ(row(first, "found").value, std::optional{2.0});
  // A range the span does not cover leaves no pass.
  spec.fields["ranges"] = nlohmann::json::parse(R"([{"start":60,"stop":200,"level":-40}])");
  auto const partly = measurement_of(input, spec);
  EXPECT_FALSE(partly.passed.has_value());
  EXPECT_EQ(partly.warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "range 1 is partly outside span"}));
}

TEST(Measure, ASpuriousRangeWithAGapDoesNotPass) {
  // Nothing at 0...9 Hz; a spur at 50 Hz, 20 dB over the limit.
  std::vector<std::pair<std::size_t, float>> points{{50, -30.0F}};
  for(std::size_t at = 0; at < 10; ++at) {
    points.emplace_back(at, std::numeric_limits<float>::quiet_NaN());
  }
  auto const input = mask_trace(points);
  // With a bandwidth above the RBW the spur behind the gap is still seen: -30 dBm in one 1 Hz cell and two cells of -80 dBm.
  auto const wide = measurement_of(input, spec_of("spurious", R"({"ranges":[{"start":20,"stop":100,"level":-50,"bandwidth":3}]})"));
  EXPECT_NEAR(row(wide, "range1").margin.value_or(0), -20.0, 1e-3);
  EXPECT_EQ(wide.passed, false);
  auto const holed = measurement_of(input, spec_of("spurious", R"({"ranges":[{"start":0,"stop":40,"level":-50}]})"));
  EXPECT_FALSE(holed.passed.has_value());
  EXPECT_EQ(row(holed, "range1").reason, "has points without a value");
  EXPECT_EQ(holed.warnings,
            (std::vector<std::string>{"points without a value are skipped", "no ENBW ratio, using 1", "range 1 has points without a value"}));
}

TEST(Measure, ASpurAtTheEdgeOfARangeIsListed) {
  // A skirt that falls from 25 Hz on: at the range's first point, 30 Hz, it is 10 dB over the limit and no peak.
  std::vector<std::pair<std::size_t, float>> points;
  for(std::size_t at = 25; at <= 40; ++at) {
    points.emplace_back(at, -30.0F - (2.0F * static_cast<float>(at - 25)));
  }
  auto const result = measurement_of(mask_trace(points), spec_of("spurious", R"({"ranges":[{"start":30,"stop":100,"level":-50}]})"));
  EXPECT_NEAR(row(result, "spur1").x.value_or(0), 30.0, 1e-9);
  EXPECT_NEAR(row(result, "range1").margin.value_or(0), -10.0, 1e-5);
  EXPECT_EQ(result.passed, false);
}

TEST(Measure, ASpuriousLineIsJudgedInTheBandwidthOfItsRange) {
  // -55 dBm per 1 Hz from 10 to 90 Hz is -45 dBm in 10 Hz: 5 dB over, for the row and for its line.
  std::vector<std::pair<std::size_t, float>> points;
  for(std::size_t at = 10; at <= 90; ++at) {
    points.emplace_back(at, -55.0F);
  }
  auto const result = measurement_of(mask_trace(points), spec_of("spurious", R"({"ranges":[{"start":30,"stop":70,"level":-50,"bandwidth":10}]})"));
  EXPECT_NEAR(row(result, "range1").margin.value_or(0), -5.0, 1e-4);
  ASSERT_EQ(result.art.limits.size(), 1U);
  EXPECT_NEAR(result.art.limits[0].margin.value_or(0), -5.0, 1e-4);
}

TEST(Measure, ALimitInDbcHasNoVerdictAgainstACarrierWindowPartlyOutsideTheSpan) {
  auto const mask = measurement_of(mask_trace({{90, -20.0F}}),
                                   spec_of("sem", R"({"start":80,"stop":120,"segments":[{"start":30,"stop":50,"level":-10,"unit":"dBc"}]})"));
  EXPECT_TRUE(row(mask, "segment1").partial);
  EXPECT_FALSE(row(mask, "segment1").passed.has_value());
  EXPECT_FALSE(mask.passed.has_value());
  EXPECT_FALSE(mask.value.has_value());
  auto const aclr =
      measurement_of(mask_trace({{5, -20.0F}}), spec_of("aclr", R"({"start":-10,"stop":10,"adjacent":[{"offset":40,"bandwidth":10,"limit":-10}]})"));
  EXPECT_TRUE(row(aclr, "a1_upper_rel").partial);
  EXPECT_FALSE(row(aclr, "a1_upper_rel").passed.has_value());
}

TEST(Measure, AtAStepOfALimitTheStricterSideCounts) {
  // Spurious: -40 dBm at 50 Hz, where a -36 dBm range and a -54 dBm range meet.
  auto const spurs = measurement_of(mask_trace({{50, -40.0F}}),
                                    spec_of("spurious", R"({"ranges":[{"start":0,"stop":50,"level":-36},{"start":50,"stop":100,"level":-54}]})"));
  EXPECT_NEAR(row(spurs, "range2").margin.value_or(0), -14.0, 1e-5);
  EXPECT_EQ(spurs.passed, false);
  // A line with a step at 50 Hz: -40 dBm there is 14 dB over an upper line, and 10 dB under a lower line that steps up to -30 there.
  Settings settings = mode(TraceMode::clear_write);
  rfbench::measure::LimitSpec line{
      .id = "l1", .name = "step", .unit = "dBm", .channel = {}, .reference = {}, .points = {{0, -36}, {50, -36}, {50, -54}, {100, -54}}};
  settings.limits = {line};
  line.id = "l2";
  line.kind = rfbench::measure::LimitKind::lower;
  line.points = {{0, -90}, {50, -90}, {50, -30}, {51, -90}, {100, -90}};
  settings.limits.push_back(line);
  Processor processor{settings};
  auto const result = processor.process(mask_trace({{50, -40.0F}}), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->limits.has_value());
  EXPECT_NEAR(result->limits->lines[0].worst_margin.value_or(0), -14.0, 1e-5);
  EXPECT_NEAR(result->limits->lines[1].worst_margin.value_or(0), -10.0, 1e-5);
  // The side it breaks is the one that fails.
  auto const &pieces = result->limits->lines[0].segments;
  EXPECT_GT(pieces[0].margin.value_or(-1), 0);
  EXPECT_NEAR(pieces[2].margin.value_or(0), -14.0, 1e-5);
}

TEST(Measure, ASweepUnderWayAndANewLineLeaveNoStateOnTheLimitLines) {
  Settings settings = mode(TraceMode::clear_write);
  settings.limits = {{.id = "l1", .name = "top", .unit = "dBm", .channel = {}, .reference = {}, .points = {{0, -10}, {10, -10}}}};
  Processor processor{settings};
  auto const state_of = [&processor](std::shared_ptr<Frame const> const &input) {
    return processor.process(input, schema(), 1).value().limits.value().lines[0].segments[0].state;
  };
  EXPECT_EQ(state_of(frame({-9, -9}, "dBm", 1, 0, 10)), rfbench::measure::LineState::fail);
  auto partial = std::make_shared<Frame>(*frame({-40, -40}, "dBm", 2, 0, 10));
  partial->swept = 1;
  EXPECT_EQ(state_of(partial), rfbench::measure::LineState::pass);
  // 0.5 dB under the line: within the hysteresis of the failing sweep.
  EXPECT_EQ(state_of(frame({-10.5F, -10.5F}, "dBm", 3, 0, 10)), rfbench::measure::LineState::fail);
  settings.limits[0].points = {{0, -10.25}, {10, -10.25}};
  processor.configure(settings);
  EXPECT_EQ(state_of(frame({-10.5F, -10.5F}, "dBm", 4, 0, 10)), rfbench::measure::LineState::close);
}

TEST(Measure, AChangedDeviceSettingForgetsWhatTheFrameBeforeHeld) {
  auto const sweep_of = [](float level, std::size_t top, double att, double stop, std::uint64_t sequence) {
    std::vector<float> levels(11, level);
    levels[top] += 0.1F;
    return frame(std::move(levels), "dBm", sequence, 0, stop, {{"rbw", 1.0}, {"att", att}});
  };
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = spec_of("channel_power", R"({"start":0,"stop":10,"limit":-10.5})");
  settings.limits = {limit_line("l1", {{0, -20.5}, {10, -20.5}})};
  settings.markers = {marker("m1", MarkerKind::peak)};
  settings.markers.front().track = false;
  // Another attenuation, another span, and none: -10 dBm fails at -10.5, -11.1 dBm is only 0.6 dB under it.
  for(auto const &[att, stop, kept] : {std::tuple{20.0, 10.0, false}, std::tuple{10.0, 10.5, false}, std::tuple{10.0, 10.0, true}}) {
    Processor processor{settings};
    auto const first = processor.process(sweep_of(-20.0F, 3, 10.0, 10, 1), schema(), 1).value();
    ASSERT_EQ(first.measurement.value().passed, false);
    auto partial = std::make_shared<Frame>(*sweep_of(-30.0F, 3, 30.0, 10, 2));
    partial->swept = 1;
    std::ignore = processor.process(partial, schema(), 1);
    auto const next = processor.process(sweep_of(-21.1F, 7, att, stop, 3), schema(), 1).value();
    EXPECT_EQ(next.measurement.value().passed, !kept) << att << ' ' << stop;
    EXPECT_EQ(next.limits.value().lines[0].segments[0].state, kept ? rfbench::measure::LineState::fail : rfbench::measure::LineState::close)
        << att << ' ' << stop;
    if(stop == 10.0) {
      EXPECT_DOUBLE_EQ(next.markers.front().x, 3.0) << att;
    }
  }
}

} // namespace
