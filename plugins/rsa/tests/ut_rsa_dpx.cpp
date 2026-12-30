#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using fake::fake;
namespace v = rfbench::plugins::rsa::vendor;

std::vector<std::string> stream_ids(Schema const &schema) {
  std::vector<std::string> out;
  std::ranges::transform(schema.streams, std::back_inserter(out), &Stream::id);
  return out;
}

float value_at(Frame const &frame, std::size_t channel, std::size_t index) {
  return std::get<std::vector<float>>(frame.channels.at(channel).data).at(index);
}

std::vector<Frame> of_stream(std::vector<Frame> const &frames, std::string_view stream) {
  std::vector<Frame> out;
  std::ranges::copy_if(frames, std::back_inserter(out), [&](Frame const &frame) { return frame.stream == stream; });
  return out;
}

TEST_F(Rsa, ARsaDpxModeConfiguresTheDpxWithTheSpectrumOffAndSwapsTheSchema) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value()); // the spectrum is running
  fake().clear_calls();
  auto const report = written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  EXPECT_EQ(result_for(report, "mode").outcome, Outcome::applied);
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(mutating(fake().calls()),
            (std::vector<std::string>{"DEVICE_Stop", "SPECTRUM_SetEnable(0)", "DPX_SetParameters(10000000,100000,801,1,0,0,-100,0,1,0)",
                                      "DPX_Configure(1,0)", "DPX_SetSpectrumTraceType(0,2)", "DPX_SetSpectrumTraceType(1,3)",
                                      "DPX_SetSpectrumTraceType(2,0)"}));
  auto const schema = dev().schema();
  EXPECT_EQ(stream_ids(schema), (std::vector<std::string>{"spectrum", "persistence"}));
  auto const *const rbw = parameter_of(schema, "rbw");
  ASSERT_NE(rbw, nullptr);
  EXPECT_DOUBLE_EQ(rbw->ranges.at(0).min, 999.881);
  EXPECT_DOUBLE_EQ(rbw->ranges.at(0).max, 5e6);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "sweep.span")->ranges.at(0).max, 40e6);
  for(char const *gone : {"sweep.start", "detector", "trigger.mode", "continuous", "unit.power"}) {
    EXPECT_EQ(parameter_of(schema, gone), nullptr) << gone;
  }
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 10e6);
  EXPECT_EQ(dev().run("single_sweep", {}, probe).error().code, Code::invalid_argument);

  fake().clear_calls();
  written({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 40e6);
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetEnable(1)"));
}

