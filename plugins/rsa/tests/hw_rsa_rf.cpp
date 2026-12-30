// These tests need the setup rsa_loopback_<dB>db: the tracking generator through that attenuation into the RF input.
#include "hw_rsa_fixture.hpp"

namespace {

using namespace rsa_hw;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
namespace v = vendor;

TEST_F(RsaHardwareRf, ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor) {
  open();
  auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                {Id{"sweep.span"}, Value{100e6}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"ref_level"}, Value{-30.0}},
                                {Id{"preamp"}, Value{false}}});
  ASSERT_TRUE(report.has_value());
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const stats = stats_of(*frame);
  std::println("[noise] min {:.2f} median {:.2f} max {:.2f} dBm, max-median {:.2f} dB, {} points, sequence {}", stats.min, stats.median, stats.max,
               stats.max - stats.median, std::get<std::vector<float>>(frame->channels[0].data).size(),
               static_cast<unsigned long long>(frame->settings_sequence));
  EXPECT_TRUE(stats.finite);
  EXPECT_GE(stats.min, -105.0);
  EXPECT_LE(stats.max, -65.0);
  EXPECT_LE(stats.median, -75.0);
  EXPECT_LT(stats.max - stats.median, 12.0);
}

TEST_F(RsaHardwareRf, ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel) {
  open();
  GeneratorOff const off{*device};
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}}})
                  .has_value());
  auto report = write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator on");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const at20 = stats_of(*frame);
  std::println("[tracking -20 dBm] max {:.2f} median {:.2f} peak(max-median) {:.2f} dB: {}; the maximum is at point {} of 801 (center is 400)",
               at20.max, at20.median, at20.max - at20.median, at20.max - at20.median > 10.0 ? "a peak" : "flat", at20.argmax);
  EXPECT_NEAR(at20.max, -20.0 - loopback_db, 6.0); // the peak at the generator level minus the attenuator

  report = write_ok({{Id{"generator.level"}, Value{-30.0}}}, "level -30");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const at30 = stats_of(*frame);
  std::println("[tracking -30 dBm] max {:.2f} median {:.2f}; difference {:.2f} dB", at30.max, at30.median, at20.max - at30.max);
  EXPECT_NEAR(at20.max - at30.max, 10.0, 2.0);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const off_stats = stats_of(*frame);
  std::println("[tracking off] max {:.2f} median {:.2f}", off_stats.max, off_stats.median);
  EXPECT_LE(off_stats.max, at20.max - 20.0); // the noise peaks of RBW 100 kHz at reference level -30 dBm reach -75 dBm
  EXPECT_LT(off_stats.max - off_stats.median, 15.0);
}

class RunnerOff {
public:
  RunnerOff(DeviceRunner &runner, RunnerRecorder &recorder) : runner(runner), recorder(recorder) {}
  ~RunnerOff() { std::ignore = runner_write(runner, recorder, {{Id{"generator.output"}, Value{false}}}); }
  RunnerOff(RunnerOff const &) = delete;
  RunnerOff &operator=(RunnerOff const &) = delete;
  RunnerOff(RunnerOff &&) = delete;
  RunnerOff &operator=(RunnerOff &&) = delete;

private:
  DeviceRunner &runner;
  RunnerRecorder &recorder;
};

