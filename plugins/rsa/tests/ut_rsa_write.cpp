#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using fake::fake;
using namespace rfbench::plugins::rsa;
using std::views::enumerate;
namespace v = rfbench::plugins::rsa::vendor;
using namespace std::chrono_literals;

TEST_F(Rsa, AWindowTheLibraryRefusesIsRejectedWholeAndTheCenterGoesBack) {
  open();
  auto const report = written({{Id{"sweep.start"}, Value{1.0e9}}, {Id{"sweep.stop"}, Value{1.0001e9}}}); // below the 300 kHz RBW
  for(char const *id : {"sweep.start", "sweep.stop"}) {
    EXPECT_EQ(result_for(report, id).outcome, Outcome::rejected) << id;
    EXPECT_NE(result_for(report, id).message.find("(1103)"), std::string::npos) << result_for(report, id).message;
  }
  auto const now = values({"sweep.center", "sweep.span"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.center"), 1.5e9);
  EXPECT_DOUBLE_EQ(real(now, "sweep.span"), 40e6);
}

TEST_F(Rsa, ACenterNearZeroNarrowsTheSpan) {
  open();
  fake().clear_calls();
  auto const report = written({{Id{"sweep.center"}, Value{1e6}}}); // the 40 MHz held would start below 0 Hz
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied) << result_for(report, "sweep.center").message;
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetSettings(span=2000000"));
  auto const now = values({"sweep.start", "sweep.stop"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.start"), 0);
  EXPECT_DOUBLE_EQ(real(now, "sweep.stop"), 2e6);
  auto const both = written({{Id{"sweep.center"}, Value{1e6}}, {Id{"sweep.span"}, Value{4e6}}});
  EXPECT_EQ(result_for(both, "sweep.span").outcome, Outcome::coerced) << result_for(both, "sweep.span").message;
  EXPECT_DOUBLE_EQ(real(values({"sweep.start"}), "sweep.start"), 0);
}

TEST_F(Rsa, ALevelBehindTheOutputInTheSameWriteIsSetBeforeTheOutputComesOn) {
  open();
  fake().clear_calls();
  auto const first = written({{Id{"generator.output"}, Value{true}}, {Id{"generator.level"}, Value{-30.0}}});
  EXPECT_EQ(result_for(first, "generator.output").outcome, Outcome::applied) << result_for(first, "generator.output").message;
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-30)"}));

  written({{Id{"generator.output"}, Value{false}}, {Id{"generator.level"}, Value{-3.0}}});
  fake().clear_calls();
  written({{Id{"generator.output"}, Value{true}}, {Id{"generator.level"}, Value{-30.0}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-30)"}));
}

TEST_F(Rsa, TheUnitIsWrittenBeforeALevel) {
  open();
  auto const report = written({{Id{"ref_level"}, Value{20.0}}, {Id{"unit.power"}, Value{std::string{"dBmV"}}}});
  EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::applied) << result_for(report, "ref_level").message;
  EXPECT_NEAR(real(values({"ref_level"}), "ref_level"), 20.0, 1e-9);
}

TEST_F(Rsa, ARsaWritesAndReadsBackEveryParameter) {
  open();
  struct Row {
    Id id;
    Value value;
    std::string call;
  };
  std::vector<Row> const rows = {
      {"sweep.center", Value{2e9}, "CONFIG_SetCenterFreq(2000000000)"},
      {"sweep.span", Value{5e6}, "SPECTRUM_SetSettings(span=5000000"},
      {"sweep.points", Value{std::int64_t{4001}}, "points=4001"},
      {"rbw", Value{3e3}, "rbw=3000"},
      {"window", Value{std::string{"hann"}}, "window=5"},
      {"ref_level", Value{-30.0}, "CONFIG_SetReferenceLevel(-30)"},
      {"attenuation.auto", Value{false}, "CONFIG_SetAutoAttenuationEnable(0)"},
      {"attenuation", Value{10.0}, "CONFIG_SetRFAttenuator(-10)"},
      {"preamp", Value{true}, "CONFIG_SetRFPreampEnable(1)"},
      {"detector", Value{std::string{"rms"}}, "SPECTRUM_SetTraceType(0,1,2)"},
      {"continuous", Value{false}, ""},
  };
  for(Row const &row : rows) {
    fake().clear_calls();
    auto const report = written({{row.id, row.value}});
    auto const &result = result_for(report, row.id);
    EXPECT_EQ(result.outcome, Outcome::applied) << row.id << ": " << result.message;
    EXPECT_TRUE(values_equal_for_test(result.value, row.value)) << row.id;
    if(!row.call.empty()) {
      EXPECT_TRUE(std::ranges::any_of(fake().calls(), [&](std::string const &call) { return call.find(row.call) != std::string::npos; }))
          << row.id << " did not log " << row.call;
    }
    auto const read_back = values({row.id});
    ASSERT_EQ(read_back.size(), 1U);
    EXPECT_TRUE(values_equal_for_test(read_back[0].second, row.value)) << row.id;
  }
  auto const all = values();
  EXPECT_DOUBLE_EQ(real(all, "sweep.span"), real(all, "sweep.stop") - real(all, "sweep.start"));
  EXPECT_DOUBLE_EQ(real(all, "sweep.start"), 2e9 - 2.5e6);

  fake().clear_calls();
  auto const edges = written({{Id{"sweep.start"}, Value{1.0e9}}, {Id{"sweep.stop"}, Value{1.2e9}}});
  EXPECT_EQ(result_for(edges, "sweep.start").outcome, Outcome::applied);
  EXPECT_EQ(result_for(edges, "sweep.stop").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetCenterFreq(1100000000)"));
  EXPECT_NE(fake().calls().at(static_cast<std::size_t>(position(fake().calls(), "SPECTRUM_SetSettings"))).find("span=200000000"), std::string::npos);

  fake().coerce(4e3, 3e3);
  auto const coerced = written({{Id{"rbw"}, Value{4e3}}});
  EXPECT_EQ(result_for(coerced, "rbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(coerced, "rbw").value), 3e3);

  // an RBW reads back a few ppm off: 3 kHz as 2999.98 Hz
  fake().coerce(3e3, 2999.98062);
  EXPECT_EQ(result_for(written({{Id{"rbw"}, Value{3e3}}}), "rbw").outcome, Outcome::applied);

  // RSA_API.h: odd only
  fake().clear_calls();
  auto const even = written({{Id{"sweep.points"}, Value{std::int64_t{1000}}}});
  EXPECT_EQ(result_for(even, "sweep.points").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(result_for(even, "sweep.points").value), 1001);
  EXPECT_NE(fake().calls().at(static_cast<std::size_t>(position(fake().calls(), "SPECTRUM_SetSettings"))).find("points=1001"), std::string::npos);
  EXPECT_DOUBLE_EQ(parameter_of(dev().schema(), "sweep.points")->ranges.at(0).step, 2.0);
  EXPECT_EQ(parameter_of(dev().schema(), "detector")->choices.at(2).label, "RMS");
}

// The read-back is Spectrum_Settings.vbw: actualVBW reads 0.
TEST_F(Rsa, ARsaWritesAndReadsBackTheVbw) {
  open();
  EXPECT_EQ(std::get<bool>(*find(values({"vbw.enabled"}), "vbw.enabled")), false);
  fake().clear_calls();
  auto const report = written({{Id{"vbw"}, Value{30e3}}, {Id{"vbw.enabled"}, Value{true}}, {Id{"rbw"}, Value{100e3}}});
  EXPECT_EQ(result_for(report, "vbw").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "vbw.enabled").outcome, Outcome::applied);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetSettings"), 1) << "one call for every sweep entry";
  auto const calls = fake().calls();
  EXPECT_NE(calls.at(static_cast<std::size_t>(position(calls, "SPECTRUM_SetSettings"))).find("vbw=30000 vbw_on=1"), std::string::npos);
  auto const back = values({"vbw", "vbw.enabled"});
  EXPECT_DOUBLE_EQ(real(back, "vbw"), 30e3) << "Spectrum_Settings.vbw, not actualVBW (0)";
  EXPECT_EQ(std::get<bool>(*find(back, "vbw.enabled")), true);
  auto const high = written({{Id{"vbw"}, Value{1e9}}});
  EXPECT_EQ(result_for(high, "vbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(high, "vbw").value), 10e6);
  auto const low = written({{Id{"vbw"}, Value{0.5}}});
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(low, "vbw").value), 1.0);
  fake().clear_calls();
  auto const bad = written({{Id{"vbw"}, Value{std::nan("")}}, {Id{"vbw.enabled"}, Value{std::string{"on"}}}});
  EXPECT_EQ(result_for(bad, "vbw").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(bad, "vbw.enabled").outcome, Outcome::rejected);
  EXPECT_FALSE(contains(fake().calls(), "SPECTRUM_SetSettings"));
  auto const off = written({{Id{"vbw.enabled"}, Value{false}}});
  EXPECT_EQ(result_for(off, "vbw.enabled").outcome, Outcome::applied);
  auto const &schema = dev().schema();
  auto const *const vbw = parameter_of(schema, "vbw");
  ASSERT_NE(vbw, nullptr);
  EXPECT_EQ(vbw->tag, "spectrum.vbw");
  EXPECT_TRUE(vbw->shapes_data);
  EXPECT_DOUBLE_EQ(vbw->ranges.at(0).max, 10e6);
}

TEST_F(Rsa, ARsaTracesTwoAndThreeAreSchemaChangesAndFramesCarryTheEnabledOnes) {
  open();
  auto const channels = [&] { return dev().schema().streams.at(0).channels; };
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]"}));
  auto const initial = values({"trace[2].enabled", "trace[2].detector", "trace[3].detector"});
  EXPECT_EQ(std::get<bool>(*find(initial, "trace[2].enabled")), false);
  EXPECT_EQ(std::get<std::string>(*find(initial, "trace[2].detector")), "neg_peak");
  EXPECT_EQ(std::get<std::string>(*find(initial, "trace[3].detector")), "rms");

  fake().clear_calls();
  auto const detector_only = written({{Id{"trace[2].detector"}, Value{std::string{"sample"}}}});
  EXPECT_FALSE(detector_only.schema_changed) << "no trace was enabled or disabled";
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(1,0,3)"));

  fake().clear_calls();
  auto const enable =
      written({{Id{"trace[3].enabled"}, Value{true}}, {Id{"trace[3].detector"}, Value{std::string{"peak"}}}, {Id{"trace[2].enabled"}, Value{true}}});
  EXPECT_TRUE(enable.schema_changed);
  EXPECT_EQ(result_for(enable, "trace[3].enabled").outcome, Outcome::applied);
  EXPECT_EQ(result_for(enable, "trace[3].detector").outcome, Outcome::applied);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetTraceType"), 2) << "one call per trace";
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(2,1,0)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(1,1,3)"));
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]", "trace[2]", "trace[3]"}));

  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(0,801)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(1,801)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(2,801)"));
  EXPECT_EQ(fake().count_of("SPECTRUM_GetTraceInfo"), 1);
  Frame const frame = probe.frames().at(0);
  ASSERT_EQ(frame.channels.size(), 3U);
  for(auto const [index, expected] : enumerate(std::array<float, 3>{-100.0F, -90.0F, -80.0F})) {
    EXPECT_EQ(frame.channels[static_cast<std::size_t>(index)].id, "trace[" + std::to_string(index + 1) + "]");
    EXPECT_FLOAT_EQ(std::get<std::vector<float>>(frame.channels[static_cast<std::size_t>(index)].data)[0], expected);
  }
  EXPECT_EQ(std::get<bool>(*find(frame.provenance, "trace[2].enabled")), true);

  auto const disable = written({{Id{"trace[2].enabled"}, Value{false}}});
  EXPECT_TRUE(disable.schema_changed);
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]", "trace[3]"}));
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_FALSE(contains(fake().calls(), "SPECTRUM_GetTrace(1,")) << "a disabled trace is never read";
  Frame const second = probe.frames().at(1);
  ASSERT_EQ(second.channels.size(), 2U);
  EXPECT_EQ(second.channels[1].id, "trace[3]");
  EXPECT_FLOAT_EQ(std::get<std::vector<float>>(second.channels[1].data)[0], -80.0F);
  EXPECT_FALSE(written({{Id{"trace[2].enabled"}, Value{false}}}).schema_changed) << "no change";
  auto const bad = written({{Id{"trace[2].enabled"}, Value{std::string{"yes"}}}, {Id{"trace[3].detector"}, Value{std::string{"x"}}}});
  EXPECT_EQ(result_for(bad, "trace[2].enabled").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(bad, "trace[3].detector").outcome, Outcome::rejected);
}

// The API takes dBm; converted at 50 ohm.
TEST_F(Rsa, ARsaUnitPowerSendsTheVendorUnitConvertsTheReferenceLevelAndLabelsTheFrame) {
  open();
  struct Row {
    char const *id;
    int vendor;
    double zero_dbm_level; // the reference level 0 dBm in the unit
    double ref_in_unit;    // written in the unit
    double ref_dbm;        // what the library gets
  };
  double const dbmv = (10.0 * std::log10(50.0)) + 30.0;
  std::vector<Row> const rows = {
      {"W", 1, 1e-3, 1e-6, -30.0},
      {"V", 2, std::sqrt(1e-3 * 50.0), 0.1, (10.0 * std::log10(0.01 / 50.0)) + 30.0},
      {"A", 3, std::sqrt(1e-3 / 50.0), 1e-3, (10.0 * std::log10(1e-6 * 50.0)) + 30.0},
      {"dBmV", 4, dbmv, 20.0, 20.0 - dbmv},
      {"dBm", 0, 0.0, -20.0, -20.0},
  };
  EXPECT_EQ(real(values({"ref_level"}), "ref_level"), 0.0);
  for(Row const &row : rows) {
    fake().reference = 0;
    fake().clear_calls();
    auto const report = written({{Id{"unit.power"}, Value{std::string{row.id}}}});
    EXPECT_TRUE(report.schema_changed) << row.id;
    EXPECT_EQ(result_for(report, "unit.power").outcome, Outcome::applied) << row.id;
    auto const calls = fake().calls();
    EXPECT_NE(calls.at(static_cast<std::size_t>(position(calls, "SPECTRUM_SetSettings"))).find("unit=" + std::to_string(row.vendor)),
              std::string::npos)
        << row.id;
    EXPECT_FALSE(contains(calls, "CONFIG_SetReferenceLevel")) << "the unit write leaves the level";
    EXPECT_NEAR(real(values({"ref_level"}), "ref_level"), row.zero_dbm_level, 1e-9) << row.id;
    auto const &schema = dev().schema();
    auto const *const level = parameter_of(schema, "ref_level");
    EXPECT_EQ(level->unit, row.id);
    if(std::string_view{row.id} == "W") {
      EXPECT_NEAR(level->ranges.at(0).max, 1.0, 1e-12);   // +30 dBm
      EXPECT_NEAR(level->ranges.at(0).min, 1e-16, 1e-24); // -130 dBm
    }
    EXPECT_EQ(std::get<std::string>(*find(values({"unit.power"}), "unit.power")), row.id);
    EXPECT_FALSE(written({{Id{"unit.power"}, Value{std::string{row.id}}}}).schema_changed) << "the same unit again";

    auto const level_write = written({{Id{"ref_level"}, Value{row.ref_in_unit}}});
    EXPECT_EQ(result_for(level_write, "ref_level").outcome, Outcome::applied) << row.id;
    EXPECT_NEAR(fake().reference, row.ref_dbm, 1e-9) << row.id;
    EXPECT_NEAR(real(values({"ref_level"}), "ref_level"), row.ref_in_unit, std::abs(row.ref_in_unit) * 1e-9) << row.id;
    ASSERT_TRUE(acquire_until(probe.frames().size() + 1).has_value());
    EXPECT_EQ(probe.frames().back().channels.at(0).unit, row.id);
    EXPECT_EQ(std::get<std::string>(*find(probe.frames().back().provenance, "unit.power")), row.id);
  }
  // a linear unit has no level at or below 0; the unit and the level may come in one write, in request order
  written({{Id{"unit.power"}, Value{std::string{"W"}}}});
  fake().clear_calls();
  auto const bad = written({{Id{"ref_level"}, Value{0.0}}, {Id{"ref_level"}, Value{-1e-3}}});
  EXPECT_EQ(bad.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(bad.results[1].outcome, Outcome::rejected);
  EXPECT_FALSE(contains(fake().calls(), "CONFIG_SetReferenceLevel"));
  auto const clamped = written({{Id{"ref_level"}, Value{1e-30}}});
  EXPECT_EQ(result_for(clamped, "ref_level").outcome, Outcome::coerced) << "below -130 dBm";
  EXPECT_NEAR(fake().reference, -130.0, 1e-9);
  auto const both = written({{Id{"unit.power"}, Value{std::string{"dBm"}}}, {Id{"ref_level"}, Value{-40.0}}});
  EXPECT_EQ(result_for(both, "ref_level").outcome, Outcome::applied);
  EXPECT_NEAR(fake().reference, -40.0, 1e-9);
  EXPECT_FALSE(written({{Id{"ref_level"}, Value{-1.0}}}).schema_changed) << "a negative dBm level is fine";
  auto const unknown = written({{Id{"unit.power"}, Value{std::string{"dBuV"}}}});
  EXPECT_EQ(result_for(unknown, "unit.power").outcome, Outcome::rejected);
  EXPECT_FALSE(unknown.schema_changed);
  EXPECT_NEAR(real(values({"display.range"}), "display.range"), 100.0, 0) << "dB values stay dB";
}

TEST_F(Rsa, ARsaGeneratorFrequencyFollowsTheCenterAndIsAbsentWithoutAGenerator) {
  open();
  EXPECT_DOUBLE_EQ(real(values({"generator.frequency"}), "generator.frequency"), 1.5e9);
  written({{Id{"sweep.center"}, Value{2.25e9}}});
  EXPECT_DOUBLE_EQ(real(values({"generator.frequency"}), "generator.frequency"), 2.25e9);
  auto const &schema = dev().schema();
  auto const *const frequency = parameter_of(schema, "generator.frequency");
  ASSERT_NE(frequency, nullptr);
  EXPECT_EQ(frequency->access, Access::read);
  EXPECT_EQ(frequency->tag, "generator.frequency");
  EXPECT_EQ(frequency->unit, "Hz");
  EXPECT_TRUE(frequency->shapes_data);
  EXPECT_EQ(result_for(written({{Id{"generator.frequency"}, Value{1e9}}}), "generator.frequency").outcome, Outcome::rejected);
  device.reset();
  EXPECT_TRUE(wait_until_released(30s));
  fake().generator_installed = false;
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "generator.frequency"), nullptr);
}

TEST_F(Rsa, ARsaWritesAndReadsBackTheTrigger) {
  open();
  struct Row {
    Id id;
    Value value;
    std::string call;
  };
  std::vector<Row> const rows = {
      {"trigger.mode", Value{std::string{"normal"}}, "TRIG_SetTriggerMode(1)"},
      {"trigger.source", Value{std::string{"video"}}, "TRIG_SetTriggerSource(1)"},
      {"trigger.slope", Value{std::string{"falling"}}, "TRIG_SetTriggerTransition(2)"},
      {"trigger.level", Value{-35.0}, "TRIG_SetIFPowerTriggerLevel(-35)"},
      {"trigger.position", Value{25.0}, "TRIG_SetTriggerPositionPercent(25)"},
  };
  for(Row const &row : rows) {
    fake().clear_calls();
    auto const report = written({{row.id, row.value}});
    auto const &result = result_for(report, row.id);
    EXPECT_EQ(result.outcome, Outcome::applied) << row.id << ": " << result.message;
    EXPECT_TRUE(values_equal_for_test(result.value, row.value)) << row.id;
    EXPECT_TRUE(contains(fake().calls(), row.call)) << row.id << " did not log " << row.call;
    auto const read_back = values({row.id}); // the five trigger Gets join read(ids)
    ASSERT_EQ(read_back.size(), 1U);
    EXPECT_TRUE(values_equal_for_test(read_back[0].second, row.value)) << row.id;
  }

  // Two of them are no shared tag_value.
  fake().clear_calls();
  auto const back = written({{Id{"trigger.mode"}, Value{std::string{"auto"}}},
                             {Id{"trigger.source"}, Value{std::string{"external"}}},
                             {Id{"trigger.slope"}, Value{std::string{"rising"}}}});
  EXPECT_EQ(result_for(back, "trigger.mode").outcome, Outcome::applied);
  EXPECT_EQ(result_for(back, "trigger.source").outcome, Outcome::applied);
  EXPECT_EQ(result_for(back, "trigger.slope").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerMode(0)"));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerSource(0)"));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerTransition(1)"));

  auto const tag_of = [&](std::string_view id, std::string_view choice) -> std::string {
    for(Parameter const &parameter : dev().schema().parameters) {
      if(parameter.id == id) {
        for(Choice const &candidate : parameter.choices) {
          if(candidate.id == choice) {
            return candidate.tag_value;
          }
        }
      }
    }
    return "<no such choice>";
  };
  EXPECT_EQ(tag_of("trigger.mode", "auto"), "auto");
  EXPECT_EQ(tag_of("trigger.mode", "normal"), "normal");
  EXPECT_EQ(tag_of("trigger.source", "video"), "video");
  EXPECT_EQ(tag_of("trigger.source", "time"), "<no such choice>") << "the API manual does not document it";
  EXPECT_EQ(tag_of("trigger.slope", "rising"), "rising");
  EXPECT_EQ(tag_of("trigger.slope", "either"), "vendor:either");

  fake().clear_calls();
  auto const above = written({{Id{"trigger.position"}, Value{150.0}}});
  EXPECT_EQ(result_for(above, "trigger.position").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(above, "trigger.position").value), 100.0);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerPositionPercent(100)"));
  fake().clear_calls();
  auto const below = written({{Id{"trigger.position"}, Value{-5.0}}});
  EXPECT_EQ(result_for(below, "trigger.position").outcome, Outcome::coerced);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerPositionPercent(0)"));

  fake().clear_calls();
  auto const rejected =
      written({{Id{"trigger.mode"}, Value{std::string{"single"}}}, {Id{"trigger.slope"}, Value{true}}, {Id{"trigger.level"}, Value{std::nan("")}}});
  EXPECT_EQ(result_for(rejected, "trigger.mode").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(rejected, "trigger.slope").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(rejected, "trigger.level").outcome, Outcome::rejected);
  EXPECT_TRUE(fake().calls().empty());

  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  fake().ready_after = 0;
  auto const stopped = written({{Id{"trigger.mode"}, Value{std::string{"normal"}}}});
  EXPECT_EQ(result_for(stopped, "trigger.mode").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"DEVICE_Stop", "TRIG_SetTriggerMode(1)"}));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_GetTriggerPositionPercent")) << "the five Gets join the write's read-back";
}