TEST_F(Rsa, ARsaDpxFramesAreTheTracesInDbmAndTheTwoImagesOfTheRecording) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"dpx.spectrogram"}, Value{true}}});
  fake().clear_calls();
  probe.pause_after_frames(3);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const calls = mutating(fake().calls());
  ASSERT_GE(calls.size(), 2U);
  EXPECT_EQ(calls.at(calls.size() - 1), "DPX_FinishFrameBuffer");
  EXPECT_TRUE(contains(calls, "DPX_SetSogramParameters(0.1,0.001,0,-100)"));
  EXPECT_TRUE(contains(calls, "DPX_SetSogramTraceType(1)"));
  auto const order = fake().calls();
  auto const position = [&](std::string const &call) { return std::ranges::find(order, call) - order.begin(); };
  EXPECT_LT(position("DPX_SetEnable(1)"), position("DEVICE_Run"));

  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 3U);
  Frame const &spectrum = frames.at(0);
  EXPECT_EQ(spectrum.stream, "spectrum");
  EXPECT_EQ(spectrum.channels.size(), 3U);
  EXPECT_EQ(spectrum.channels.at(0).unit, "dBm");
  auto const &frequencies = std::get<Grid>(spectrum.x.points);
  EXPECT_DOUBLE_EQ(frequencies.start, 1.5e9 - 5e6);
  EXPECT_DOUBLE_EQ(frequencies.stop, 1.5e9 + 5e6);
  EXPECT_EQ(frequencies.count, 801U);
  EXPECT_NEAR(value_at(spectrum, 0, 400), -49.6, 0.1) << "max hold";
  EXPECT_LT(value_at(spectrum, 1, 400), value_at(spectrum, 0, 400)) << "min";
  EXPECT_DOUBLE_EQ(real(spectrum.provenance, "sweep.span"), 10e6);
  EXPECT_EQ(std::get<std::string>(*find(spectrum.provenance, "mode")), "dpx");

  Frame const &persistence = frames.at(1);
  EXPECT_EQ(persistence.stream, "persistence");
  ASSERT_TRUE(persistence.y.has_value());
  auto const &levels = std::get<Grid>(persistence.y->points);
  EXPECT_DOUBLE_EQ(levels.start, 0.0);
  EXPECT_DOUBLE_EQ(levels.stop, -100.0);
  EXPECT_EQ(levels.count, 201U);
  auto const &bitmap = std::get<std::vector<float>>(persistence.channels.at(0).data);
  ASSERT_EQ(bitmap.size(), 801U * 201U);
  std::size_t peak = 0;
  for(std::size_t row = 0; row < 201; ++row) {
    if(bitmap[(row * 801) + 400] > bitmap[(peak * 801) + 400]) {
      peak = row;
    }
  }
  EXPECT_EQ(peak, 75U) << "the tone's row of the recording";

  Frame const &spectrogram = frames.at(2);
  EXPECT_EQ(spectrogram.stream, "spectrogram");
  EXPECT_EQ(std::get<Grid>(spectrogram.x.points).count, 267U);
  ASSERT_TRUE(spectrogram.y.has_value());
  auto const &times = std::get<std::vector<double>>(spectrogram.y->points);
  ASSERT_EQ(times.size(), 20U) << "the valid lines only";
  EXPECT_DOUBLE_EQ(times.at(0), 0.0);
  EXPECT_NEAR(times.at(1), -0.1, 1e-6);
  EXPECT_EQ(std::get<std::vector<float>>(spectrogram.channels.at(0).data).size(), 267U * 20U);
  // the recorded byte of the tone's column scaled to the levels 0 to -100 dBm
  auto const recorded = fake::DpxRecording::get().sogram.at(133);
  EXPECT_NEAR(value_at(spectrogram, 0, 133), -100.0 + (recorded * 100.0 / 254.0), 1e-3);
  EXPECT_GT(value_at(spectrogram, 0, 133), value_at(spectrogram, 0, 10) + 20.0F);
}

TEST_F(Rsa, ARsaDpxImagesComeAtMostEvery100MsAndTheTracesWithEveryFrame) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(4); // the clock stands still: ready at once
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(of_stream(probe.frames(), "persistence").size(), 1U);
  EXPECT_EQ(of_stream(probe.frames(), "spectrum").size(), 3U);

  clock.advance(100ms);
  probe.pause_after_frames(6);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(of_stream(probe.frames(), "persistence").size(), 2U);
}

