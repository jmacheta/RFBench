#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

std::size_t calls_on(char const *method, std::size_t channel) {
  return static_cast<std::size_t>(
      std::ranges::count_if(fake::fake().calls(), [&](fake::Call const &call) { return call.method == method && call.channel == channel; }));
}

// Both at once on the Lime only.
TEST_F(Soapy, ASoapyOffersTheReceiverChoiceItsDeviceHas) {
  struct Case {
    char const *driver = nullptr;
    bool pluto = false;
    std::size_t num_channels = 2;
    std::vector<std::string> expected;
  };
  for(auto const &[driver, pluto, num_channels, expected] :
      {Case{.driver = "lime", .expected = {"rx1", "rx2", "both"}}, Case{.driver = "lime", .num_channels = 1, .expected = {}},
       Case{.driver = "other", .expected = {"rx1", "rx2"}}, Case{.driver = "plutosdr", .pluto = true, .expected = {}}}) {
    fake::fake().reset();
    if(pluto) {
      fake::fake().set_pluto();
    } else {
      fake::fake().num_channels = num_channels;
    }
    open(driver);
    auto const schema = dev().schema(); // param points into it
    auto const *param = find_param(schema, "receiver");
    std::vector<std::string> choices;
    if(param != nullptr) {
      EXPECT_EQ(param->group, "input");
      for(auto const &choice : param->choices) {
        choices.push_back(choice.id);
      }
    }
    EXPECT_EQ(choices, expected) << driver << " " << num_channels;
  }
}

// The LibreSDR over ip:, whose second channels libiio reaches.
TEST_F(Soapy, APlutoWithTwoReceiversControlsEachOnItsOwn) {
  fake::fake().set_pluto();
  fake::fake().num_channels = 2;
  fake::fake().other_gain_elements = { "PGA" };
  fake::fake().other_antennas = { "A_BALANCED" };
  fake::fake().iio_present = true;
  auto &attrs = fake::fake().iio_attrs;
  for(std::string const channel : {"voltage0", "voltage1"}) {
    attrs["ad9361-phy." + channel + ".gain_control_mode"] = "manual";
    attrs["ad9361-phy." + channel + ".rssi"] = channel == "voltage0" ? "91.75 dB" : "126.00 dB";
  }
  open("plutosdr");
  EXPECT_EQ(find_param(dev().schema(), "receiver")->choices.size(), 3U);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_EQ(fake::fake().setup_calls().back().channels, (std::vector<std::size_t>{0, 1}));
  EXPECT_DOUBLE_EQ(real(values(), "rf.rssi"), 91.75);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].rf.rssi"), 126.0);
  auto const agc = written({{Id{"rx[2].agc.mode"}, Value{std::string{"fast_attack"}}}});
  EXPECT_EQ(agc.results[0].outcome, Outcome::applied) << agc.results[0].message;
  EXPECT_EQ(attrs["ad9361-phy.voltage1.gain_control_mode"], "fast_attack");
  EXPECT_EQ(attrs["ad9361-phy.voltage0.gain_control_mode"], "manual");
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "manual");
  // Both share the link.
  (void)written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{200e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 8e6);
}

TEST_F(Soapy, ASoapyNamesTheStreamChannelsByReceiverAndAntenna) {
  open("lime");
  auto const labels = [this](char const *stream_id) {
    auto const schema = dev().schema();
    return std::ranges::find(schema.streams, Id{stream_id}, &Stream::id)->channel_labels;
  };
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · LNAP"}));
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · LNAP", "RX2 · LNAW"}));
  EXPECT_EQ(labels("iq"), labels("trace"));
  auto const renamed = written({{Id{"antenna"}, Value{std::string{"bx"}}}});
  EXPECT_TRUE(renamed.schema_changed) << "the antenna write renamed a channel and did not say so";
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · BX", "RX2 · LNAW"}));
  // one receiver: nothing to tell apart
  fake::fake().reset();
  fake::fake().num_channels = 1;
  open("lime");
  EXPECT_TRUE(labels("trace").empty());
}