TEST_F(Rsa, ARsaSweepEntriesApplyInOrderAndAnInvalidOneRejectsAllWithoutACall) {
  open();
  auto report = written({{Id{"sweep.span"}, Value{1e6}}, {Id{"sweep.center"}, Value{3e9}}});
  auto const now = values({"sweep.start", "sweep.stop"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.start"), 3e9 - 5e5) << "the center keeps the span";
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied);

  report = written({{Id{"sweep.center"}, Value{3e9}}, {Id{"sweep.span"}, Value{2e6}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.stop"}), "sweep.stop"), 3e9 + 1e6) << "the span keeps the center";

  auto const rejected_without_call = [&](Values const &changes, std::vector<Id> const &ids) {
    fake().clear_calls();
    auto const sweep_report = written(changes);
    for(auto const &id : ids) {
      EXPECT_EQ(result_for(sweep_report, id).outcome, Outcome::rejected) << id;
    }
    EXPECT_FALSE(contains(mutating(fake().calls()), "SPECTRUM_Set")) << "no sweep call";
    EXPECT_FALSE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq")) << "no sweep call";
    EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  };
  rejected_without_call({{Id{"sweep.start"}, Value{1e3}}, {Id{"sweep.stop"}, Value{5e3}}}, {"sweep.start", "sweep.stop"});
  rejected_without_call({{Id{"sweep.start"}, Value{0.0}}, {Id{"sweep.stop"}, Value{7.6e9}}}, {"sweep.start", "sweep.stop"});
  rejected_without_call({{Id{"sweep.start"}, Value{std::nan("")}}}, {"sweep.start"});
  rejected_without_call({{Id{"sweep.span"}, Value{-1e6}}}, {"sweep.span"}); // a negative span has no edge to keep

  // an invalid sweep does not stop the other entries
  fake().clear_calls();
  report = written({{Id{"sweep.start"}, Value{1e3}}, {Id{"sweep.stop"}, Value{5e3}}, {Id{"ref_level"}, Value{-20.0}}});
  EXPECT_EQ(result_for(report, "sweep.start").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "sweep.stop").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::applied);
}

TEST_F(Rsa, ARsaCoercesNumbersOutsideTheirRanges) {
  open();
  // The order keeps every derived window inside the library's center and span ranges.
  fake().clear_calls();
  auto const start = written({{Id{"sweep.start"}, Value{-1e9}}});
  EXPECT_EQ(result_for(start, "sweep.start").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(start, "sweep.start").value), 0.0);
  auto const center = written({{Id{"sweep.center"}, Value{8e9}}});
  EXPECT_EQ(result_for(center, "sweep.center").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(center, "sweep.center").value), 7.5e9);
  fake().clear_calls();
  auto const span = written({{Id{"sweep.span"}, Value{8e9}}});
  EXPECT_EQ(result_for(span, "sweep.span").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(span, "sweep.span").value), 7.5e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "SPECTRUM_SetSettings(span=7500000000"));

  auto const rbw = written({{Id{"rbw"}, Value{2e7}}});
  EXPECT_EQ(result_for(rbw, "rbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(rbw, "rbw").value), 1e7);

  auto const ref = written({{Id{"ref_level"}, Value{40.0}}});
  EXPECT_EQ(result_for(ref, "ref_level").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(ref, "ref_level").value), 30.0);

  // Kept in the plugin: no vendor call.
  fake().clear_calls();
  auto const range = written({{Id{"display.range"}, Value{201.0}}});
  EXPECT_EQ(result_for(range, "display.range").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(range, "display.range").value), 200.0);
  EXPECT_TRUE(mutating(fake().calls()).empty());
}

