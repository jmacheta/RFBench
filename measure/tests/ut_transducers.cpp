#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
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

// cable at 100/1k/10k is 1/2/3 dB (log midpoint), pad 2/4/6 dB, preamp 10 dB.
std::vector<TransducerSpec> three_factors() {
  return {factor("cable", TransducerKind::loss, {{100, 1}, {10000, 3}}), factor("pad", TransducerKind::loss, {{10, 0}, {1000, 4}, {100000, 8}}),
          factor("preamp", TransducerKind::gain, {{100, 10}, {10000, 10}})};
}

std::vector<float> corrected_values(std::shared_ptr<Frame const> const &input, std::vector<TransducerSpec> const &chain) {
  auto const out = rfbench::measure::apply_transducers(input, schema(), chain);
  return std::get<std::vector<float>>(out.frame->channels.front().data);
}

std::shared_ptr<Frame const> measured_frame(std::vector<double> freqs, std::vector<float> values) {
  auto out = std::make_shared<Frame>(*points_frame(std::move(freqs), std::move(values)));
  out->provenance = {{"rbw", 1.0}};
  return out;
}

// 0 dB from 100 Hz to 1 kHz: every point above has no value.
std::vector<TransducerSpec> ends_at_1khz() { return {factor("cable", TransducerKind::loss, {{100, 0}, {1000, 0}})}; }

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
  EXPECT_EQ(without.warnings.at(0), "the device reports no center frequency");
}

TEST(Transducers, AChainLeftOffForTheAxisSaysWhy) {
  Settings settings;
  settings.transducers = three_factors();
  Processor processor{std::move(settings)};
  auto const result = processor.process(points_frame({0, 1, 2}, {-10, -20, -30}, "dBm", "dBm"), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->corrected);
  EXPECT_EQ(result->correction_warnings, std::vector<std::string>{"the transducer chain needs a frequency axis"});
  EXPECT_EQ(std::get<std::vector<float>>(result->frame->channels.front().data).at(0), -10);
  auto plane = std::make_shared<Frame>(*points_frame({1e6, 2e6}, {-10, -20}, "dBm", "Hz"));
  plane->y = plane->x;
  auto const two = rfbench::measure::apply_transducers(plane, schema(), three_factors());
  EXPECT_FALSE(two.applied);
  EXPECT_EQ(two.warnings.size(), 1U);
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
  EXPECT_EQ(loud->limits->passed, false);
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
  settings.measurement = spec_of("channel_power", R"({"start":100,"stop":1000})");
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
  memory.slots[0][0] = Memory::Slot{.frame = processor.last_processed()};
  settings.traces[1].mode = TraceMode::view;
  processor.configure(settings);
  (void)processor.process(input, schema(), 1, &memory);
  settings.transducers = {factor("horn", TransducerKind::antenna, {{1, 10}, {10000, 10}})};
  for(std::string const math : {"-T2", "+T2"}) {
    settings.traces[0].math = math;
    processor.configure(settings);
    auto const result = processor.process(input, schema(), 1, &memory);
    EXPECT_EQ(result->frame->channels[0].unit, "dBµV/m");
    EXPECT_EQ(result->frame->channels[1].unit, "dBm");
    EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -50, 1e-5);
    EXPECT_EQ(result->traces[0].math_reason, "the units of the two traces differ") << math;
    EXPECT_NEAR(values_of(*result)[0], 66.99, 1e-4);
  }
  settings.traces[0].math = "-T1M1";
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
  EXPECT_EQ(loud->ripple->passed, false);
}

TEST(Transducers, AGapEndsAPeaksSideLikeTheEndOfTheTrace) {
  Settings settings;
  settings.transducers = ends_at_1khz();
  settings.markers = {marker("M1", MarkerKind::peak), marker("M2", MarkerKind::next_peak)};
  settings.markers[1].of = "M1";
  settings.measurement = spec_of("peak_table");
  Processor processor{settings};
  auto const result = processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr);
  EXPECT_FALSE(result->markers[1].found);
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_EQ(result->measurement->art.marks.size(), 1U);
  EXPECT_EQ(result->measurement->warnings.at(0), "points without a value are skipped");
}

