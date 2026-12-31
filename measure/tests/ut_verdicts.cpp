#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "measurement_rows.hpp"

#include "rfbench/measure/measure.hpp"

namespace {

using namespace measurement_test;

TEST(Verdict, FailsOverTheLimitAndPassesAgainOneDbUnderIt) {
  Settings settings;
  settings.measurement = of("channel_power", R"({"start":99.5,"stop":199.5,"limit":-80})");
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const passed = [&](double above_limit) {
    auto const dbm = sampled(Domain::spectrum, [above_limit](double) { return floor_dbm + above_limit; });
    return processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1)->measurement->passed;
  };
  EXPECT_EQ(passed(-2), true);
  EXPECT_EQ(passed(-0.1), true);
  EXPECT_EQ(passed(0.1), false);
  EXPECT_EQ(passed(-0.5), false);
  EXPECT_EQ(passed(-1.5), true);
}

TEST(Verdict, AnObwPassesAgainOnePointUnderItsLimit) {
  Settings settings;
  settings.measurement = of("obw", R"({"mode":"db_down","limit":200})");
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const passed = [&](double upto) {
    auto const dbm = sampled(Domain::spectrum, block(400, upto, -20, -100));
    return processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1)->measurement->passed;
  };
  // The 3 dB width of a block from 400 to `upto` is upto - 399.9.
  EXPECT_EQ(passed(598), true);
  EXPECT_EQ(passed(600), false); // 0.1 Hz over
  EXPECT_EQ(passed(599), false); // 0.9 Hz under
  EXPECT_EQ(passed(598), true);
}

// A level that sits at its limit on an averaged trace: each frame's margin is on either side of 0.
TEST(Verdict, HoldsStillForALevelAtTheLimitOfAnAveragedTrace) {
  struct AtLimit {
    std::string id;
    std::string row;   // whose verdict
    std::string limit; // the settings' pointer to its limit
    MeasurementSpec spec;
    Levels levels;
    Domain domain = Domain::spectrum;
  };
  auto const carrier_and_tone = [](double at_x) {
    if(at_x >= 450 && at_x <= 550) {
      return -30.0;
    }
    return std::abs(at_x - 700) < 0.5 ? -60.0 : floor_dbm;
  };
  std::vector<AtLimit> const tried{
      {"channel_power", "limit", "/limit", of("channel_power", R"({"start":449.5,"stop":550.5,"limit":0})"), block(450, 550, -60, floor_dbm)},
      {"aclr", "a1_upper_rel", "/adjacent/0/limit",
       of("aclr", R"({"start":399.5,"stop":499.5,"adjacent":[{"offset":200,"bandwidth":100,"limit":0}]})"), block(399.6, 699.4, -60, floor_dbm)},
      {"obw", "limit", "/limit", of("obw", R"({"limit":100})"), block(400, 599, -40, -200)},
      {"sem", "segment1", "/segments/0/level",
       of("sem", R"({"start":449.5,"stop":550.5,"segments":[{"from":"carrier","start":150,"stop":250,"level":0,"unit":"abs"}]})"), carrier_and_tone},
      {"spurious", "range1", "/ranges/0/level", of("spurious", R"({"ranges":[{"start":650,"stop":750,"level":-60}]})"),
       tones({{500, -30}, {700, -60}})},
      {"phase_noise", "offset1", "/offsets/0/limit", of("phase_noise", R"({"offsets":[{"offset":100,"limit":0}]})"),
       [](double at_x) { return std::abs(at_x - 500) < 0.5 ? -10.0 : -80.0; }},
  };
  for(AtLimit const &one : tried) {
    SCOPED_TRACE(one.id);
    Case const signal{.id = one.id, .domain = one.domain, .levels = one.levels};
    std::vector<double> const clean = sampled(one.domain, one.levels);
    // The margins and verdicts of 200 averaged frames after 40 to settle.
    auto const judged = [&](MeasurementSpec const &spec) {
      std::mt19937 rng(5); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
      Settings settings;
      settings.measurement = spec;
      settings.traces[0].mode = TraceMode::average;
      settings.traces[0].count = 10;
      Processor processor{settings};
      std::vector<measure::Row> out;
      for(std::uint64_t sequence = 1; sequence <= 240; ++sequence) {
        auto const result = processor.process(noisy(signal, clean, 60, rng, sequence), tags(), 1);
        if(sequence > 40) {
          out.push_back(row_of(*result->measurement, one.row));
        }
      }
      return out;
    };
    // The limit moved to where the mean margin is 0.
    MeasurementSpec spec = one.spec;
    auto const pointer = nlohmann::json::json_pointer{one.limit};
    double mean = 0;
    auto const first = judged(spec);
    for(auto const &row : first) {
      mean += value_of(row.margin) / static_cast<double>(first.size());
    }
    spec.fields[pointer] = spec.fields[pointer].get<double>() - mean;
    std::size_t above = 0;
    std::size_t changes = 0;
    auto const rows = judged(spec);
    std::optional<bool> last = rows.front().passed;
    for(auto const &row : rows) {
      above += value_of(row.margin) > 0 ? 1U : 0U;
      EXPECT_FALSE(value_of(row.margin) < 0 && row.passed == true);
      changes += last != row.passed ? 1U : 0U;
      last = row.passed;
    }
    EXPECT_LE(changes, 1U) << "margins above 0: " << above;
  }
}