// The written edge wins, the other moves toward it, the span is minSpan.
TEST_F(Rsa, ARsaCoercesAWindowWithStartAboveStop) {
  open();
  ASSERT_EQ(written({{Id{"rbw"}, Value{1e3}}}).results.size(), 1U); // the 1 kHz span needs it
  fake().clear_calls();
  auto const above = written({{Id{"sweep.start"}, Value{2e9}}});
  EXPECT_EQ(result_for(above, "sweep.start").outcome, Outcome::coerced) << result_for(above, "sweep.start").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(above, "sweep.start").value), 2e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq(2000000500)")) << "the sweep call is sent";
  EXPECT_TRUE(contains(mutating(fake().calls()), "SPECTRUM_SetSettings(span=1000"));
  auto const now = values({"sweep.start", "sweep.stop", "sweep.span"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.start"), 2e9);
  EXPECT_DOUBLE_EQ(real(now, "sweep.stop"), 2e9 + 1000);
  EXPECT_DOUBLE_EQ(real(now, "sweep.span"), 1000);

  ASSERT_EQ(written({{Id{"sweep.center"}, Value{3e9}}, {Id{"sweep.span"}, Value{2e6}}}).results.size(), 2U);
  fake().clear_calls();
  auto const below = written({{Id{"sweep.stop"}, Value{1e9}}});
  EXPECT_EQ(result_for(below, "sweep.stop").outcome, Outcome::coerced) << result_for(below, "sweep.stop").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(below, "sweep.stop").value), 1e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq(999999500)"));
  auto const low = values({"sweep.start", "sweep.stop", "sweep.span"});
  EXPECT_DOUBLE_EQ(real(low, "sweep.start"), 1e9 - 1000);
  EXPECT_DOUBLE_EQ(real(low, "sweep.stop"), 1e9);
  EXPECT_DOUBLE_EQ(real(low, "sweep.span"), 1000);

  // A coerced window whose center falls outside the library's ranges rejects every sweep entry.
  fake().clear_calls();
  auto const outside = written({{Id{"sweep.start"}, Value{7.5e9 + 4}}}); // inside the edge range, past the max center
  EXPECT_EQ(result_for(outside, "sweep.start").outcome, Outcome::rejected) << result_for(outside, "sweep.start").message;
  EXPECT_FALSE(contains(mutating(fake().calls()), "SPECTRUM_Set")) << "no sweep call";
  EXPECT_FALSE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq")) << "no sweep call";
}

