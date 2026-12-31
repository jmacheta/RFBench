#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/device/helpers.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

TEST_F(Generator, ASoapyOpensWithTheOutputOffAndSettingsWriteNothingWhileItIsOff) {
  open_pluto();
  auto const schema = dev().schema();
  ASSERT_NE(find_param(schema, "generator.output"), nullptr);
  EXPECT_EQ(find_param(schema, "generator.output")->tag, "generator.output");
  EXPECT_EQ(find_param(schema, "generator.frequency")->tag, "generator.frequency");
  EXPECT_EQ(find_param(schema, "generator.level"), nullptr);
  EXPECT_EQ(find_param(schema, "generator.antenna"), nullptr) << "one antenna is no choice";
  auto const before = values();
  EXPECT_FALSE(output_is_on());
  EXPECT_DOUBLE_EQ(real(before, "generator.gain.pga"), 0.0) << "the lowest gain, not the device's leftover";
  auto const report = written({{Id{"generator.frequency"}, Value{433e6}},
                               {Id{"generator.gain.pga"}, Value{40.0}},
                               {Id{"generator.waveform"}, Value{std::string{"am"}}},
                               {Id{"generator.bandwidth"}, Value{2e6}},
                               {Id{"generator.output"}, Value{false}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << " " << result.message;
  }
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.pga"), 40.0);
  acquire_until(2);
  device.reset();
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

// A killed process leaves the Pluto's TX LO and gain as they were; a LimeSDR is never written at open.
TEST_F(Generator, ASoapyOpenBringsAPlutoRadioBackToFdd) {
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.ensm_mode"] = "alert";
  open("plutosdr");
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.ensm_mode"], "fdd");
  ASSERT_EQ(host.warnings.size(), 1U);
  EXPECT_NE(host.warnings.front().find("alert"), std::string::npos) << host.warnings.front();
}

TEST_F(Generator, ASoapyAPlutoReceiverThatRepeatsOneValueIsReportedUntilItDeliversAgain) {
  open_pluto();
  auto const fault = [this] { return std::get<std::string>(*find(values({Id{"status.receiver_fault"}}), "status.receiver_fault")); };
  fake::fake().tone_bin = 8; // the default tone stands at DC: one repeated value
  acquire_until(probe.frames().size() + 2000);
  EXPECT_EQ(fault(), "");
  fake::fake().tone_amplitude = 0;
  acquire_until(probe.frames().size() + 2000);
  EXPECT_NE(fault().find("constant data"), std::string::npos) << fault();
  EXPECT_EQ(host.warnings.size(), 1U);
  auto const reports = probe.changed_reports();
  EXPECT_TRUE(std::ranges::any_of(reports, [](Values const &report) { return find(report, "status.receiver_fault") != nullptr; }));
  fake::fake().tone_amplitude = 1;
  acquire_until(probe.frames().size() + 20);
  EXPECT_EQ(fault(), "");
}

TEST_F(Generator, ASoapyOpenSwitchesAPlutoTransmitterOffAndLeavesALimeAlone) {
  fake::fake().set_pluto(); // the script holds a leftover gain of 79 dB
  open("plutosdr");
  EXPECT_EQ(fake::fake().tx_writes(), (std::vector<std::string>{"set_gain_element", "setup_stream", "close_stream"}));
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("PGA"), 0.0);
  device.reset();
  fake::fake().reset();
  fake::fake().tx_channels = 1;
  open("lime");
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

// Below 25/48 MS/s the module hands a factor 8 to the FPGA, which the LibreSDR does not apply.
TEST_F(Generator, ASoapyNeverRunsAPlutoBelowTheRateItsFpgaWouldHaveToDivide) {
  open_pluto();
  written({{Id{"sweep.span"}, Value{0.0}}, {Id{"rbw"}, Value{1e3}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_GE(fake::fake().sample_rate, 521000);
}

TEST_F(Generator, ASoapyWithoutATransmitChannelHasNoGenerator) {
  fake::fake().tx_channels = 0;
  open();
  EXPECT_EQ(find_param(dev().schema(), "generator.output"), nullptr);
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

TEST_F(Generator, ASoapySwitchesOnWithTheGainSetBeforeTheStreamAndTheReceiversRate) {
  open_pluto();
  auto const report = written({{Id{"generator.output"}, Value{true}}, // applied last, whatever its place
                               {Id{"generator.frequency"}, Value{433e6}},
                               {Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  auto const writes = fake::fake().tx_writes();
  auto const gain_at = std::ranges::find(writes, std::string{"set_gain_element"});
  auto const setup_at = std::ranges::find(writes, std::string{"setup_stream"});
  ASSERT_NE(gain_at, writes.end());
  ASSERT_NE(setup_at, writes.end());
  EXPECT_LT(gain_at, setup_at);
  EXPECT_EQ(std::ranges::count(writes, std::string{"set_gain_element"}), 1);
  EXPECT_TRUE(fake::fake().tx_stream_active);
  EXPECT_DOUBLE_EQ(tx_gain(), 40.0);
  EXPECT_DOUBLE_EQ(fake::fake().tx_frequency, 433e6 - 100e3);
  EXPECT_DOUBLE_EQ(fake::fake().tx_sample_rate, fake::fake().sample_rate);
  EXPECT_EQ(fake::fake().tx_setup_kwargs.at("skipCal"), "true");
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapySwitchesOffWithTheGainLowestAndTheStreamClosed) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  expect_off_on_the_device();
  EXPECT_FALSE(output_is_on());
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.pga"), 40.0) << "the setting stays for the next time";
  auto const writes = fake::fake().tx_writes().size();
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  device.reset();
  EXPECT_EQ(fake::fake().tx_writes().size(), writes) << "an output that is off takes no second off";
}

TEST_F(Generator, ASoapyCloseSwitchesTheOutputOff) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  device.reset();
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyAFailedSwitchOnLeavesTheOutputOff) {
  for(char const *failing : {"set_sample_rate", "set_frequency", "set_bandwidth", "set_gain_element", "setup_stream", "activate_stream"}) {
    SCOPED_TRACE(failing);
    device.reset();
    fake::fake().reset();
    open_pluto();
    (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
    fake::fake().tx_fail(failing);
    auto const result = output(true);
    EXPECT_EQ(result.outcome, Outcome::rejected);
    EXPECT_NE(result.message.find("refused"), std::string::npos) << result.message;
    EXPECT_FALSE(fake::fake().tx_stream_open);
    // A gain that cannot be written fails the off too.
    EXPECT_EQ(output_is_on(), std::string{failing} == "set_gain_element");
    if(std::string{failing} != "set_gain_element") {
      EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
    }
  }
}

TEST_F(Generator, ASoapyDoesNotSwitchOnWhenTheGainReadsBackHigher) {
  open_pluto();
  fake::fake().tx_gain_surplus = 20;
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
}

TEST_F(Generator, ASoapyAFailedStreamStopStillMutesAndClosesAndTheNextOffRetries) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("deactivate_stream");
  EXPECT_EQ(output(false).outcome, Outcome::rejected);
  EXPECT_FALSE(fake::fake().tx_stream_open);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
  EXPECT_TRUE(output_is_on()) << "an off that fails is not off";
  fake::fake().tx_fail("");
  auto const gains = std::ranges::count(fake::fake().tx_writes(), std::string{"set_gain_element"});
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"set_gain_element"}), gains + 1);
}

TEST_F(Generator, ASoapyAFailedOffKeepsTheOutputOnUntilAnOffSucceeds) {
  std::string const why = "switching off failed: set_gain_element refused; the output may still be on";
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("set_gain_element");
  auto const failed = output(false);
  EXPECT_EQ(failed.outcome, Outcome::rejected);
  EXPECT_EQ(failed.message, why);
  EXPECT_TRUE(output_is_on());
  EXPECT_EQ(std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")), why);
  for(auto const &[id, value] : {std::pair{Id{"generator.output"}, Value{true}}, std::pair{Id{"generator.frequency"}, Value{433e6}},
                                 std::pair{Id{"generator.gain.pga"}, Value{10.0}}}) {
    auto const refused = written({{id, value}}).results.front();
    EXPECT_EQ(refused.outcome, Outcome::rejected) << id;
    EXPECT_EQ(refused.message, why) << id;
  }
  EXPECT_EQ(output(false).outcome, Outcome::rejected) << "asked again";
  EXPECT_DOUBLE_EQ(tx_gain(), 40.0);
  fake::fake().tx_fail("");
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
  EXPECT_FALSE(output_is_on());
  EXPECT_TRUE(std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")).empty());
  EXPECT_EQ(output(true).outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyTheTransmitThreadSaysThatItsOffFailedAndTheCloseTriesAgain) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("set_gain_element");
  {
    std::scoped_lock const lock{fake::fake().mutex};
    fake::fake().tx_write_result = -2;
  }
  auto const fault = [this] { return std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")); };
  ASSERT_TRUE(wait_for([&] { return !fault().empty(); }));
  EXPECT_EQ(fault(), "switching off failed: set_gain_element refused; the output may still be on");
  EXPECT_TRUE(output_is_on());
  acquire_until(probe.frames().size() + 2);
  bool reported = false;
  for(auto const &changed : probe.changed_reports()) {
    reported = reported || find(changed, "generator.fault") != nullptr;
  }
  EXPECT_TRUE(reported) << "the output stays on, the fault alone is news";
  fake::fake().tx_fail("");
  device.reset();
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyRefusesAnLoThatReadsBackElsewhere) {
  open_pluto();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  fake::fake().tx_drop_frequency = true;
  auto const refused = output(true);
  EXPECT_EQ(refused.outcome, Outcome::rejected);
  EXPECT_NE(refused.message.find("TX LO reads"), std::string::npos) << refused.message;
  EXPECT_FALSE(output_is_on());
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
}

TEST_F(Generator, ASoapyADeadTransmitStreamSwitchesTheOutputOffByItself) {
  for(long const code : {-2L, -1L}) { // a stream error at once, a stream that takes nothing after its time limit
    SCOPED_TRACE(code);
    device.reset();
    fake::fake().reset();
    probe.clear_stop();
    open_pluto();
    (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
    ASSERT_EQ(output(true).outcome, Outcome::applied);
    {
      std::scoped_lock const lock{fake::fake().mutex};
      fake::fake().tx_write_result = code;
    }
    // The output reads off once the thread is done with the device; only then is the fake looked at.
    ASSERT_TRUE(wait_for([this] { return !output_is_on(); })) << "no call was made, the thread alone switches off";
    expect_off_on_the_device();
    acquire_until(probe.frames().size() + 2);
    EXPECT_FALSE(output_is_on());
    bool reported = false;
    for(auto const &changed : probe.changed_reports()) {
      reported = reported || find(changed, "generator.output") != nullptr;
    }
    EXPECT_TRUE(reported);
    auto const back = values({Id{"generator.fault"}});
    EXPECT_FALSE(std::get<std::string>(*find(back, "generator.fault")).empty());
  }
}

TEST_F(Generator, ASoapyALostReceiverSwitchesTheOutputOff) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().read_error = -2;
  EXPECT_FALSE(dev().acquire(probe).has_value());
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyAFailedWriteSwitchesTheOutputOff) {
  open("lime");
  (void)written({{Id{"generator.gain.pad"}, Value{10.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().fail_setups = 2; // the rebuild and the restore
  EXPECT_FALSE(write({{Id{"receiver"}, Value{std::string{"both"}}}}).has_value());
  EXPECT_FALSE(fake::fake().tx_stream_open);
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("PAD"), 0.0);
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("IAMP"), -12.0);
}

TEST_F(Generator, ASoapyKeepsTheCwAtItsFrequencyAcrossAReceiveRateChange) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{700e3}}, {Id{"rbw"}, Value{1e3}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const first_rate = fake::fake().tx_sample_rate;
  auto [low, high] = frequencies(next_samples(8192), first_rate);
  EXPECT_NEAR(low, 100e3, 2e3);
  EXPECT_NEAR(high, 100e3, 2e3);
  (void)written({{Id{"sweep.span"}, Value{200e3}}});
  double const rate = fake::fake().tx_sample_rate;
  EXPECT_LT(rate, first_rate / 2);
  EXPECT_DOUBLE_EQ(rate, fake::fake().sample_rate);
  std::tie(low, high) = frequencies(next_samples(8192), rate);
  EXPECT_NEAR(low, 100e3, 1e3);
  EXPECT_NEAR(high, 100e3, 1e3);
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapyRefusesARateThatCannotHoldTheWaveform) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{500e3}}, {Id{"rbw"}, Value{1e3}}, {Id{"generator.offset"}, Value{0.9e6}}});
  auto const refused = output(true);
  EXPECT_EQ(refused.outcome, Outcome::rejected) << "the rate of a 500 kHz window holds no 900 kHz offset";
  EXPECT_NE(refused.message.find("sample rate"), std::string::npos) << refused.message;
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);

  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const rate = fake::fake().sample_rate;
  auto const report = written({{Id{"rf.sample_rate"}, Value{1e6}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_NE(report.results.front().message.find("output is on"), std::string::npos) << report.results.front().message;
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, rate);
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.sample_rate.auto"))) << "a refused write leaves the auto on";
  EXPECT_TRUE(output_is_on());
  auto const offset = written({{Id{"generator.offset"}, Value{10e6}}});
  EXPECT_EQ(offset.results.front().outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(real(values(), "generator.offset"), 0.9e6);
}

TEST_F(Generator, ASoapyWaveformsHaveTheirSidebandsAndLevel) {
  open_pluto();
  (void)written({{Id{"generator.digital_level"}, Value{-6.0206}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const rate = fake::fake().tx_sample_rate;
  std::size_t const count = 65536;
  EXPECT_NEAR(amplitude_at(next_samples(count), 100e3, rate), 0.5, 0.01);

  (void)written(
      {{Id{"generator.waveform"}, Value{std::string{"am"}}}, {Id{"generator.mod_rate"}, Value{20e3}}, {Id{"generator.depth"}, Value{50.0}}});
  auto samples = next_samples(count);
  double const carrier = 0.5 / 1.5; // the level is the envelope's peak
  EXPECT_NEAR(amplitude_at(samples, 100e3, rate), carrier, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 120e3, rate), carrier / 4, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 80e3, rate), carrier / 4, 0.01);
  EXPECT_NEAR(std::abs(*std::ranges::max_element(samples, {}, [](auto sample) { return std::abs(sample); })), 0.5, 0.01);

  (void)written({{Id{"generator.waveform"}, Value{std::string{"fm"}}}, {Id{"generator.deviation"}, Value{40e3}}});
  auto const [low, high] = frequencies(next_samples(count), rate);
  EXPECT_NEAR(low, 60e3, 3e3);
  EXPECT_NEAR(high, 140e3, 3e3);

  (void)written({{Id{"generator.waveform"}, Value{std::string{"two_tone"}}}, {Id{"generator.spacing"}, Value{60e3}}});
  samples = next_samples(count);
  EXPECT_NEAR(amplitude_at(samples, 70e3, rate), 0.25, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 130e3, rate), 0.25, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 100e3, rate), 0.0, 0.01);
}

TEST_F(Generator, ASoapyChangesTheOutputWhileItIsOn) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"generator.frequency"}, Value{915e6}}, {Id{"generator.gain.pga"}, Value{45.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << " " << result.message;
  }
  EXPECT_DOUBLE_EQ(fake::fake().tx_frequency, 915e6 - 100e3);
  EXPECT_DOUBLE_EQ(tx_gain(), 45.0);
  EXPECT_FALSE(next_samples(100).empty()) << "the transmitter goes on writing";
  EXPECT_EQ(written({{Id{"generator.gain.pga"}, Value{200.0}}}).results.front().outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(tx_gain(), 89.0);
  fake::fake().tx_fail("set_frequency");
  EXPECT_EQ(written({{Id{"generator.frequency"}, Value{433e6}}}).results.front().outcome, Outcome::rejected);
  EXPECT_FALSE(output_is_on()) << "a setting the device refuses switches the output off";
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyCountsUnderrunsAndReportsThem) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)next_samples(100);
  {
    std::scoped_lock const lock{fake::fake().mutex};
    fake::fake().tx_stall_once = 100ms;
  }
  ASSERT_TRUE(wait_for([this] {
    auto const back = values({Id{"generator.underruns"}});
    return std::get<std::int64_t>(*find(back, "generator.underruns")) > 0;
  }));
  acquire_until(2);
  bool reported = false;
  for(auto const &changed : probe.changed_reports()) {
    reported = reported || find(changed, "generator.underruns") != nullptr;
  }
  EXPECT_TRUE(reported);
  EXPECT_TRUE(output_is_on()) << "an underrun is counted, not a fault";
}

TEST_F(Generator, ASoapyRefusesTheRxCalibrationWhileTheOutputIsOn) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const result = dev().run("calibrate_rx", {}, probe);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::busy);
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::applied);
  EXPECT_FALSE(next_samples(100).empty());
}

