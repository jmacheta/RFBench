// What the plugin leaves the instrument and the schema in, on FakeFsh.

#include <gtest/gtest.h>

#include "fsh_session.hpp"

namespace {

using namespace rfbench::fsh_test;

FshOptions short_limit() {
  auto options = Session::default_options();
  options.sweep_limit_floor = 300ms;
  return options;
}

TEST(FshState, AMarkerActionAfterContinuousOffStillEndsItsSweep) {
  auto state = fake_state();
  state->answers.merge(recorded_answers({"AFshReadsTheDeviceMarkerResults"}));
  Session session{std::make_unique<FakeFsh>(state), short_limit()};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"continuous"}, Value{false}}});
  auto const done = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_FALSE(state->continuous) << "continuous is off: the sweep stays off";
}

} // namespace