TEST_F(Rsa, ARsaWritesDisplayRangeWithoutAVendorCall) {
  open();
  auto const initial = values({"display.range"});
  ASSERT_EQ(initial.size(), 1U);
  EXPECT_DOUBLE_EQ(real(initial, "display.range"), 100);

  fake().clear_calls();
  auto const report = written({{Id{"display.range"}, Value{50.0}}});
  EXPECT_EQ(result_for(report, "display.range").outcome, Outcome::applied) << result_for(report, "display.range").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "display.range").value), 50.0);
  EXPECT_TRUE(fake().calls().empty()) << "the display range makes no vendor call";
  auto const now = values({"display.range"});
  EXPECT_DOUBLE_EQ(real(now, "display.range"), 50.0);

  fake().clear_calls();
  auto const outside = written({{Id{"display.range"}, Value{201.0}}});
  EXPECT_EQ(result_for(outside, "display.range").outcome, Outcome::coerced);
  EXPECT_TRUE(fake().calls().empty()) << "the coerced write makes no vendor call";
  auto const back = values({"display.range"});
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 200.0);
}

TEST_F(Rsa, ARsaWritingGeneratorOutputOnAgainKeepsTheDisplayRange) {
  open();
  written({{Id{"generator.level"}, Value{-25.0}}});
  auto report = written({{Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  written({{Id{"display.range"}, Value{50.0}}});
  fake().clear_calls();
  report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  EXPECT_TRUE(fake().calls().empty()) << "the output is already on: no vendor call, no read-back";
  EXPECT_DOUBLE_EQ(real(values({"display.range"}), "display.range"), 50.0);
  EXPECT_EQ(find(report.changed, "display.range"), nullptr) << "the display range did not change";
}

TEST_F(Rsa, ARsaAttenuationWrittenWhileAutoIsOnSwitchesAutoOff) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"attenuation"}, Value{10.0}}});
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"CONFIG_SetAutoAttenuationEnable(0)", "CONFIG_SetRFAttenuator(-10)"}));
  EXPECT_DOUBLE_EQ(fake().attenuator, -10.0);
  EXPECT_FALSE(std::get<bool>(*find(report.changed, "attenuation.auto")));
  EXPECT_EQ(parameter_of(dev().schema(), "attenuation.auto")->label, "Attenuation auto");

  // the later entry wins: auto switched on and then a value leaves auto off
  report = written({{Id{"attenuation.auto"}, Value{true}}, {Id{"attenuation"}, Value{20.0}}});
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "attenuation.auto").outcome, Outcome::coerced);
}

