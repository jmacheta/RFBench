#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/run.hpp"

namespace {

using namespace rfbench::measure;
using Json = nlohmann::json;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();

Json step(Json const &more) {
  Json out{{"id", "s"}, {"action", "sweep"}, {"start", 1e6}, {"stop", 2e6}};
  out.update(more);
  return out;
}

Json profile(Json steps, Json limits = Json::array()) { return {{"steps", std::move(steps)}, {"limits", std::move(limits)}}; }

Profile parsed(Json const &a_profile, Json const &inputs = Json::object()) {
  auto const out = parse_profile(a_profile, inputs);
  EXPECT_TRUE(out.has_value()) << (out ? "" : out.error());
  return out.value_or(Profile{});
}

RunInputs const radio{.carrier = 868e6, .width = 100e3, .band_start = 863e6, .band_stop = 870e6};

std::vector<std::pair<double, double>> ends(std::vector<Interval> const &windows) {
  std::vector<std::pair<double, double>> out;
  out.reserve(windows.size());
  for(auto const &window : windows) {
    out.emplace_back(window.from, window.to);
  }
  return out;
}

using Ends = std::vector<std::pair<double, double>>;

Limit flat(double start, double stop, double level, std::optional<double> bandwidth = std::nullopt) {
  return {.start = start, .stop = stop, .level = level, .bandwidth = bandwidth};
}

/** 0 to 100 kHz in steps of 100 Hz, `floor` dBm everywhere. */
Trace noise(double floor) {
  Trace out;
  for(int point = 0; point <= 1000; ++point) {
    out.x.push_back(100.0 * point);
    out.level.push_back(floor);
  }
  return out;
}

JudgeRules rules(RunLimit limit, double rbw = 1000) { return {.limits = {limit}, .reference = {}, .rbw = rbw, .noise_bandwidth = rbw}; }

TEST(RunProfile, WindowsCountFromZeroTheCarrierAndTheBandWithEdgesInWidths) {
  Span const zero{.from = "zero", .start = {.hz = 1e6}, .stop = {.hz = 2e6}};
  EXPECT_EQ(ends(windows_of_span(zero, radio)), (Ends{{1e6, 2e6}}));
  Span const carrier{.from = "carrier", .start = {.hz = 200e3, .widths = 4}, .stop = {.widths = 10}};
  EXPECT_EQ(ends(windows_of_span(carrier, radio)), (Ends{{867e6, 867.6e6}, {868.4e6, 869e6}}));
  Span const whole{.from = "carrier", .start = {}, .stop = {.widths = 0.5}};
  EXPECT_EQ(ends(windows_of_span(whole, radio)), (Ends{{867.95e6, 868.05e6}}));
  Span const band{.from = "band", .start = {}, .stop = {.hz = 200e3}};
  EXPECT_EQ(ends(windows_of_span(band, radio)), (Ends{{862.8e6, 863e6}, {870e6, 870.2e6}}));
}

TEST(RunProfile, WhatAStepExcludesIsCutOutOfItsWindows) {
  auto const out = parsed(
      profile(Json::array({step({{"start", 800e6}, {"stop", 900e6}, {"exclude", {{"from", "carrier"}, {"widths", 10}, {"at_least", 500e3}}}})})));
  EXPECT_EQ(ends(windows_of_step(out.steps.front(), radio)), (Ends{{800e6, 867e6}, {869e6, 900e6}}));
  auto const band = parsed(profile(Json::array({step({{"start", 800e6}, {"stop", 900e6}, {"exclude", {{"from", "band"}, {"widths", 2}}}})})));
  EXPECT_EQ(ends(windows_of_step(band.steps.front(), radio)), (Ends{{800e6, 862.8e6}, {870.2e6, 900e6}}));
}

TEST(RunProfile, ASlopedLimitIsMirroredBelowTheCarrier) {
  auto const out = parsed(profile(Json::array({step(Json::object())}), Json::array({{{"from", "carrier"},
                                                                                     {"start", {{"widths", 0.5}}},
                                                                                     {"stop", 200e3},
                                                                                     {"level", -10},
                                                                                     {"level_stop", -30},
                                                                                     {"unit", "dBm"},
                                                                                     {"bandwidth", {{"widths", 0.01}, {"at_least", 100}}}}})));
  auto const limits = resolve_limits(out, radio);
  ASSERT_EQ(limits.size(), 2U);
  EXPECT_EQ(limits[0].limit.start, 867.8e6);
  EXPECT_EQ(limits[0].limit.stop, 867.95e6);
  EXPECT_EQ(limits[0].limit.level, -30);
  EXPECT_EQ(limits[0].limit.level_stop, -10);
  EXPECT_EQ(limits[1].limit.start, 868.05e6);
  EXPECT_EQ(limits[1].limit.level, -10);
  EXPECT_EQ(limits[1].limit.level_stop, -30);
  EXPECT_EQ(limits[1].limit.bandwidth, 1000);
}

TEST(RunProfile, TheChannelIsCountedOutwardsFromItsEdges) {
  Span const channel{.from = "channel", .start = {}, .stop = {.widths = 1}};
  EXPECT_EQ(ends(windows_of_span(channel, radio)), (Ends{{867.85e6, 867.95e6}, {868.05e6, 868.15e6}}));
  auto const out = parsed(profile(
      Json::array({step({{"action", "obw"}})}),
      Json::array({{{"from", "channel"}, {"start", 0}, {"stop", 1e6}, {"level", 0}, {"level_stop", -20}, {"unit", "dBc"}, {"or_dbm", -30}}})));
  auto const limits = resolve_limits(out, radio);
  ASSERT_EQ(limits.size(), 2U);
  EXPECT_EQ(limits[0].limit.stop, 867.95e6);
  EXPECT_EQ(limits[0].limit.level, -20);
  EXPECT_EQ(limits[1].limit.start, 868.05e6);
  EXPECT_EQ(limits[1].limit.level, 0);
  EXPECT_EQ(limits[1].or_dbm, -30);
  EXPECT_EQ(parse_inputs(out, {{"carrier", 868e6}}).error(), "inputs: width is required");
  EXPECT_EQ(parse_inputs(out, {{"width", 1e5}}).error(), "inputs: carrier is required");
}

TEST(RunProfile, WhatAWidthLeavesEmptyIsRefused) {
  auto const limit = [](Json const &more) {
    Json out{{"from", "carrier"}, {"start", {{"widths", 2}}}, {"stop", 300e3}, {"level", -36}, {"unit", "dBm"}};
    out.update(more);
    return out;
  };
  auto const refusal = [](Json const &steps, Json const &limits, double width) {
    auto const out = parse_inputs(parsed(profile(steps, limits)), {{"carrier", 868e6}, {"width", width}});
    return out ? std::string{} : out.error();
  };
  Json const plain = Json::array({step(Json::object())});
  // Two widths of 200 kHz are 400 kHz, past the stop.
  EXPECT_EQ(refusal(plain, Json::array({limit(Json::object())}), 200e3), "limit 1: start is not below stop at this width");
  EXPECT_EQ(refusal(plain, Json::array({limit(Json::object())}), 100e3), "");
  EXPECT_EQ(refusal(Json::array({step({{"start", {{"widths", 2}}}, {"stop", 300e3}, {"from", "carrier"}})}), Json::array(), 200e3),
            "step s: start is not below stop at this width");
  // A tail may be empty where the other limits reach its stop.
  Json const near = limit({{"start", {{"widths", 1}}}, {"stop", {{"widths", 2}}}});
  EXPECT_EQ(refusal(plain, Json::array({near, limit(Json::object())}), 200e3), "");
  Json const short_of_it = limit({{"start", {{"widths", 1}}}, {"stop", {{"widths", 1.2}}}});
  EXPECT_EQ(refusal(plain, Json::array({short_of_it, limit(Json::object())}), 200e3), "limit 2: start is not below stop at this width");
  EXPECT_EQ(refusal(plain, Json::array({limit({{"start", 0}, {"bandwidth", {{"widths", 0}}}})}), 200e3),
            "limit 1: bandwidth is below 1 Hz at this width");
  EXPECT_EQ(refusal(Json::array({step({{"conditions", {{"rbw", {{"widths", -1}}}}}})}), Json::array(), 200e3),
            "step s: rbw is below 1 Hz at this width");
  EXPECT_EQ(refusal(Json::array({step({{"action", "obw"}, {"min_width", {{"widths", 0}}}})}), Json::array(), 200e3),
            "step s: min_width is below 1 Hz at this width");
}

TEST(RunProfile, AConditionTakesItsValueFromAnInput) {
  auto const conditions = Json{{"trace_mode", {{"input", "trace"}}}, {"rbw", {{"widths", 0.02}, {"at_least", 100}}}};
  auto const out = parsed(profile(Json::array({step({{"conditions", conditions}})})), {{"trace", "average"}});
  EXPECT_EQ(out.steps.front().conditions.trace_mode, "average");
  EXPECT_EQ(edge_hz(*out.steps.front().conditions.rbw, radio), 2000);
  auto const without = parse_profile(profile(Json::array({step({{"conditions", conditions}})})), Json::object());
  ASSERT_FALSE(without.has_value());
  EXPECT_EQ(without.error(), "step s: conditions.trace_mode names an input that is not given");
}

TEST(RunProfile, AnInputOutsideItsRangeIsRefused) {
  Json given = profile(Json::array({step(Json::object())}));
  given["inputs"] = Json::array({{{"id", "width"}, {"min", 100}, {"max", 25e3}}});
  auto const out = parsed(given);
  EXPECT_TRUE(parse_inputs(out, {{"width", 100}}).has_value());
  EXPECT_EQ(parse_inputs(out, {{"width", 99}}).error(), "inputs: width is below 100");
  EXPECT_EQ(parse_inputs(out, {{"width", 26e3}}).error(), "inputs: width is above 25000");
}

TEST(RunProfile, AnInputLeftOutTakesItsDefault) {
  Json given = profile(Json::array({step(Json::object())}));
  given["inputs"] = Json::array({{{"id", "carrier"}, {"default", 868e6}}, {{"id", "trace"}, {"default", "average"}}, {{"id", "width"}}});
  EXPECT_EQ(inputs_with_defaults(given, {{"carrier", 1e6}}), (Json{{"carrier", 1e6}, {"trace", "average"}}));
  EXPECT_EQ(inputs_with_defaults(given, Json::object()), (Json{{"carrier", 868e6}, {"trace", "average"}}));
}

TEST(RunProfile, TheFieldsOfTheActionsAreChecked) {
  auto const refusal = [](Json const &more) { return parse_profile(profile(Json::array({step(more)})), {}).error(); };
  EXPECT_EQ(refusal({{"action", "scan"}}), "step s: action is not power, sweep, remeasure or obw");
  EXPECT_EQ(refusal({{"action", "obw"}, {"inside", "here"}}), "step s: inside is not width, channel or band");
  EXPECT_EQ(refusal({{"action", "obw"}, {"percent", 100}}), "step s: percent is not between 0 and 100");
  EXPECT_EQ(refusal({{"exclude", {{"from", "zero"}, {"widths", 1}}}}), "step s: exclude.from is not carrier or band");
  auto const needs = parsed(profile(Json::array({step({{"action", "obw"}, {"inside", "width"}})})));
  EXPECT_EQ(parse_inputs(needs, Json::object()).error(), "inputs: width is required");
}

TEST(RunProfile, TheSecondLevelAndTheFieldsOfPowerAndObwAreChecked) {
  auto const limit = [](char const *unit, char const *key) {
    Json const one{{"start", 0}, {"stop", 1e6}, {"level", -10}, {"unit", unit}, {key, -30}};
    return parse_profile(profile(Json::array({step(Json::object())}), Json::array({one})), {}).error();
  };
  EXPECT_EQ(limit("dBm", "or_dbm"), "limit 1: or_dbm goes with dBc");
  EXPECT_EQ(limit("dBc", "or_dbc"), "limit 1: or_dbc goes with an absolute unit");
  auto const refusal = [](Json const &more) { return parse_profile(profile(Json::array({step(more)})), {}).error(); };
  EXPECT_EQ(refusal({{"action", "power"}, {"highest", 1}}), "step s: highest is not true or false");
  EXPECT_EQ(refusal({{"action", "obw"}, {"min_width", 0}}), "step s: min_width is not 1 Hz or more");
  auto const least = parsed(profile(Json::array({step({{"action", "obw"}, {"min_width", {{"widths", 0.8}}}})})));
  EXPECT_EQ(parse_inputs(least, Json::object()).error(), "inputs: width is required");
}

// ---- the form and the parser

/** A profile with one step or one limit that holds `column` = `value`. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the table, then its column
std::expected<Profile, std::string> with_column(std::string_view table, std::string_view column, Json const &value) {
  Json row = table == "steps" ? step(Json::object()) : Json{{"start", 0}, {"stop", 1e6}, {"level", -10}, {"unit", "dBm"}};
  std::string const id{column};
  if(id == "or_dbm") {
    row["unit"] = "dBc";
  }
  if(id.ends_with(".widths") && id != "exclude.widths") {
    std::string const base = id.substr(0, id.size() - 7);
    row[Json::json_pointer{"/" + std::string{base == "conditions.rbw" ? "conditions/rbw" : base}}] = {{"widths", value}};
  } else {
    std::string path = "/" + id;
    std::ranges::replace(path, '.', '/');
    if(id.starts_with("exclude.")) {
      row["exclude"] = {{"from", "carrier"}, {"widths", 1}};
    }
    row[Json::json_pointer{path}] = value;
  }
  return table == "steps" ? parse_profile(profile(Json::array({row})), Json::object())
                          : parse_profile(profile(Json::array({step(Json::object())}), Json::array({row})), Json::object());
}

/** A value the column takes and one it does not. */
std::pair<std::vector<Json>, Json> values_of(Field const &column) {
  if(column.kind == FieldKind::text) {
    return {{"word"}, 5};
  }
  if(column.kind == FieldKind::choice) {
    std::vector<Json> good;
    for(Option const &one : column.options) {
      if(!one.value.empty()) {
        good.emplace_back(one.value == "true" ? Json(true) : Json(one.value));
      }
    }
    return {good, "zzz"};
  }
  if(column.id == "conditions.sweeps" || column.id == "percent") {
    return {{10}, "x"};
  }
  return {{column.id == "stop" ? Json(3e6) : Json(2000)}, "x"}; // above the start of the row
}

TEST(RunForm, TheParserTakesEachColumnAndRefusesAWrongValue) {
  ASSERT_EQ(run_fields().size(), 2U);
  for(Field const &table : run_fields()) {
    for(Field const &column : std::span{table.columns, table.column_count}) {
      auto const [good, wrong] = values_of(column);
      SCOPED_TRACE(std::string{table.id} + ' ' + std::string{column.id});
      EXPECT_FALSE(good.empty());
      for(Json const &value : good) {
        auto const taken = with_column(table.id, column.id, value);
        EXPECT_TRUE(taken.has_value()) << value.dump() << ' ' << (taken ? "" : taken.error());
      }
      EXPECT_FALSE(with_column(table.id, column.id, wrong).has_value());
    }
  }
}

TEST(RunForm, AKeyWithoutAColumnIsRefused) {
  auto const refusal = [](Json const &more) { return parse_profile(profile(Json::array({step(more)})), {}).error(); };
  EXPECT_EQ(refusal({{"swp", 1}}), "step s: swp is not a field");
  EXPECT_EQ(refusal({{"conditions", {{"vbw", 1}}}}), "step s: conditions.vbw is not a field");
  EXPECT_EQ(refusal({{"exclude", {{"from", "band"}, {"width", 1}}}}), "step s: exclude.width is not a field");
  auto const limit = Json{{"start", 0}, {"stop", 1e6}, {"level", -10}, {"unit", "dBm"}, {"id", "x"}};
  EXPECT_EQ(parse_profile(profile(Json::array({step(Json::object())}), Json::array({limit})), {}).error(), "limit 1: id is not a field");
}

/** 0 to 100 kHz in steps of 1 kHz: -80 dBm, 0 dBm at 30 and 70 kHz. */
Trace two_tones() {
  Trace out;
  for(int point = 0; point <= 100; ++point) {
    out.x.push_back(1000.0 * point);
    out.level.push_back(point == 30 || point == 70 ? 0.0 : -80.0);
  }
  return out;
}

TEST(RunJudge, TheWindowBelowThePeakIsBetweenTheOutermostPointsThere) {
  // From 0 to -80 dB within 1 kHz, linear in dB: -6 dB is 75 Hz off a tone.
  auto const window = window_below_peak(two_tones(), 6);
  ASSERT_TRUE(window.has_value());
  EXPECT_NEAR(window->from, 29925, 1e-6);
  EXPECT_NEAR(window->to, 70075, 1e-6);
  EXPECT_FALSE(window_below_peak(two_tones(), 90).has_value()); // no fall of 90 dB
}

TEST(RunProfile, ABandwidthBelowThePeakHasItsOwnRefusalsAndVerdict) {
  auto const refusal = [](Json const &more) { return parse_profile(profile(Json::array({step(more)})), {}).error(); };
  EXPECT_EQ(refusal({{"action", "obw"}, {"down_db", 0}}), "step s: down_db is not above 0");
  EXPECT_EQ(refusal({{"action", "obw"}, {"down_db", 6}, {"percent", 99}}), "step s: percent and down_db exclude each other");
  ProfileStep const least{.action = StepAction::obw, .down_db = 6, .min_width = Edge{.hz = 500e3}};
  EXPECT_EQ(fits_inside(least, {.from = 0, .to = 499e3}, {}), false);
  EXPECT_EQ(fits_inside(least, {.from = 0, .to = 500e3}, {}), true);
  RunResult run;
  run.profile.steps = {least};
  EXPECT_TRUE(run.judges(0));
}

TEST(RunPlan, PointsAreNoFartherApartThanHalfTheRbw) {
  rfbench::device::Parameter points;
  points.ranges = {{.min = 11, .max = 10001}};
  EXPECT_EQ(split_sweep(500e3, 1e3, 1001, &points).parts, 1U);
  EXPECT_EQ(split_sweep(500e3, 1e3, 1001, &points).points, std::nullopt);
  EXPECT_EQ(split_sweep(100e3, 1e3, 1001, &points).points, 401) << "more than four per RBW only take time";
  EXPECT_EQ(split_sweep(100e3, 1e3, 401, &points).points, std::nullopt);
  EXPECT_EQ(split_sweep(1e3, 1e3, 1001, &points).points, 101);
  EXPECT_EQ(split_sweep(1e6, 1e3, 1001, &points).points, 2001);
  auto const wide = split_sweep(20e6, 1e3, 1001, &points);
  EXPECT_EQ(wide.points, 10001);
  EXPECT_EQ(wide.parts, 4U);
  EXPECT_TRUE(split_sweep(6e9, 10, 1001, &points).too_wide);
}

TEST(RunJudge, ALimitIsReadInItsBandwidth) {
  auto const trace = noise(-80);
  auto const wide = judge_trace(trace, rules({.limit = flat(0, 100e3, -60, 10e3)}));
  EXPECT_NEAR(wide.level[500], -80 + 10, 0.05); // ten noise bandwidths
  EXPECT_NEAR(wide.margin[500], 10, 0.05);
  EXPECT_FALSE(wide.wide);
  auto const own = judge_trace(trace, rules({.limit = flat(0, 100e3, -60)}));
  EXPECT_EQ(own.level[500], -80);
}

TEST(RunJudge, ALimitWithoutABandwidthIsPerTheRbwTheStepAsks) {
  auto trace = noise(-80);
  auto asked = rules({.limit = flat(0, 100e3, -60)});
  asked.asked_rbw = 10e3;
  EXPECT_NEAR(judge_trace(trace, asked).level[500], -70, 0.05);
  // Taken wider than asked: noise is corrected, a tone is not.
  asked.asked_rbw = 100;
  trace.level[500] = -40;
  auto const judged = judge_trace(trace, asked);
  EXPECT_TRUE(judged.wide);
  EXPECT_EQ(judged.level[500], -40);
  EXPECT_NEAR(judged.level[100], -90, 1e-9);
}

TEST(RunJudge, ALimitAsWideAsItsBandwidthGivesOneValueOfItsOwnRange) {
  auto trace = noise(-80);
  std::ranges::fill(trace.level.begin(), trace.level.begin() + 300, -20); // the carrier beside it
  auto const judged = judge_trace(trace, rules({.limit = flat(30e3, 40e3, -60, 10e3)}));
  EXPECT_NEAR(judged.level[300], -70, 0.05); // 101 points of 100 Hz in 1 kHz of noise bandwidth
  EXPECT_EQ(judged.level[300], judged.level[400]);
}

TEST(RunJudge, ALimitPastTheTraceReadsItsWholeBandwidthInsideIt) {
  auto const judged = judge_trace(noise(-80), rules({.limit = flat(0, 200e3, -60, 10e3)}));
  EXPECT_NEAR(judged.level[1000], -70, 0.05); // ten noise bandwidths, not the five the trace holds of +-5 kHz
}

TEST(RunJudge, TheLessStrictOfALevelAndALevelAgainstTheCarrierCounts) {
  RunLimit const either{.limit = flat(0, 100e3, -13), .or_dbc = -70};
  EXPECT_EQ(level_of(either, 30, 0), -13);
  EXPECT_EQ(level_of(either, 60, 0), -10);
}

TEST(RunJudge, AnAbsoluteLevelHoldsALimitInDbcUp) {
  Limit sloped = flat(0, 100e3, -20);
  sloped.level_stop = -40;
  sloped.unit = "dBc";
  RunLimit const limit{.limit = sloped, .or_dbm = -30};
  EXPECT_EQ(level_of(limit, 0, 25e3), -25);
  EXPECT_EQ(level_of(limit, 0, 75e3), -30);
  EXPECT_EQ(level_of(limit, 10, 75e3), -25);
  EXPECT_EQ(level_of(limit, std::nullopt, 75e3), std::nullopt);
}

TEST(RunJudge, TheHighestLevelIsThatOfOnePoint) {
  auto trace = noise(-80);
  trace.level[10] = nan;
  trace.level[500] = -12.5;
  EXPECT_EQ(highest_level(trace), -12.5);
  EXPECT_EQ(highest_level({.x = {1, 2}, .level = {nan, nan}}), std::nullopt);
}

TEST(RunJudge, ATraceThatStartsWithoutAValueHasAHighestPoint) {
  auto const window = window_below_peak({.x = {0, 1, 2, 3}, .level = {nan, -60, -20, -60}}, 6);
  ASSERT_TRUE(window.has_value());
  EXPECT_NEAR(window->from, 1.85, 1e-9); // 6 of the 40 dB to the neighbour
  EXPECT_NEAR(window->to, 2.15, 1e-9);
}

TEST(RunJudge, TheSmallestMarginOfTheLimitsCounts) {
  JudgeRules const two{
      .limits = {{.limit = flat(0, 100e3, -60)}, {.limit = flat(50e3, 60e3, -90)}}, .reference = {}, .rbw = 1000, .noise_bandwidth = 1000};
  auto const judged = judge_trace(noise(-80), two);
  EXPECT_EQ(judged.margin[400], 20);
  EXPECT_EQ(judged.margin[550], -10);
  EXPECT_EQ(worst_of(judged)->margin, -10);
}

TEST(RunJudge, ALimitInDbcNeedsItsReference) {
  Limit relative = flat(0, 100e3, -50);
  relative.unit = "dBc";
  auto with = rules({.limit = relative});
  EXPECT_FALSE(worst_of(judge_trace(noise(-80), with)).has_value());
  with.reference = -10;
  EXPECT_EQ(worst_of(judge_trace(noise(-80), with))->margin, 20);
}

TEST(RunJudge, EmissionsArePeaksNearTheirLimitTheSmallestMarginFirst) {
  auto trace = noise(-90);
  trace.level[200] = -63; // 3 dB under
  trace.level[500] = -50; // over
  trace.level[800] = -70; // 10 dB under: not listed
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  auto const found = emissions_of(judge_trace(trace, judge), judge, 6, 6).found;
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].x, 50e3);
  EXPECT_EQ(found[0].margin, -10);
  EXPECT_EQ(found[1].x, 20e3);
  EXPECT_EQ(noise_margin(judge_trace(trace, judge)), 30);
}