TEST_F(RsaHardwareRfLong, ARsaRunsInARunnerForSixtySeconds) {
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}}})
                  .has_value());
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  auto const frames_now = [&] {
    std::scoped_lock const lock{recorder.mutex};
    return recorder.frame_count;
  };
  runner->watch();
  auto const phase_start = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(10s);
  auto const frames_after_10s = frames_now();
  std::println("[runner] {} frames in the first 10 s", frames_after_10s);
  EXPECT_GE(frames_after_10s, 2U);

  EXPECT_TRUE(runner_write(*runner, recorder, {{Id{"rbw"}, Value{30e3}}}).has_value()) << "the write of rbw during acquisition";

  // the generator on for 10 s
  {
    RunnerOff const off{*runner, recorder};
    auto const on_write = runner_write(*runner, recorder, {{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}});
    ASSERT_TRUE(on_write.has_value());
    std::this_thread::sleep_for(10s);
  }

  // no frame for 25 s; single_sweep gives one
  auto const stopped = runner_write(*runner, recorder, {{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(stopped.has_value());
  std::this_thread::sleep_for(2s); // an acquisition that was running finishes and delivers
  auto const frames_at_stop = frames_now();
  std::this_thread::sleep_for(23s);
  EXPECT_EQ(frames_now(), frames_at_stop) << "no frame while continuous is off";
  std::atomic<bool> single_done{false};
  runner->run("single_sweep", {}, [&](Result<Values>) { single_done = true; });
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.frame_count > frames_at_stop; }, 15s)) << "single_sweep gave no frame";
  std::this_thread::sleep_for(2s);
  EXPECT_EQ(frames_now(), frames_at_stop + 1) << "single_sweep gives exactly one frame";
  EXPECT_FALSE(recorder.unresponsive_seen.load()) << "no unresponsive event";
  {
    std::scoped_lock const lock{recorder.mutex};
    EXPECT_FALSE(recorder.disconnected) << recorder.close_error;
  }
  std::println("[runner] {:.1f} s run, {} frames", std::chrono::duration<double>(std::chrono::steady_clock::now() - phase_start).count(),
               frames_now());
  runner->close();
}

TEST_F(RsaHardwareRf, ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack) {
  open();
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}).has_value());
  device.reset(); // closed with the generator on
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  for(auto const &entry : log) {
    EXPECT_NE(entry, "TRKGEN_SetEnable(false)") << "the close switched the generator off";
    EXPECT_NE(entry, "GNSS_SetAntennaPower(false)") << "the close switched the GNSS power off";
  }

  open();
  auto const all = device->read({}, sink);
  ASSERT_TRUE(all.has_value());
  // A Disconnect and a new Connect leave the tracking generator off.
  bool device_enable = true;
  ASSERT_EQ(api.TRKGEN_GetEnable(&device_enable), v::noError);
  EXPECT_EQ(std::get<bool>(*find(*all, "generator.output")), device_enable) << "the open reads the generator as the device reports it";
  std::println("[teardown] generator.output after close and open {}", device_enable ? "true" : "false");
  std::println("[teardown] gnss.antenna_power {}", std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  double level = 0;
  auto const status = api.TRKGEN_GetOutputLevel(&level);
  std::println("[teardown] TRKGEN_GetOutputLevel after the reopen: status {}, {:.2f} dBm", static_cast<int>(status), level);
}

// A video (IF power) trigger holds the swept acquisition while the input stays below its level. The level sits 5 dB above the
// generator's input level: the IF power of the whole acquisition band reads higher.
TEST_F(RsaHardwareRf, ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached) {
  double const trigger_dbm = -20.0 - loopback_db + 5.0;
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.output"}, Value{false}},
                        {Id{"trigger.source"}, Value{"video"}},
                        {Id{"trigger.slope"}, Value{"rising"}},
                        {Id{"trigger.level"}, Value{trigger_dbm}},
                        {Id{"trigger.mode"}, Value{"normal"}}},
                       "normal trigger")
                  .has_value());
  RunnerRecorder recorder;
  // Ends before the recorder it reports to, also after a failed assertion.
  auto const local_runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  DeviceRunner &trigger_runner = *local_runner;
  RunnerOff const off{trigger_runner, recorder};
  auto const frames_now = [&] {
    std::scoped_lock const lock{recorder.mutex};
    return recorder.frame_count;
  };
  trigger_runner.watch();
  std::this_thread::sleep_for(1s);
  auto const before = frames_now();
  std::this_thread::sleep_for(3s);
  auto const held = frames_now() - before;
  ASSERT_TRUE(runner_write(trigger_runner, recorder, {{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}).has_value());
  std::this_thread::sleep_for(1s);
  auto const with_generator = frames_now();
  std::this_thread::sleep_for(3s);
  auto const fired = frames_now() - with_generator;
  std::println("[trigger] level {:.0f} dBm: {} frames in 3 s with the generator off, {} with it on", trigger_dbm, held, fired);
  EXPECT_LE(held, 10U) << "the trigger did not hold the sweep (noise spikes give a few frames)";
  EXPECT_GE(fired, 100U) << "the trigger did not fire with the generator on";
  EXPECT_TRUE(runner_write(trigger_runner, recorder, {{Id{"trigger.mode"}, Value{"auto"}}}).has_value());
}