TEST_F(Rsa, ARsaTakesAWholeNumberForARealParameter) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{std::int64_t{1000000000}}}, {Id{"attenuation"}, Value{std::int64_t{10}}}});
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake().attenuator, -10.0);
}

TEST_F(Rsa, ARsaIqCenterIsComparedAsAFrequency) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  fake().center_error = 500.0; // 5e-7 off, inside the tolerance of other reals
  auto const report = written({{Id{"iq.center"}, Value{1.0e9}}});
  EXPECT_EQ(result_for(report, "iq.center").outcome, Outcome::coerced);
}

TEST_F(Rsa, ARsaMaximumInputFollowsTheAttenuationAndTheCenter) {
  open();
  auto const maximum = [&] { return std::get<double>(values({Id{"max_input_level"}}).at(0).second); };
  EXPECT_DOUBLE_EQ(maximum(), 20.0) << "auto attenuation reads 0 dB at open";
  auto report = written({{Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, Value{30.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 33.0);
  EXPECT_DOUBLE_EQ(maximum(), 33.0);
  report = written({{Id{"attenuation"}, Value{10.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 20.0);
  report = written({{Id{"attenuation"}, Value{20.0}}});
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more: the boundary itself reads 33";
  report = written({{Id{"sweep.center"}, Value{10e6}}});
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "a center of 10 MHz or more: the boundary itself reads 33";
  report = written({{Id{"sweep.center"}, Value{5e6}}, {Id{"attenuation"}, Value{30.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 13.0) << "below 10 MHz the lowest rating applies";
  auto const &parameters = dev().schema().parameters;
  auto const found = std::ranges::find(parameters, Id{"max_input_level"}, &Parameter::id);
  ASSERT_NE(found, parameters.end());
  EXPECT_EQ(found->tag, "device.max_input_level");
  EXPECT_EQ(found->access, Access::read);
  EXPECT_FALSE(found->shapes_data);
}

TEST_F(Rsa, ARsaWriteSendsSetSettingsAfterSetCenterFreqWhateverTheEntryOrder) {
  open();
  fake().clear_calls();
  written({{Id{"sweep.points"}, Value{std::int64_t{1001}}}, {Id{"sweep.span"}, Value{1e6}}, {Id{"sweep.center"}, Value{3e9}}});
  auto const &calls = fake().calls();
  auto const center = position(calls, "CONFIG_SetCenterFreq");
  auto const settings = position(calls, "SPECTRUM_SetSettings");
  ASSERT_GE(center, 0);
  ASSERT_GE(settings, 0);
  EXPECT_LT(center, settings);
}

TEST_F(Rsa, ARsaWriteStopsTheDeviceBeforeTheFirstSetCallAndSendsOneSetSettings) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value()); // spectrum enabled, device running
  fake().clear_calls();
  auto const report = written({{Id{"ref_level"}, Value{-20.0}},
                               {Id{"sweep.span"}, Value{1e6}},
                               {Id{"rbw"}, Value{1e3}},
                               {Id{"preamp"}, Value{true}},
                               {Id{"sweep.points"}, Value{std::int64_t{1001}}}});
  auto const calls = mutating(fake().calls());
  ASSERT_EQ(calls.size(), 4U);
  EXPECT_EQ(calls[0], "DEVICE_Stop");
  EXPECT_EQ(calls[1], "CONFIG_SetReferenceLevel(-20)");
  EXPECT_EQ(calls[2], "SPECTRUM_SetSettings(span=1000000 rbw=1000 points=1001 window=0 vbw=0 vbw_on=0 unit=0)")
      << "one call, at the first sweep entry";
  EXPECT_EQ(calls[3], "CONFIG_SetRFPreampEnable(1)");
  EXPECT_FALSE(fake().running);

  // a level written while the output is off makes no Stop
  ASSERT_TRUE(acquire_until(2).has_value());
  ASSERT_TRUE(fake().running);
  fake().clear_calls();
  written({{Id{"generator.level"}, Value{-25.0}}});
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_TRUE(fake().running);
  (void)report;
}

TEST_F(Rsa, ARsaRefusedSetSettingsRejectsEveryEntryOfTheCall) {
  open();
  Values const all = {{Id{"sweep.points"}, Value{std::int64_t{4001}}},
                      {Id{"rbw"}, Value{1e3}},
                      {Id{"sweep.span"}, Value{1e6}},
                      {Id{"sweep.start"}, Value{1.4e9}},
                      {Id{"sweep.stop"}, Value{1.6e9}}};
  auto const rejected_ids = [&](int status) {
    fake().fail("SPECTRUM_SetSettings", status);
    auto const report = written(all);
    std::set<Id> ids;
    for(auto const &result : report.results) {
      if(result.outcome == Outcome::rejected) {
        ids.insert(result.id);
        EXPECT_NE(result.message.find("(" + std::to_string(status) + ")"), std::string::npos) << result.message;
      }
    }
    return ids;
  };
  for(int const status : {1101, 1103, 1104, 302, 3004}) {
    EXPECT_EQ(rejected_ids(status), (std::set<Id>{"sweep.points", "rbw", "sweep.span", "sweep.start", "sweep.stop"})) << status;
  }

  // the other calls of the write are still made
  fake().fail("CONFIG_SetReferenceLevel", 302);
  fake().clear_calls();
  auto const report = written({{Id{"ref_level"}, Value{-20.0}}, {Id{"preamp"}, Value{true}}});
  EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "preamp").outcome, Outcome::applied);

  // these statuses end the write
  for(auto const &[status, code] : std::vector<std::pair<int, Code>>{{3001, Code::timeout}, {101, Code::disconnected}}) {
    fake().fail("SPECTRUM_SetSettings", status);
    auto const failed = write(all);
    ASSERT_FALSE(failed.has_value()) << status;
    EXPECT_EQ(failed.error().code, code) << status;
  }
}

TEST_F(Rsa, ARsaWriteReportsSideEffectsAndRaisesTheSettingsSequenceOncePerChangingWrite) {
  open();
  auto report = written({{Id{"ref_level"}, Value{-10.0}}});
  EXPECT_EQ(report.settings_sequence, 2U);
  EXPECT_NE(find(report.changed, "ref_level"), nullptr);
  ASSERT_NE(find(report.changed, "attenuation"), nullptr) << "the automatic attenuator follows the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "attenuation")), 6.0);

  report = written({{Id{"sweep.center"}, Value{2e9}}});
  EXPECT_EQ(report.settings_sequence, 3U);
  EXPECT_NE(find(report.changed, "sweep.start"), nullptr);
  EXPECT_NE(find(report.changed, "sweep.stop"), nullptr);

  report = written({{Id{"continuous"}, Value{false}}});
  EXPECT_EQ(report.settings_sequence, 3U) << "continuous does not shape data";
  EXPECT_NE(find(report.changed, "continuous"), nullptr);

  report = written({{Id{"sweep.center"}, Value{2e9}}});
  EXPECT_EQ(report.settings_sequence, 3U) << "no value changed";
  EXPECT_TRUE(report.changed.empty());
}

TEST_F(Rsa, ARsaWritesToReadOnlyParametersAreRejected) {
  open();
  fake().clear_calls();
  auto const report = written({{Id{"info.model"}, Value{std::string{"x"}}},
                               {Id{"status.warmed_up"}, Value{false}},
                               {Id{"status.adc_overrange"}, Value{false}},
                               {Id{"clock.reference_rate"}, Value{10e6}},
                               {Id{"position.latitude"}, Value{1.0}},
                               {Id{"position.fix"}, Value{std::string{"gps"}}},
                               {Id{"max_input_level"}, Value{10.0}}});
  EXPECT_EQ(report.results.size(), 7U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_EQ(result.message, "read-only") << result.id;
  }
  EXPECT_EQ(result_for(written({{Id{"no.such"}, Value{1.0}}}), "no.such").message, "unknown parameter");
  EXPECT_TRUE(mutating(fake().calls()).empty());
}

TEST_F(Rsa, ARsaReadsStatusInfoAndGnssValues) {
  fake().over_temperature = true;
  fake().warmed_up = false;
  open();
  auto const all = values();
  EXPECT_EQ(std::get<std::string>(*find(all, "info.model")), "RSA507A");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.serial")), serial);
  EXPECT_EQ(std::get<std::string>(*find(all, "info.firmware")), "FW 3.4");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.fpga")), "FPGA 1");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.hardware")), "HW 2");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.api_version")), "1.0.0014");
  EXPECT_EQ(std::get<std::string>(*find(all, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(*find(all, "status.over_temperature")));
  EXPECT_FALSE(std::get<bool>(*find(all, "status.warmed_up")));
  EXPECT_TRUE(std::get<bool>(*find(all, "status.alignment_needed")));
  EXPECT_FALSE(std::get<bool>(*find(all, "generator.output")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(all, "generator.level")));

  fake().clear_calls();
  fake().fail("GNSS_GetAntennaPower", 107);
  EXPECT_FALSE(std::get<bool>(*find(values({"gnss.antenna_power"}), "gnss.antenna_power")));
  fake().fail("GNSS_GetAntennaPower", 106);
  EXPECT_FALSE(std::get<bool>(*find(values({"gnss.antenna_power"}), "gnss.antenna_power")));

  fake().clear_calls();
  values({"status.warmed_up"});
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"ALIGN_GetWarmupStatus"})) << "only the Gets the ids need";
  auto unknown = dev().read(std::vector<Id>{"nothing"}, probe);
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST_F(Rsa, ARsaGeneratorRulesForLevelAndSwitchOn) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::rejected);
  EXPECT_NE(result_for(report, "generator.output").message.find("set generator.level first"), std::string::npos);
  EXPECT_TRUE(mutating(fake().calls()).empty());

  // The plugin adds no limit of its own.
  for(double level : {-2.9, 0.0}) {
    report = written({{Id{"generator.level"}, Value{level}}});
    EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::applied) << level;
    EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "generator.level").value), level);
  }
  report = written({{Id{"generator.level"}, Value{std::nan("")}}});
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::rejected);
  EXPECT_TRUE(mutating(fake().calls()).empty());

  // a level while off is kept, with no call
  report = written({{Id{"generator.level"}, Value{-25.0}}});
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::applied);
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_DOUBLE_EQ(real(values({"generator.level"}), "generator.level"), -25.0);

  // enable before level
  report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)"}));
  EXPECT_TRUE(fake().generator_on);

  // the library clamps -43.1
  fake().clear_calls();
  report = written({{Id{"generator.level"}, Value{-43.1}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetOutputLevel(-43.1)"}));
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "generator.level").value), -43.0);

  // the level kept while off is used
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_FALSE(fake().generator_on);
  written({{Id{"generator.level"}, Value{-25.0}}});
  fake().clear_calls();
  written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)"}));
  EXPECT_DOUBLE_EQ(fake().generator_level, -25.0);
  EXPECT_TRUE(real(values({"generator.level"}), "generator.level") == -25.0);

  // a switch off is always sent
  fake().clear_calls();
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(0)"}));
}

