// The modes share the center and not the window.

#include "rsa_fixture.hpp"

namespace rsa_test {
namespace {

Values mode_write(std::string const &mode) { return {{Id{"mode"}, Value{mode}}}; }

TEST_F(Rsa, ACenterMovedInAnyModeLeavesAWindowTheAnalyzerCanWrite) {
  open();
  for(std::string const from : {"analyzer", "iq", "dpx"}) {
    for(std::string const to : {"analyzer", "iq", "dpx"}) {
      if(from == to) {
        continue;
      }
      SCOPED_TRACE(from + " -> " + to);
      written(mode_write("analyzer"));
      written({{Id{"sweep.span"}, Value{7.5e9}}, {Id{"sweep.center"}, Value{3.75e9}}});
      written(mode_write(from));
      char const *const center = from == "iq" ? "iq.center" : "sweep.center";
      EXPECT_EQ(result_for(written({{Id{center}, Value{100e6}}}), center).outcome, Outcome::applied);
      written(mode_write(to));
      written(mode_write("analyzer"));
      auto const report = written({{Id{"rbw"}, Value{100e3}}});
      EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::applied) << result_for(report, "rbw").message;
      EXPECT_GE(real(values({"sweep.start"}), "sweep.start"), 0.0);
      EXPECT_EQ(real(values({"sweep.center"}), "sweep.center"), 100e6);
    }
  }
}

TEST_F(Rsa, ADpxCenterIsTakenWhateverTheAnalyzerHoldsAndNarrowsTheDpxSpan) {
  open();
  written({{Id{"rbw"}, Value{10e6}}});
  written(mode_write("dpx"));
  written({{Id{"sweep.span"}, Value{10e6}}});
  auto const report = written({{Id{"sweep.center"}, Value{1e6}}});
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied) << result_for(report, "sweep.center").message;
  EXPECT_EQ(real(report.changed, "sweep.span"), 2e6);
  EXPECT_EQ(real(values({"sweep.span"}), "sweep.span"), 2e6);
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_GE(std::get<Grid>(probe.frames().front().x.points).start, 0.0);
  auto const wide = written({{Id{"sweep.span"}, Value{10e6}}});
  EXPECT_EQ(result_for(wide, "sweep.span").outcome, Outcome::coerced);
}

TEST_F(Rsa, APresetInIqAndDpxModeStopsTheDeviceAndTheStreamGoesOn) {
  open();
  for(std::string const mode : {"iq", "dpx"}) {
    SCOPED_TRACE(mode);
    written(mode_write(mode));
    ASSERT_TRUE(acquire_until(probe.frames().size() + 1).has_value());
    auto const preset = dev().run("preset", {}, probe);
    ASSERT_TRUE(preset.has_value()) << preset.error().message;
    EXPECT_TRUE(acquire_until(probe.frames().size() + 1).has_value());
  }
}

Values window_of(Values const &values) {
  Values out;
  for(char const *id : {"sweep.center", "sweep.start", "sweep.stop", "sweep.span"}) {
    out.emplace_back(id, *find(values, id));
  }
  return out;
}

TEST_F(Rsa, ARefusedCenterSendsNoHalfOfTheWindow) {
  open();
  auto const before = window_of(values());
  double const span = fake().settings.span;
  fake().clear_calls();
  fake().fail("CONFIG_SetCenterFreq", v::errorFrequencyOutOfRange);
  auto const report = written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{300e6}}});
  EXPECT_EQ(result_for(report, "sweep.start").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "sweep.stop").outcome, Outcome::rejected);
  EXPECT_FALSE(contains(fake().calls(), "SPECTRUM_SetSettings"));
  EXPECT_EQ(fake().settings.span, span);
  auto const after = window_of(values());
  for(auto const &[id, value] : before) {
    EXPECT_EQ(real(after, id), std::get<double>(value)) << id;
  }
}

TEST_F(Rsa, ARefusedCenterKeepsTheOtherSettingsOfTheWrite) {
  open();
  double const span = fake().settings.span;
  fake().fail("CONFIG_SetCenterFreq", v::errorFrequencyOutOfRange);
  auto const report = written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{300e6}}, {Id{"rbw"}, Value{100e3}}});
  EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::applied) << result_for(report, "rbw").message;
  EXPECT_EQ(fake().settings.rbw, 100e3);
  EXPECT_EQ(fake().settings.span, span);
}

