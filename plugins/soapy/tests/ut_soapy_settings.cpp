#include <algorithm>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <map>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/device/helpers.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

TEST_F(Soapy, ASoapyReadsBackEverySetting) {
  open();
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx2"}}},
                               {Id{"sweep.center"}, Value{200e6}},
                               {Id{"sweep.span"}, Value{4e6}},
                               {Id{"sweep.start"}, Value{197e6}},
                               {Id{"sweep.stop"}, Value{203e6}},
                               {Id{"rbw"}, Value{20e3}},
                               {Id{"gain"}, Value{30.0}},
                               {Id{"gain.lna"}, Value{25.0}},
                               {Id{"antenna"}, Value{std::string{"lnaw"}}},
                               {Id{"ref_level"}, Value{-20.0}},
                               {Id{"display.range"}, Value{60.0}},
                               {Id{"trace.window"}, Value{std::string{"hann"}}}});
  for(auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "sweep.center"), 200e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.span"), 6e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.start"), 197e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.stop"), 203e6);
  EXPECT_DOUBLE_EQ(real(back, "gain"), 30.0);
  EXPECT_DOUBLE_EQ(real(back, "gain.lna"), 25.0);
  EXPECT_EQ(std::get<std::string>(*find(back, "antenna")), "lnaw");
  EXPECT_EQ(std::get<std::string>(*find(back, "receiver")), "rx2");
  EXPECT_DOUBLE_EQ(real(back, "ref_level"), -20.0);
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 60.0);
  EXPECT_EQ(std::get<std::string>(*find(back, "trace.window")), "hann");
  // ENBW × rate / FFT size
  double const resolved = 1.5 * real(back, "rf.sample_rate") / static_cast<double>(std::get<std::int64_t>(*find(back, "trace.fft_size")));
  EXPECT_DOUBLE_EQ(real(back, "rbw"), resolved);
  EXPECT_LT(real(back, "rf.frequency"), 197e6);
  EXPECT_GT(real(back, "rf.sample_rate"), 0.0);
  EXPECT_GT(real(back, "rf.bandwidth"), 0.0);
}