double channel_max(Frame const &frame, std::size_t channel) {
  auto const &data = std::get<std::vector<float>>(frame.channels.at(channel).data);
  return static_cast<double>(std::ranges::max(data));
}

TEST_F(RsaHardwareRf, ARsaUnitsTracesAndVbwMatchTheDevice) {
  open();
  RestoreOnExit const restore{*device,
                              {{Id{"generator.output"}, Value{false}},
                               {Id{"unit.power"}, Value{"dBm"}},
                               {Id{"trace[2].enabled"}, Value{false}},
                               {Id{"vbw.enabled"}, Value{false}}}};
  ASSERT_TRUE(write_ok({{Id{"unit.power"}, Value{"dBm"}},
                        {Id{"trace[2].enabled"}, Value{false}},
                        {Id{"vbw.enabled"}, Value{false}},
                        {Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.level"}, Value{-20.0}},
                        {Id{"generator.output"}, Value{true}}},
                       "start state")
                  .has_value());
  auto report = write_ok({{Id{"detector"}, Value{"peak"}}}, "dBm");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  double const tone_dbm = channel_max(*frame, 0);

  report = write_ok({{Id{"unit.power"}, Value{"V"}}}, "V");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->channels.at(0).unit, "V");
  double const tone_v = channel_max(*frame, 0);
  double const expected_v = std::sqrt(std::pow(10.0, (tone_dbm - 30.0) / 10.0) * 50.0);
  auto const reference = device->write({{Id{"ref_level"}, Value{std::sqrt(std::pow(10.0, (-30.0 - 30.0) / 10.0) * 50.0)}}}, sink);
  ASSERT_TRUE(reference.has_value());
  auto const *const reference_v = std::get_if<double>(&reference->results.at(0).value);
  std::println("[unit V] tone {:.2f} dBm -> {:.4g} V expected, the device shows {:.4g} V ({:+.2f} dB); ref_level reads {:.4g} V ({})", tone_dbm,
               expected_v, tone_v, 20.0 * std::log10(tone_v / expected_v), reference_v != nullptr ? *reference_v : 0.0,
               static_cast<int>(reference->results.at(0).outcome));
  EXPECT_NEAR(20.0 * std::log10(tone_v / expected_v), 0.0, 1.0);
  ASSERT_NE(reference_v, nullptr);
  EXPECT_NEAR(*reference_v, 7.071e-3, 7.071e-5);

  report = write_ok({{Id{"unit.power"}, Value{"dBmV"}}}, "dBmV");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  double const tone_dbmv = channel_max(*frame, 0);
  std::println("[unit dBmV] the device shows {:.2f} dBmV, dBm + 46.99 is {:.2f}", tone_dbmv, tone_dbm + 46.99);
  EXPECT_NEAR(tone_dbmv, tone_dbm + 46.99, 1.0);

  report = write_ok({{Id{"unit.power"}, Value{"dBm"}},
                     {Id{"trace[2].enabled"}, Value{true}},
                     {Id{"trace[2].detector"}, Value{"rms"}},
                     {Id{"vbw.enabled"}, Value{true}},
                     {Id{"vbw"}, Value{1e3}}},
                    "trace 2 and VBW");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->channels.size(), 2U);
  EXPECT_EQ(frame->channels.at(1).id, "trace[2]");
  double const peak = channel_max(*frame, 0);
  double const rms = channel_max(*frame, 1);
  std::println("[trace 2] peak {:.2f} dBm, rms {:.2f} dBm (tone at dBm {:.2f})", peak, rms, tone_dbm);
  EXPECT_NEAR(peak, tone_dbm, 2.0);
  EXPECT_NEAR(rms, peak, 3.0); // a CW tone: the rms and peak detectors agree within the RBW shape
}

// Arm to trace read (`time - time_start`), averaged over up to 8 s; spans up to 40 MHz must keep 50 frames per second.
struct RateRow {
  std::string label;
  Values settings;
  double min_fps = 0; // 0: only printed
};