TEST_F(Soapy, ASoapyShowsTheSharedTraceSettingsOnTheSecondTrace) {
  open("lime");
  ASSERT_EQ(find_param(dev().schema(), "trace[2].mode"), nullptr);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  auto const schema = dev().schema();
  for(char const *id : {"trace[2].mode", "trace[2].detector", "trace[2].average_count"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values(), "trace[2].mode")), "max_hold");
}

TEST_F(Soapy, ASoapyMimoWriteSetsTheStreamUpOnBothChannels) {
  open("lime");
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  EXPECT_TRUE(report.schema_changed) << "the toggle changed the schema and did not say so";
  auto const setups = fake::fake().setup_calls();
  ASSERT_FALSE(setups.empty());
  EXPECT_EQ(setups.back().channels, (std::vector<std::size_t>{0, 1}));
  EXPECT_EQ(setups.back().format, "CF32");
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration());
  Schema const schema = dev().schema();
  auto const iq_stream = std::ranges::find_if(schema.streams, [](Stream const &stream) { return stream.id == "iq"; });
  ASSERT_NE(iq_stream, schema.streams.end());
  EXPECT_EQ(iq_stream->channels, (std::vector<Id>{Id{"rx[1]"}, Id{"rx[2]"}}));
  auto const trace = std::ranges::find_if(schema.streams, [](Stream const &stream) { return stream.id == "trace"; });
  ASSERT_NE(trace, schema.streams.end());
  EXPECT_EQ(trace->channels, (std::vector<Id>{Id{"trace[1]"}, Id{"trace[2]"}}));
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "both");
}

TEST_F(Soapy, ASoapyMimoFramesCarryBothChannelTones) {
  // In the 96–104 MHz window bin 414 is 99.93 MHz and bin 600 is 101.8 MHz.
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 600;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2); // one iq and one trace frame
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 2U);
  Frame const *iq_frame = nullptr;
  for(Frame const &frame : frames) {
    if(frame.stream == "iq") {
      iq_frame = &frame;
      break;
    }
  }
  ASSERT_NE(iq_frame, nullptr);
  ASSERT_EQ(iq_frame->channels.size(), 2U);
  EXPECT_EQ(iq_frame->channels[0].id, "rx[1]");
  EXPECT_EQ(iq_frame->channels[1].id, "rx[2]");
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&iq_frame->channels[0].data);
  auto const *samples2 = std::get_if<std::vector<std::complex<float>>>(&iq_frame->channels[1].data);
  ASSERT_NE(samples, nullptr);
  ASSERT_NE(samples2, nullptr);
  ASSERT_EQ(samples->size(), static_cast<std::size_t>(fft_size));
  ASSERT_EQ(samples2->size(), samples->size());
  // A·(cos, sin) at the block's bin
  constexpr double two_pi = 6.283185307179586;
  std::size_t const count = samples->size();
  for(std::size_t const index : std::views::iota(std::size_t{0}, count)) {
    double const phase = two_pi * 414.0 * static_cast<double>(index) / static_cast<double>(count);
    EXPECT_NEAR(samples->at(index).real(), std::cos(phase), 1e-4) << "rx[1] sample " << index;
    EXPECT_NEAR(samples->at(index).imag(), std::sin(phase), 1e-4) << "rx[1] sample " << index;
    double const phase2 = two_pi * 600.0 * static_cast<double>(index) / static_cast<double>(count);
    EXPECT_NEAR(samples2->at(index).real(), 0.5 * std::cos(phase2), 1e-4) << "rx[2] sample " << index;
    EXPECT_NEAR(samples2->at(index).imag(), 0.5 * std::sin(phase2), 1e-4) << "rx[2] sample " << index;
  }
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_EQ(magnitude2->size(), magnitude->size());
  // the fft-shift puts bin b at index (b + fft_size/2) mod fft_size; the crop starts at the first bin in the window
  std::size_t const peak0 = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  std::size_t const peak1 = static_cast<std::size_t>((600 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  ASSERT_LT(peak0, magnitude->size());
  ASSERT_LT(peak1, magnitude2->size());
  auto const peak = std::ranges::max_element(*magnitude);
  auto const peak2 = std::ranges::max_element(*magnitude2);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), peak0);
  EXPECT_NEAR(*peak, 0.0, 0.1); // a unit-amplitude tone with a rectangular window reads 0 dBFS
  EXPECT_EQ(static_cast<std::size_t>(peak2 - magnitude2->begin()), peak1);
  EXPECT_NEAR(*peak2, 20.0 * std::log10(0.5), 0.1); // the half-amplitude tone reads −6 dBFS
}