TEST_F(Soapy, ASoapyARefusedDerivationLeavesTheAutosAsTheyWere) {
  fake::fake().frequency_range = { {90e6, 110e6, 0} };
  open();
  // one capture holds it, but no place is left for the LO
  auto const report = written({{Id{"rf.bandwidth"}, Value{2e6}}, {Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{110e6}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected) << report.results.front().message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.bandwidth.auto"))) << "a refused write turned the auto off";
}

TEST_F(Soapy, ASoapyARefusedCorrectionReadsBackUnchanged) {
  open();
  fake::fake().refuse_corrections = true;
  for(char const *id : {"rf.dc_offset.re", "rf.iq_balance.im"}) {
    double const held = real(values(), id);
    auto const report = written({{Id{id}, Value{0.625}}});
    EXPECT_EQ(report.results.front().outcome, Outcome::rejected) << id;
    EXPECT_EQ(find(report.changed, id), nullptr) << id << ": the refused value was taken over";
    EXPECT_DOUBLE_EQ(real(values(), id), held) << id;
  }
}

TEST_F(Soapy, ASoapyGfirReachesBothChannelsOfMimo) {
  open("lime");
  ASSERT_EQ(written({{Id{"receiver"}, Value{std::string{"both"}}}}).results.front().outcome, Outcome::applied);
  auto const before = fake::fake().calls().size();
  auto const report = written({{Id{"rf.gfir"}, Value{true}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  std::set<std::size_t> channels;
  auto const calls = fake::fake().calls();
  for(auto const &call : calls | std::views::drop(before)) {
    if(call.method == "write_setting") {
      channels.insert(call.channel);
    }
  }
  EXPECT_EQ(channels, (std::set<std::size_t>{0, 1}));
}

TEST_F(Soapy, ASoapyRewritesTheGfirPassbandWithEveryNewBandwidth) {
  open();
  (void)written({{Id{"rf.gfir"}, Value{true}}});
  for(Values const &changes : {Values{{Id{"rf.bandwidth"}, Value{3e6}}}, Values{{Id{"sweep.span"}, Value{8e6}}}}) {
    fake::fake().setting_writes.clear();
    (void)written(changes);
    ASSERT_FALSE(fake::fake().setting_writes.empty()) << changes.front().first << ": the passband stayed at the old bandwidth";
    EXPECT_EQ(fake::fake().setting_writes.back().first, "ENABLE_GFIR_LPF");
    EXPECT_DOUBLE_EQ(std::stod(fake::fake().setting_writes.back().second), real(values(), "rf.bandwidth")) << changes.front().first;
  }
}

TEST_F(Soapy, ASoapySwitchingTheReceiverAndBackKeepsEachChannelsSettings) {
  open("lime");
  (void)written({{Id{"gain"}, Value{33.0}}, {Id{"antenna"}, Value{std::string{"lnaw"}}}, {Id{"rf.dc_offset.re"}, Value{0.125}}});
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  (void)written({{Id{"gain"}, Value{11.0}}, {Id{"gain.lna"}, Value{7.0}}});
  // a driver that forgets a channel's settings on the rebuild
  fake::fake().gain = 1.0;
  fake::fake().antenna = "BX";
  fake::fake().dc_offset = {};
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(report.results.front().message, "");
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 33.0);
  EXPECT_EQ(std::get<std::string>(*find(values(), "antenna")), "lnaw");
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.re"), 0.125);
  EXPECT_DOUBLE_EQ(fake::fake().second.gain, 11.0) << "the first receiver's gain reached the second";
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 33.0);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 11.0);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain.lna"), 7.0);
}

TEST_F(Soapy, ASoapyAGainWriteReadsBackTheOtherGainsItMoved) {
  open("lime");
  fake::fake().element_gains["LNA"] = 7; // the driver distributes the overall gain over the elements
  (void)written({{Id{"gain"}, Value{11.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain.lna"), 7.0);
  fake::fake().gain = 4; // and the total follows an element
  (void)written({{Id{"gain.lna"}, Value{9.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 4.0);
}

TEST_F(Soapy, ASoapyTheReceiverChoiceDoesNotWriteWhatWasNeverSet) {
  open("lime");
  auto const before = fake::fake().calls().size();
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const calls = fake::fake().calls();
  EXPECT_TRUE(std::ranges::none_of(calls | std::views::drop(before), [](fake::Call const &call) {
    return call.method == "set_dc_offset" || call.method == "set_iq_balance" || call.method == "set_gain" || call.method == "set_antenna";
  })) << "the receiver choice overwrote a channel's own settings";
}

TEST_F(Soapy, ASoapyARejectedEntryCarriesTheValueTheDeviceHolds) {
  open();
  auto const report = written({{Id{"gain"}, Value{std::string{"loud"}}}, {Id{"rf.frequency"}, Value{200e6}}, {Id{"nothing"}, Value{1.0}}});
  ASSERT_EQ(report.results.size(), 3U);
  EXPECT_EQ(report.results[0].message, "a finite number is required");
  EXPECT_TRUE(same_value(report.results[0].value, Value{20.0}));
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_TRUE(same_value(report.results[1].value, Value{real(values(), "rf.frequency")}));
  EXPECT_EQ(report.results[2].message, "unknown parameter");
  EXPECT_TRUE(same_value(report.results[2].value, Value{}));
  auto const unknown = dev().run(Id{"no_such_action"}, {}, probe);
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST_F(Soapy, ASoapyKeepsTheReceiverControlsApartFromTheReadOuts) {
  open();
  Schema const schema = dev().schema();
  for(auto const &[id, group] :
      {std::pair{"gain", "amplitude"}, std::pair{"gain.lna", "amplitude"}, std::pair{"antenna", "input"}, std::pair{"rf.bandwidth", "bandwidth"},
       std::pair{"status.temperature", "status"}, std::pair{"info.serial", "status"}}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->group, group) << id;
    EXPECT_TRUE(std::ranges::any_of(schema.groups, [&](Group const &declared) { return declared.id == group; })) << group;
  }
}

TEST_F(Soapy, ASoapyRefLevelAndDisplayRangeArePluginSideValues) {
  open();
  auto const opened = values();
  EXPECT_DOUBLE_EQ(real(opened, "ref_level"), 0.0);
  EXPECT_DOUBLE_EQ(real(opened, "display.range"), 100.0);
  acquire_until(1);
  auto const sequence = probe.frames()[0].settings_sequence;
  // not shapes_data: the settings sequence stays
  auto const report = written({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  EXPECT_EQ(report.settings_sequence, sequence) << "a display write rose the settings sequence";
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "ref_level"), -30.0);
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 80.0);
  // the stream did not restart
  acquire_until(2);
  EXPECT_EQ(probe.frames().back().settings_sequence, sequence);
}

TEST_F(Soapy, ASoapyTheFirstAcquireReportsTheSettingsItSends) {
  open();
  auto const opened = values();
  acquire_until(1);
  auto const reports = probe.changed_reports();
  ASSERT_FALSE(reports.empty());
  auto const *const rate = find(reports[0], "rf.sample_rate");
  ASSERT_NE(rate, nullptr) << "the open left the device's own rate";
  EXPECT_NE(std::get<double>(*rate), real(opened, "rf.sample_rate"));
  EXPECT_DOUBLE_EQ(std::get<double>(*rate), real(values(), "rf.sample_rate"));
}

TEST_F(Soapy, ASoapyAWideWindowNarrowsToWhatItsStepsReach) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{5.9e9}}, {Id{"sweep.span"}, Value{1e9}}});
  EXPECT_EQ(report.results[1].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[1].value), 200e6) << "up to 6 GHz, around the written center";
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 5.9e9);
}

TEST_F(Soapy, ASoapyTheWholeRangeLeavesTheLoItsPlace) {
  open();
  auto const report = written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{6e9}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_NEAR(real(values(), "sweep.start"), 76e6, 1e6);
  EXPECT_NEAR(real(values(), "sweep.stop"), 5.994e9, 1e6);
}

TEST_F(Soapy, ASoapyAnEdgeOutsideTheRangeDoesNotPullTheOtherOne) {
  open();
  (void)written({{Id{"sweep.center"}, Value{70e6}}}); // one capture reaches below the lowest LO
  ASSERT_LT(real(values(), "sweep.start"), 70e6);
  (void)written({{Id{"sweep.stop"}, Value{72e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "sweep.start"), 70e6);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 71e6);
}

TEST_F(Soapy, ASoapyCenterAndSpanKeepEachOther) {
  open_with_rectangle(); // the window 99–101 MHz
  (void)written({{Id{"sweep.center"}, Value{200e6}}});
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "sweep.start"), 199e6) << "center did not keep the span";
  EXPECT_DOUBLE_EQ(real(back, "sweep.stop"), 201e6);
  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  auto const wider = values();
  EXPECT_DOUBLE_EQ(real(wider, "sweep.start"), 198e6) << "span did not keep the center";
  EXPECT_DOUBLE_EQ(real(wider, "sweep.stop"), 202e6);
  (void)written({{Id{"sweep.start"}, Value{197e6}}});
  auto const moved = values();
  EXPECT_DOUBLE_EQ(real(moved, "sweep.stop"), 202e6) << "start did not keep the stop";
  EXPECT_DOUBLE_EQ(real(moved, "sweep.span"), 5e6);
  (void)written({{Id{"sweep.stop"}, Value{203e6}}});
  auto const moved2 = values();
  EXPECT_DOUBLE_EQ(real(moved2, "sweep.start"), 197e6) << "stop did not keep the start";
  EXPECT_DOUBLE_EQ(real(moved2, "sweep.span"), 6e6);
  // onto the written edge, span 0
  auto const report = written({{Id{"sweep.start"}, Value{210e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  auto const collapsed = values();
  EXPECT_DOUBLE_EQ(real(collapsed, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(collapsed, "sweep.center"), 210e6);
  // a later edge that lands as written ends the collapse
  auto const ends = written({{Id{"sweep.stop"}, Value{212e6}}});
  ASSERT_EQ(ends.results.size(), 1U);
  EXPECT_EQ(ends.results[0].outcome, Outcome::applied);
  auto const reopened = values();
  EXPECT_DOUBLE_EQ(real(reopened, "sweep.start"), 210e6);
  EXPECT_DOUBLE_EQ(real(reopened, "sweep.stop"), 212e6);
  // the LO stays where the last write placed it
  auto const rejected = write({{Id{"sweep.span"}, Value{-1.0}}});
  ASSERT_TRUE(rejected.has_value()) << rejected.error().message;
  ASSERT_EQ(rejected->results.size(), 1U);
  EXPECT_EQ(rejected->results[0].outcome, Outcome::rejected);
  EXPECT_NE(rejected->results[0].message.find("window must end above its start"), std::string::npos) << rejected->results[0].message;
  EXPECT_NEAR(fake::fake().frequency, 210e6 - 150e3 - (8 * real(reopened, "rbw")), 1e-3) << "the rejected write touched the device";
}

TEST_F(Soapy, ASoapyDerivesTheRateAboveARangeGap) {
  open_with_rectangle();
  // The range has a gap between 20 MHz and 20 MHz + 1. Span 7771875.2 Hz with 2048 points needs 2 · (7771875.2 + 228125) / 0.8 =
  // 20000000.5 Hz, inside the gap: the next range above serves.
  (void)written({{Id{"sweep.span"}, Value{7771875.2}}});
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 20e6 + 1);
}

TEST_F(Soapy, ASoapyCoercesWindowEdgesOutsideTheFrequencyRange) {
  open();
  auto const low = write({{Id{"sweep.start"}, Value{1e6}}});
  ASSERT_TRUE(low.has_value());
  ASSERT_EQ(low->results.size(), 1U);
  EXPECT_EQ(low->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low->results[0].value), 70e6); // the device's lowest frequency
  // A stop alone at the top of the range would leave the LO no room outside the window and reject it.
  auto const high = write({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{7e9}}});
  ASSERT_TRUE(high.has_value());
  ASSERT_EQ(high->results.size(), 2U);
  EXPECT_EQ(high->results[1].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(high->results[1].value), 6e9); // the device's highest frequency
  // the LO moved off the 98.77 MHz of the open's window
  EXPECT_NE(fake::fake().frequency, 98.77e6);
}

TEST_F(Soapy, ASoapyCoercesNumbersOutsideTheRanges) {
  open();
  auto const gain = write({{Id{"gain"}, Value{80.0}}});
  ASSERT_TRUE(gain.has_value());
  EXPECT_EQ(gain->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(gain->results[0].value), 72.0); // the device's highest gain
  EXPECT_DOUBLE_EQ(real(values({"gain"}), "gain"), 72.0);

  auto const points = write({{Id{"sweep.points"}, Value{std::int64_t{0}}}});
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(points->results[0].value), 1);

  auto const count = write({{Id{"trace[1].average_count"}, Value{std::int64_t{2000}}}});
  ASSERT_TRUE(count.has_value());
  EXPECT_EQ(count->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(count->results[0].value), 1000);
}

TEST_F(Soapy, ASoapyRejectsWritesToReadOnlyParameters) {
  open();
  // rf.rssi: see ASoapyFrequencyCorrectionAndRssiViaLibiio.
  auto const report = write({{Id{"info.serial"}, Value{std::string{"9"}}},
                             {Id{"rf.frequency"}, Value{200e6}},
                             {Id{"trace.fft_size"}, Value{std::int64_t{2048}}},
                             {Id{"clock.master_rate"}, Value{50e6}},
                             {Id{"status.temperature"}, Value{40.0}}});
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 5U);
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("read-only"), std::string::npos) << result.message;
  }
  EXPECT_DOUBLE_EQ(fake::fake().frequency, 100e6) << "a read-only write touched the device";
}

