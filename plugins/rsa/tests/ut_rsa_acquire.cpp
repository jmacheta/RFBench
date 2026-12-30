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

TEST_F(Rsa, AnIqStreamStartedAgainBeginsWithAGap) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_FALSE(probe.frames().back().gap);
  probe.script([] { return StopReason::idle; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_TRUE(probe.frames().back().gap);
}

TEST_F(Rsa, AnIqTimestampThatStartsAgainGivesANewOrigin) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  probe.script([] { return StopReason::idle; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().stream_ticks = 0;
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_DOUBLE_EQ(std::get<Grid>(probe.frames().back().x.points).start, 0);
}

TEST_F(Rsa, ADpxThatFailedToRunIsStartedAgain) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().fail("DEVICE_Run", 3004);
  EXPECT_FALSE(acquire_until(1).has_value());
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_FALSE(probe.frames().empty());
}

// The server writes the defaults back after the library's preset.
TEST_F(Rsa, TheDefaultsOfAPresetCoverTheSweepTimeAndTheSpectrogram) {
  open();
  auto const default_of = [&](char const *id) {
    Schema const schema = dev().schema();
    Parameter const *const parameter = parameter_of(schema, id);
    return parameter != nullptr && parameter->default_value.has_value() ? *parameter->default_value : Value{};
  };
  written({{Id{"sweep.span"}, Value{0.0}}});
  EXPECT_EQ(default_of("sweep_time"), Value{0.1});
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  written({{Id{"dpx.spectrogram"}, Value{true}}});
  EXPECT_EQ(default_of("dpx.spectrogram.line_time"), Value{0.1});
  EXPECT_EQ(default_of("dpx.spectrogram.detector"), Value{std::string{"max"}});
}

TEST_F(Rsa, APresetForgetsTheFrameAReadHeld) {
  open();
  fake().ready_after = 3;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  values(); // finishes the sweep and holds its frame
  ASSERT_TRUE(dev().run("preset", {}, probe).has_value());
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
}

TEST_F(Rsa, TheReferenceIsStoredWithTheDeviceStopped) {
  open();
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  ASSERT_TRUE(dev().run("store_reference", {}, probe).has_value());
  ASSERT_TRUE(contains(fake().calls(), "DEVICE_Stop"));
  EXPECT_LT(position(fake().calls(), "DEVICE_Stop"), position(fake().calls(), "CONFIG_SetFreqRefUserSetting"));
}

TEST_F(Rsa, TheFlagsOnlyASpectrumReportsDoNotStayInIqMode) {
  open();
  fake().trace_info.acqDataStatus = rfbench::plugins::rsa::vendor::AcqDataStatus_REF_OSC_UNLOCK;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_TRUE(std::get<bool>(*find(values({"status.ref_osc_unlock"}), "status.ref_osc_unlock")));
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  auto const now = values({"status.ref_osc_unlock", "status.low_supply"});
  EXPECT_FALSE(std::get<bool>(*find(now, "status.ref_osc_unlock")));
  EXPECT_FALSE(std::get<bool>(*find(now, "status.low_supply")));
}

TEST_F(Rsa, ARecordLengthTheLibraryRefusesChangesNothingAndRejectsEveryEntryOfTheConfiguration) {
  open();
  written({{Id{"sweep.span"}, Value{0.0}}});
  double const before = real(values({"sweep_time"}), "sweep_time");
  fake().fail("IQBLK_SetIQRecordLength", 302);
  auto const report = written({{Id{"rbw"}, Value{1e5}}, {Id{"sweep_time"}, Value{0.5}}});
  EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "sweep_time").outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), before);
  EXPECT_TRUE(acquire_until(1).has_value());
}

TEST_F(Rsa, APositionIsFiniteOrNotReported) {
  open();
  written({{Id{"gps.receiver"}, Value{true}}});
  fake().nav_bytes = "$GPGGA,1,nan,N,00000.0,E,1,-5,1,inf,M,0,M,,\n";
  auto const now = values({"position.fix", "position.latitude", "position.altitude", "position.satellites"});
  EXPECT_EQ(*find(now, "position.latitude"), Value{});
  EXPECT_EQ(*find(now, "position.altitude"), Value{});
  EXPECT_EQ(*find(now, "position.satellites"), Value{});
}

TEST_F(Rsa, TheTriggerSlopeIsOfferedWithTheTriggerOnly) {
  open();
  Schema const schema = dev().schema();
  Parameter const *const slope = parameter_of(schema, "trigger.slope");
  ASSERT_NE(slope, nullptr);
  ASSERT_TRUE(slope->applies_when.has_value());
  EXPECT_EQ(slope->applies_when->id, "trigger.mode");
}

TEST_F(Rsa, AWriteThatEndsInATimeoutRaisesTheSettingsSequence) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const before = probe.frames().back().settings_sequence;
  fake().fail("SPECTRUM_SetSettings", 3001);
  EXPECT_FALSE(write({{Id{"rbw"}, Value{1e4}}}).has_value());
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_GT(probe.frames().back().settings_sequence, before);
}

TEST_F(Rsa, AWindowReadBackUpsideDownIsADeviceError) {
  open();
  fake().upside_down = true;
  auto const read = dev().read(std::vector<Id>{}, probe);
  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code, Code::device_error);
}

} // namespace