TEST_F(Rsa, ARsaDpxKeepsRunningOnPauseStopsOnIdleAndCloseIsCancelled) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().running);
  EXPECT_TRUE(fake().dpx.enabled);
  fake().clear_calls();
  probe.pause_after_frames(probe.frames().size() + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_FALSE(contains(fake().calls(), "DPX_SetEnable(1)")) << "the run goes on";

  fake().clear_calls();
  probe.script([] { return StopReason::idle; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DPX_SetEnable(0)", "DEVICE_Stop"}));
  probe.script([] { return StopReason::close; });
  EXPECT_EQ(dev().acquire(probe).error().code, Code::cancelled);

  probe.pause_after_frames(probe.frames().size() + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DPX_SetEnable(0)", "DEVICE_Stop", "DEVICE_Disconnect"}));
}

TEST_F(Rsa, ARsaDpxWritesStopTheRunReconfigureAndCoerceIntoTheRanges) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  auto report = written({{Id{"sweep.span"}, Value{100e3}}, {Id{"rbw"}, Value{1e6}}});
  auto calls = mutating(fake().calls());
  EXPECT_EQ(calls.at(0), "DPX_SetEnable(0)");
  EXPECT_EQ(calls.at(1), "DEVICE_Stop");
  EXPECT_TRUE(contains(calls, "DPX_SetParameters(100000,312000,801,1,0,0,-100,0,1,0)"));
  EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::coerced);
  EXPECT_TRUE(report.schema_changed) << "the RBW range follows the span";
  EXPECT_EQ(report.settings_sequence, 3U);
  EXPECT_DOUBLE_EQ(parameter_of(dev().schema(), "rbw")->ranges.at(0).max, 312e3);

  report = written({{Id{"sweep.span"}, Value{100e6}},
                    {Id{"sweep.points"}, Value{std::int64_t{900}}},
                    {Id{"dpx.points_per_pixel"}, Value{std::int64_t{4}}},
                    {Id{"dpx.persistence"}, Value{100.0}},
                    {Id{"dpx.persistence.infinite"}, Value{true}},
                    {Id{"trace[2].mode"}, Value{std::string{"min_hold"}}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "sweep.span"), 40e6);
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(result_for(report, "sweep.points").value), 801);
  EXPECT_EQ(std::get<std::int64_t>(result_for(report, "dpx.points_per_pixel").value), 3);
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.persistence"), 60.0);
  EXPECT_TRUE(contains(fake().calls(), "DPX_SetSpectrumTraceType(1,4)"));
  EXPECT_EQ(fake().dpx.points_per_pixel, 3);
  EXPECT_TRUE(fake().dpx.infinite);

  // the written level wins, the other keeps 1 dB
  report = written({{Id{"dpx.level_top"}, Value{-120.0}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.level_bottom"), -121.0);
  report = written({{Id{"dpx.level_bottom"}, Value{-10.0}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.level_top"), -9.0);

  written({{Id{"sweep.center"}, Value{2e9}}, {Id{"sweep.span"}, Value{10e6}}});
  auto const before = probe.frames().size();
  probe.pause_after_frames(before + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_DOUBLE_EQ(std::get<Grid>(probe.frames().at(before).x.points).start, 2e9 - 5e6);

  report = written({{Id{"trace[1].mode"}, Value{std::string{"view"}}},
                    {Id{"dpx.spectrogram"}, Value{1.0}},
                    {Id{"dpx.persistence"}, Value{true}},
                    {Id{"dpx.points_per_pixel"}, Value{2.6}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
  }
}

TEST_F(Rsa, ARsaDpxSpectrogramIsAStreamWhileItIsOn) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  auto report = written({{Id{"dpx.spectrogram"}, Value{true}},
                         {Id{"dpx.spectrogram.line_time"}, Value{1e-6}},
                         {Id{"dpx.spectrogram.detector"}, Value{std::string{"average"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.spectrogram.line_time"), 0.001);
  EXPECT_EQ(fake().dpx.sogram_type, 0);
  EXPECT_EQ(stream_ids(dev().schema()), (std::vector<std::string>{"spectrum", "persistence", "spectrogram"}));
  report = written({{Id{"dpx.spectrogram"}, Value{false}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(stream_ids(dev().schema()), (std::vector<std::string>{"spectrum", "persistence"}));
}

TEST_F(Rsa, ARsaDpxConfigurationTheLibraryRefusesRejectsItsEntriesAndKeepsTheSettings) {
  open();
  fake().fail("DPX_Configure", v::errorParameter);
  Probe progress;
  auto const refused = dev().write({{"mode", Value{std::string{"dpx"}}}}, progress);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(std::get<std::string>(values({"mode"}).at(0).second), "analyzer") << "the mode stays";

  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().fail("DPX_SetParameters", v::errorParameter);
  auto const report = written({{Id{"sweep.span"}, Value{20e6}}, {Id{"dpx.persistence"}, Value{5.0}}});
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "dpx.persistence").outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 10e6);
}

TEST_F(Rsa, ARsaDpxBufferOfAnotherSizeIsADeviceErrorAndStillGivenBack) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().dpx_bitmap_width_off = 1;
  auto const acquired = dev().acquire(probe);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::device_error);
  EXPECT_EQ(fake().count_of("DPX_FinishFrameBuffer"), 1);
  EXPECT_TRUE(probe.frames().empty());
}

TEST_F(Rsa, ARsaDpxFlagsFollowTheFrameAndNoFrameForTenMinutesIsATimeout) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().dpx_status = v::AcqDataStatus_ADC_OVERRANGE | v::AcqDataStatus_ADC_DATA_LOST;
  probe.pause_after_frames(2);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  for(auto const &frame : probe.frames()) {
    EXPECT_TRUE(frame.overload) << frame.stream;
    EXPECT_TRUE(frame.gap) << frame.stream;
  }
  EXPECT_TRUE(std::get<bool>(values({"status.adc_overrange"}).at(0).second));

  fake().dpx_ready_after = 1000000;
  probe.script({});
  auto const timed_out = dev().acquire(probe);
  ASSERT_FALSE(timed_out.has_value());
  EXPECT_EQ(timed_out.error().code, Code::timeout);
}

} // namespace