TEST_F(Generator, ASoapyWritesTheLimeReceiversLoAgainAfterTheTransmitters) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const receiver_lo = fake::fake().frequency;
  auto const writes = fake::fake().frequency_writes.size();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  ASSERT_GT(fake::fake().frequency_writes.size(), writes) << "the receiver keeps the stale LO";
  EXPECT_DOUBLE_EQ(fake::fake().frequency_writes.back(), receiver_lo);
}

TEST_F(Generator, ASoapyLeavesThePlutoReceiversLoAloneWhenTheTransmitterMoves) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const writes = fake::fake().frequency_writes.size();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  EXPECT_EQ(fake::fake().frequency_writes.size(), writes);
}

TEST_F(Generator, ASoapyNeverSetsUpTheLimeTransmitStreamWhileTheReceiverRuns) {
  open("lime");
  acquire_until(1);
  ASSERT_TRUE(fake::fake().rx_active);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_EQ(fake::fake().tx_setups_while_receiving, 0);
  EXPECT_TRUE(fake::fake().rx_active) << "the receiver runs again";
}

// SoapyLMS7 mixes the channels of a receiver set up under a running transmitter until a rate write restarts the streams.
TEST_F(Generator, ASoapyWritesTheRateAfterRebuildingTheReceiverUnderTheOutput) {
  open("lime");
  acquire_until(1);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().clear_calls();
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  auto const calls = fake::fake().calls();
  auto const activated = std::ranges::find(calls, std::string{"activate_stream"}, &fake::Call::method);
  ASSERT_NE(activated, calls.end());
  EXPECT_NE(std::ranges::find(activated, calls.end(), std::string{"set_sample_rate"}, &fake::Call::method), calls.end());
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapyKeepsTheLimeReceiversRateAfterAnOversamplingWrite) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  auto const calls = fake::fake().calls();
  auto const setting = std::ranges::find(calls, std::string{"write_device_setting"}, &fake::Call::method);
  ASSERT_NE(setting, calls.end());
  EXPECT_NE(std::ranges::find_if(setting, calls.end(),
                                 [](fake::Call const &call) { return call.method == "set_sample_rate" && call.direction == soapysdr_rx; }),
            calls.end());
}