TEST_F(Rsa, ARsaFailedGeneratorLevelSwitchesTheOutputOffAgainAndRejects) {
  open();
  fake().fail("TRKGEN_SetOutputLevel", 302);
  fake().clear_calls();
  auto const report = written({{Id{"generator.level"}, Value{-25.0}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)", "TRKGEN_SetEnable(0)"}));
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::rejected);
  EXPECT_FALSE(fake().generator_on);
  auto const now = values({"generator.output", "generator.level"});
  EXPECT_FALSE(std::get<bool>(*find(now, "generator.output")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(now, "generator.level"))) << "the rejected level was not kept";

  // the cleanup is made also when the failing status ends the write
  fake().fail("TRKGEN_SetOutputLevel", 3001);
  fake().clear_calls();
  written({{Id{"generator.level"}, Value{-25.0}}});
  auto const ended = write({{Id{"generator.output"}, Value{true}}});
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::timeout);
  EXPECT_EQ(mutating(fake().calls()).back(), "TRKGEN_SetEnable(0)");
  EXPECT_FALSE(fake().generator_on);
}

TEST_F(Rsa, ARsaRemovedDeviceAtAnyVendorCallFailsTheOperation) {
  Values const changes{{Id{"sweep.center"}, Value{1.0e9}},    {Id{"sweep.span"}, Value{10.0e6}},      {Id{"rbw"}, Value{100.0e3}},
                       {Id{"ref_level"}, Value{-30.0}},       {Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, Value{10.0}},
                       {Id{"generator.level"}, Value{-25.0}}, {Id{"generator.output"}, Value{true}}};
  auto const run_one = [&](std::string const &operation) -> bool { // true when it succeeded in full
    if(operation == "read") {
      return dev().read(std::vector<Id>{}, probe).has_value();
    }
    if(operation == "acquire") {
      return acquire_until(probe.frames().size() + 1).has_value();
    }
    auto const report = write(changes);
    return report.has_value() && std::ranges::none_of(report->results, [](WriteResult const &result) { return result.outcome == Outcome::rejected; });
  };
  for(std::string const operation : {"write", "read", "acquire"}) {
    device.reset();
    ASSERT_TRUE(wait_until_released(30s));
    fake().reset();
    fake().clock = &clock;
    open();
    fake().clear_calls();
    ASSERT_TRUE(run_one(operation)) << operation;
    std::set<std::string> functions;
    for(std::string const &call : fake().calls()) {
      functions.insert(call.substr(0, call.find('(')));
    }
    ASSERT_FALSE(functions.empty()) << operation;
    for(std::string const &function : functions) {
      device.reset();
      ASSERT_TRUE(wait_until_released(30s));
      fake().reset();
      fake().clock = &clock;
      open();
      fake().fail(function, static_cast<int>(v::errorDisconnectedDeviceRemoved));
      EXPECT_FALSE(run_one(operation)) << operation << " succeeded although " << function << " found the device removed";
    }
  }
}

TEST_F(Rsa, ARsaGeneratorStaysOnAcrossAWriteOfASpectrumSetting) {
  open();
  written({{Id{"generator.level"}, Value{-25.0}}});
  written({{Id{"generator.output"}, Value{true}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().clear_calls();
  written({{Id{"sweep.span"}, Value{1e6}}, {Id{"rbw"}, Value{1e3}}});
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetEnable"));
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetOutputLevel"));
  EXPECT_TRUE(fake().generator_on);
  EXPECT_TRUE(std::get<bool>(*find(values({"generator.output"}), "generator.output")));
}

} // namespace
