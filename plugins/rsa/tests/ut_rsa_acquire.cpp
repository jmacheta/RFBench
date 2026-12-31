#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace std::chrono_literals;
using fake::fake;
using namespace rfbench::plugins::rsa;
namespace v = rfbench::plugins::rsa::vendor;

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

TEST_F(Rsa, AModeOffersOnlyTheFlagsItReports) {
  open();
  auto const offered = [this](std::string_view id) { return parameter_of(dev().schema(), id) != nullptr; };
  EXPECT_TRUE(offered("status.event_1pps"));
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  EXPECT_TRUE(offered("status.adc_overrange"));
  for(char const *id : {"status.ref_osc_unlock", "status.low_supply", "status.event_overrange", "status.event_trigger", "status.event_1pps"}) {
    EXPECT_FALSE(offered(id)) << id;
  }
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  EXPECT_TRUE(offered("status.ref_osc_unlock"));
  EXPECT_FALSE(offered("status.event_overrange"));
}

TEST_F(Rsa, ASingleSweepArmedWhileContinuousIsUsedUpByTheNextFrame) {
  open();
  ASSERT_TRUE(dev().run("single_sweep", {}, probe).has_value());
  ASSERT_TRUE(acquire_until(2).has_value());
  written({{Id{"continuous"}, Value{false}}});
  fake().clear_calls();
  probe.script({});
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0);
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

TEST_F(Rsa, ARsaTraceBecomesAFrameWithProvenanceSequenceAndFlags) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  auto frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 1U);
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 1.5e9 - 20e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.5e9 + 20e6);
  EXPECT_EQ(grid.count, 801U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const &data = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 801U);
  EXPECT_FLOAT_EQ(data[0], -100.0F);
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.center"), 1.5e9);
  EXPECT_NE(find(frame.provenance, "rbw"), nullptr);
  EXPECT_NE(find(frame.provenance, "generator.output"), nullptr);
  EXPECT_EQ(find(frame.provenance, "continuous"), nullptr) << "only shapes_data values";
  EXPECT_EQ(std::get<std::int64_t>(*find(frame.info, "acq_status")), 0);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap || frame.overload || frame.uncalibrated);
  EXPECT_FALSE(frame.device_sweep_count.has_value());
  EXPECT_LE(frame.time_start, frame.time);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetEnable(1)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_Run"), 1);

  struct Case {
    std::uint16_t status;
    bool gap, overload, uncalibrated;
    int info;
  };
  std::size_t total = 1;
  for(Case const status_case : {Case{.status = 0x1, .gap = false, .overload = true, .uncalibrated = false, .info = 1},
                                Case{.status = 0x2, .gap = false, .overload = false, .uncalibrated = true, .info = 2},
                                Case{.status = 0x20, .gap = true, .overload = false, .uncalibrated = false, .info = 0x20},
                                Case{.status = 0x10, .gap = false, .overload = false, .uncalibrated = false, .info = 0x10},
                                Case{.status = 0xFFCC, .gap = false, .overload = false, .uncalibrated = false, .info = 0x00}}) {
    fake().trace_info.acqDataStatus = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    Frame const delivered = probe.frames().back();
    EXPECT_EQ(delivered.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(delivered.overload, status_case.overload) << status_case.status;
    EXPECT_EQ(delivered.uncalibrated, status_case.uncalibrated) << status_case.status;
    EXPECT_EQ(std::get<std::int64_t>(*find(delivered.info, "acq_status")), status_case.info) << "masked with 0x33: " << status_case.status;
  }
  fake().trace_info.acqDataStatus = 0x10;
  ASSERT_TRUE(acquire_until(++total).has_value());
  EXPECT_EQ(host.count(Level::warning), 1U) << "LOW_SUPPLY_VOLTAGE is logged once per open";
}