TEST_F(Soapy, ASoapyWritesEachReceiversControlsToItsOwnChannel) {
  open("lime");
  ASSERT_EQ(find_param(dev().schema(), "rx[2].gain"), nullptr);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const schema = dev().schema();
  for(std::string const base : {"gain", "gain.lna", "antenna", "rf.dc_offset_mode", "rf.dc_offset.re", "rf.iq_balance.im"}) {
    auto const *first = find_param(schema, base);
    auto const *second = find_param(schema, "rx[2]." + base);
    ASSERT_NE(first, nullptr) << base;
    ASSERT_NE(second, nullptr) << base;
    EXPECT_TRUE(first->label.starts_with("RX1 ")) << first->label;
    EXPECT_TRUE(second->label.starts_with("RX2 ")) << second->label;
    EXPECT_EQ(second->group, first->group) << base;
  }
  Values const changes{{Id{"rx[2].gain"}, Value{30.0}},
                       {Id{"rx[2].gain.lna"}, Value{10.0}},
                       {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}},
                       {Id{"rx[2].rf.dc_offset_mode"}, Value{true}},
                       {Id{"rx[2].rf.dc_offset.re"}, Value{0.3}},
                       {Id{"rx[2].rf.iq_balance.im"}, Value{-0.25}}};
  fake::fake().clear_calls(); // the stream's switch tuned both receivers' filters
  auto const report = written(changes);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  for(char const *method : {"set_gain", "set_gain_element", "set_antenna", "set_dc_offset_mode", "set_dc_offset", "set_iq_balance"}) {
    EXPECT_EQ(calls_on(method, 0), 0U) << method;
    EXPECT_EQ(calls_on(method, 1), 1U) << method;
  }
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 30.0);
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 20.0) << "the second receiver's gain moved the first";
  EXPECT_EQ(std::get<std::string>(*find(values(), "rx[2].antenna")), "lnaw");
  EXPECT_EQ(std::get<std::string>(*find(values(), "antenna")), "lnap");
  (void)written({{Id{"gain"}, Value{12.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 30.0) << "the first receiver's gain moved the second";
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(find_param(dev().schema(), "rx[2].gain"), nullptr);
}

TEST_F(Soapy, ASoapyMimoToggleRebuildsTheStream) {
  open("lime");
  acquire_until(2); // the first acquire set up and activated the stream
  ASSERT_EQ(fake::fake().setup_count, 1);
  auto const on_report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_TRUE(on_report.schema_changed);
  EXPECT_EQ(fake::fake().setup_count, 2) << "the toggle did not set the stream up again";
  EXPECT_EQ(fake::fake().activate_count, 2) << "the toggle did not re-activate the running stream";
  EXPECT_EQ(fake::fake().stream_channels, (std::vector<std::size_t>{0, 1}));
  acquire_until(4); // the frames after the toggle carry both channels
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 3U);
  EXPECT_EQ(frames.back().channels.size(), 2U);
  auto const off_report = written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_TRUE(off_report.schema_changed);
  EXPECT_EQ(fake::fake().setup_count, 3);
  EXPECT_EQ(fake::fake().activate_count, 3);
  EXPECT_EQ(fake::fake().stream_channels, (std::vector<std::size_t>{0}));
  acquire_until(6);
  EXPECT_EQ(probe.frames().back().channels.size(), 1U);
}

TEST_F(Soapy, ASoapyAFailedStreamRebuildKeepsThePreviousChannelSet) {
  open("lime");
  for(auto const &wanted : {std::string{"both"}, std::string{"rx2"}}) {
    Id const id{"receiver"};
    Value const value{wanted};
    fake::fake().fail_setups = 1;
    auto const report = write({{id, value}});
    ASSERT_FALSE(report.has_value()) << id;
    EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx1") << wanted;
    EXPECT_EQ(fake::fake().setup_calls().back().channels, std::vector<std::size_t>{0}) << id;
    Probe probe;
    probe.pause_after_frames(1);
    ASSERT_TRUE(dev().acquire(probe).has_value());
    EXPECT_EQ(probe.frames().front().channels.size(), 1U) << id;
  }
}

TEST_F(Soapy, ASoapyAFailedRebuildAndRestoreRecoverAtTheNextAcquire) {
  open("lime");
  fake::fake().fail_setups = 2;
  auto const report = write({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_FALSE(report.has_value());
  EXPECT_NE(report.error().message.find("restoring"), std::string::npos) << report.error().message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx1");
  Probe probe;
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake::fake().setup_calls().back().channels, std::vector<std::size_t>{0});
  EXPECT_EQ(probe.frames().front().channels.size(), 1U);
}

TEST_F(Soapy, ASoapyMimoConvertsBothChannelsOfACs16Stream) {
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  Device &device = **opened;
  ASSERT_TRUE(device.write({{Id{"receiver"}, Value{std::string{"both"}}}}, probe).has_value());
  fake::fake().full_scale = 2048;
  Probe continuous;
  continuous.pause_after_frames(1);
  ASSERT_TRUE(device.acquire(continuous).has_value());
  auto const frame = continuous.frames().front();
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_NEAR(std::abs(std::get<std::vector<std::complex<float>>>(frame.channels[0].data)[1]), 1.0F, 0.01F);
  EXPECT_NEAR(std::abs(std::get<std::vector<std::complex<float>>>(frame.channels[1].data)[1]), 0.5F, 0.01F);
  ASSERT_TRUE(device.write({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{200e6}}}, probe).has_value());
  // inside every step's sub-window: the tone at the LO is cropped out
  auto const size = device.read(std::vector<Id>{"trace.fft_size"}, probe);
  ASSERT_TRUE(size.has_value());
  fake::fake().tone_bin = std::get<std::int64_t>(size->front().second) / 4;
  fake::fake().second_tone_bin = fake::fake().tone_bin;
  Probe wide;
  wide.pause_after_trace_frames(1);
  ASSERT_TRUE(device.acquire(wide).has_value());
  auto const trace = wide.frames().back();
  ASSERT_EQ(trace.channels.size(), 2U);
  EXPECT_GT(std::ranges::max(std::get<std::vector<float>>(trace.channels[0].data)), -1.0F);
  EXPECT_NEAR(std::ranges::max(std::get<std::vector<float>>(trace.channels[1].data)), -6.0F, 0.5F);
}

TEST_F(Soapy, ASoapyARefusedOversamplingRatioLeavesThePreviousOneSet) {
  open();
  (void)written({{Id{"rf.oversampling"}, Value{std::int64_t{8}}}});
  fake::fake().refused_setting = "32";
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{32}}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(fake::fake().device_settings["OVERSAMPLING"], "8");
}