TEST_F(RsaHardwareRfLong, ARsaMeasuresTheFrameRate) {
  std::vector<RateRow> rows;
  Values const clean{{Id{"trigger.mode"}, Value{"auto"}},
                     {Id{"preamp"}, Value{false}},
                     {Id{"trace[2].enabled"}, Value{false}},
                     {Id{"trace[3].enabled"}, Value{false}},
                     {Id{"sweep.points"}, Value{std::int64_t{801}}},
                     {Id{"ref_level"}, Value{-30.0}}};
  for(auto const &[span, center, rbws] : std::vector<std::tuple<double, double, std::vector<double>>>{
          {1e6, 1e9, {1e3, 10e3}}, {40e6, 1e9, {10e3, 100e3, 1e6}}, {1e9, 1.5e9, {100e3, 1e6}}, {1.5e9, 1.5e9, {100e3, 1e6}}, {6e9, 3.2e9, {1e6}}}) {
    for(double const rbw : rbws) {
      Values settings{{Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{span}}, {Id{"rbw"}, Value{rbw}}};
      settings.insert(settings.end(), clean.begin(), clean.end());
      rows.push_back({std::format("span {:g} Hz rbw {:g} Hz", span, rbw), std::move(settings), span <= 40e6 ? 50.0 : 0.0});
    }
  }
  open();
  GeneratorOff const off{*device};
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator").has_value());
  std::println("[rate] {:<42} {:>6} {:>12} {:>9} {:>14}", "row", "frames", "acquisition", "frames/s", "first acq");
  for(auto const &row : rows) {
    auto const report = write_ok(row.settings, row.label.c_str());
    if(!report.has_value()) {
      continue;
    }
    auto const first = next_frame(report->settings_sequence, 40s);
    if(!first.has_value()) {
      continue;
    }
    auto const have = sink.frames().size();
    auto const began = std::chrono::steady_clock::now();
    sink.script(
        [&] { return (sink.frames().size() >= have + 20 || std::chrono::steady_clock::now() - began > 8s) ? StopReason::pause : StopReason::none; });
    EXPECT_TRUE(device->acquire(sink).has_value());
    auto const elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    auto const count = std::max<std::size_t>(1, sink.frames().size() - have);
    auto const frames = sink.frames();
    double acquisition_ms = 0;
    for(auto const index : std::views::iota(have, frames.size())) {
      acquisition_ms += std::chrono::duration<double, std::milli>(frames[index].time - frames[index].time_start).count();
    }
    acquisition_ms /= static_cast<double>(count);
    double const rate = 1000.0 * static_cast<double>(count) / elapsed;
    if(row.min_fps > 0) {
      EXPECT_GE(rate, row.min_fps) << row.label;
    }
    std::println("[rate] {:<42} {:>6} {:>10.1f}ms {:>9.2f} {:>12.0f}ms", row.label, sink.frames().size() - have, acquisition_ms, rate,
                 std::chrono::duration<double, std::milli>(first->time - first->time_start).count());
  }
}