TEST_F(Rsa, ARsaWaitsInSlicesOfAtMost40MsAndStopsPausesOrCancelsWithinOne) {
  open();
  fake().ready_after = 1000;
  fake().clear_calls();
  probe.pause_after_waits(3);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady(40)"), 3);
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 3);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_TRUE(probe.frames().empty());

  // the second acquire call continues the same acquisition
  fake().ready_after = 5;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "pause keeps the acquisition";
  EXPECT_EQ(probe.frames().size(), 1U);

  // close: cancelled within one slice
  fake().ready_after = 1000;
  fake().clear_calls();
  std::atomic<bool> closing{false};
  probe.script([&] {
    if(fake().count_of("SPECTRUM_WaitForTraceReady") >= 2) {
      closing = true;
    }
    return closing ? StopReason::close : StopReason::none;
  });
  auto const closed = dev().acquire(probe);
  ASSERT_FALSE(closed.has_value());
  EXPECT_EQ(closed.error().code, Code::cancelled);
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 2) << "no wait after the stop request";

  // idle ends the pending acquisition
  fake().clear_calls();
  probe.script([] { return StopReason::idle; });
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 0);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0);
  EXPECT_TRUE(contains(fake().calls(), "DEVICE_Stop"));
}

TEST_F(Rsa, ARsaReadDuringAnAcquisitionKeepsTheHeldFrameAndAcquireDeliversItFirst) {
  open();
  fake().ready_after = 3;
  fake().clear_calls();
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  ASSERT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  fake().clear_calls();
  probe.script({});
  auto const read = values({"sweep.center"});
  EXPECT_DOUBLE_EQ(real(read, "sweep.center"), 1.5e9);
  auto const calls = fake().calls();
  ASSERT_GE(calls.size(), 5U);
  EXPECT_EQ(names(calls), (std::vector<std::string>{"SPECTRUM_WaitForTraceReady", "SPECTRUM_WaitForTraceReady", "SPECTRUM_WaitForTraceReady",
                                                    "SPECTRUM_GetTrace", "SPECTRUM_GetTraceInfo", "DEVICE_GetEventStatus", "DEVICE_GetEventStatus",
                                                    "DEVICE_GetEventStatus", "CONFIG_GetCenterFreq"}))
      << "no other call while the acquisition is pending";
  EXPECT_TRUE(probe.frames().empty());

  // a write that leaves the data as it is keeps the held frame, with its own grid and provenance
  EXPECT_EQ(written({{Id{"display.range"}, Value{80.0}}}).settings_sequence, 1U);
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].settings_sequence, 1U);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames[0].x.points).start, 1.5e9 - 20e6);
  EXPECT_DOUBLE_EQ(real(frames[0].provenance, "sweep.span"), 40e6);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0) << "the held frame needed no new acquisition";
}

TEST_F(Rsa, ARsaWriteThatShapesTheDataDropsTheHeldFrame) {
  open();
  fake().ready_after = 3;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  values({"sweep.center"}); // finishes the acquisition: the frame is held
  EXPECT_EQ(written({{Id{"sweep.span"}, Value{1e6}}}).settings_sequence, 2U);
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].settings_sequence, 2U);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames[0].x.points).start, 1.5e9 - 5e5);
}

TEST_F(Rsa, ARsaFailedWaitOfAReadClearsTheBusyState) {
  open();
  written({{Id{"sweep.span"}, Value{1e9}}}); // 4 s expected: a read announces busy
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  fake().fail("SPECTRUM_WaitForTraceReady", v::errorTransfer);
  auto const cleared = probe.not_busy_count();
  auto const announced = probe.busy().size();
  EXPECT_FALSE(dev().read(std::vector<Id>{"sweep.center"}, probe).has_value());
  EXPECT_EQ(probe.busy().size(), announced + 1);
  EXPECT_EQ(probe.not_busy_count(), cleared + 1);
}