TEST(RunJudge, ASecondHumpOverTheLimitIsListedThoughItDoesNotStandOut) {
  auto trace = noise(-90);
  for(std::size_t point = 400; point < 600; ++point) {
    trace.level[point] = -61 + (4 * std::pow(std::cos((static_cast<double>(point) - 450) * std::numbers::pi / 100), 2));
  }
  trace.level[550] = -57.5; // the lower of two, 3 dB between them
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  auto const found = emissions_of(judge_trace(trace, judge), judge, 6, 6).found;
  ASSERT_GE(found.size(), 2U);
  EXPECT_EQ(found[0].x, 45e3);
  EXPECT_TRUE(std::ranges::any_of(found, [](Finding const &one) { return std::abs(one.x - 55e3) <= 1e3; }));
}

TEST(RunJudge, TheFlankOfAStrongToneIsNoEmissionOfItsOwn) {
  auto trace = noise(-90);
  for(std::size_t point = 460; point <= 540; ++point) {
    trace.level[point] = -10 - (0.12 * std::pow(static_cast<double>(point) - 500, 2));
  }
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  EXPECT_EQ(emissions_of(judge_trace(trace, judge), judge, 6, 6).found.size(), 1U);
}

TEST(RunJudge, AnEmissionThatNoLongerFitsTheListIsKeptAside) {
  auto trace = noise(-90);
  for(std::size_t tone = 0; tone < 40; ++tone) {
    trace.level[(tone * 25) + 5] = -50 + (0.1 * static_cast<double>(tone));
  }
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  auto const out = emissions_of(judge_trace(trace, judge), judge, 6, 6);
  EXPECT_EQ(out.found.size(), max_emissions);
  ASSERT_TRUE(out.beyond.has_value());
  EXPECT_NEAR(out.beyond->margin, -10.7, 1e-9);
  // Passing, but near the limit: left aside too.
  auto const near = rules({.limit = flat(0, 100e3, -45)});
  auto const passing = emissions_of(judge_trace(trace, near), near, 6, 6);
  ASSERT_TRUE(passing.beyond.has_value());
  EXPECT_NEAR(passing.beyond->margin, 4.3, 1e-9);
}