TEST_F(Soapy, ASoapyReceiverWriteRebuildsTheSchemaOfTheNewChannel) {
  open();
  ASSERT_EQ(find_param(dev().schema(), "gain.vga"), nullptr) << "the first channel has no VGA element";
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  EXPECT_TRUE(report.schema_changed) << "the write changed the schema and did not say so";
  Schema const schema = dev().schema();
  EXPECT_NE(find_param(schema, "gain.vga"), nullptr) << "the new channel's gain element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  EXPECT_EQ(antenna->choices.size(), 4U) << "the new channel's antennas are missing";
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx2");
}

TEST_F(Soapy, ASoapyFixedSampleRateConstrainsTheSpan) {
  open_with_rectangle();
  fake::fake().frequency_writes.clear();
  (void)written({{Id{"rf.sample_rate.auto"}, Value{false}}, {Id{"rf.sample_rate"}, Value{10e6}}});
  ASSERT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6);
  // clamped, never stepped: 0.4 · rate − guard around the same center; the guard is 150 kHz and 8 bins of 10 MHz / 1024
  auto const report = written({{Id{"sweep.center"}, Value{200e6}}, {Id{"sweep.span"}, Value{30e6}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[1].outcome, Outcome::coerced) << report.results[1].message;
  constexpr double widest = (0.4 * 10e6) - 228125;
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), widest);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 200e6);  // the center stays
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6); // the fixed rate, not a derived one
  // two setFrequency calls, not a sweep's steps
  acquire_trace_until(1);
  EXPECT_EQ(fake::fake().frequency_writes.size(), 2U);
  auto const frames = probe.frames();
  auto const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 200e6 - (widest / 2)); // the clamped window
  EXPECT_DOUBLE_EQ(grid->stop, 200e6 + (widest / 2));
}