TEST_F(Rsa, ARsaWriteDuringAnAcquisitionStopsItAndDropsTheFrame) {
  open();
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  fake().ready_after = 0;
  written({{Id{"ref_level"}, Value{-20.0}}});
  EXPECT_EQ(mutating(fake().calls())[0], "DEVICE_Stop");
  EXPECT_TRUE(probe.frames().empty());
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(probe.frames().size(), 1U) << "the aborted acquisition's frame is not delivered";
  EXPECT_EQ(probe.frames()[0].settings_sequence, 2U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "a new acquisition after the clear";
  EXPECT_EQ(fake().count_of("DEVICE_Run"), 1) << "the device runs again";
}

TEST_F(Rsa, ARsaStoppedAcquiresOnlyWhenArmedPollsStatusEveryTenSecondsAndSingleSweepClearsTheFlag) {
  open();
  written({{Id{"continuous"}, Value{false}}});
  fake().clear_calls();
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().calls().empty()) << "not armed and no poll due";
  clock.advance(10s);
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().calls(),
            (std::vector<std::string>{"DEVICE_GetOverTemperatureStatus", "ALIGN_GetWarmupStatus", "ALIGN_GetAlignmentNeeded", "GNSS_GetEnable",
                                      "CONFIG_GetModeGnssFreqRefCorrection", "CONFIG_GetStatusGnssFreqRefCorrection",
                                      "CONFIG_GetEnableGnssTimeRefAlign", "CONFIG_GetStatusGnssTimeRefAlign", "REFTIME_GetReferenceTimeSource"}))
      << "the status Gets, the receiver and its corrections and the reference time; no power Get without power rows";
  EXPECT_TRUE(probe.changed_values().empty());
  clock.advance(9s);
  fake().clear_calls();
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().calls().empty());
  clock.advance(1s);
  fake().over_temperature = true;
  EXPECT_TRUE(dev().acquire(probe).has_value());
  auto const changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "status.over_temperature")));
  EXPECT_EQ(changed[0].first.size(), 1U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0);

  auto const result = dev().run("single_sweep", {}, probe);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->empty());
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(probe.frames().size(), 1U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  probe.script({});
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the flag was cleared by the frame";
  EXPECT_EQ(probe.frames().size(), 1U);

  // armed with continuous on: one more frame after continuous goes off
  written({{Id{"continuous"}, Value{true}}});
  EXPECT_TRUE(dev().run("single_sweep", {}, probe).has_value());
  written({{Id{"continuous"}, Value{false}}});
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_EQ(dev().run("nothing", {}, probe).error().code, Code::invalid_argument);
}

TEST_F(Rsa, ARsaEstimateAndBusyFollowTheRules) {
  open();
  auto const base = probe.busy().size(); // the open announced its connect
  auto const base_not_busy = probe.not_busy_count();
  // the first estimate: 1 s + 3 s * 40 MHz / 1 GHz = 1.12 s; 60 not-ready waits are 2.4 s
  fake().ready_after = 60;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto reports = probe.reports();
  auto const first_count = reports.size();
  ASSERT_GE(reports.size(), 8U);
  EXPECT_NEAR(reports.front(), 0.28 / 1.12, 0.01);
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction <= 0.99; })) << "never 1";
  EXPECT_DOUBLE_EQ(reports.back(), 0.99);
  EXPECT_LE(reports.size(), 10U) << "one report per 250 ms";

  // the next one expects the last duration plus 20 %: 2.4 s * 1.2 = 2.88 s
  fake().ready_after = 60;
  ASSERT_TRUE(acquire_until(2).has_value());
  reports = probe.reports();
  EXPECT_NEAR(reports[first_count], 0.28 / 2.88, 0.01) << "the first report of the second acquisition";

  // a write changes the sequence: the estimate is the first one again
  written({{Id{"sweep.span"}, Value{1e9}}});
  EXPECT_EQ(probe.busy().size(), base);

  // busy for a read of an acquisition expected to take 1 s + 3 s = 4 s
  fake().ready_after = 120; // 4.8 s
  probe.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(probe.busy().size(), base) << "acquire never calls busy_until";
  auto const reads_start = clock.now();
  probe.script({});
  values({"sweep.center"});
  auto const busy = probe.busy();
  ASSERT_GE(busy.size(), base + 2);
  EXPECT_EQ(busy[base].second, "waiting for an acquisition");
  EXPECT_GT(busy[base].first, reads_start + 3s) << "the first end is t0 + estimate";
  EXPECT_LE(busy[base].first, reads_start + 4s);
  EXPECT_GT(busy[base + 1].first, busy[base].first) << "the extension passes the first end";
  EXPECT_EQ(probe.not_busy_count(), base_not_busy + 1);
  EXPECT_EQ(fake().count_of("SPECTRUM_GetTrace("), 1);

  probe.script({});
  written({{Id{"sweep.span"}, Value{40e6}}});
  Probe quiet;
  fake().ready_after = 10; // 0.4 s of an expected 1.12 s
  quiet.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(quiet).has_value());
  quiet.script({});
  EXPECT_TRUE(dev().read(std::vector<Id>{"sweep.center"}, quiet).has_value());
  EXPECT_TRUE(quiet.busy().empty());
  EXPECT_EQ(quiet.not_busy_count(), 0);
}

