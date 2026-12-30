#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using fake::fake;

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

} // namespace