TEST_F(Soapy, ASoapyMimoSteppedSweepDeliversBothChannels) {
  fake::fake().tone_bin = 1000;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 1400;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  double const step_hz = (0.8 * 30.72e6 / 2) - 6e6; // the link carries two channels at half the highest rate
  double const span = 4.5 * step_hz;
  double const start = 200e6;
  (void)written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  // One bin per point.
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  acquire_until(1); // one stitched frame
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const back = values();
  double const rate = real(back, "rf.sample_rate");
  EXPECT_DOUBLE_EQ(rate, 30.72e6);
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  // the per-step crop summed over the 5 steps
  std::size_t const expected = expected_stepped_points(start, span, 5, rate, fft_size, 6e6);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  EXPECT_EQ(magnitude->size(), expected);
  EXPECT_EQ(magnitude2->size(), expected);
  double const sub_width = span / 5.0;
  double const sub_start_2 = start + (2.0 * sub_width);
  auto const [k_first, k_last] = crop_bins(sub_start_2 - 6e6, rate, fft_size, sub_start_2, sub_start_2 + sub_width);
  auto const per_step = static_cast<std::size_t>(k_last - k_first + 1);
  auto const post0 = static_cast<std::size_t>((1000 + fft_size / 2) % fft_size);
  auto const post1 = static_cast<std::size_t>((1400 + fft_size / 2) % fft_size);
  std::size_t const index0 = (2 * per_step) + (post0 - static_cast<std::size_t>(k_first));
  std::size_t const index1 = (2 * per_step) + (post1 - static_cast<std::size_t>(k_first));
  ASSERT_LT(index0, magnitude->size());
  ASSERT_LT(index1, magnitude2->size());
  EXPECT_NEAR((*magnitude)[index0], 0.0, 0.1);
  EXPECT_NEAR((*magnitude2)[index1], 20.0 * std::log10(0.5), 0.1);
}