TEST_F(Rsa, ARsaAcquisitionOfTenMinutesEndsInATimeoutAndKeepsTheAcquisitionPending) {
  open();
  fake().ready_after = 100000;
  fake().clear_calls();
  auto const start = clock.now();
  auto const timed_out = dev().acquire(probe);
  ASSERT_FALSE(timed_out.has_value());
  EXPECT_EQ(timed_out.error().code, Code::timeout);
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  EXPECT_GE(clock.now() - start, 10min); // the acquisition ran to its ten minutes on the clock
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_TRUE(probe.frames().empty());

  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the same acquisition is waited for again";
  EXPECT_EQ(probe.frames().size(), 1U);
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
}

TEST_F(Rsa, ARsaTriggeredAcquisitionWaitsWithoutBlockingAndAReadEndsIt) {
  open();
  ASSERT_EQ(written({{Id{"trigger.mode"}, Value{"normal"}}}).results.at(0).outcome, Outcome::applied);
  fake().ready_after = 100000;
  fake().clear_calls();
  auto const start = clock.now();
  ASSERT_TRUE(dev().acquire(probe).has_value()) << "a trigger wait is not an error";
  EXPECT_LT(clock.now() - start, 10s) << "acquire returned within the trigger wait slice";
  EXPECT_TRUE(probe.frames().empty());
  EXPECT_EQ(probe.report_notes().back(), "waiting for trigger") << "past its estimate the wait is reported as a trigger wait";
  EXPECT_TRUE(std::isnan(probe.reports().back()));
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the same acquisition is waited for again";
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));

  fake().clear_calls();
  auto const read = values({"sweep.center"});
  EXPECT_DOUBLE_EQ(real(read, "sweep.center"), 1.5e9);
  EXPECT_TRUE(contains(fake().calls(), "DEVICE_Stop")) << "the read ended the waiting acquisition";
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 0) << "the read did not wait for the trigger";

  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the next acquire armed a new acquisition";
}

TEST_F(Rsa, ARsaTraceOfAnotherPointCountIsADeviceError) {
  open();
  fake().trace_points = 800;
  auto const result = acquire_until(1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::device_error);
  EXPECT_NE(result.error().message.find("RSA SPECTRUM_GetTrace returned 800 points, not 801"), std::string::npos) << result.error().message;
  EXPECT_TRUE(probe.frames().empty());
}