TEST(LevelOffset, MovesEveryLevelInItsUnitAndNamesItself) {
  Settings settings;
  settings.level_offset = 20;
  Processor processor{settings};
  auto const dbm = processor.process(measured_frame({100, 200}, {-30, -70}), schema(), 1, nullptr);
  ASSERT_TRUE(dbm.has_value());
  EXPECT_TRUE(dbm->corrected);
  EXPECT_FLOAT_EQ(values_of(*dbm)[0], -10);
  ASSERT_NE(device::find_value(dbm->frame->provenance, "level_offset"), nullptr);
  EXPECT_EQ(device::find_value(dbm->frame->provenance, "transducers"), nullptr);
  // 20 dB is a factor of 100 in watts and of 10 in volts.
  EXPECT_FLOAT_EQ(values_of(*processor.process(frame({1e-3F}, "W", 2), schema(), 1, nullptr))[0], 0.1F);
  EXPECT_FLOAT_EQ(values_of(*processor.process(frame({1e-3F}, "V", 3), schema(), 1, nullptr))[0], 1e-2F);
  // A value without a level stays.
  auto const plain = frame({0.5F}, "%", 4);
  auto const untouched = processor.process(plain, schema(), 1, nullptr);
  EXPECT_FALSE(untouched->corrected);
  EXPECT_EQ(untouched->frame, plain);
}

TEST(LevelOffset, NeedsNoCenterFrequencyAndAddsToTheChain) {
  auto zero_span = std::make_shared<Frame>(*frame({-30, -40}));
  zero_span->x.unit = "s";
  Settings settings;
  settings.level_offset = 3;
  auto const alone = rfbench::measure::apply_transducers(zero_span, schema(), {}, nullptr, 3);
  EXPECT_TRUE(alone.warnings.empty());
  EXPECT_FLOAT_EQ(std::get<std::vector<float>>(alone.frame->channels[0].data)[0], -27);
  settings.transducers = ends_at_1khz();
  Processor plain{settings};
  settings.level_offset = 0;
  Processor without{settings};
  auto const input = measured_frame({100, 200}, {-30, -70});
  EXPECT_NEAR(values_of(*plain.process(input, schema(), 1))[0], values_of(*without.process(input, schema(), 1))[0] + 3, 1e-4);
}

TEST(LevelOffset, AChangeRestartsAHold) {
  Settings settings = mode(TraceMode::max_hold);
  Processor processor{settings};
  std::ignore = processor.process(frame({-30}, "dBm", 1), schema(), 1);
  settings.level_offset = -10;
  processor.configure(settings);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  EXPECT_FLOAT_EQ(values_of(*result)[0], -40);
  EXPECT_EQ(result->traces.at(0).count, 1U);
}

TEST(LevelOffset, IsWithin200Db) {
  Settings settings;
  for(double const inside : {-200.0, 200.0}) {
    settings.level_offset = inside;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}), std::nullopt);
  }
  for(double const outside : {200.5, std::numeric_limits<double>::quiet_NaN()}) {
    settings.level_offset = outside;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}), "level_offset is not within -200-200");
  }
}

TEST(LevelOffset, ALineRelativeToTheReferenceLevelMovesWithIt) {
  device::Schema tags;
  device::Parameter ref;
  ref.id = "ref_level";
  ref.type = device::Type::real;
  ref.tag = "spectrum.ref_level";
  tags.parameters = {ref};
  auto line = limit_line("L1", {{0, -10}, {2, -10}});
  line.relative = true;
  line.unit = "dB";
  line.reference = "ref_level";
  Settings settings = with_limits({line});
  settings.level_offset = 20;
  Processor processor{settings};
  // The line stands at -30 - 10 + 20 = -20, the trace at -15 after the offset.
  auto const result = processor.process(frame({-35, -45, -55}, "dBm", 1, 0, 2, {{"ref_level", device::Value{-30.0}}}), tags, 1);
  auto const *const out = only_line(*result);
  ASSERT_TRUE(out != nullptr);
  EXPECT_TRUE(out->evaluated) << out->reason;
  EXPECT_DOUBLE_EQ(out->worst_margin.value_or(0), -5);
}

