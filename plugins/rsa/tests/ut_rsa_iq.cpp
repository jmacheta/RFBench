#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using fake::fake;
using std::views::enumerate;
namespace v = rfbench::plugins::rsa::vendor;

TEST_F(Rsa, ARsaSpanZeroIsZeroSpanItsWindowIsTheCenterAndItConfiguresTheIqBlock) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"rbw"}, Value{100e3}}, {Id{"sweep.span"}, Value{0.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const state = values({"sweep.span", "sweep.start", "sweep.stop", "sweep.center", "sweep_time"});
  EXPECT_DOUBLE_EQ(real(state, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(state, "sweep.start"), 1.5e9);
  EXPECT_DOUBLE_EQ(real(state, "sweep.stop"), 1.5e9);
  EXPECT_DOUBLE_EQ(real(state, "sweep_time"), 0.1);
  auto const calls = fake().calls();
  EXPECT_GE(position(calls, "IQBLK_SetIQBandwidth(100000)"), 0) << "the bandwidth is the RBW";
  EXPECT_GE(position(calls, "IQBLK_SetIQRecordLength(21875"), 0) << "0.1 s at 218.75 kS/s";
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(report.schema_changed);

  // Edges that meet are zero span too, and a span between 0 and minSpan is coerced up.
  report = written({{Id{"sweep.span"}, Value{40e6}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 40e6);
  report = written({{Id{"sweep.start"}, Value{1e9}}, {Id{"sweep.stop"}, Value{1e9}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(values({"sweep.center"}), "sweep.center"), 1e9);
  written({{Id{"rbw"}, Value{1e3}}}); // a 1 kHz span needs it
  report = written({{Id{"sweep.span"}, Value{500.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 1e3);
}

TEST_F(Rsa, ARsaZeroSpanFrameIsTheLevelAgainstTimeOfOneIqBlockReducedByEachTracesDetector) {
  open();
  fake().iq_levels_dbm = {-60.0, -50.0, -40.0, -30.0}; // every group of points holds all four levels
  written({{Id{"rbw"}, Value{1e6}},
           {Id{"sweep.span"}, Value{0.0}},
           {Id{"sweep_time"}, Value{19224.0 / 1.75e6}},
           {Id{"trace[2].enabled"}, Value{true}},
           {Id{"trace[3].enabled"}, Value{true}}});
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.x.unit, "s");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 19224.0 / 1.75e6) << "19224 samples (24 per point) at 1.75 MS/s: the sweep time";
  EXPECT_EQ(grid.count, 801U);
  ASSERT_EQ(frame.channels.size(), 3U);
  double const rms_dbm = 10.0 * std::log10((1e-6 + 1e-5 + 1e-4 + 1e-3) / 4.0); // the mean of the powers in mW: 24 samples a point, six of each level
  std::array<double, 3> const expected = {-30.0, -60.0, rms_dbm};              // the fake's detectors: positive peak, negative peak, RMS
  for(auto const [index, channel] : enumerate(frame.channels)) {
    EXPECT_EQ(channel.unit, "dBm");
    auto const &data = std::get<std::vector<float>>(channel.data);
    ASSERT_EQ(data.size(), 801U);
    EXPECT_TRUE(std::ranges::all_of(data, [&](float level) {
      return std::abs(static_cast<double>(level) - expected[static_cast<std::size_t>(index)]) < 0.01;
    })) << channel.id;
  }
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep_time"), 19224.0 / 1.75e6);
  auto const calls = fake().calls();
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(contains(calls, "SPECTRUM_GetTrace"));
  EXPECT_EQ(fake().count_of("IQBLK_AcquireIQData"), 1);
  EXPECT_EQ(fake().count_of("IQBLK_GetIQData"), 1);
  EXPECT_EQ(fake().count_of("IQBLK_FinishedIQData"), 1);
  EXPECT_FALSE(fake().spectrum_enabled) << "the library aborts an IQ block with the spectrum measurement enabled";

  written({{Id{"unit.power"}, Value{"W"}}});
  probe.pause_after_frames(2);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const watts = probe.frames().back();
  EXPECT_EQ(watts.channels[0].unit, "W");
  EXPECT_NEAR(std::get<std::vector<float>>(watts.channels[0].data)[0], 1e-6F, 1e-9F);
}

TEST_F(Rsa, ARsaZeroSpanSweepTimeOfWholeSamplesStaysInItsRange) {
  open();
  for(double const rbw : {100.0, 333.0, 7e3, 33e3, 1e6}) {
    written({{Id{"rbw"}, Value{rbw}}, {Id{"sweep.span"}, Value{0.0}}});
    written({{Id{"sweep_time"}, Value{0.001}}});
    EXPECT_GE(real(values({"sweep_time"}), "sweep_time"), 0.001) << rbw;
    written({{Id{"sweep_time"}, Value{2.2}}});
    EXPECT_LE(real(values({"sweep_time"}), "sweep_time"), 2.2) << rbw;
  }
}

TEST_F(Rsa, ARsaZeroSpanSweepTimeSetsTheRecordAndIsCoercedIntoItsRange) {
  open();
  written({{Id{"rbw"}, Value{1e6}}, {Id{"sweep.span"}, Value{0.0}}});
  fake().clear_calls();
  auto report = written({{Id{"sweep_time"}, Value{0.5}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_GE(position(fake().calls(), "IQBLK_SetIQRecordLength(875000"), 0) << "0.5 s at 1.75 MS/s";
  report = written({{Id{"sweep_time"}, Value{10.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 2.2);
  report = written({{Id{"sweep_time"}, Value{0.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 0.001);
  auto const wrong_type = write({{Id{"sweep_time"}, Value{"long"}}});
  ASSERT_TRUE(wrong_type.has_value());
  EXPECT_FALSE(wrong_type->results.at(0).outcome == Outcome::applied);

  // A record shorter than the points gives fewer points; the bandwidth floor is the library's 100 Hz.
  written({{Id{"rbw"}, Value{10.0}}});
  EXPECT_GE(position(fake().calls(), "IQBLK_SetIQBandwidth(100)"), 0);
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const grid = std::get<Grid>(probe.frames().back().x.points);
  EXPECT_EQ(grid.count, 2U) << "1 ms at 213.6 S/s is under one sample: the shortest record, two samples";

  written({{Id{"sweep.span"}, Value{40e6}}});
  fake().clear_calls();
  report = written({{Id{"sweep_time"}, Value{0.3}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 0.3);
}

TEST_F(Rsa, ARsaZeroSpanFlagsFollowTheIqBlockStatusAndTheSpectrumComesBackWithASpan) {
  open();
  written({{Id{"sweep.span"}, Value{0.0}}});
  struct Case {
    std::uint32_t status;
    bool gap, overload, uncalibrated;
  };
  std::size_t total = 0;
  for(Case const status_case : {Case{.status = v::IQBLK_STATUS_INPUT_OVERRANGE, .gap = false, .overload = true, .uncalibrated = false},
                                Case{.status = v::IQBLK_STATUS_FREQREF_UNLOCKED, .gap = false, .overload = false, .uncalibrated = true},
                                Case{.status = v::IQBLK_STATUS_ACQ_SYS_ERROR, .gap = true, .overload = false, .uncalibrated = false},
                                Case{.status = v::IQBLK_STATUS_DATA_XFER_ERROR, .gap = true, .overload = false, .uncalibrated = false}}) {
    fake().iq_status = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    auto const frame = probe.frames().back();
    EXPECT_EQ(frame.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(frame.overload, status_case.overload) << status_case.status;
    EXPECT_EQ(frame.uncalibrated, status_case.uncalibrated) << status_case.status;
  }
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange")) == false) << "the last block had no overrange";

  fake().clear_calls();
  written({{Id{"sweep.span"}, Value{40e6}}});
  ASSERT_TRUE(acquire_until(++total).has_value());
  auto const frame = probe.frames().back();
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.span"), 40e6);
  auto const calls = fake().calls();
  EXPECT_GE(position(calls, "SPECTRUM_SetEnable(1)"), 0) << "the spectrum measurement is enabled again";
  EXPECT_TRUE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(contains(calls, "IQBLK_AcquireIQData"));
}

TEST_F(Rsa, ARsaIqModeIsAModeWriteThatSwapsTheSpectrumForTheIqStreamAndBack) {
  open();
  auto const opened = dev().schema();
  auto const *const mode = parameter_of(opened, "mode");
  ASSERT_NE(mode, nullptr);
  EXPECT_EQ(mode->access, Access::read_write);
  EXPECT_EQ(mode->choices.size(), 3U);
  EXPECT_EQ(parameter_of(dev().schema(), "iq.center"), nullptr);

  ASSERT_TRUE(acquire_until(1).has_value()); // the spectrum is running
  fake().clear_calls();
  auto const bad = written({{Id{"mode"}, Value{std::string{"vna"}}}});
  EXPECT_EQ(result_for(bad, "mode").outcome, Outcome::rejected);
  EXPECT_FALSE(bad.schema_changed);
  EXPECT_TRUE(fake().running) << "a rejected mode changes nothing";

  auto const report = written({{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.center"}, Value{2e9}}});
  EXPECT_EQ(result_for(report, "mode").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "iq.center").outcome, Outcome::applied) << "the other entries are validated in the target mode";
  EXPECT_TRUE(report.schema_changed);
  EXPECT_FALSE(fake().running) << "the mode change stops the device";
  EXPECT_EQ(std::get<std::string>(*find(values({"mode"}), "mode")), "iq");
  auto const &schema = dev().schema();
  for(char const *id :
      {"iq.center", "iq.sample_rate", "iq.bandwidth", "ref_level", "preamp", "trigger.mode", "generator.level", "status.adc_overrange"}) {
    EXPECT_NE(parameter_of(schema, id), nullptr) << id;
  }
  for(char const *id :
      {"sweep.span", "sweep.points", "rbw", "window", "vbw", "unit.power", "detector", "trace[2].enabled", "sweep_time", "continuous"}) {
    EXPECT_EQ(parameter_of(schema, id), nullptr) << id;
  }
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "rx");
  EXPECT_EQ(schema.streams[0].kind, StreamKind::iq);
  EXPECT_EQ(schema.streams[0].channels, std::vector<Id>{"rx[1]"});
  EXPECT_EQ(parameter_of(schema, "iq.sample_rate")->allowed.size(), 13U);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.sample_rate")->allowed.front(), 56e6 / 4096);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.sample_rate")->allowed.back(), 56e6);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.bandwidth")->ranges.at(0).min, 9765.625);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.bandwidth")->ranges.at(0).max, 40e6);
  EXPECT_DOUBLE_EQ(real(values({"iq.center"}), "iq.center"), 2e9);
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 56e6);
  EXPECT_NE(dev().read({{Id{"sweep.span"}}}, probe).has_value(), true) << "a spectrum id is no parameter of the IQ mode";
  EXPECT_EQ(result_for(written({{Id{"sweep.span"}, Value{1e6}}}), "sweep.span").outcome, Outcome::rejected);
  EXPECT_FALSE(dev().run("single_sweep", {}, probe).has_value());

  fake().clear_calls();
  auto const back = written({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  EXPECT_TRUE(back.schema_changed);
  EXPECT_NE(parameter_of(dev().schema(), "sweep.span"), nullptr);
  EXPECT_EQ(parameter_of(dev().schema(), "iq.center"), nullptr);
  EXPECT_EQ(dev().schema().streams.at(0).id, "spectrum");
  EXPECT_FALSE(written({{Id{"mode"}, Value{std::string{"analyzer"}}}}).schema_changed) << "no change";
}

TEST_F(Rsa, ARsaIqStreamDeliversCf32BlocksWithXFromTheTimestampsAndStopsTheStreamOnIdle) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  fake().clear_calls();
  fake().stream_block = 2048;
  fake().iq_levels_dbm = {-50.0};
  probe.script([this] { return probe.frames().size() >= 3 ? StopReason::idle : StopReason::none; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 3U);
  auto const calls = fake().calls();
  EXPECT_LT(position(calls, "DEVICE_Run"), position(calls, "IQSTREAM_Start")) << "the device runs before the stream starts";
  EXPECT_GE(position(calls, "IQSTREAM_SetOutputConfiguration(0,0)"), 0) << "to the client, as float32";
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_EQ(calls.back(), "IQSTREAM_Stop") << "idle ends the stream";
  EXPECT_FALSE(fake().streaming);
  double const rate = 56e6;
  for(auto const [position_in_run, frame] : enumerate(frames)) {
    EXPECT_EQ(frame.stream, "rx");
    EXPECT_EQ(frame.x.unit, "s");
    auto const &grid = std::get<Grid>(frame.x.points);
    EXPECT_EQ(grid.count, 2048U);
    EXPECT_NEAR(grid.start, static_cast<double>(position_in_run) * 2048 / rate, 1e-12) << "x counts from the first block";
    EXPECT_NEAR(grid.stop - grid.start, 2048 / rate, 1e-12);
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "rx[1]");
    EXPECT_EQ(frame.channels[0].unit, "V");
    auto const &samples = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
    ASSERT_EQ(samples.size(), 2048U);
    double const watts = std::norm(samples[7]) / 100.0;
    EXPECT_NEAR((10.0 * std::log10(watts)) + 30.0, -50.0, 1e-3) << "(I2 + Q2) / (2 x 50 ohm)";
    EXPECT_FALSE(frame.gap);
    EXPECT_FALSE(frame.overload);
    EXPECT_DOUBLE_EQ(real(frame.provenance, "iq.sample_rate"), rate);
  }
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop")) << "idle stops only the stream";
}

TEST_F(Rsa, ARsaIqStreamKeepsRunningOnPauseAndTheNextBlockCarriesTheGapAndCloseIsCancelled) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_TRUE(fake().streaming) << "a pause leaves the hardware stream running";
  EXPECT_EQ(fake().count_of("IQSTREAM_Stop"), 0);
  fake().stream_ticks += 112000; // the samples lost while nobody read, without a status bit
  ASSERT_TRUE(acquire_until(3).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Start"), 1) << "the next acquire continues the stream";
  EXPECT_FALSE(probe.frames().at(1).gap);
  EXPECT_TRUE(probe.frames().at(2).gap);

  probe.script([] { return StopReason::close; });
  auto const closed = dev().acquire(probe);
  ASSERT_FALSE(closed.has_value());
  EXPECT_EQ(closed.error().code, Code::cancelled);
}

TEST_F(Rsa, ARsaSwitchesTheSpectrumOffBeforeTheFirstIqCallWhateverTheLibraryHolds) {
  open();
  fake().spectrum_enabled = true; // the library is process-global: an earlier session left it on
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value()) << "the fake fails IQSTREAM_Start with the spectrum on";
  EXPECT_EQ(fake().count_of("SPECTRUM_SetEnable(0)"), 1);
}

TEST_F(Rsa, ARsaSwitchesTheSpectrumOffInTheFirstZeroSpanWriteWhateverTheLibraryHolds) {
  open();
  fake().spectrum_enabled = true;
  written({{Id{"rbw"}, Value{1e6}}, {Id{"sweep.span"}, Value{0.0}}});
  EXPECT_FALSE(fake().spectrum_enabled);
  ASSERT_TRUE(acquire_until(1).has_value());
}

TEST_F(Rsa, ARsaZeroSpanSweepTimeReadsBackTheRecordTheSweepRunsUnder) {
  open();
  auto const report = written({{Id{"rbw"}, Value{100.0}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.001}}});
  double const applied = 2.0 / fake::Calls::iq_rate_of(100.0);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), applied) << "1 ms is under one sample: the shortest record, two samples";
  EXPECT_EQ(result_for(report, "sweep_time").outcome, Outcome::coerced);
}

TEST_F(Rsa, ARsaAlignAfterAFailedIqReadStopsTheStreamAndTheStreamRestarts) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().fail("IQSTREAM_GetIQData", 3004);
  probe.script({});
  EXPECT_FALSE(dev().acquire(probe).has_value());
  fake().clear_calls();
  ASSERT_TRUE(dev().run("align", {}, probe).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Stop"), 1) << "align ends the stream through stop_run";
  EXPECT_FALSE(fake().streaming);
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Start"), 1) << "the stream starts again";
}

TEST_F(Rsa, ARsaIqStreamEntriesSetTheBandwidthAndTheRateThroughOneCall) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  ASSERT_TRUE(fake().running);
  fake().clear_calls();
  auto report = written({{Id{"iq.sample_rate"}, Value{7e6}}});
  EXPECT_EQ(result_for(report, "iq.sample_rate").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values({"iq.bandwidth"}), "iq.bandwidth"), 5e6) << "the widest bandwidth of the rate, 5/7 of it";
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"IQSTREAM_Stop", "DEVICE_Stop", "IQSTREAM_SetAcqBandwidth(5000000)"}))
      << "the stream a pause left running stops first";
  EXPECT_TRUE(report.schema_changed == false);
  EXPECT_NE(report.settings_sequence, 0U);

  report = written({{Id{"iq.sample_rate"}, Value{5e6}}});
  EXPECT_EQ(result_for(report, "iq.sample_rate").outcome, Outcome::coerced) << "the nearest rate of 56 MS/s / 2^N";
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "iq.sample_rate").value), 7e6);

  fake().clear_calls();
  report = written({{Id{"iq.bandwidth"}, Value{1e6}}, {Id{"iq.sample_rate"}, Value{3.5e6}}, {Id{"iq.center"}, Value{3e9}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"IQSTREAM_SetAcqBandwidth(2500000)", "CONFIG_SetCenterFreq(3000000000)"}))
      << "one bandwidth call, at the first of its entries, the later of the two winning";
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::coerced) << "the bandwidth the rate's entry left is not the one asked for";
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 3.5e6);

  report = written({{Id{"iq.bandwidth"}, Value{1.0}}});
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"iq.bandwidth"}), "iq.bandwidth"), 9765.625) << "coerced to the library's lowest";
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 56e6 / 4096);
  report = written({{Id{"iq.bandwidth"}, Value{std::string{"wide"}}}});
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::rejected);
}