// The tone at -50 dBm (-20 dBm through 30 dB) overranges the ADC with the preamp on, the attenuator at 0 dB and the reference
// level at or below -65 dBm.
TEST_F(RsaHardwareRf, ARsaOverrangeShowsInTheStatus) {
  if(loopback_db != 30) {
    GTEST_SKIP() << "the levels of this test fit 30 dB of attenuation only";
  }
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"preamp"}, Value{false}}, {Id{"attenuation.auto"}, Value{true}}, {Id{"ref_level"}, Value{-30.0}}}};
  auto const settings = [&](bool preamp, double ref_level_dbm) {
    return Values{{Id{"sweep.center"}, Value{1e9}},
                  {Id{"sweep.span"}, Value{10e6}},
                  {Id{"rbw"}, Value{100e3}},
                  {Id{"sweep.points"}, Value{std::int64_t{801}}},
                  {Id{"attenuation.auto"}, Value{false}},
                  {Id{"attenuation"}, Value{0.0}},
                  {Id{"preamp"}, Value{preamp}},
                  {Id{"ref_level"}, Value{ref_level_dbm}}};
  };
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator").has_value());
  auto const flags = [&] {
    auto const values = current_values(*device, {"status.adc_overrange", "status.event_overrange"});
    return std::pair{std::get<bool>(*find(values, "status.adc_overrange")), std::get<bool>(*find(values, "status.event_overrange"))};
  };
  auto const acq_status = [](Frame const &frame) {
    for(auto const &[id, value] : frame.info) {
      if(id == "acq_status") {
        return std::get<std::int64_t>(value);
      }
    }
    return std::int64_t{-1};
  };

  auto report = write_ok(settings(true, -30.0), "reference level -30 dBm");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->overload);
  EXPECT_EQ(acq_status(*frame) % 2, 0);
  EXPECT_EQ(flags(), (std::pair{false, false}));

  report = write_ok(settings(true, -70.0), "reference level -70 dBm");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  std::println("[overload] overload:  {}, acq_status {}, status.adc_overrange / event_overrange {} / {}", frame->overload, acq_status(*frame),
               flags().first, flags().second);
  EXPECT_TRUE(frame->overload);
  EXPECT_EQ(acq_status(*frame) % 2, 1);
  EXPECT_EQ(flags(), (std::pair{true, true}));
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_TRUE(frame->overload) << "every frame of an overloaded input carries the flag";

  report = write_ok(settings(true, -30.0), "reference level -30 dBm again");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->overload) << "the flag follows the frame, it is not sticky";
  EXPECT_FALSE(flags().first);
  std::println("[overload] first clean frame after the overload: event_overrange {}", flags().second); // the event may still carry the switch itself
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(flags(), (std::pair{false, false}));

  // A read returns the event once and clears it.
  report = write_ok(settings(true, -70.0), "reference level -70 dBm for the raw event");
  ASSERT_TRUE(report.has_value());
  auto &real = guard().real;
  ASSERT_EQ(real.SPECTRUM_SetEnable(true), v::noError);
  ASSERT_EQ(real.DEVICE_Run(), v::noError);
  auto const acquire_raw = [&](int count) {
    for(int index = 0; index < count; ++index) {
      ASSERT_EQ(real.SPECTRUM_AcquireTrace(), v::noError);
      bool ready = false;
      auto const began = std::chrono::steady_clock::now();
      auto const deadline = began + 5s; // the generator stays on until TearDown if this fails
      while(!ready) {
        ASSERT_EQ(real.SPECTRUM_WaitForTraceReady(100, &ready), v::noError);
        ASSERT_TRUE(ready || std::chrono::steady_clock::now() < deadline) << "no trace within 5 s";
      }
      std::println("[overload] acquisition {}: trace ready after {:.1f} ms of the 5 s deadline", index + 1,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      std::vector<float> data(801);
      int out = 0;
      ASSERT_EQ(real.SPECTRUM_GetTrace(v::SpectrumTrace1, 801, data.data(), &out), v::noError);
    }
  };
  auto const event = [&] {
    bool occurred = false;
    std::uint64_t stamp = 0;
    EXPECT_EQ(real.DEVICE_GetEventStatus(v::DEVEVENT_OVERRANGE, &occurred, &stamp), v::noError);
    return occurred;
  };
  auto const status_of_last = [&] {
    v::Spectrum_TraceInfo info{};
    EXPECT_EQ(real.SPECTRUM_GetTraceInfo(&info), v::noError);
    return static_cast<unsigned>(info.acqDataStatus);
  };
  acquire_raw(3); // three overloaded acquisitions with no read in between
  EXPECT_EQ(status_of_last() & 1U, 1U);
  EXPECT_TRUE(event());
  EXPECT_FALSE(event()) << "a read clears the event";
  acquire_raw(1);
  EXPECT_TRUE(event()) << "the next overloaded acquisition sets it again";
  acquire_raw(3);
  ASSERT_EQ(real.TRKGEN_SetEnable(false), v::noError); // the tone goes away while the settings stay as they are
  acquire_raw(2);
  EXPECT_EQ(status_of_last() & 1U, 0U) << "the acquisition status is per acquisition";
  bool const sticky = event();
  std::println("[overload] event after two clean acquisitions that follow overloaded ones: {}", sticky);
  EXPECT_FALSE(sticky) << "an acquisition without overload does not report the event of the ones before it";
  acquire_raw(2);
  EXPECT_FALSE(event());
  ASSERT_EQ(real.DEVICE_Stop(), v::noError);
}