TEST(Transducers, AMeasurementIsRefusedOnlyForAGapItReads) {
  Settings settings;
  settings.transducers = ends_at_1khz();
  auto const run = [&settings](std::string const &id, char const *fields = "{}") {
    settings.measurement = spec_of(id, fields);
    Processor processor{settings};
    auto const result = processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr);
    return result->measurement.value();
  };
  std::string const refused = "the trace has points without a value";
  EXPECT_TRUE(run("channel_power", R"({"start":100,"stop":400})").value.has_value());
  EXPECT_EQ(run("channel_power", R"({"start":100,"stop":2000})").warnings.at(0), refused);
  EXPECT_TRUE(run("aclr", R"({"adjacent":[{"offset":100,"bandwidth":100}],"start":200,"stop":300})").value.has_value());
  EXPECT_EQ(run("aclr", R"({"adjacent":[{"offset":1750,"bandwidth":100}],"start":200,"stop":300})").warnings.at(0), refused);
  EXPECT_EQ(run("cnr", R"({"start":100,"stop":200,"noise_offset":1850,"noise_bandwidth":100})").warnings.at(0), refused);
  EXPECT_EQ(run("obw").warnings.at(0), refused);
  auto const harmonics = run("harmonics", R"({"fundamental":1000,"count":2,"window":1})");
  EXPECT_EQ(row(harmonics, "h2").reason, "no value");
  auto const toi = run("toi", R"({"window":1,"tone1":100,"tone2":2000})");
  EXPECT_FALSE(toi.value.has_value());
  EXPECT_EQ(toi.warnings.at(1), "the trace has no value at the tone at 2000");
}

TEST(Transducers, AGapIsRefusedOnlyInsideTheBandsAMeasurementReads) {
  Settings settings;
  settings.transducers = ends_at_1khz(); // the point at 2000 Hz has no value
  auto const run = [&settings](std::string const &id, char const *fields = "{}") {
    settings.measurement = spec_of(id, fields);
    Processor processor{settings};
    return processor.process(measured_frame({100, 200, 300, 400, 2000}, {-30, -70, -58, -59, 0}), schema(), 1, nullptr)->measurement.value();
  };
  std::string const refused = "the trace has points without a value";
  EXPECT_EQ(run("channel_power", R"({"start":2000,"stop":2100})").warnings.at(0), refused);
  auto const figure = run("noise_figure", R"({"start":100,"stop":400})").warnings;
  EXPECT_FALSE(std::ranges::contains(figure, refused));
  EXPECT_EQ(run("aclr", R"({"adjacent":[{"offset":250,"bandwidth":100}],"start":2200,"stop":2300})").warnings.at(0), refused);
  EXPECT_TRUE(row(run("aclr", R"({"adjacent":[{"offset":1600,"bandwidth":100}],"start":200,"stop":300})"), "channel_power").value.has_value());
  EXPECT_TRUE(row(run("aclr", R"({"adjacent":[{"offset":1900,"bandwidth":100}],"start":200,"stop":300})"), "channel_power").value.has_value());
}

TEST(Measure, TheChainLeavesAMarkerThatIsNoPeakAlone) {
  Settings settings;
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::min), marker("m3", MarkerKind::peak)};
  rfbench::measure::chain_markers(settings);
  EXPECT_EQ(settings.markers[1].kind, MarkerKind::min);
  EXPECT_EQ(settings.markers[2].kind, MarkerKind::next_peak);
  EXPECT_EQ(settings.markers[2].of, "m1");
}

} // namespace