TEST_F(Soapy, ASoapySampleRateWriteTurnsTheAutoOffAndApplies) {
  open();
  auto const report = written({{Id{"rf.sample_rate"}, Value{10e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 10e6);
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6);
  EXPECT_EQ(std::get<bool>(*find(values(), "rf.sample_rate.auto")), false);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 2e6);
}

TEST_F(Soapy, ASoapySampleRateOutsideTheRangeIsCoerced) {
  open();
  auto const high = written({{Id{"rf.sample_rate"}, Value{100e6}}});
  ASSERT_EQ(high.results.size(), 1U);
  EXPECT_EQ(high.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(high.results[0].value), 61e6); // the device's highest rate
  auto const low = written({{Id{"rf.sample_rate"}, Value{0.5}}});
  EXPECT_EQ(low.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low.results[0].value), 1.0); // the device's lowest rate
}

// The LMS7002M now and then cannot tune its filter at one bandwidth: the next wider one serves; a device that takes neither rejects
// the write.
TEST_F(Soapy, AReceiveFilterThatDoesNotTuneGetsTheNextWiderOne) {
  open();
  (void)written({{Id{"rf.bandwidth.auto"}, Value{false}}});
  fake::fake().untunable = { 5e6 };
  auto const report = written({{Id{"rf.bandwidth"}, Value{5e6}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "rf.bandwidth"), 6e6);
  fake::fake().untunable = { 7e6, 7e6 * 1.2 };
  EXPECT_EQ(written({{Id{"rf.bandwidth"}, Value{7e6}}}).results.at(0).outcome, Outcome::rejected);
}

TEST_F(Soapy, ASoapyFixedBandwidthIsWrittenAndReadBack) {
  open();
  (void)written({{Id{"rf.bandwidth.auto"}, Value{false}}, {Id{"rf.bandwidth"}, Value{5e6}}});
  ASSERT_DOUBLE_EQ(real(values(), "rf.bandwidth"), 5e6);
  EXPECT_DOUBLE_EQ(fake::fake().bandwidth, 5e6); // the device holds it
  auto const report = written({{Id{"rf.bandwidth"}, Value{50e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 28e6); // the device's highest bandwidth
  // The fixed bandwidth constrains neither the window nor the rate.
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 2e6);
}

TEST_F(Soapy, ASoapyOversamplingWritesReadsBackAndRejectsOtherValues) {
  open();
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::int64_t>(report.results[0].value), 4);
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "rf.oversampling")), 4);
  ASSERT_EQ(fake::fake().setting_writes.size(), 1U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "OVERSAMPLING");
  EXPECT_EQ(fake::fake().setting_writes[0].second, "4");
  auto const bad = write({{Id{"rf.oversampling"}, Value{std::int64_t{3}}}});
  ASSERT_TRUE(bad.has_value());
  EXPECT_EQ(bad->results[0].outcome, Outcome::rejected);
}