// In `normal` mode it gates SPECTRUM_AcquireTrace; DEVEVENT_TRIGGER is set by an acquisition in either mode.
TEST_F(RsaHardwareRf, ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent) {
  if(loopback_db != 30) {
    GTEST_SKIP() << "the levels of this test fit 30 dB of attenuation only";
  }
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"trigger.mode"}, Value{"auto"}}}};
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.level"}, Value{-20.0}},
                        {Id{"generator.output"}, Value{true}},
                        {Id{"trigger.source"}, Value{"video"}},
                        {Id{"trigger.slope"}, Value{"rising"}},
                        {Id{"trigger.position"}, Value{25.0}}},
                       "setup")
                  .has_value());
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"trigger.position"}), "trigger.position"), 25.0);
  auto const frames_in_window = [&](double level_dbm) {
    EXPECT_TRUE(write_ok({{Id{"trigger.level"}, Value{level_dbm}}, {Id{"trigger.mode"}, Value{"normal"}}}, "level").has_value());
    auto const have = sink.frames().size();
    auto const began = std::chrono::steady_clock::now();
    sink.script([&] { return std::chrono::steady_clock::now() - began > 1500ms ? StopReason::pause : StopReason::none; });
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.frames().size() - have;
  };
  auto const below = frames_in_window(-70.0);
  auto const above = frames_in_window(-30.0);
  std::println("[trigger] tone -50 dBm, normal, rising: {} frames in 1.5 s at level -70 dBm, {} at -30 dBm", below, above);
  EXPECT_GE(below, 100U) << "a level below the signal lets the sweeps through";
  EXPECT_EQ(above, 0U) << "a level above the signal holds the sweep";

  auto &real = guard().real;
  auto const raw_event = [&](bool triggered) {
    EXPECT_TRUE(write_ok({{Id{"trigger.level"}, Value{-70.0}}, {Id{"trigger.mode"}, Value{triggered ? "normal" : "auto"}}}, "event").has_value());
    EXPECT_EQ(real.SPECTRUM_SetEnable(true), v::noError);
    EXPECT_EQ(real.DEVICE_Run(), v::noError);
    bool occurred = false;
    for(int index = 0; index < 3; ++index) {
      EXPECT_EQ(real.SPECTRUM_AcquireTrace(), v::noError);
      bool ready = false;
      auto const began = std::chrono::steady_clock::now();
      auto const deadline = began + 5s; // the generator stays on until TearDown if this fails
      while(!ready) {
        EXPECT_EQ(real.SPECTRUM_WaitForTraceReady(100, &ready), v::noError);
        if(!ready && std::chrono::steady_clock::now() >= deadline) {
          ADD_FAILURE() << "no trace within 5 s";
          real.DEVICE_Stop();
          return false;
        }
      }
      std::println("[trigger] acquisition {}: trace ready after {:.1f} ms of the 5 s deadline", index + 1,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      std::vector<float> data(801);
      int out = 0;
      EXPECT_EQ(real.SPECTRUM_GetTrace(v::SpectrumTrace1, 801, data.data(), &out), v::noError);
      std::uint64_t stamp = 0;
      EXPECT_EQ(real.DEVICE_GetEventStatus(v::DEVEVENT_TRIGGER, &occurred, &stamp), v::noError);
    }
    EXPECT_EQ(real.DEVICE_Stop(), v::noError);
    return occurred;
  };
  bool const free_run = raw_event(false);
  bool const triggered = raw_event(true);
  std::println("[trigger] DEVEVENT_TRIGGER after three acquisitions: free run {}, triggered {}", free_run, triggered);
  EXPECT_TRUE(triggered);
  EXPECT_TRUE(free_run) << "a free-run acquisition reports the trigger event as well: it does not tell the two modes apart";
}