TEST_F(Rsa, ARsaVendorStatusesMapToErrorCodes) {
  open();
  struct Row {
    int status;
    Code code;
  };
  std::vector<Row> const rows = {
      {101, Code::disconnected},      {3101, Code::disconnected},     {3102, Code::disconnected},    {3103, Code::disconnected},
      {3104, Code::disconnected},     {3106, Code::disconnected},     {102, Code::unsupported},      {3105, Code::unsupported},
      {3001, Code::timeout},          {3002, Code::io_error},         {302, Code::invalid_argument}, {1101, Code::invalid_argument},
      {1103, Code::invalid_argument}, {1104, Code::invalid_argument}, {106, Code::device_error},     {107, Code::device_error},
      {103, Code::device_error},      {3004, Code::device_error},     {1102, Code::device_error}};
  for(Row const &row : rows) {
    fake().fail("CONFIG_GetCenterFreq", row.status);
    auto const read = dev().read(std::vector<Id>{"sweep.center"}, probe);
    ASSERT_FALSE(read.has_value()) << row.status;
    EXPECT_EQ(read.error().code, row.code) << row.status;
    EXPECT_EQ(read.error().id, "sweep.center");
    EXPECT_EQ(read.error().message,
              "RSA CONFIG_GetCenterFreq failed: " + std::string{fake::Calls::DEVICE_GetErrorString(static_cast<vendor::ReturnStatus>(row.status))} +
                  " (" + std::to_string(row.status) + ")");
  }
  // the rejecting set rejects, the end set ends the write, other statuses reject with the vendor text
  for(Row const &row : rows) {
    fake().fail("CONFIG_SetReferenceLevel", row.status);
    auto const report = write({{Id{"ref_level"}, Value{-20.0}}});
    bool const ends = row.code == Code::disconnected || row.code == Code::unsupported || row.code == Code::timeout || row.code == Code::io_error;
    if(ends) {
      ASSERT_FALSE(report.has_value()) << row.status;
      EXPECT_EQ(report.error().code, row.code) << row.status;
    } else {
      ASSERT_TRUE(report.has_value()) << row.status;
      EXPECT_EQ(report->results[0].outcome, Outcome::rejected) << row.status;
      EXPECT_NE(report->results[0].message.find("(" + std::to_string(row.status) + ")"), std::string::npos);
    }
  }
}

TEST_F(Rsa, ARsaAcquisitionFlagsAndEventsFollowEveryFrameAndAreReportedWhenTheyChange) {
  open();
  for(char const *const id : acquisition_flag_ids_for_test) {
    Schema const schema_copy = dev().schema(); // schema() returns a copy: keep it alive while a pointer into it is used
    auto const *parameter = parameter_of(schema_copy, id);
    ASSERT_NE(parameter, nullptr) << id;
    EXPECT_EQ(parameter->access, Access::read) << id;
    EXPECT_EQ(parameter->type, Type::boolean) << id;
  }
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_TRUE(probe.changed_values().empty()) << "all false at open and on the first frame";

  fake().trace_info.acqDataStatus = 0x11;
  fake().events[0] = true;
  fake().events[2] = true;
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(0)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(1)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(2)"), 1);
  auto const read = values({"status.adc_overrange", "status.ref_osc_unlock", "status.low_supply", "status.data_lost", "status.event_overrange",
                            "status.event_trigger", "status.event_1pps"});
  EXPECT_TRUE(std::get<bool>(*find(read, "status.adc_overrange")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.ref_osc_unlock")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.low_supply")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.data_lost")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.event_overrange")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.event_trigger")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.event_1pps")));
  auto changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(changed[0].first.size(), 4U);
  EXPECT_EQ(changed[0].second, 1U) << "no settings sequence rises";
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "status.adc_overrange")));
  EXPECT_EQ(std::get<std::int64_t>(*find(probe.frames().back().info, "acq_status")), 0x11);

  // the same again: no report; then the flags fall
  ASSERT_TRUE(acquire_until(3).has_value());
  EXPECT_EQ(probe.changed_values().size(), 1U);
  fake().trace_info.acqDataStatus = 0x22;
  fake().events[0] = fake().events[2] = false;
  fake().events[1] = true;
  ASSERT_TRUE(acquire_until(4).has_value());
  changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 2U);
  EXPECT_FALSE(std::get<bool>(*find(changed[1].first, "status.adc_overrange")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.ref_osc_unlock")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.data_lost")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.event_trigger")));
  EXPECT_FALSE(std::get<bool>(*find(changed[1].first, "status.event_1pps")));
}