TEST(Limits, AChannelPowerPassesOrFailsByItsLimitInTheTracesUnit) {
  for(std::string const unit : {"dBm", "W"}) {
    SCOPED_TRACE(unit);
    auto const judged = [&unit](double limit_dbm) {
      auto spec = of("channel_power", R"({"start":99.5,"stop":199.5})");
      spec.fields["limit"] = in_unit(limit_dbm, unit);
      return run(spec, clean_frame(Domain::spectrum, flat(), unit));
    };
    auto const under = judged(-78);
    EXPECT_NEAR(value_of(row_of(under, "limit").margin), 2, 1e-4);
    EXPECT_EQ(under.passed, true);
    auto const over = judged(-83);
    EXPECT_NEAR(value_of(row_of(over, "limit").margin), -3, 1e-4);
    EXPECT_EQ(over.passed, false);
  }
  EXPECT_FALSE(run(of("channel_power", R"({"start":99.5,"stop":199.5})"), clean_frame(Domain::spectrum, flat())).passed.has_value());
  // A window the sweep holds in part can fail, not pass.
  EXPECT_FALSE(run(of("channel_power", R"({"start":-200,"stop":100,"limit":0})"), clean_frame(Domain::spectrum, flat())).passed.has_value());
  EXPECT_EQ(run(of("channel_power", R"({"start":-200,"stop":100,"limit":-99})"), clean_frame(Domain::spectrum, flat())).passed, false);
}

TEST(Limits, AnAdjacentPairHasItsOwnInDbcOrInTheChannelsUnit) {
  // Both sides 40 dB below the channel, at -80 dBm.
  auto const judged = [](char const *adjacent) {
    auto spec = of("aclr", R"({"start":399.5,"stop":499.5})");
    spec.fields["adjacent"] = nlohmann::json::parse(adjacent);
    return run(spec, clean_frame(Domain::spectrum, block(399.6, 499.4, -60, floor_dbm)));
  };
  auto const relative = judged(R"([{"offset":200,"bandwidth":100,"limit":-30}])");
  EXPECT_NEAR(value_of(row_of(relative, "a1_lower_rel").margin), 10, 1e-4);
  EXPECT_FALSE(row_of(relative, "a1_lower").limit.has_value());
  EXPECT_EQ(relative.passed, true);
  auto const absolute = judged(R"([{"offset":200,"bandwidth":100,"limit":-90,"unit":"abs"}])");
  EXPECT_NEAR(value_of(row_of(absolute, "a1_upper").margin), -10, 1e-4);
  EXPECT_FALSE(row_of(absolute, "a1_upper_rel").limit.has_value());
  EXPECT_EQ(absolute.passed, false);
  EXPECT_FALSE(judged(R"([{"offset":200,"bandwidth":100}])").passed.has_value());
  // The upper channel lies outside the span: the passing lower one decides nothing, a failing one does.
  EXPECT_FALSE(judged(R"([{"offset":400,"bandwidth":100},{"offset":600,"bandwidth":100,"limit":-30}])").passed.has_value());
  auto spec = of("aclr", R"({"start":599.5,"stop":699.5,"adjacent":[{"offset":400,"bandwidth":100,"limit":-30}]})");
  auto const input = clean_frame(Domain::spectrum, block(599.6, 699.4, -60, floor_dbm));
  EXPECT_FALSE(run(spec, input).passed.has_value());
  spec.fields["adjacent"][0]["limit"] = -50;
  EXPECT_EQ(run(spec, input).passed, false);
}