// The tone at the center reads as a flat line in time.
TEST_F(RsaHardwareRf, ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel) {
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"sweep.span"}, Value{40e6}}}};
  auto report = write_ok({{Id{"sweep.center"}, Value{1e9}},
                          {Id{"sweep.span"}, Value{10e6}},
                          {Id{"rbw"}, Value{100e3}},
                          {Id{"sweep.points"}, Value{std::int64_t{801}}},
                          {Id{"ref_level"}, Value{-30.0}},
                          {Id{"preamp"}, Value{false}},
                          {Id{"trace[2].enabled"}, Value{false}},
                          {Id{"trigger.mode"}, Value{"auto"}},
                          {Id{"generator.level"}, Value{-20.0}},
                          {Id{"generator.output"}, Value{true}}},
                         "spectrum");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  double const spectrum_peak = channel_max(*spectrum, 0);

  report = write_ok({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.05}}}, "zero span");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"sweep.span"}), "sweep.span"), 0.0);
  auto const zero = next_frame(report->settings_sequence);
  ASSERT_TRUE(zero.has_value());
  EXPECT_EQ(zero->x.unit, "s");
  auto const &grid = std::get<Grid>(zero->x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_NEAR(grid.stop, 0.05, 1e-3) << "the sweep time sets the window (to the sample)";
  EXPECT_EQ(grid.count, 801U);
  auto const &line = std::get<std::vector<float>>(zero->channels.at(0).data);
  double const high = *std::ranges::max_element(line);
  double const low = *std::ranges::min_element(line);
  double const mean = std::ranges::fold_left(line, 0.0, std::plus<>{}) / static_cast<double>(line.size());
  std::println("[zero span] spectrum peak {:.2f} dBm; line min {:.2f} mean {:.2f} max {:.2f} dBm, x 0..{:.4f} s, {} points, overload {}",
               spectrum_peak, low, mean, high, grid.stop, grid.count, zero->overload);
  EXPECT_NEAR(mean, spectrum_peak, 1.0) << "the IQ level agrees with the spectrum peak of the same tone (bench: +0.2 to +0.3 dB)";
  EXPECT_LT(high - low, 1.0) << "a steady tone is a flat line (bench: 0.5 dB)";
  EXPECT_FALSE(zero->overload);

  report = write_ok({{Id{"generator.level"}, Value{-30.0}}}, "level");
  ASSERT_TRUE(report.has_value());
  auto const lower = next_frame(report->settings_sequence);
  ASSERT_TRUE(lower.has_value());
  auto const &lower_line = std::get<std::vector<float>>(lower->channels.at(0).data);
  double const lower_mean = std::ranges::fold_left(lower_line, 0.0, std::plus<>{}) / static_cast<double>(lower_line.size());
  std::println("[zero span] generator -30 dBm: mean {:.2f} dBm ({:.2f} dB lower)", lower_mean, mean - lower_mean);
  EXPECT_NEAR(mean - lower_mean, 10.0, 1.5);
  report = write_ok({{Id{"sweep_time"}, Value{0.2}}}, "sweep time");
  ASSERT_TRUE(report.has_value());
  auto const longer = next_frame(report->settings_sequence);
  ASSERT_TRUE(longer.has_value());
  EXPECT_NEAR(std::get<Grid>(longer->x.points).stop, 0.2, 1e-3);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  auto const noise = next_frame(report->settings_sequence);
  ASSERT_TRUE(noise.has_value());
  auto const &noise_line = std::get<std::vector<float>>(noise->channels.at(0).data);
  double const noise_mean = std::ranges::fold_left(noise_line, 0.0, std::plus<>{}) / static_cast<double>(noise_line.size());
  std::println("[zero span] generator off: mean {:.2f} dBm", noise_mean);
  EXPECT_LT(noise_mean, mean - 20.0);
}