TEST_F(Rsa, ARsaIqStreamFlagsFollowTheNonStickyStatusBitsAndASettingsChangeRestartsX) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  struct Case {
    std::uint32_t status;
    bool gap, overload;
  };
  std::size_t total = 0;
  for(Case const status_case : {Case{.status = v::IQSTRM_STATUS_OVERRANGE, .gap = false, .overload = true},
                                Case{.status = v::IQSTRM_STATUS_XFER_DISCONTINUITY, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_IBUFFOVFLOW, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_OBUFFOVFLOW, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_IBUFF75PCT | v::IQSTRM_STATUS_OBUFF75PCT, .gap = false, .overload = false},
                                Case{.status = 0x40020000U, .gap = false, .overload = false}}) { // the sticky bits are the run's, not the block's
    fake().stream_status = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    auto const frame = probe.frames().back();
    EXPECT_EQ(frame.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(frame.overload, status_case.overload) << status_case.status;
  }
  fake().stream_status = v::IQSTRM_STATUS_OVERRANGE;
  ASSERT_TRUE(acquire_until(++total).has_value());
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange"))) << "the block's overrange is a status value";

  auto const before = probe.frames().back();
  EXPECT_GT(std::get<Grid>(before.x.points).start, 0.0);
  auto const report = written({{Id{"iq.center"}, Value{2e9}}});
  ASSERT_TRUE(acquire_until(++total).has_value());
  auto const after = probe.frames().back();
  EXPECT_NE(after.settings_sequence, before.settings_sequence);
  EXPECT_EQ(after.settings_sequence, report.settings_sequence);
  EXPECT_DOUBLE_EQ(std::get<Grid>(after.x.points).start, 0.0) << "the stream restarts and x starts again at 0";
}

TEST_F(Rsa, ARsaIqStreamSeesTheMissingBlocksOfAGapInX) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().stream_ticks += 112000000; // one second of ticks lost between two blocks
  ASSERT_TRUE(acquire_until(2).has_value());
  auto const frames = probe.frames();
  double const first_end = std::get<Grid>(frames[0].x.points).stop;
  EXPECT_NEAR(std::get<Grid>(frames[1].x.points).start - first_end, 1.0, 1e-6) << "x follows the timestamp, so a lost second shows";
  EXPECT_TRUE(frames[1].gap);
}

} // namespace
