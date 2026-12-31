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

} // namespace
} // namespace rsa_test