TEST_F(RsaHardwareRf, ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc) {
  open();
  GeneratorOff const off{*device};
  auto report = write_ok({{Id{"mode"}, Value{std::string{"iq"}}},
                          {Id{"iq.center"}, Value{1e9}},
                          {Id{"iq.sample_rate"}, Value{56e6 / 512}},
                          {Id{"ref_level"}, Value{-30.0}},
                          {Id{"preamp"}, Value{false}},
                          {Id{"trigger.mode"}, Value{"auto"}},
                          {Id{"generator.level"}, Value{-20.0}},
                          {Id{"generator.output"}, Value{true}}},
                         "iq mode");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"iq.sample_rate"}), "iq.sample_rate"), 56e6 / 512);
  auto const mean_dbm = [](Frame const &frame) {
    auto const &samples = std::get<std::vector<std::complex<float>>>(frame.channels.at(0).data);
    double watts = 0;
    for(auto const &sample : samples) {
      watts += std::norm(sample) / 100.0;
    }
    return (10.0 * std::log10(watts / static_cast<double>(samples.size()))) + 30.0;
  };
  auto const tone = next_frame(report->settings_sequence);
  ASSERT_TRUE(tone.has_value());
  EXPECT_EQ(tone->stream, "rx");
  EXPECT_EQ(tone->x.unit, "s");
  EXPECT_DOUBLE_EQ(std::get<Grid>(tone->x.points).start, 0.0);
  auto const &samples = std::get<std::vector<std::complex<float>>>(tone->channels.at(0).data);
  ASSERT_EQ(samples.size(), std::get<Grid>(tone->x.points).count);
  std::complex<double> sum = 0;
  for(auto const &sample : samples) {
    sum += std::complex<double>{sample};
  }
  double const dc_dbm = (10.0 * std::log10(std::norm(sum / static_cast<double>(samples.size())) / 100.0)) + 30.0;
  double const level = mean_dbm(*tone);
  std::println("[iq] tone: block {} samples, mean power {:.2f} dBm, DC component {:.2f} dBm, overload {}", samples.size(), level, dc_dbm,
               tone->overload);
  EXPECT_NEAR(level, -20.0 - loopback_db, 1.5) << "-20 dBm through the loopback (bench, 30 dB: -50.7)";
  EXPECT_NEAR(dc_dbm, level, 0.5) << "the tone is at the center: all of the power is DC";
  EXPECT_FALSE(tone->overload);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  auto const noise = next_frame(report->settings_sequence);
  ASSERT_TRUE(noise.has_value());
  double const noise_dbm = mean_dbm(*noise);
  std::println("[iq] generator off: mean power {:.2f} dBm", noise_dbm);
  EXPECT_LT(noise_dbm, level - 15.0);
}

TEST_F(RsaHardwareRf, ARsaDpxOfTheTrackingToneIsAtItsLevelAtTheCenter) {
  open();
  GeneratorOff const off{*device};
  auto const report = write_ok({{Id{"mode"}, Value{std::string{"dpx"}}},
                                {Id{"sweep.center"}, Value{1e9}},
                                {Id{"sweep.span"}, Value{10e6}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"ref_level"}, Value{-30.0}},
                                {Id{"dpx.level_top"}, Value{0.0}},
                                {Id{"dpx.level_bottom"}, Value{-100.0}},
                                {Id{"dpx.spectrogram"}, Value{true}},
                                {Id{"generator.level"}, Value{-20.0}},
                                {Id{"generator.output"}, Value{true}}},
                               "dpx tone");
  ASSERT_TRUE(report.has_value());
  std::this_thread::sleep_for(1s);
  auto const set = dpx_set(*device, sink, report->settings_sequence);
  ASSERT_EQ(set.size(), 3U);
  double const level = -20.0 - loopback_db;
  auto const trace = stats_of(set[0]); // trace 1 is max hold
  std::println("[dpx] tone: max {:.2f} dBm at point {} of 801, median {:.2f}", trace.max, trace.argmax, trace.median);
  EXPECT_NEAR(trace.max, level, 6.0);
  EXPECT_NEAR(static_cast<double>(trace.argmax), 400.0, 4.0);

  // row 0 is 0 dBm, 0.5 dB a row
  auto const &bitmap = std::get<std::vector<float>>(set[1].channels.at(0).data);
  ASSERT_EQ(bitmap.size(), 801U * 201U);
  std::size_t best = 0;
  for(std::size_t row = 0; row < 201; ++row) {
    if(bitmap[(row * 801) + trace.argmax] > bitmap[(best * 801) + trace.argmax]) {
      best = row;
    }
  }
  std::println("[dpx] bitmap: the most hit row of the tone's column is {} = {:.1f} dBm", best, -0.5 * static_cast<double>(best));
  EXPECT_NEAR(-0.5 * static_cast<double>(best), level, 6.0);

  auto const lines = stats_of(set[2]);
  auto const columns = std::get<Grid>(set[2].x.points).count;
  std::println("[dpx] spectrogram: max {:.2f} dBm at column {} of {}", lines.max, lines.argmax % columns, columns);
  EXPECT_NEAR(lines.max, level, 6.0);
  EXPECT_NEAR(static_cast<double>(lines.argmax % columns), static_cast<double>(columns) / 2, 4.0);
}

} // namespace