TEST(RunJudge, OnlyAPointWithoutALevelInsideALimitIsAGap) {
  auto trace = noise(-90);
  trace.level[100] = nan;
  EXPECT_TRUE(judge_trace(trace, rules({.limit = flat(0, 100e3, -60)})).gaps);
  EXPECT_FALSE(judge_trace(trace, rules({.limit = flat(50e3, 100e3, -60)})).gaps);
}

TEST(RunJudge, AnEmissionUnderAStricterLimitComesBeforeAHigherOne) {
  auto trace = noise(-90);
  trace.level[200] = -63;
  trace.level[500] = -50;
  JudgeRules const two{
      .limits = {{.limit = flat(0, 100e3, -60)}, {.limit = flat(15e3, 25e3, -75)}}, .reference = {}, .rbw = 1000, .noise_bandwidth = 1000};
  auto const found = emissions_of(judge_trace(trace, two), two, 6, 6).found;
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].x, 20e3);
  EXPECT_EQ(found[1].x, 50e3);
}

TEST(RunJudge, NoiseChangesNeitherTheVerdictNorWhatIsListed) {
  std::mt19937 rng{1}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same noise in every run
  std::exponential_distribution<double> power{1.0};
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  for(int frame = 0; frame < 200; ++frame) {
    auto trace = noise(-90);
    for(double &level : trace.level) {
      level += 10 * std::log10(power(rng)); // at most some 9 dB over the mean
    }
    trace.level[200] = -63;
    auto const judged = judge_trace(trace, judge);
    auto const found = emissions_of(judged, judge, 6, 6).found;
    ASSERT_EQ(found.size(), 1U) << frame;
    ASSERT_EQ(found.front().x, 20e3) << frame;
    ASSERT_EQ(found.front().margin, 3) << frame;
  }
}