TEST_F(Soapy, ASoapyGfirWriteReadsBack) {
  open();
  auto const on_report = written({{Id{"rf.gfir"}, Value{true}}});
  ASSERT_EQ(on_report.results.size(), 1U);
  EXPECT_EQ(on_report.results[0].outcome, Outcome::applied) << on_report.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.gfir")));
  ASSERT_FALSE(fake::fake().setting_writes.empty());
  EXPECT_EQ(fake::fake().setting_writes.back().first, "ENABLE_GFIR_LPF");
  EXPECT_EQ(fake::fake().setting_writes.back().second, std::to_string(real(values(), "rf.bandwidth")));
  auto const off = written({{Id{"rf.gfir"}, Value{false}}});
  EXPECT_EQ(off.results[0].outcome, Outcome::applied);
  EXPECT_FALSE(std::get<bool>(*find(values(), "rf.gfir")));
  EXPECT_EQ(fake::fake().setting_writes.back().first, "DISABLE_GFIR_LPF");
}

TEST_F(Soapy, ASoapyDcOffsetModeWriteReadsBack) {
  open("plutosdr");
  auto const report = written({{Id{"rf.dc_offset_mode"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.dc_offset_mode")));
  EXPECT_TRUE(fake::fake().dc_offset_mode_auto);
  // The Pluto over ip: bb_dc_offset_tracking_en and rf_dc_offset_tracking_en together.
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.bb_dc_offset_tracking_en"] = "false";
  fake::fake().iio_attrs["ad9361-phy.rf_dc_offset_tracking_en"] = "false";
  open("plutosdr");
  auto const pluto = written({{Id{"rf.dc_offset_mode"}, Value{true}}});
  ASSERT_EQ(pluto.results.size(), 1U);
  EXPECT_EQ(pluto.results[0].outcome, Outcome::applied) << pluto.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.dc_offset_mode")));
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.bb_dc_offset_tracking_en"], "true");
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.rf_dc_offset_tracking_en"], "true");
}

TEST_F(Soapy, ASoapyManualDcOffsetAndIqBalanceRoundTrip) {
  open();
  auto const dc_report = written({{Id{"rf.dc_offset.re"}, Value{0.3}}, {Id{"rf.dc_offset.im"}, Value{-0.4}}});
  ASSERT_EQ(dc_report.results.size(), 2U);
  EXPECT_EQ(dc_report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(dc_report.results[1].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.re"), 0.3);
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.im"), -0.4);
  EXPECT_DOUBLE_EQ(fake::fake().dc_offset.real(), 0.3);
  EXPECT_DOUBLE_EQ(fake::fake().dc_offset.imag(), -0.4);
  auto const iq_report = written({{Id{"rf.iq_balance.re"}, Value{1.2}}, {Id{"rf.iq_balance.im"}, Value{0.5}}});
  EXPECT_EQ(iq_report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(iq_report.results[1].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().iq_balance.real(), 1.2);
  EXPECT_DOUBLE_EQ(fake::fake().iq_balance.imag(), 0.5);
}

TEST_F(Soapy, ASoapyAgcModeOnThePluto) {
  // Over usb: manual and slow_attack only.
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const usb_schema = dev().schema();
  auto const *agc = find_param(usb_schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  ASSERT_EQ(agc->choices.size(), 2U);
  EXPECT_EQ(agc->choices[0].id, "manual");
  EXPECT_EQ(agc->choices[1].id, "slow_attack");
  auto const report = written({{Id{"agc.mode"}, Value{std::string{"slow_attack"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "slow_attack");
  EXPECT_TRUE(fake::fake().gain_mode_auto);
  // Over ip: all four choices.
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.voltage0.gain_control_mode"] = "manual";
  open("plutosdr");
  Schema const ip_schema = dev().schema();
  agc = find_param(ip_schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  ASSERT_EQ(agc->choices.size(), 4U);
  auto const fast = written({{Id{"agc.mode"}, Value{std::string{"fast_attack"}}}});
  EXPECT_EQ(fast.results[0].outcome, Outcome::applied) << fast.results[0].message;
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.voltage0.gain_control_mode"], "fast_attack");
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "fast_attack");
}

TEST_F(Soapy, ASoapyClockSourceAndReferenceRate) {
  open("plutosdr");
  auto const source = written({{Id{"clock.source"}, Value{std::string{"external"}}}});
  ASSERT_EQ(source.results.size(), 1U);
  EXPECT_EQ(source.results[0].outcome, Outcome::applied) << source.results[0].message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "clock.source")), "external");
  EXPECT_EQ(fake::fake().clock_source, "external");
  auto const rate = written({{Id{"clock.reference_rate"}, Value{40e6}}});
  EXPECT_EQ(rate.results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().reference_clock_rate, 40e6);
  auto const master = write({{Id{"clock.master_rate"}, Value{50e6}}});
  ASSERT_TRUE(master.has_value());
  EXPECT_EQ(master->results[0].outcome, Outcome::rejected);
  // The Pluto's module has no clocking.
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const pluto_schema = dev().schema();
  EXPECT_EQ(find_param(pluto_schema, "clock.source"), nullptr);
  EXPECT_EQ(find_param(pluto_schema, "clock.reference_rate"), nullptr);
  EXPECT_EQ(find_param(pluto_schema, "clock.master_rate"), nullptr);
}

TEST_F(Soapy, ASoapyFrequencyCorrectionAndRssiViaLibiio) {
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.xo_correction"] = "0";
  fake::fake().iio_attrs["ad9361-phy.quadrature_tracking_en"] = "false";
  fake::fake().iio_attrs["ad9361-phy.voltage0.rssi"] = "-50";
  open("plutosdr");
  auto const correction = written({{Id{"rf.freq_correction"}, Value{12.5}}});
  ASSERT_EQ(correction.results.size(), 1U);
  EXPECT_EQ(correction.results[0].outcome, Outcome::applied) << correction.results[0].message;
  EXPECT_DOUBLE_EQ(real(values(), "rf.freq_correction"), 12.5);
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.xo_correction"], std::to_string(12.5));
  auto const tracking = written({{Id{"rf.iq_tracking"}, Value{true}}});
  EXPECT_EQ(tracking.results[0].outcome, Outcome::applied);
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.iq_tracking")));
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.quadrature_tracking_en"], "true");
  // The rssi of ad9361-phy voltage0.
  EXPECT_DOUBLE_EQ(real(values(), "rf.rssi"), -50.0);
  auto const rssi = write({{Id{"rf.rssi"}, Value{-40.0}}});
  ASSERT_TRUE(rssi.has_value());
  EXPECT_EQ(rssi->results[0].outcome, Outcome::rejected);
  EXPECT_NE(rssi->results[0].message.find("read-only"), std::string::npos);
}

TEST_F(Soapy, ALimeTransmitsOnTheChosenChannelAndCalibratesIt) {
  fake::fake().tx_channels = 2;
  open("lime");
  EXPECT_EQ(find_param(dev().schema(), "generator.channel")->choices.size(), 2U);
  auto const early = dev().run("calibrate_tx", {}, probe);
  ASSERT_FALSE(early.has_value());
  EXPECT_EQ(early.error().code, Code::busy);
  EXPECT_TRUE(fake::fake().setting_writes.empty());

  auto const chosen = written({{Id{"generator.channel"}, Value{std::string{"tx2"}}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(chosen.results[1].outcome, Outcome::applied) << chosen.results[1].message;
  EXPECT_EQ(fake::fake().tx_setup_channels, (std::vector<std::size_t>{1}));
  EXPECT_EQ(fake::fake().tx_gain_channels, (std::set<std::size_t>{1}));
  auto const run = dev().run("calibrate_tx", {}, probe);
  ASSERT_TRUE(run.has_value()) << run.error().message;
  EXPECT_EQ(fake::fake().setting_writes.back().first, "CALIBRATE_TX");
  EXPECT_TRUE(std::get<bool>(*find(values(), "generator.output")));

  // A running output does not jump to the other connector.
  auto const back = written({{Id{"generator.channel"}, Value{std::string{"tx1"}}}});
  EXPECT_EQ(std::get<std::string>(*find(back.changed, "generator.channel")), "tx1");
  EXPECT_FALSE(std::get<bool>(*find(back.changed, "generator.output")));
}

// SoapyRTLSDR and the others read gains and a frequency that the device was never given.
TEST_F(Soapy, ASoapyReceiverThatRemembersIsToldItsSettingsOnceBeforeTheFirstStream) {
  fake::fake().set_receiver("hackrf");
  Device &unit = open("hackrf");
  auto const writes = [] {
    std::map<std::string, int> count;
    for(auto const &call : fake::fake().calls()) {
      ++count[call.method];
    }
    return std::pair{count["set_frequency"], count["set_gain_element"]};
  };
  EXPECT_EQ(writes(), (std::pair{0, 0})) << "the open wrote something";
  auto const promised = values({Id{"rf.frequency"}, Id{"rf.sample_rate"}, Id{"rbw"}});
  EXPECT_GT(real(promised, "rbw"), 0) << "the module starts without a rate";
  acquire_trace_until(1);
  EXPECT_EQ(writes(), (std::pair{1, 3}));
  EXPECT_DOUBLE_EQ(real(promised, "rf.frequency"), fake::fake().frequency);
  EXPECT_DOUBLE_EQ(real(promised, "rf.sample_rate"), fake::fake().sample_rate);
  acquire_until_idle(probe.frames().size() + 1);
  acquire_trace_until(probe.trace_frames() + 1);
  EXPECT_EQ(writes(), (std::pair{1, 3})) << "told again";
  EXPECT_EQ(find_param(unit.schema(), "generator.output"), nullptr) << "a transmitter that would stop the receiver";
}

// The module reads back what it was asked, whatever step the device took.
TEST_F(Soapy, ASoapyGainThatIsOnlyRememberedGoesOutOnTheStepsOfTheElement) {
  fake::fake().set_receiver("hackrf");
  open("hackrf");
  auto const lna = written({{Id{"gain.lna"}, Value{21.0}}}).results.front();
  EXPECT_EQ(lna.outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(as_number(lna.value).value_or(-1), 24);
  EXPECT_DOUBLE_EQ(as_number(written({{Id{"gain.amp"}, Value{6.0}}}).results.front().value).value_or(-1), 0);
  fake::fake().reset();
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_DOUBLE_EQ(as_number(written({{Id{"gain.tuner"}, Value{49.6}}}).results.front().value).value_or(-1), 49);
}

TEST_F(Soapy, ASoapyGainWriteLeavesTheAutomaticGainOn) {
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_EQ(written({{Id{"agc.mode"}, Value{std::string{"automatic"}}}}).results.front().outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"gain.tuner"}, Value{20.0}}});
  auto const calls = fake::fake().calls();
  auto const sent = [&](char const *method) { return std::ranges::count(calls, std::string{method}, &fake::Call::method); };
  EXPECT_EQ(sent("set_gain_mode"), 1) << "librtlsdr went over to manual gain";
}

// The Airspy HF+ tunes to 31 MHz and from 60 MHz on.
TEST_F(Soapy, ASoapyDoesNotTuneIntoAGapOfItsRange) {
  fake::fake().set_receiver("airspyhf");
  open("airspyhf");
  auto const window = [&](double start, double stop) {
    return written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{stop}}}).results.back().outcome;
  };
  EXPECT_EQ(window(20e6, 21e6), Outcome::applied);
  EXPECT_EQ(window(40e6, 41e6), Outcome::rejected);
  EXPECT_EQ(window(25e6, 70e6), Outcome::rejected) << "some steps of the sweep lie in the gap";
  EXPECT_EQ(window(60e6, 61e6), Outcome::applied);
  EXPECT_EQ(std::ranges::count_if(fake::fake().frequency_writes, [](double tuned) { return tuned > 31e6 && tuned < 60e6; }), 0);
}

TEST_F(Soapy, ASoapyRateAndBandwidthLandOnWhatTheDeviceHas) {
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  auto const rate_of = [&](double asked) { return as_number(written({{Id{"rf.sample_rate"}, Value{asked}}}).results.front().value).value_or(0); };
  EXPECT_DOUBLE_EQ(rate_of(400e3), 300000);
  EXPECT_DOUBLE_EQ(rate_of(800e3), 900001);
  EXPECT_DOUBLE_EQ(rate_of(3.2e6), 3.2e6) << "above what the plugin takes by itself, but the user asked";
  fake::fake().reset();
  fake::fake().set_receiver("hackrf");
  open("hackrf");
  auto const bandwidth = written({{Id{"rf.bandwidth"}, Value{3e6}}}).results.front();
  EXPECT_DOUBLE_EQ(as_number(bandwidth.value).value_or(0), 2.5e6);
}

// The floor is for an LO below 30 MHz of the window that is taken: not for one above it, nor for the asked span that the fixed rate narrows.
TEST_F(Soapy, ALimeKeepsAFixedLowRateWhereItsLoStaysAbove30MHz) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"rf.sample_rate"}, Value{1e6}}}));
  static_cast<void>(written({{Id{"sweep.start"}, Value{33e6}}, {Id{"sweep.stop"}, Value{33.1e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{60e6}}, {Id{"sweep.span"}, Value{100e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
}

// LimeSuite tunes the receive filter for the TIA gain in force and keeps it there when the gain changes.
TEST_F(Soapy, ALimeTunesItsReceiveFilterWithTheTiaAtItsTop) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"gain.tia"}, Value{3.0}}}));
  fake::fake().tia_at_filter_tunes.clear();
  static_cast<void>(written({{Id{"sweep.center"}, Value{10e6}}, {Id{"sweep.span"}, Value{1e6}}})); // below 30 MHz
  static_cast<void>(written({{Id{"sweep.center"}, Value{200e6}}}));                                // and back
  EXPECT_FALSE(fake::fake().tia_at_filter_tunes.empty());
  EXPECT_TRUE(std::ranges::all_of(fake::fake().tia_at_filter_tunes, [](double tia) { return tia == 20; }));
  EXPECT_DOUBLE_EQ(real(values({"gain.tia"}), "gain.tia"), 3);
  EXPECT_DOUBLE_EQ(fake::fake().element_gains["TIA"], 3);
}

} // namespace