TEST_F(Rsa, ARsaFlagsOfAFrameFinishedByAReadAreReportedWhenItsFrameIsDelivered) {
  open();
  fake().ready_after = 3;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().trace_info.acqDataStatus = 0x1;
  probe.script({});
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange")));
  EXPECT_TRUE(probe.changed_values().empty());
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  ASSERT_EQ(probe.changed_values().size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(probe.changed_values()[0].first, "status.adc_overrange")));
}

TEST_F(Rsa, ARsaPresetIsTheLibrarysAndTheValuesFollow) {
  open();
  auto const before = values();
  written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{110e6}}, {Id{"ref_level"}, Value{-37.0}}});
  fake().ready_after = 1000000; // an acquisition stays pending
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  fake().clear_calls();
  auto const result = dev().run("preset", {}, probe);
  ASSERT_TRUE(result.has_value()) << result.error().message;
  auto const calls = names(fake().calls());
  ASSERT_GE(calls.size(), 3U);
  EXPECT_EQ((std::vector<std::string>{calls.begin(), calls.begin() + 3}),
            (std::vector<std::string>{"DEVICE_Stop", "CONFIG_Preset", "SPECTRUM_SetDefault"}));
  for(char const *id : {"sweep.center", "sweep.span", "ref_level"}) {
    EXPECT_TRUE(rfbench::device::same_value(*find(values({id}), id), *find(before, id))) << id;
  }
  fake().fail("CONFIG_Preset", 3004);
  EXPECT_FALSE(dev().run("preset", {}, probe).has_value());
}

TEST_F(Rsa, ARsaAlignStopsTheAcquisitionRunsTheAlignmentAndReadsTheStatusBack) {
  open();
  auto const schema = dev().schema();
  auto const found = std::ranges::find_if(schema.actions, [](Action const &action) { return action.id == "align"; });
  ASSERT_NE(found, schema.actions.end());
  EXPECT_EQ(found->label, "Align");
  EXPECT_EQ(found->prompt, "Runs the internal alignment (about 2 s); the acquisition stops while it runs.");
  EXPECT_FALSE(found->cancellable);
  EXPECT_TRUE(std::get<bool>(*find(values({"status.alignment_needed"}), "status.alignment_needed")));

  fake().ready_after = 1000000; // an acquisition stays pending
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  fake().clear_calls();
  auto const busy_before = probe.busy().size();
  auto const not_busy_before = probe.not_busy_count();
  auto const result = dev().run("align", {}, probe);
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_TRUE(result->empty());
  EXPECT_EQ(names(fake().calls()), (std::vector<std::string>{"DEVICE_Stop", "ALIGN_RunAlignment", "DEVICE_GetOverTemperatureStatus",
                                                             "ALIGN_GetWarmupStatus", "ALIGN_GetAlignmentNeeded"}));
  EXPECT_EQ(fake().alignments, 1);
  ASSERT_EQ(probe.busy().size(), busy_before + 1);
  EXPECT_EQ(probe.busy().back().second, "aligning the analyzer");
  EXPECT_EQ(probe.not_busy_count(), not_busy_before + 1);
  EXPECT_FALSE(std::get<bool>(*find(values({"status.alignment_needed"}), "status.alignment_needed")));

  // nothing pending: no stop
  fake().clear_calls();
  EXPECT_TRUE(dev().run("align", {}, probe).has_value());
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  fake().fail("ALIGN_RunAlignment", 3004);
  auto const failed = dev().run("align", {}, probe);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::device_error);
  EXPECT_EQ(probe.not_busy_count(), not_busy_before + 3) << "busy ends on a failure too";
}

} // namespace