TEST(RunJudge, TheSweepsOfAStepAreHeldOrAveraged) {
  Hold last;
  Hold held;
  Hold mean;
  for(double const level : {-20.0, -30.0}) {
    last.add({level}, "clear_write");
    held.add({level}, "max_hold");
    mean.add({level}, "average");
  }
  EXPECT_EQ(last.levels().front(), -30);
  EXPECT_EQ(held.levels().front(), -20);
  EXPECT_NEAR(mean.levels().front(), 10 * std::log10((1e-2 + 1e-3) / 2), 1e-9);
}

TEST(RunJudge, TheOccupiedWindowHoldsTheShareOfThePower) {
  auto trace = noise(-200);
  std::ranges::fill(trace.level.begin() + 400, trace.level.begin() + 601, -30);
  auto const window = occupied_window(trace, 99);
  ASSERT_TRUE(window.has_value());
  EXPECT_NEAR(window->from, 40.1e3, 100);
  EXPECT_NEAR(window->to, 59.9e3, 100);
}

TEST(LineColour, AMarginHasTheStateOfItsThreshold) {
  EXPECT_EQ(line_state(6, 6), LineState::pass);
  EXPECT_EQ(line_state(5.9, 6), LineState::close);
  EXPECT_EQ(line_state(0, 6), LineState::close);
  EXPECT_EQ(line_state(-0.1, 6), LineState::fail);
  EXPECT_EQ(line_state(std::nullopt, 6, LineState::fail), std::nullopt);
  EXPECT_EQ(line_state(0, 0), LineState::pass); // a unit that is no dB
}