TEST(Limits, AnObwHasItsOwnInHz) {
  auto const input = clean_frame(Domain::spectrum, block(400, 599, -20, -200));
  auto const under = run(of("obw", R"({"percent":97.9,"limit":200})"), input);
  EXPECT_NEAR(value_of(row_of(under, "limit").margin), 4.2, 1e-9);
  EXPECT_EQ(under.passed, true);
  EXPECT_EQ(run(of("obw", R"({"percent":97.9,"limit":190})"), input).passed, false);
  EXPECT_FALSE(run(of("obw", R"({"percent":97.9})"), input).passed.has_value());
}

TEST(Limits, ASegmentInChannelWidthsWithASlope) {
  // The channel is 200 Hz wide around 500: one to two widths below it are 100...300 Hz, the limit -30 near and -40 far.
  auto const result = run(of("sem", R"({"start":400,"stop":600,"segments":[
                               {"from":"width","side":"lower","start":1,"stop":2,"level":-30,"level_stop":-40,"unit":"abs"},
                               {"from":"zero","start":700,"stop":900,"level":-50,"unit":"abs"}]})"),
                          clean_frame(Domain::spectrum, tones({{200, -38}, {800, -45}})));
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "segment1").x), 200);
  EXPECT_NEAR(value_of(row_of(result, "segment1").limit), -35, 1e-4);
  EXPECT_NEAR(value_of(row_of(result, "segment1").margin), 3, 1e-4);
  EXPECT_NEAR(value_of(row_of(result, "segment2").margin), -5, 1e-4);
  EXPECT_EQ(result.passed, false);
  ASSERT_EQ(result.art.limits.size(), 2U);
  EXPECT_DOUBLE_EQ(result.art.limits[0].from, 100);
  EXPECT_DOUBLE_EQ(result.art.limits[0].to, 300);
  EXPECT_NEAR(result.art.limits[0].y, -40, 1e-9);
  EXPECT_NEAR(result.art.limits[0].y2, -30, 1e-9);
  EXPECT_DOUBLE_EQ(result.art.limits[1].from, 700);
  EXPECT_DOUBLE_EQ(result.art.limits[1].to, 900);
  // 3 dB under the first piece is close, the second is crossed.
  EXPECT_NEAR(value_of(result.art.limits[0].margin), 3, 1e-4);
  EXPECT_EQ(result.art.limits[0].state, rfbench::measure::LineState::close);
  EXPECT_EQ(result.art.limits[1].state, rfbench::measure::LineState::fail);
}

TEST(Limits, ASpurRangeFromTheCarrierInWidthsInDbcAndPerBandwidth) {
  // The carrier 0 dBm at 500 Hz. 550...750 Hz at -30 dBc, one to three widths of 100 Hz below it at -20 dBm.
  auto const result = run(of("spurious", R"({"width":100,"exclude":0,"ranges":[
                               {"from":"carrier","side":"upper","start":50,"stop":250,"level":-30,"unit":"dBc"},
                               {"from":"width","side":"lower","start":1,"stop":3,"level":-20},
                               {"start":850,"stop":950,"level":-50,"bandwidth":3}]})"),
                          clean_frame(Domain::spectrum, tones({{300, -25}, {500, 0}, {700, -25}, {899, -55}, {900, -55}, {901, -55}})));
  EXPECT_NEAR(value_of(row_of(result, "range1").margin), -5, 1e-4);
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "range1").x), 700);
  EXPECT_NEAR(value_of(row_of(result, "range2").margin), 5, 1e-4);
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "range2").x), 300);
  EXPECT_NEAR(value_of(row_of(result, "range3").value), -55 + (10 * std::log10(3.0)), 1e-3);
  EXPECT_EQ(result.passed, false);
}

} // namespace