TEST_F(Generator, ASoapyTheOffsetAndTheCarrierStayInTheirRanges) {
  open_pluto();
  auto const wide = written({{Id{"generator.offset"}, Value{-1e18}}});
  EXPECT_EQ(wide.results.front().outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "generator.offset"), -10e6);
  (void)written({{Id{"generator.frequency"}, Value{0.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "generator.frequency"), 70e6);
}

TEST_F(Generator, ASoapyAnotherReceiverAndAnUnfitRateInOneWriteAreAnswered) {
  open("lime");
  (void)written({{Id{"generator.offset"}, Value{4e6}}, {Id{"rf.sample_rate"}, Value{20e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"rf.sample_rate"}, Value{5e6}}, {Id{"receiver"}, Value{std::string{"rx2"}}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyBothReceiversAreRefusedWhileTheWaveformNeedsMoreThanTheirRate) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{100e6}},
                 {Id{"generator.waveform"}, Value{"fm"}},
                 {Id{"generator.offset"}, Value{10e6}},
                 {Id{"generator.deviation"}, Value{5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_NE(std::get<std::string>(*find(values(), "receiver")), "both");
  EXPECT_TRUE(std::get<bool>(*find(values(), "generator.output")));
}

TEST_F(Generator, ASoapyDoesNotSwitchOnTheOutputWhoseTrackingWasRefused) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{0.0}}});
  fake::fake().clear_calls();
  auto const report = written({{Id{"generator.tracking"}, Value{true}}, {Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected);
  EXPECT_FALSE(output_is_on());
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
}

TEST_F(Generator, ASoapySwitchesOffBeforeTheRestOfTheWriteMovesTheCarrier) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"generator.frequency"}, Value{900e6}}, {Id{"generator.output"}, Value{false}}});
  auto const writes = fake::fake().tx_writes();
  EXPECT_LT(std::ranges::find(writes, std::string{"close_stream"}), std::ranges::find(writes, std::string{"set_frequency"}));
  EXPECT_FALSE(output_is_on());
}