TEST(LineColour, ABetterStateReturnsOnlyOneDbInsideItsThreshold) {
  EXPECT_EQ(line_state(6.9, 6, LineState::close), LineState::close);
  EXPECT_EQ(line_state(7, 6, LineState::close), LineState::pass);
  EXPECT_EQ(line_state(0.9, 6, LineState::fail), LineState::fail);
  EXPECT_EQ(line_state(1, 6, LineState::fail), LineState::close);
  EXPECT_EQ(line_state(6.5, 6, LineState::fail), LineState::close);
  EXPECT_EQ(line_state(5.9, 6, LineState::pass), LineState::close); // a worse one at once
}

TEST(LineColour, NoiseOnAThresholdDoesNotMakeItAlternate) {
  std::mt19937 rng{1}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same noise in every run
  std::uniform_real_distribution<double> noise{-0.45, 0.45};
  for(double const threshold : {line_close_db, 0.0}) {
    std::optional<LineState> state;
    int changes = 0;
    for(int frame = 0; frame < 200; ++frame) {
      auto const next = line_state(threshold + noise(rng), line_close_db, state);
      changes += state && next != state ? 1 : 0;
      state = next;
    }
    EXPECT_LE(changes, 1) << threshold;
    EXPECT_EQ(state, threshold > 0 ? LineState::close : LineState::fail);
  }
}

// A power step, a sweep of 100 to 200 MHz with a limit of -40 dBm, and a remeasure step.
RunResult measured_run() {
  RunResult out;
  out.profile = parsed(
      profile(Json::array({step({{"id", "power"}, {"action", "power"}}), step({{"id", "sweep"}}), step({{"id", "final"}, {"action", "remeasure"}})}),
              Json::array({{{"start", 100e6}, {"stop", 200e6}, {"level", -40}, {"unit", "dBm"}},
                           {{"start", 100e6}, {"stop", 200e6}, {"level", -50}, {"unit", "dBc"}}})));
  out.limits = resolve_limits(out.profile, {});
  out.steps.resize(3);
  for(RunStep &one : out.steps) {
    one.state = StepState::measured;
  }
  out.steps[0].power = 0;
  out.steps[1].windows = {{.span = {.from = 100e6, .to = 200e6}, .trace = {}, .margins = {20, 3}, .worst = {}}};
  return out;
}

TEST(RunVerdict, AnEmissionDecidesItsStepOnceItIsMeasuredAgain) {
  RunResult run = measured_run();
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 150e6, .level = -30, .limit = -50, .margin = -20}, .prescan_margin = -20}};
  EXPECT_EQ(run.step_verdict(1).passed, std::nullopt);
  EXPECT_EQ(run.verdict().judged, 0U);
  run.emissions[0].final = true;
  EXPECT_EQ(run.step_verdict(1).passed, false);
  EXPECT_EQ(run.step_verdict(2).passed, false);
  EXPECT_EQ(run.verdict().passed, false);
  run.emissions[0].found = {.x = 150e6, .level = -60, .limit = -50, .margin = 10};
  EXPECT_EQ(run.verdict().passed, true);
  EXPECT_EQ(run.verdict().total, 1U);
  run.steps[1].covered = false;
  EXPECT_EQ(run.verdict().passed, std::nullopt);
}

TEST(RunVerdict, NothingPassesWithAnEmissionThatWasNotMeasuredAgain) {
  RunResult run = measured_run();
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 150e6, .level = -55, .limit = -50, .margin = 5}, .prescan_margin = 2, .final = true},
                   {.id = 2, .step = 1, .found = {.x = 160e6, .level = -49, .limit = -50, .margin = -1}, .prescan_margin = -1}};
  EXPECT_EQ(run.step_verdict(1).passed, std::nullopt);
  EXPECT_EQ(run.step_verdict(2).passed, std::nullopt);
  run.emissions[0].found.margin = -5;
  EXPECT_EQ(run.step_verdict(2).passed, false);
}

TEST(RunVerdict, APassingEmissionLeftOutOfTheListIsNotPassed) {
  RunResult run = measured_run();
  run.steps[1].windows[0].beyond = Finding{.x = 150e6, .level = -53, .limit = -50, .margin = 3};
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 160e6, .level = -53, .limit = -50, .margin = 3}, .prescan_margin = 3, .final = true}};
  EXPECT_EQ(run.step_verdict(1).passed, std::nullopt);
  EXPECT_EQ(run.step_verdict(2).passed, std::nullopt);
  run.steps[2].chosen = false; // nothing is measured again
  EXPECT_EQ(run.step_verdict(1).passed, true);
  run.steps[2].chosen = true;
  run.steps[1].windows[0].beyond->margin = 7; // not near the limit
  EXPECT_EQ(run.step_verdict(1).passed, true);
}

TEST(RunJudge, AWindowWithHolesHasAWidthButNoFit) {
  ProfileStep const step{.action = StepAction::obw, .inside = "width"};
  RunInputs const inputs{.width = 50e3};
  auto trace = noise(-90);
  for(std::size_t point = 400; point <= 600; ++point) {
    trace.level[point] = -20;
  }
  auto const whole = judge_occupied(step, trace, inputs);
  EXPECT_FALSE(whole.holed);
  EXPECT_EQ(whole.fits, true);
  trace.level[500] = nan;
  auto const holed = judge_occupied(step, trace, inputs);
  EXPECT_TRUE(holed.holed);
  EXPECT_TRUE(holed.window.has_value());
  EXPECT_FALSE(holed.fits.has_value());
}

TEST(RunVerdict, AWindowSweptInPartCanFailAnOccupiedBandwidthButNotPassIt) {
  RunResult run;
  run.profile.steps = {{.id = "o", .action = StepAction::obw, .inside = "width"}};
  run.steps.resize(1);
  run.steps[0].state = StepState::measured;
  run.steps[0].fits = true;
  EXPECT_EQ(run.step_verdict(0).passed, true);
  run.steps[0].covered = false;
  EXPECT_EQ(run.step_verdict(0).passed, std::nullopt);
  run.steps[0].fits = false;
  EXPECT_EQ(run.step_verdict(0).passed, false);
  run.steps[0].covered = true;
  EXPECT_EQ(run.step_verdict(0).passed, false);
}

