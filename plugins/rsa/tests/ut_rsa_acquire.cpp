#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace std::chrono_literals;
using fake::fake;

bool reported(Probe const &probe, std::string_view id) {
  auto const changes = probe.changed_values();
  return std::ranges::any_of(changes, [&](auto const &change) { return find(change.first, id) != nullptr; });
}

TEST_F(Rsa, TheStatusIsPolledWhileSweepingInEveryMode) {
  for(char const *mode : {"analyzer", "iq", "dpx"}) {
    fake().reset();
    fake().clock = &clock;
    open();
    written({{Id{"mode"}, Value{std::string{mode}}}});
    Probe watch;
    watch.pause_after_frames(1);
    ASSERT_TRUE(dev().acquire(watch).has_value()) << mode;
    fake().over_temperature = true;
    clock.advance(10s);
    watch.pause_after_frames(watch.frames().size() + 2);
    ASSERT_TRUE(dev().acquire(watch).has_value()) << mode;
    EXPECT_TRUE(reported(watch, "status.over_temperature")) << mode;
    fake().over_temperature = false;
    device.reset();
    ASSERT_TRUE(wait_until_released(30s));
  }
}

TEST_F(Rsa, AWaitForALateTriggerIsNotTakenForTheSweepTime) {
  open();
  written({{Id{"trigger.mode"}, Value{std::string{"normal"}}}});
  fake().ready_after = 1500;                                        // 60 s of 40 ms waits
  for(int turn = 0; turn < 100 && probe.frames().empty(); ++turn) { // one turn per second of waiting
    ASSERT_TRUE(acquire_until(1).has_value());
  }
  ASSERT_EQ(probe.frames().size(), 1U);
  auto const notes = probe.report_notes().size();
  fake().ready_after = 100000;
  probe.pause_after_waits(fake().count_of("SPECTRUM_WaitForTraceReady") + 40); // past 1.12 s
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const after = probe.report_notes();
  ASSERT_GT(after.size(), notes);
  EXPECT_EQ(after.back(), "waiting for trigger");
}

TEST_F(Rsa, ASweepPendingWhenTheLastWatcherWentIsStopped) {
  open();
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  probe.script([] { return StopReason::idle; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(contains(fake().calls(), "DEVICE_Stop"));
  fake().ready_after = 0;
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "a new sweep, not the old one";
}

} // namespace