TEST_F(Generator, ASoapySwitchesOffBeforeTheReceiverThatTheOutputWouldRefuse) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{100e6}},
                 {Id{"generator.waveform"}, Value{"fm"}},
                 {Id{"generator.offset"}, Value{10e6}},
                 {Id{"generator.deviation"}, Value{5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"generator.output"}, Value{false}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(report.results[1].outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyAnFftWindowWhoseRateTheWaveformDoesNotFitIsRefused) {
  open("lime");
  (void)written({{Id{"trace.window"}, Value{"rectangle"}}, {Id{"sweep.span"}, Value{1e3}}, {Id{"rbw"}, Value{60e3}}});
  double const one = real(values(), "rf.sample_rate");
  (void)written({{Id{"trace.window"}, Value{"blackman_harris"}}});
  double const other = real(values(), "rf.sample_rate");
  ASSERT_GT(one, other);
  (void)written({{Id{"trace.window"}, Value{"rectangle"}}, {Id{"generator.offset"}, Value{0.2 * (one + other)}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"trace.window"}, Value{"blackman_harris"}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_EQ(std::get<std::string>(*find(values(), "trace.window")), "rectangle");
  probe.pause_after_frames(1);
  EXPECT_TRUE(dev().acquire(probe).has_value());
}

TEST_F(Generator, ASoapyALowFixedRateNarrowsATrackingSweepToABoundedNumberOfSteps) {
  open("unlisted"); // no rate floor of a driver
  (void)written({{Id{"generator.tracking"}, Value{true}}, {Id{"sweep.center"}, Value{1.9e9}}, {Id{"sweep.span"}, Value{3e9}}});
  (void)written({{Id{"rbw"}, Value{1e3}}, {Id{"rf.sample_rate"}, Value{400e3}}});
  EXPECT_LE(real(values(), "sweep.span"), 10'000 * 0.4 * real(values(), "rf.sample_rate"));
  EXPECT_LT(real(values(), "sweep.span"), 200e6);
}

TEST_F(Generator, ASoapyTakesAPadGainTheLimeRoundsUpByLessThanAStep) {
  open("lime");
  fake::fake().tx_gain_surplus = 1.5;
  (void)written({{Id{"generator.gain.pad"}, Value{4.5}}});
  EXPECT_EQ(output(true).outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyShowsNoLimeRxBandwidthUntilOneWasSet) {
  fake::fake().bandwidth = -1;
  open("lime");
  auto const back = values();
  auto const *value = find(back, "rf.bandwidth");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->index(), 0U) << "-1 Hz is not a bandwidth";
}

TEST_F(Generator, ASoapyShowsNoLimeTxBandwidthUntilOneWasSet) {
  fake::fake().tx_bandwidth = -1;
  open("lime");
  auto const back = values({Id{"generator.bandwidth"}});
  auto const *value = find(back, "generator.bandwidth");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->index(), 0U) << "-1 Hz is not a bandwidth";
}

TEST_F(Generator, ASoapySwitchesOnWhenTheLimeIampCannotGoAsLowAsAsked) {
  fake::fake().tx_gain_floor["IAMP"] = -6.02;
  open("lime");
  (void)written({{Id{"generator.gain.iamp"}, Value{-12.0}}});
  auto const result = output(true);
  EXPECT_EQ(result.outcome, Outcome::applied) << result.message;
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.iamp"), -6.02);
}

TEST_F(Generator, ASoapyRefusesAnIampFarAboveANegativeGain) {
  fake::fake().tx_gain_floor["IAMP"] = 0;
  open("lime");
  (void)written({{Id{"generator.gain.iamp"}, Value{-12.0}}});
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
}

TEST_F(Generator, ASoapyReportsTheRateTheOutputLeaves) {
  open_pluto();
  auto const report = written({{Id{"rf.sample_rate.auto"}, Value{false}}, {Id{"rf.sample_rate"}, Value{8e6}}, {Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(report.results.at(2).outcome, Outcome::applied) << report.results.at(2).message;
  EXPECT_EQ(report.results.at(1).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(as_number(report.results.at(1).value).value_or(0), real(values(), "rf.sample_rate"));
}

// LimeSuite reaches a frequency below 30 MHz only with a sample rate near 2 MS/s or higher.
TEST_F(Soapy, ALimeHoldsARateThatTunesBelow30MHz) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{100e3}}}));
  EXPECT_LT(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{7e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"rf.sample_rate"}, Value{1e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{100e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
}

TEST_F(Generator, ALimeOutputBringsTheRateThatTunesBelow30MHz) {
  open("lime");
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{100e3}}});
  EXPECT_LT(fake::fake().sample_rate, 2e6);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  EXPECT_DOUBLE_EQ(fake::fake().tx_sample_rate, 2e6);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_LT(fake::fake().sample_rate, 2e6);
}

} // namespace