TEST(RunVerdict, AnEmissionBeyondTheListFailsItsStep) {
  RunResult run = measured_run();
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 150e6, .level = -60, .limit = -50, .margin = 10}, .prescan_margin = -2, .final = true}};
  run.steps[1].windows[0].worst = Finding{.x = 150e6, .margin = -2};
  EXPECT_EQ(run.step_verdict(1).passed, true);
  run.steps[1].windows[0].beyond = Finding{.x = 160e6, .margin = -1};
  EXPECT_EQ(run.step_verdict(1).passed, false);
}

TEST(RunVerdict, APieceTakesTheMarginOfAnEmissionBeyondTheList) {
  RunResult run = measured_run();
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 150e6, .level = -60, .limit = -40, .margin = 20}, .prescan_margin = -2, .final = true}};
  run.steps[1].windows[0].beyond = Finding{.x = 160e6, .level = -39, .limit = -40, .margin = -1};
  auto const pieces = run.limit_pieces();
  ASSERT_EQ(pieces.size(), 2U);
  EXPECT_EQ(pieces[0].margin, -1);
  EXPECT_EQ(pieces[0].state, LineState::fail);
}

TEST(RunVerdict, ALimitInDbcWithoutACarrierLevelPassesNothing) {
  RunResult run = measured_run();
  run.steps[1].windows[0].worst = Finding{.x = 150e6, .margin = 20};
  EXPECT_EQ(run.step_verdict(1).passed, true);
  run.steps[0].power.reset();
  EXPECT_EQ(run.step_verdict(1).passed, std::nullopt);
}

// -20 to -40 dBm, not below 30 dB under a carrier of 0 dBm.
TEST(RunVerdict, AnAbsoluteLimitBendsWhereTheLevelUnderTheCarrierTakesOver) {
  RunResult run = measured_run();
  run.limits = {{.limit = {.start = 100e6, .stop = 200e6, .level = -20, .level_stop = -40, .unit = "dBm"}, .or_dbc = -30}};
  auto const pieces = run.limit_pieces();
  ASSERT_EQ(pieces.size(), 2U);
  EXPECT_EQ(pieces[0].to, 150e6);
  EXPECT_EQ(pieces[1].y, -30);
}

TEST(RunVerdict, APieceTakesTheMarginOfItsTraceOrOfItsEmission) {
  RunResult run = measured_run();
  auto pieces = run.limit_pieces();
  ASSERT_EQ(pieces.size(), 2U);
  EXPECT_EQ(pieces[0].margin, 20);
  EXPECT_EQ(pieces[0].state, LineState::pass);
  EXPECT_EQ(pieces[1].y, -50); // 50 dB under a carrier of 0 dBm
  EXPECT_EQ(pieces[1].state, LineState::close);
  run.emissions = {{.id = 1, .step = 1, .found = {.x = 150e6, .level = -45, .limit = -50, .margin = -5}, .prescan_margin = -5}};
  pieces = run.limit_pieces();
  EXPECT_EQ(pieces[0].margin, 5);
  EXPECT_EQ(pieces[1].margin, -5);
  EXPECT_EQ(pieces[1].state, LineState::fail);
  run.steps[0].power.reset();
  EXPECT_EQ(run.limit_pieces().size(), 1U); // nothing to count the dBc limit from
}

// -20 to -40 dB under a carrier of 0 dBm, not below -30 dBm: the line bends half way.
TEST(RunVerdict, APieceBendsWhereTheAbsoluteLevelTakesOver) {
  RunResult run = measured_run();
  run.limits = {{.limit = {.start = 100e6, .stop = 200e6, .level = -20, .level_stop = -40, .unit = "dBc"}, .or_dbm = -30}};
  auto const pieces = run.limit_pieces();
  ASSERT_EQ(pieces.size(), 2U);
  EXPECT_EQ(pieces[0].from, 100e6);
  EXPECT_EQ(pieces[0].to, 150e6);
  EXPECT_EQ(pieces[0].y, -20);
  EXPECT_EQ(pieces[0].y2, -30);
  EXPECT_EQ(pieces[1].from, 150e6);
  EXPECT_EQ(pieces[1].to, 200e6);
  EXPECT_EQ(pieces[1].y, -30);
  EXPECT_EQ(pieces[1].y2, -30);
}

TEST(RunVerdict, ALimitInDbcNeedsAChosenPowerStepBeforeTheSweeps) {
  RunResult run = measured_run();
  run.steps[0].power.reset();
  EXPECT_EQ(run.limit_without_reference(), std::nullopt);
  run.steps[0].chosen = false;
  EXPECT_EQ(run.limit_without_reference(), 1U);
}

TEST(RunFinal, AZeroSpanReadsThePeakOrTheMeanOfTheBurst) {
  Trace const burst{.x = {0, 1, 2, 3}, .level = {-20, -90, -90, -90}};
  auto const judge = rules({.limit = flat(0, 100e3, -60)});
  EXPECT_EQ(final_level(burst, judge, 0, {.zero_span = true, .detector = "peak"}).found->level, -20);
  EXPECT_NEAR(final_level(burst, judge, 0, {.zero_span = true, .detector = "rms"}).found->level, -26.02, 0.01);
  EXPECT_EQ(final_level(burst, judge, 0, {.zero_span = true, .detector = "rms", .on_above = -26}).found->level, -20);
}

// 1 kHz RBW for a limit in 10 kHz: noise may be 10 dB higher than read.
TEST(RunFinal, ALevelReadInTooNarrowAnRbwFailsButPassesOnlyWithThatMuchToSpare) {
  auto const with_limit = [](double level) {
    return final_level({.x = {0, 1}, .level = {nan, -50}}, rules({.limit = flat(0, 100e3, level, 10e3)}), 0, {.zero_span = true});
  };
  EXPECT_EQ(with_limit(-60).found->margin, -10);
  EXPECT_EQ(with_limit(-45).found, std::nullopt);
  EXPECT_EQ(with_limit(-45).warnings.size(), 1U);
  EXPECT_EQ(with_limit(-39).found->margin, 11);
}

// Noise of -82 dBm in 1 kHz: 22 dB under one limit, 2 dB under the other.
TEST(RunFinal, TheFinalLevelIsJudgedByTheLimitWhoseBandwidthItCountsIn) {
  auto const both = JudgeRules{
      .limits = {{.limit = flat(0, 100e3, -65, 1e3)}, {.limit = flat(0, 100e3, -60, 100e3)}}, .reference = {}, .rbw = 1000, .noise_bandwidth = 1000};
  auto const found = final_level(noise(-82), both, 50e3, {}).found;
  ASSERT_TRUE(found.has_value());
  EXPECT_NEAR(found->level, -62, 0.05);
  EXPECT_NEAR(found->margin, 2, 0.05);
}