TEST_F(Rsa, ARefusedZeroSpanPutsTheSpanBack) {
  open();
  auto const before = window_of(values());
  double const span = fake().settings.span;
  fake().fail("IQBLK_SetIQBandwidth", v::errorParameter);
  auto const report = written({{Id{"sweep.span"}, Value{0.0}}});
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::rejected);
  EXPECT_EQ(fake().settings.span, span);
  auto const after = window_of(values());
  for(auto const &[id, value] : before) {
    EXPECT_EQ(real(after, id), std::get<double>(value)) << id;
  }
}

TEST_F(Rsa, TheReferenceLevelIsInDbmWhereTheUnitIsNotOffered) {
  open();
  written({{Id{"unit.power"}, Value{std::string{"V"}}}});
  for(std::string const mode : {"iq", "dpx"}) {
    SCOPED_TRACE(mode);
    written(mode_write(mode));
    EXPECT_EQ(parameter_of(dev().schema(), "ref_level")->unit, "dBm");
    auto const report = written({{Id{"ref_level"}, Value{-10.0}}});
    EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::applied) << result_for(report, "ref_level").message;
    EXPECT_EQ(fake().reference, -10.0);
    EXPECT_EQ(real(values({"ref_level"}), "ref_level"), -10.0);
  }
  written(mode_write("analyzer"));
  EXPECT_EQ(parameter_of(dev().schema(), "ref_level")->unit, "V");
}

TEST_F(Rsa, AZeroSpanOffersOnlyWhatItsIqBlockTakes) {
  open();
  auto const offered = [this](std::string_view id) { return parameter_of(dev().schema(), id) != nullptr; };
  EXPECT_FALSE(offered("sweep_time"));
  EXPECT_TRUE(offered("window"));
  auto report = written({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.2}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(result_for(report, "sweep_time").outcome, Outcome::applied) << result_for(report, "sweep_time").message;
  EXPECT_TRUE(offered("sweep_time"));
  EXPECT_FALSE(offered("window"));
  EXPECT_FALSE(offered("vbw"));
  EXPECT_FALSE(offered("vbw.enabled"));
  report = written({{Id{"rbw"}, Value{10.0}}});
  EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::coerced);
  EXPECT_EQ(real(values({"rbw"}), "rbw"), 100.0);
  report = written({{Id{"sweep.span"}, Value{40e6}}, {Id{"rbw"}, Value{100e3}}, {Id{"window"}, Value{std::string{"hann"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(result_for(report, "window").outcome, Outcome::applied) << result_for(report, "window").message;
  EXPECT_FALSE(offered("sweep_time"));
}

TEST_F(Rsa, AZeroSpanNearZeroHzIsNotRefusedForTheSpanItDoesNotUse) {
  open();
  written({{Id{"rbw"}, Value{1e6}}});
  auto const report = written({{Id{"sweep.center"}, Value{100e3}}, {Id{"sweep.span"}, Value{0.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
}

TEST_F(Rsa, TheRbwAskedForIsSentAgainNotTheRoundedOne) {
  open();
  fake().coerce(10e6, 9602707);
  written({{Id{"rbw"}, Value{10e6}}});
  written({{Id{"sweep.points"}, Value{std::int64_t{1001}}}});
  EXPECT_EQ(fake().settings.rbw, 10e6);
  fake().coerce(100e3, 99000);
  written(mode_write("dpx"));
  EXPECT_EQ(real(values({"rbw"}), "rbw"), 99000);
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().dpx.rbw, 100e3);
}

TEST_F(Rsa, APresetForgetsWhetherTheSpectrumMeasurementIsOn) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  ASSERT_TRUE(dev().run("preset", {}, probe).has_value());
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_SetEnable(1)"), 2);
}

TEST_F(Rsa, ADpxBufferWithoutOneOfItsTracesIsADeviceError) {
  open();
  written(mode_write("dpx"));
  fake().dpx_null_trace = true;
  auto const failed = acquire_until(1);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::device_error);
}

TEST_F(Rsa, AWriteWhoseReadBackFailsRaisesTheSettingsSequence) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().fail("CONFIG_GetCenterFreq", v::errorTimeout);
  ASSERT_FALSE(write({{Id{"sweep.span"}, Value{20e6}}}).has_value());
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_GT(probe.frames().back().settings_sequence, probe.frames().front().settings_sequence);
}

TEST_F(Rsa, AStatusAReadSawIsStillToldByTheNextPoll) {
  open();
  written({{Id{"continuous"}, Value{false}}});
  fake().over_temperature = true;
  EXPECT_TRUE(std::get<bool>(*find(values({"status.over_temperature"}), "status.over_temperature")));
  clock.advance(10s);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed.front().first, "status.over_temperature")));
}

} // namespace
} // namespace rsa_test