TEST_F(Soapy, ASoapyMimoZeroSpanFrameCarriesBothChannels) {
  open("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}},
                 {Id{"sweep.center"}, Value{100e6}},
                 {Id{"sweep.span"}, Value{0.0}},
                 {Id{"sweep_time"}, Value{0.1}}});
  auto const back = values();
  // amplitude 1.0 reads 0 dBFS, 0.5 reads −6 dBFS
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  fake::fake().second_tone_bin = fake::fake().tone_bin;
  fake::fake().second_tone_amplitude = 0.5;
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), magnitude2->size());
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.1);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  EXPECT_NEAR(*std::ranges::max_element(*magnitude), 0.0, 0.1);
  EXPECT_NEAR(*std::ranges::max_element(*magnitude2), 20.0 * std::log10(0.5), 0.1);
}

TEST_F(Soapy, ASoapyMimoHoldsEachChannelSeparately) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 600;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}},
                 {Id{"trace[1].mode"}, Value{std::string{"max_hold"}}},
                 {Id{"sweep.start"}, Value{96e6}},
                 {Id{"sweep.stop"}, Value{104e6}}});
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  ASSERT_EQ(magnitude2->size(), magnitude->size());
  std::size_t const peak0 = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  std::size_t const peak1 = static_cast<std::size_t>((600 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  ASSERT_LT(peak0, magnitude->size());
  ASSERT_LT(peak1, magnitude2->size());
  EXPECT_NEAR((*magnitude)[peak0], 0.0, 0.1);                     // the first channel holds its tone
  EXPECT_NEAR((*magnitude2)[peak1], 20.0 * std::log10(0.5), 0.1); // the second holds its own
  EXPECT_LT((*magnitude2)[peak0], -20.0) << "the second channel's frame holds the first channel's peak";
  EXPECT_LT((*magnitude)[peak1], -20.0) << "the first channel's frame holds the second channel's peak";
}

TEST_F(Soapy, ASoapyMimoCalibrateRxWritesBothChannels) {
  open("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const run = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  ASSERT_EQ(fake::fake().setting_writes.size(), 2U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "CALIBRATE_RX");
  EXPECT_EQ(fake::fake().setting_writes[1].first, "CALIBRATE_RX");
  EXPECT_EQ(calls_on("write_setting", 0), 1U);
  EXPECT_EQ(calls_on("write_setting", 1), 1U);
}

} // namespace