TEST(RunFinal, ANarrowSweepReadsTheHighestPointNearTheEmission) {
  auto trace = noise(-90);
  trace.level[500] = -30;
  trace.level[900] = -10;
  EXPECT_EQ(final_level(trace, rules({.limit = flat(0, 100e3, -60)}), 50e3, {}).found->level, -30);
}

TEST(RunFinal, ALevelBesideAHoleFailsButDoesNotPass) {
  auto trace = noise(-90);
  trace.level[500] = nan;
  auto const under = final_level(trace, rules({.limit = flat(0, 100e3, -60)}), 50e3, {});
  EXPECT_FALSE(under.found.has_value());
  EXPECT_EQ(under.warnings.size(), 1U);
  trace.level[501] = -30;
  auto const over = final_level(trace, rules({.limit = flat(0, 100e3, -60)}), 50e3, {});
  ASSERT_TRUE(over.found.has_value());
  EXPECT_EQ(over.found->level, -30);
  trace.level[501] = -90;
  trace.level[900] = nan; // far from the emission
  trace.level[500] = -90;
  EXPECT_TRUE(final_level(trace, rules({.limit = flat(0, 100e3, -60)}), 50e3, {}).found.has_value());
}

TEST(RunFinal, TheOccupiedBandwidthFitsTheChannelOrTheBand) {
  ProfileStep const width{.inside = "width"};
  ProfileStep const band{.inside = "band"};
  Interval const narrow{.from = 867.96e6, .to = 868.04e6};
  EXPECT_EQ(fits_inside(width, narrow, radio), true);
  EXPECT_EQ(fits_inside(width, {.from = 867.9e6, .to = 868.1e6}, radio), false);
  EXPECT_EQ(fits_inside(band, narrow, radio), true);
  EXPECT_EQ(fits_inside(band, {.from = 862e6, .to = 868e6}, radio), false);
  ProfileStep const channel{.inside = "channel"};
  EXPECT_EQ(fits_inside(channel, narrow, radio), true);
  EXPECT_EQ(fits_inside(channel, {.from = 868e6, .to = 868.08e6}, radio), false); // narrow enough, off its place
  EXPECT_EQ(fits_inside({}, narrow, radio), std::nullopt);
}

TEST(RunFinal, AnOccupiedBandwidthCanBeTooNarrow) {
  ProfileStep const least{.inside = "width", .min_width = Edge{.hz = 20e3, .widths = 0.8}};
  EXPECT_EQ(fits_inside(least, {.from = 867.96e6, .to = 868.04e6}, radio), true);
  EXPECT_EQ(fits_inside(least, {.from = 867.961e6, .to = 868.039e6}, radio), false);
}

TEST(RunTrace, TheFirstOfTwoOverlappingWindowsStaysAndAGapIsMarked) {
  Trace const first{.x = {10, 11, 12}, .level = {1, 1, 1}};
  Trace const second{.x = {11, 12, 13}, .level = {2, 2, 2}};
  Trace const apart{.x = {50, 51}, .level = {3, nan}};
  auto const out = result_trace({&first, &second, &apart});
  EXPECT_EQ(out.x.size(), out.level.size());
  EXPECT_EQ(out.x, (std::vector<double>{10, 11, 12, 13, 31.5, 50, 51}));
  EXPECT_EQ(out.level[1], 1);
  EXPECT_EQ(out.level[3], 2);
  EXPECT_TRUE(std::isnan(out.level[4]));
}

TEST(RunTimes, ASweepScalesWithItsSpanAndNeverGoesBelowTheQuickest) {
  SweepTimes times;
  EXPECT_EQ(times.seconds(1e6, 1e3), std::nullopt);
  EXPECT_FALSE(times.reaches(1e6, 1e3));
  times.add(1e6, 1e3, 2);
  EXPECT_DOUBLE_EQ(*times.seconds(3e6, 1e3), 6);
  EXPECT_DOUBLE_EQ(*times.seconds(1e5, 1e3), 2);  // the quickest sweep seen
  EXPECT_DOUBLE_EQ(*times.seconds(3e6, 50e3), 6); // one RBW known: by the span alone
  EXPECT_DOUBLE_EQ(*times.seconds(0, 1e3), 2);    // zero span
  EXPECT_TRUE(times.reaches(1e7, 1e3));
  EXPECT_FALSE(times.reaches(2e7, 1e3));
  EXPECT_FALSE(times.reaches(1e6, 100));
}

TEST(RunTimes, BetweenTwoRbwsTheLogarithmOfTheTimePerHzIsInterpolated) {
  SweepTimes times;
  times.add(1e7, 1e4, 10);                         // 1 us per Hz
  times.add(1e8, 1e6, 1);                          // 10 ns per Hz
  EXPECT_NEAR(*times.seconds(1e8, 1e5), 10, 1e-9); // half way: 100 ns per Hz
  EXPECT_NEAR(*times.seconds(1e8, 1e3), 100, 1e-9);
  EXPECT_NEAR(*times.seconds(1e9, 1e7), 10, 1e-9);
}

// A LimeSDR: 0.6 s for 400 MHz, and 0.09 s for any narrow sweep.
TEST(RunTimes, ANarrowSweepSaysNothingOfAWideOne) {
  SweepTimes times;
  times.add(2e5, 1e5, 0.09);
  EXPECT_EQ(times.seconds(4e8, 1e5), std::nullopt);
  EXPECT_DOUBLE_EQ(*times.seconds(1e5, 1e5), 0.09);
  times.add(4e8, 1.2e5, 0.6);
  times.add(4e5, 1e4, 0.09);
  EXPECT_NEAR(*times.seconds(4e8, 1e5), 0.6, 1e-9);
  times.add(4e8, 1e4, 0.8);
  times.add(4e5, 1e4, 0.09); // no longer counts
  EXPECT_NEAR(*times.seconds(4e8, 1e4), 0.8, 1e-9);
}

TEST(RunTimes, AStepTakesItsPartsTimesItsSweepsAndNotLessThanItsSweepTime) {
  RunResult run;
  run.profile = parsed(profile({step({{"conditions", {{"sweeps", 3}}}}), step({{"id", "t"}, {"conditions", {{"sweep_time", 5}}}})}));
  run.steps.resize(2);
  for(auto &one : run.steps) {
    one.windows.push_back({.span = {.from = 0, .to = 4e6}, .trace = {}, .worst = {}});
    one.windows.front().parts = 4;
    one.windows.front().rbw = 1e3;
  }
  SweepTimes times;
  EXPECT_EQ(step_seconds(run, 0, times), std::nullopt);
  times.add(1e6, 1e3, 2);
  EXPECT_DOUBLE_EQ(*step_seconds(run, 0, times), 24);
  EXPECT_DOUBLE_EQ(*step_seconds(run, 1, times), 20);
  times.add_change(1.5);
  EXPECT_DOUBLE_EQ(*step_seconds(run, 0, times), 30); // a move to each part
  EXPECT_DOUBLE_EQ(*step_seconds(run, 1, times), 20); // one sweep: timed with it
}

TEST(RunSingle, AnRmsSweepWiderThan10KHzWithLimitsNoNarrowerTakesIt) {
  auto const takes = [](Json const &conditions, double bandwidth) {
    RunResult run;
    run.profile = parsed(profile(Json::array({step({{"conditions", conditions}})})));
    run.limits = {{.limit = flat(1e6, 2e6, 0, bandwidth > 0 ? std::optional{bandwidth} : std::nullopt)}};
    run.steps.resize(1);
    run.steps[0].windows.push_back({.span = {.from = 1e6, .to = 2e6}, .trace = {}, .worst = {}});
    EXPECT_FALSE(run.sweeps_single(0));
    run.single = true;
    EXPECT_EQ(run.written_rbw(0), run.takes_single_rbw(0) ? std::optional{10e3} : run.asked_rbw(0));
    return run.takes_single_rbw(0);
  };
  Json const rms{{"detector", "rms"}, {"rbw", 100e3}};
  EXPECT_TRUE(takes(rms, 0));
  EXPECT_TRUE(takes(rms, 10e3));
  EXPECT_FALSE(takes(rms, 1e3));
  EXPECT_FALSE(takes({{"detector", "peak"}, {"rbw", 100e3}}, 0));
  EXPECT_FALSE(takes({{"detector", "rms"}, {"rbw", 10e3}}, 0));
  EXPECT_FALSE(takes({{"detector", "rms"}}, 100e3));
}

TEST(RunSingle, TheFrequencyOfASumIsThatOfTheHighestPointRead) {
  auto trace = noise(-90);
  trace.level[500] = -30;
  trace.level[900] = -10;
  EXPECT_EQ(peak_near(trace, 45e3, 10e3), 50e3);
  EXPECT_EQ(peak_near(trace, 200e3, 10e3), 200e3);
}

} // namespace

TEST(RunJudge, NoiseAtTheEdgeOfASweepIsNoTone) {
  auto trace = noise(-80);
  trace.level[0] = -75; // 4.9 dB over the mean of the 5 kHz inside the trace
  auto asked = rules({.limit = flat(0, 100e3, -60)});
  asked.asked_rbw = 100;
  EXPECT_NEAR(judge_trace(trace, asked).level[0], -85, 1e-9);
}

TEST(RunProfile, AFieldWithoutABoundIsRefusedWithoutNamingOne) {
  Json const limit{{"from", "zero"}, {"start", 0}, {"stop", 1}, {"level", -36}, {"unit", "dBm"}, {"or_dbm", "x"}};
  auto const out = parse_profile(profile(Json::array({step(Json::object())}), Json::array({limit})), Json::object());
  ASSERT_FALSE(out.has_value());
  EXPECT_TRUE(out.error().ends_with("or_dbm is not a number")) << out.error();
}

namespace {
TEST(RunTimes, AnEmissionIsMeasuredAgainInItsLimitsBandwidthElseInItsOwnWindowsRbw) {
  RunResult run;
  run.profile = parsed(profile({step(Json::object()), step({{"id", "again"}})}));
  run.steps.resize(2);
  for(double const from : {1e6, 3e6}) {
    run.steps[0].windows.push_back({.span = {.from = from, .to = from + 1e6}, .trace = {}, .worst = {}});
    run.steps[0].windows.back().rbw = from / 1000; // 1 and 3 kHz
  }
  RunEmission const emission{.id = 1, .step = 0, .found = {.x = 3.5e6}};
  run.zero_span = true;
  Remeasure const own = run.remeasure_of(1, emission);
  EXPECT_DOUBLE_EQ(own.rbw, 3000);
  EXPECT_DOUBLE_EQ(own.width, 30000); // ten RBWs, the step not asking for zero span
  EXPECT_DOUBLE_EQ(own.span.from, 3.485e6);
  run.limits = {{.limit = flat(1e6, 5e6, -30, 100e3)}};
  Remeasure const limited = run.remeasure_of(1, emission);
  EXPECT_DOUBLE_EQ(limited.rbw, 100e3);
  EXPECT_DOUBLE_EQ(limited.width, 1e6); // ten RBWs, more than two bandwidths
}
TEST(RunTrace, APartAnswersForItsLowerEdgeAndTheLastPartForBoth) {
  Trace const trace{.x = {0, 10, 20, 30}, .level = {1, 2, 3, 4}};
  EXPECT_EQ(clip(trace, {.from = 10, .to = 20}, false).x, (std::vector<double>{10}));
  EXPECT_EQ(clip(trace, {.from = 10, .to = 20}, true).level, (std::vector<double>{2, 3}));
  // a thousandth of the spacing is the same point
  EXPECT_EQ(clip(trace, {.from = 10.005, .to = 20.005}, false).x, (std::vector<double>{10}));
  EXPECT_TRUE(clip(trace, {.from = 40, .to = 50}, true).x.empty());
  EXPECT_TRUE(clip({}, {.from = 0, .to = 1}, true).x.empty());
}

TEST(RunTrace, ASweepReachesAPartsEdgesWithinOneSpacing) {
  Trace const trace{.x = {0, 10, 20, 30}, .level = {1, 2, 3, 4}};
  EXPECT_EQ(spacing(trace), 10);
  EXPECT_EQ(spacing({.x = {5}, .level = {1}}), 0);
  EXPECT_TRUE(reaches(trace, {.from = -10, .to = 40}));
  EXPECT_FALSE(reaches(trace, {.from = -10.1, .to = 30}));
  EXPECT_FALSE(reaches(trace, {.from = 0, .to = 40.1}));
  EXPECT_FALSE(reaches({}, {.from = 0, .to = 1}));
}

TEST(RunTrace, JoinedPartsKeepTheWorstAndAPartWithoutPointsChangesNothing) {
  auto const judged = [](double at_x, double margin) {
    return Judged{.x = {at_x}, .level = {0}, .limit = {margin}, .margin = {margin}, .margins = {margin}};
  };
  Joined const one = Joined{}.with({.x = {1}, .level = {0}}, judged(1, 3));
  Joined const two = one.with({.x = {2}, .level = {0}}, judged(2, 3));
  EXPECT_EQ(two.trace.x, (std::vector<double>{1, 2}));
  ASSERT_TRUE(two.worst.has_value());
  EXPECT_EQ(two.worst->x, 2) << "of equal margins the later one";
  Joined const none = two.with({}, {.x = {}, .level = {}, .limit = {}, .margin = {}, .margins = {std::nullopt}});
  EXPECT_EQ(none.trace.x, two.trace.x);
  EXPECT_EQ(none.worst->x, 2);
  EXPECT_EQ(none.margins, two.margins);
}

TEST(RunTrace, ASweepWithoutAStatedRbwTakesThePointSpacing) {
  rfbench::device::Frame frame;
  frame.x = rfbench::device::Axis{.points = rfbench::device::Grid{.start = 100, .stop = 120, .count = 3}, .unit = "Hz"};
  frame.channels.push_back(rfbench::device::Channel{.id = "a", .unit = "dBm", .data = std::vector<float>{-10, -20, -30}});
  auto const swept = read_sweep(frame, {});
  ASSERT_TRUE(swept.has_value());
  EXPECT_EQ(swept->trace.x, (std::vector<double>{100, 110, 120}));
  EXPECT_EQ(swept->rbw, 10);
  EXPECT_TRUE(swept->rbw_assumed);
  frame.channels.front().unit = "dBFS";
  EXPECT_FALSE(read_sweep(frame, {}).has_value());
}

} // namespace
