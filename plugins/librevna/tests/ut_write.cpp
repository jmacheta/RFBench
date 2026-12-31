#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;
using namespace std::chrono_literals;

TEST(LibreVna, ALibreVnaWindowEntriesActInRequestOrder) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  // No packet goes out: the copies carry the window into the next settings packet.
  write_ok(session, {{"sweep.start", 400e6}, {"sweep.stop", 500e6}}, "the first window");
  write_ok(session, {{"sweep.center", 450e6}}, "the center");
  auto const center = session.read({"sweep.start", "sweep.stop"});
  ASSERT_TRUE(center.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(center.value(), "sweep.start")), 400e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(center.value(), "sweep.stop")), 500e6);
  write_ok(session, {{"sweep.span", 200e6}}, "the span");
  auto const span = session.read({"sweep.start", "sweep.stop", "sweep.center"});
  ASSERT_TRUE(span.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(span.value(), "sweep.start")), 350e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(span.value(), "sweep.stop")), 550e6);
  write_ok(session, {{"sweep.stop", 600e6}}, "the stop");
  auto const stop = session.read({"sweep.start", "sweep.span"});
  ASSERT_TRUE(stop.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(stop.value(), "sweep.start")), 350e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(stop.value(), "sweep.span")), 250e6);
  EXPECT_TRUE(sent_of_type(session, PacketType::SetIdle).empty());
  EXPECT_TRUE(sent_of_type(session, PacketType::SweepSettings).empty());
}

TEST(LibreVna, ALibreVnaCoercesAWindowWithStartAboveStop) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.start", 400e6}, {"sweep.stop", 500e6}}, "the first window");
  auto const report = session.write({{"sweep.start", 600e6}, {"sweep.stop", 550e6}});
  ASSERT_TRUE(report.has_value());
  for(auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id; // the inverted window collapsed, the written edge won
  }
  auto const window = session.read({"sweep.start", "sweep.stop"});
  ASSERT_TRUE(window.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(window.value(), "sweep.start")), 550e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(window.value(), "sweep.stop")), 550e6);
}

TEST(LibreVna, ALibreVnaRejectsANegativeSpanAndSendsNothing) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write({{"sweep.span", -1e6}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().results.front().outcome, Outcome::rejected);
  EXPECT_NE(report.value().results.front().message.find("negative span"), std::string::npos) << report.value().results.front().message;
  EXPECT_TRUE(session.fake->sent_packets().size() <= 2U); // the two reads of the open
}

TEST(LibreVna, ALibreVnaWriteClampsEverySetting) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  // As the GUI's setters clamp.
  auto const vna = session.write({{"if_bandwidth", 0.001}, {"sweep.points", std::int64_t{1}}, {"generator.level", -90.0}});
  ASSERT_TRUE(vna.has_value());
  for(auto const &result : vna.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const back = session.read({"if_bandwidth", "sweep.points", "generator.level"});
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "if_bandwidth")), 6.0);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(back.value(), "sweep.points")), 2);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.level")), -40.0);
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  auto const analyzer = session.write({{"rbw", 1.0}, {"generator.offset", 7e9}, {"trace[1].average_count", std::int64_t{0}}});
  ASSERT_TRUE(analyzer.has_value());
  for(auto const &result : analyzer.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const sa_back = session.read({"rbw", "generator.offset", "trace[1].average_count"});
  ASSERT_TRUE(sa_back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(sa_back.value(), "rbw")), 13.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(sa_back.value(), "generator.offset")), 4.95e9); // 6 GHz less the stop
  EXPECT_EQ(std::get<std::int64_t>(*find_value(sa_back.value(), "trace[1].average_count")), 1);
}

TEST(LibreVna, ALibreVnaWriteRefusesFaultyEntries) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write(
      {{"banana", 1.0}, {"sweeping", true}, {"mode", true}, {"detector", text("banana")}, {"s_parameters.select", text("other")}, {"rbw", 1e3}});
  ASSERT_TRUE(report.has_value());
  ASSERT_EQ(report.value().results.size(), 6U);
  EXPECT_EQ(report.value().results.at(0).outcome, Outcome::rejected); // unknown parameter
  EXPECT_NE(report.value().results.at(0).message.find("unknown parameter"), std::string::npos);
  EXPECT_EQ(report.value().results.at(1).outcome, Outcome::rejected); // read-only
  EXPECT_EQ(report.value().results.at(2).outcome, Outcome::rejected); // a boolean is not a choice
  EXPECT_EQ(report.value().results.at(3).outcome, Outcome::rejected); // not one of the choices
  EXPECT_EQ(report.value().results.at(4).outcome, Outcome::rejected); // not one of the choices
  EXPECT_EQ(report.value().results.at(5).outcome, Outcome::rejected); // the analyzer's id in the network analyzer mode
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  auto const points = session.write({{"sweep.points", std::int64_t{500}}});
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points.value().results.front().outcome, Outcome::applied);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(points.value().changed, "sweep.points")), 500);
  auto const coerced = session.write({{"sweep.points", std::int64_t{1}}});
  ASSERT_TRUE(coerced.has_value());
  EXPECT_EQ(coerced.value().results.front().outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(coerced.value().changed, "sweep.points")), 2);
}

TEST(LibreVna, ALibreVnaModeSwitchSendsSetIdleAndChangesTheSchema) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write({{"mode", text("analyzer")}});
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report.value().schema_changed);
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "analyzer");
  EXPECT_NE(find_parameter(session.device->schema().parameters, "rbw"), nullptr);
  EXPECT_EQ(find_parameter(session.device->schema().parameters, "if_bandwidth"), nullptr);
  write_ok(session, {{"generator.output", true}}, "the tracking generator on");
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  write_ok(session, {{"mode", text("network_analyzer")}}, "the mode away");
  write_ok(session, {{"mode", text("analyzer")}}, "the mode back");
  EXPECT_FALSE(std::get<bool>(read_one(session, "generator.output")));
}

TEST(LibreVna, ALibreVnaGeneratorWriteSendsOnePacketWithAllFourValues) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  auto const &fake = *session.fake;
  write_ok(session, {{"generator.frequency", 433.92e6}, {"generator.level", -30.0}, {"generator.port", text("port2")}, {"generator.output", true}},
           "the generator on");
  EXPECT_EQ(fake.generator_sends, 1); // one packet with all four values
  EXPECT_EQ(fake.generator_frequency, 433920000U);
  EXPECT_EQ(fake.generator_cdbm, -3000);
  EXPECT_EQ(fake.generator_port, 2);
  EXPECT_TRUE(fake.generator_amplitude_correction);
  // Port 0 is off; the copy keeps the port.
  write_ok(session, {{"generator.output", false}}, "the generator off");
  EXPECT_EQ(fake.generator_sends, 2);
  EXPECT_EQ(fake.generator_port, 0);
  EXPECT_EQ(std::get<std::string>(read_one(session, "generator.port")), "port2");
  write_ok(session, {{"generator.frequency", 500e6}}, "the frequency");
  EXPECT_EQ(fake.generator_sends, 3);
  EXPECT_EQ(fake.generator_frequency, 500000000U);
  EXPECT_EQ(fake.generator_port, 0);
  EXPECT_EQ(fake.generator_cdbm, -3000);
}

TEST(LibreVna, ALibreVnaGeneratorSwitchOnWithoutAnAckLeavesTheOutputOff) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  session.fake->lose_acks = PacketType::Generator; // the device switches on, the plugin never hears of it
  EXPECT_FALSE(session.write({{"generator.output", true}}).has_value());
  auto const sent = session.fake->sent_packets();
  EXPECT_EQ(sent.back().type, PacketType::SetIdle) << "no SetIdle followed the unanswered switch-on";
  EXPECT_FALSE(std::get<bool>(read_one(session, "generator.output")));
}

TEST(LibreVna, ALibreVnaAFailedOffKeepsTheOutputReadingOn) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  write_ok(session, {{"generator.output", true}}, "the generator on");
  session.fake->lose_acks = PacketType::Generator;
  EXPECT_FALSE(session.write({{"generator.output", false}}).has_value());
  EXPECT_TRUE(std::get<bool>(read_one(session, "generator.output")));
}

TEST(LibreVna, ALibreVnaALostSwitchOnWhoseOffFailsReadsOn) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  session.fake->lose_acks = PacketType::Generator;
  session.fake->refuse = PacketType::SetIdle;
  EXPECT_FALSE(session.write({{"generator.output", true}}).has_value());
  EXPECT_TRUE(std::get<bool>(read_one(session, "generator.output")));
}

TEST(LibreVna, ALibreVnaModeSwitchWithoutAnAckFailsTheWriteAndKeepsTheMode) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.fake->lose_acks = PacketType::SetIdle;
  auto const report = session.write({{"mode", text("generator")}});
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::timeout);
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "network_analyzer");
}

TEST(LibreVna, ALibreVnaTrackingGeneratorStaysACopyUntilTheSweep) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  write_ok(session, {{"generator.output", true}, {"generator.level", -20.0}, {"generator.offset", 1e6}, {"generator.port", text("port2")}},
           "the tracking generator");
  EXPECT_EQ(session.fake->generator_sends, 0); // the tracking generator lives inside the settings packet
  auto const back = session.read({"generator.output", "generator.level", "generator.offset", "generator.port"});
  ASSERT_TRUE(back.has_value());
  EXPECT_TRUE(std::get<bool>(*find_value(back.value(), "generator.output")));
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.level")), -20.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.offset")), 1e6);
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "generator.port")), "port2");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.fake->tracking_generator);
  EXPECT_EQ(session.fake->tracking_port, 1); // the port minus one
  EXPECT_EQ(session.fake->tracking_offset, 1000000);
  EXPECT_EQ(session.fake->tracking_power, -2000);
}

TEST(LibreVna, ALibreVnaSParametersSelectChangesTheChannels) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write({{"s_parameters.select", text("full")}});
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report.value().schema_changed);
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s11", "s21", "s12", "s22"}));
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  ASSERT_EQ(frames.front().channels.size(), 4U);
  // Port 1 in stage 0, port 2 in stage 1, where the fake's receivers read three times as much; ports 3 and 4 behind them.
  std::array const expected{0.5F, 0.25F, 1.5F, 0.75F};
  for(std::size_t channel = 0; channel < 4; ++channel) {
    EXPECT_FLOAT_EQ(std::get<std::vector<std::complex<float>>>(frames.front().channels.at(channel).data).front().real(), expected.at(channel))
        << channel;
  }
  EXPECT_EQ(session.fake->stage_count, 2);
  EXPECT_EQ((unsigned{session.fake->stages} >> 3U) & 0x07U, 0U);
  EXPECT_EQ((unsigned{session.fake->stages} >> 6U) & 0x07U, 1U);
  EXPECT_EQ((unsigned{session.fake->stages} >> 9U) & 0x07U, 2U);
  auto const same = session.write({{"s_parameters.select", text("full")}});
  ASSERT_TRUE(same.has_value());
  EXPECT_FALSE(same.value().schema_changed); // the value did not change
  write_ok(session, {{"s_parameters.select", text("forward")}}, "forward again");
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s11", "s21"}));
}

// Port 2 alone, in stage 0; port 1 sits in the stage after the last one, which no sweep reaches.
TEST(LibreVna, ALibreVnaReverseSweepDrivesPortTwoAlone) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"s_parameters.select", text("reverse")}}, "reverse");
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s12", "s22"}));
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  ASSERT_EQ(frames.front().channels.size(), 2U);
  EXPECT_FLOAT_EQ(std::get<std::vector<std::complex<float>>>(frames.front().channels.front().data).front().real(), 0.5F);
  EXPECT_FLOAT_EQ(std::get<std::vector<std::complex<float>>>(frames.front().channels.back().data).front().real(), 0.25F);
  EXPECT_EQ(session.fake->stage_count, 1);
  EXPECT_EQ((unsigned{session.fake->stages} >> 3U) & 0x07U, 1U) << "port 1 is excited";
  EXPECT_EQ((unsigned{session.fake->stages} >> 6U) & 0x07U, 0U) << "port 2 is not";
}

TEST(LibreVna, ALibreVnaContinuousWriteSendsNothing) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const before = session.fake->sent_packets().size();
  auto const report = session.write({{"continuous", false}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().results.front().outcome, Outcome::applied);
  EXPECT_FALSE(report.value().schema_changed);
  EXPECT_EQ(session.fake->sent_packets().size(), before);
  EXPECT_FALSE(std::get<bool>(read_one(session, "continuous")));
  EXPECT_EQ(report.value().settings_sequence, 1U); // no shapes_data value changed: the sequence stays
}

TEST(LibreVna, ALibreVnaShapesWriteDropsThePendingCycleWithSetIdle) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5; // five points, then silence
  pause_mid_cycle(session, 5, session.sink);
  EXPECT_TRUE(sent_of_type(session, PacketType::SetIdle).empty());
  EXPECT_TRUE(session.fake->device_sweeping());
  session.sink.request(StopReason::none);
  write_ok(session, {{"if_bandwidth", 20e3}}, "the IF bandwidth");
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  EXPECT_FALSE(session.fake->device_sweeping());
  session.fake->budget = -1;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(sent_of_type(session, PacketType::SweepSettings).size(), 2U);
  ASSERT_EQ(session.sink.received_frames().size(), 1U);
}

// The device drops the Ack when its transmit FIFO is full (FW usb.c:244).
TEST(LibreVna, ACommandWhoseAckIsDroppedIsSentOnceMore) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.fake->drop_first_ack = PacketType::SetIdle;
  write_ok(session, {{"mode", text("analyzer")}}, "the mode switch");
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 2U); // the first send went out without its Ack
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "analyzer");
}

TEST(LibreVna, ALibreVnaReadAnswersFromTheCopiesAndAsksForTheStatus) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const before = session.fake->sent_packets().size();
  EXPECT_EQ(before, 2U); // the two reads of the open
  auto const mode = session.read({"mode"});
  ASSERT_TRUE(mode.has_value());
  EXPECT_EQ(std::get<std::string>(mode.value().front().second), "network_analyzer");
  EXPECT_EQ(session.fake->sent_packets().size(), before);
  auto const status = session.read({"status.adc_overload"});
  ASSERT_TRUE(status.has_value());
  EXPECT_FALSE(std::get<bool>(status.value().front().second));
  EXPECT_EQ(session.fake->sent_packets().size(), before + 1U); // RequestDeviceStatus
  session.fake->adc_overload = true;
  auto const overloaded = session.read({"status.adc_overload"});
  ASSERT_TRUE(overloaded.has_value());
  EXPECT_TRUE(std::get<bool>(overloaded.value().front().second));
  auto const everything = session.read_all();
  ASSERT_TRUE(everything.has_value());
  EXPECT_EQ(session.fake->sent_packets().size(), before + 6U);
  auto const unknown = session.read({"banana"});
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST(LibreVna, ASegmentTableIsHeldAsWrittenCorrectedOrRefused) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  Table table = std::get<Table>(read_one(session, "sweep.segments"));
  auto const outcome = [&] {
    auto const report = session.write({{"sweep.segments", table}});
    return report.has_value() ? report->results.front().outcome : Outcome::rejected;
  };
  table.rows.at(0).at(2) = std::int64_t{21};
  EXPECT_EQ(outcome(), Outcome::applied);
  EXPECT_EQ(std::get<Table>(read_one(session, "sweep.segments")).rows, table.rows);
  table.rows.at(0).at(4) = 20.0;
  EXPECT_EQ(outcome(), Outcome::coerced);
  EXPECT_EQ(std::get<Table>(read_one(session, "sweep.segments")).rows.at(0).at(4), Scalar{0.0});
  table.rows.clear();
  EXPECT_EQ(outcome(), Outcome::rejected);
  EXPECT_EQ(std::get<Table>(read_one(session, "sweep.segments")).rows.size(), 2U);
}

TEST(LibreVna, ALibreVnaNewSettingsWriteAppliesAndReadsBack) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"sweep.spacing", text("log")},
            {"sweep.type", text("power")},
            {"sweep.stimulus_frequency", 2.4e9},
            {"sweep.power_start", -35.0},
            {"sweep.power_stop", -15.0},
            {"sweep.fixed_power", false},
            {"sweep.suppress_peaks", false},
            {"dwell_time", 0.001},
            {"acquisition.limit", std::int64_t{10}}},
           "the new settings");
  auto const back = session.read({"sweep.spacing", "sweep.type", "sweep.stimulus_frequency", "sweep.power_start", "sweep.power_stop",
                                  "sweep.fixed_power", "sweep.suppress_peaks", "dwell_time", "acquisition.limit"});
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "sweep.spacing")), "log");
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "sweep.type")), "power");
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "sweep.stimulus_frequency")), 2.4e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "sweep.power_start")), -35.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "sweep.power_stop")), -15.0);
  EXPECT_FALSE(std::get<bool>(*find_value(back.value(), "sweep.fixed_power")));
  EXPECT_FALSE(std::get<bool>(*find_value(back.value(), "sweep.suppress_peaks")));
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "dwell_time")), 0.001);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(back.value(), "acquisition.limit")), 10);
  auto const coerced = session.write({{"dwell_time", 1.0}, {"acquisition.limit", std::int64_t{99999}}, {"sweep.power_start", -90.0}});
  ASSERT_TRUE(coerced.has_value());
  for(auto const &result : coerced.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "dwell_time")), 10239e-6);
  EXPECT_EQ(std::get<std::int64_t>(read_one(session, "acquisition.limit")), 65535);
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "sweep.power_start")), -40.0);
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  write_ok(session, {{"signal_id", false}, {"dft_mode", false}, {"apply_receiver_correction", false}, {"apply_source_correction", true}},
           "the analyzer settings");
  auto const sa_back = session.read({"signal_id", "dft_mode", "apply_receiver_correction", "apply_source_correction"});
  ASSERT_TRUE(sa_back.has_value());
  EXPECT_FALSE(std::get<bool>(*find_value(sa_back.value(), "signal_id")));
  EXPECT_FALSE(std::get<bool>(*find_value(sa_back.value(), "dft_mode")));
  EXPECT_FALSE(std::get<bool>(*find_value(sa_back.value(), "apply_receiver_correction")));
  EXPECT_TRUE(std::get<bool>(*find_value(sa_back.value(), "apply_source_correction")));
  EXPECT_EQ(find_parameter(session.device->schema().parameters, "sweep.spacing"), nullptr);
}

TEST(LibreVna, AnAnsweredStatusGivesOnlyTheCpuTemperature) {
  Session session;
  session.fake->own_status_waits = false;
  session.fake->answer_is_unfilled = true;
  ASSERT_TRUE(session.open()) << session.error.message;
  for(auto const *id : {"status.pll_unlocked", "status.level_error", "status.adc_overload", "temperature.source", "temperature.lo"}) {
    EXPECT_TRUE(std::holds_alternative<std::monostate>(read_one(session, id))) << id;
  }
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.cpu")), 32.0);
  session.fake->own_status_waits = true;
  EXPECT_FALSE(std::get<bool>(read_one(session, "status.adc_overload")));
  EXPECT_FALSE(std::get<bool>(read_one(session, "status.pll_unlocked")));
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.source")), 30.0);
}

// Outside the device's range the firmware leaves the source where it was, on.
TEST(LibreVna, TheTrackingOffsetStaysInsideTheDevicesRange) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.start", 5e9}, {"sweep.stop", 5.5e9}}, "the window");
  auto const report = session.write({{"generator.offset", 1e9}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.front().outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(report->results.front().value), 500e6);
  auto const moved = session.write({{"sweep.start", 5.2e9}, {"sweep.stop", 5.7e9}});
  ASSERT_TRUE(moved.has_value());
  auto const *const told = find_value(moved->changed, "generator.offset");
  ASSERT_NE(told, nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*told), 300e6);
  write_ok(session, {{"sweep.start", 1e9}, {"sweep.stop", 2e9}}, "a low window");
  auto const below = session.write({{"generator.offset", -2e9}});
  ASSERT_TRUE(below.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(below->results.front().value), -1e9);
}

// The firmware multiplies from point to point, so a log sweep from 0 Hz has no frequencies.
TEST(LibreVna, ALogSweepStartsAtOneHertzAtLeast) {
  for(bool const spacing_first : {true, false}) {
    Session session;
    ASSERT_TRUE(session.open()) << session.error.message;
    write_ok(session, spacing_first ? Values{{"sweep.spacing", text("log")}} : Values{{"sweep.start", 0.0}}, "the first write");
    auto const report = session.write(spacing_first ? Values{{"sweep.start", 0.0}} : Values{{"sweep.spacing", text("log")}});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->results.front().outcome, spacing_first ? Outcome::coerced : Outcome::applied) << spacing_first;
    EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "sweep.start")), 1.0) << spacing_first;
    write_ok(session, {{"sweep.stop", 0.0}}, "no span");
    EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "sweep.stop")), 1.0) << spacing_first;
  }
}

TEST(LibreVna, AModeSwitchDropsAnArmedSweep) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"continuous", false}}, "continuous off");
  ASSERT_TRUE(session.run("single_sweep").has_value());
  write_ok(session, {{"mode", text("generator")}}, "away");
  write_ok(session, {{"mode", text("network_analyzer")}}, "and back");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.received_frames().empty());
}

TEST(LibreVna, ARefusedSetIdleRejectsTheModeSwitchInASweep) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5;
  pause_mid_cycle(session, 5, session.sink);
  session.sink.request(StopReason::none);
  session.fake->refuse = PacketType::SetIdle;
  auto const report = session.write({{"mode", text("analyzer")}});
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.front().outcome, Outcome::rejected);
}

// The packets carry whole hertz, hundredths of a dB and microseconds.
TEST(LibreVna, AValueIsHeldAsThePacketCarriesIt) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const check = [&](std::pair<Id, Value> const &asked, double held) {
    auto const &id = asked.first;
    auto const report = session.write({asked});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->results.front().outcome, Outcome::coerced) << id;
    EXPECT_NEAR(std::get<double>(report->results.front().value), held, 1e-12) << id;
  };
  check({"if_bandwidth", 1000.4}, 1000);
  check({"generator.level", -12.344}, -12.34);
  EXPECT_EQ(session.write({{"generator.level", -12.29}})->results.front().outcome, Outcome::applied) << "the packet carries it";
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  check({"rbw", 13.4}, 13);
}

TEST(LibreVna, FixedPowerAppliesWhereTheStimulusLevelIsOne) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const schema = session.device->schema();
  auto const *const fixed = find_parameter(schema.parameters, "sweep.fixed_power");
  ASSERT_NE(fixed, nullptr);
  ASSERT_TRUE(fixed->applies_when.has_value());
  EXPECT_EQ(fixed->applies_when->values, (std::vector<std::string>{"frequency", "segments"}));
}

// As the GUI derives them: fixed power when the two excitation levels are equal; DFT with the tracking generator off, a span and
// an RBW of at most 3 kHz.
TEST(LibreVna, ADerivedBitsGoOutAsTheGuiDerivesThem) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}, {"dwell_time", 0.0005}}, "the sweep");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.fake->dwell_us, 500);
  EXPECT_TRUE(session.fake->fixed_power); // one stimulus level makes the two equal
  EXPECT_TRUE(session.fake->suppress_peaks);
  EXPECT_FALSE(session.fake->log_sweep);
  write_ok(session, {{"sweep.type", text("power")}, {"sweep.power_start", -30.0}, {"sweep.power_stop", -20.0}}, "the power sweep");
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_FALSE(session.fake->fixed_power); // the two excitation levels differ
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  session.sink.request_after_frames(3, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.fake->sa_signal_id); // the GUI's default is on
  EXPECT_TRUE(session.fake->sa_arc);
  EXPECT_FALSE(session.fake->sa_asc);
  EXPECT_FALSE(session.fake->sa_use_dft); // the default span's automatic RBW is above the 3 kHz limit
  write_ok(session, {{"rbw", 1e3}}, "the narrow RBW");
  session.sink.request_after_frames(4, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.fake->sa_use_dft); // the tracking generator off, the span non-zero, the RBW at most 3 kHz
  write_ok(session, {{"generator.output", true}}, "the tracking generator");
  session.sink.request_after_frames(5, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_FALSE(session.fake->sa_use_dft); // GUI librevnadriver.cpp:568
  write_ok(session, {{"apply_source_correction", true}}, "the source correction");
  session.sink.request_after_frames(6, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.fake->sa_asc);
}

// Below 1 Hz of spacing per point the firmware's DFT sends no result.
TEST(LibreVna, ANarrowSpanRunsWithoutTheDft) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.center", 433.92e6}, {"sweep.span", 100e3}}, "100 kHz");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.fake->sa_use_dft);
  write_ok(session, {{"sweep.span", 500.0}}, "500 Hz");
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_FALSE(session.fake->sa_use_dft);
}

TEST(LibreVna, ALibreVnaReferenceWriteSendsOnePacket) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const &fake = *session.fake;
  write_ok(session, {{"clock.source", text("external")}, {"reference.output", text("10")}}, "the reference");
  EXPECT_EQ(fake.reference_sends, 1);
  EXPECT_EQ(fake.reference_freq, 10000000U);
  EXPECT_TRUE(fake.reference_external);
  EXPECT_FALSE(fake.reference_auto);
  write_ok(session, {{"clock.source", text("auto")}}, "the automatic switch");
  EXPECT_EQ(fake.reference_sends, 2);
  EXPECT_TRUE(fake.reference_auto);
  EXPECT_FALSE(fake.reference_external);
  write_ok(session, {{"clock.source", text("internal")}, {"reference.output", text("0")}}, "internal, output off");
  EXPECT_EQ(fake.reference_sends, 3);
  EXPECT_EQ(fake.reference_freq, 0U);
  EXPECT_FALSE(fake.reference_auto);
  EXPECT_FALSE(fake.reference_external);
  auto const back = session.read({"clock.source", "reference.output"});
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "clock.source")), "internal");
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "reference.output")), "0");
  write_ok(session, {{"reference.output", text("100")}}, "the 100 MHz output");
  EXPECT_EQ(fake.reference_freq, 100000000U);
}

TEST(LibreVna, ATrace2EnableChangesTheSchemaAndTheChannels) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  auto const report = session.write({{"trace[2].enabled", true}});
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report.value().schema_changed);
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"trace[1]", "trace[2]"}));
  EXPECT_TRUE(std::get<bool>(read_one(session, "trace[2].enabled")));
  auto const same = session.write({{"trace[2].enabled", true}});
  ASSERT_TRUE(same.has_value());
  EXPECT_FALSE(same.value().schema_changed); // the value did not change
  write_ok(session, {{"mode", text("network_analyzer")}}, "the mode back");
  auto const refused = session.write({{"trace[2].enabled", true}});
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ(refused.value().results.front().outcome, Outcome::rejected);
}

TEST(LibreVna, AReadFetchesTheStoredTablesAndTheCorrection) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.fake->source_cal = {{200000000, 50, -25}}; // 2 GHz in 10 Hz steps, +0.5 dB, −0.25 dB
  session.fake->frequency_correction_ppm = 1.25F;
  auto const table = read_one(session, "calibration.source");
  ASSERT_TRUE(std::holds_alternative<Table>(table)) << "the source table reads as a table";
  auto const &rows = std::get<Table>(table).rows;
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_DOUBLE_EQ(std::get<double>(rows.at(0).at(0)), 2e9);
  EXPECT_DOUBLE_EQ(std::get<double>(rows.at(0).at(1)), 0.5);
  EXPECT_DOUBLE_EQ(std::get<double>(rows.at(0).at(2)), -0.25);
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "frequency.correction")), 1.25);
  // The firmware's default: one point at 1 GHz with no corrections (FW Cal.cpp:61).
  auto const receiver = read_one(session, "calibration.receiver");
  ASSERT_TRUE(std::holds_alternative<Table>(receiver));
  auto const &default_rows = std::get<Table>(receiver).rows;
  ASSERT_EQ(default_rows.size(), 1U);
  EXPECT_DOUBLE_EQ(std::get<double>(default_rows.at(0).at(0)), 1e9);
  EXPECT_DOUBLE_EQ(std::get<double>(default_rows.at(0).at(1)), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.source")), 30.0);
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.lo")), 31.0);
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.cpu")), 32.0);
  session.fake->temp_source = 41;
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "temperature.source")), 41.0);
}

// An empty table is told by a wait alone; the plugin never writes the tables.
TEST(LibreVna, AReadOfAllFetchesTheStoredTablesOnce) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  ASSERT_TRUE(session.read_all().has_value());
  ASSERT_TRUE(session.read_all().has_value());
  for(PacketType const type : {PacketType::RequestSourceCal, PacketType::RequestReceiverCal, PacketType::RequestFrequencyCorrection}) {
    EXPECT_EQ(sent_of_type(session, type).size(), 1U) << std::string{packet_name(type)};
  }
  ASSERT_TRUE(session.read({"calibration.source"}).has_value());
  EXPECT_EQ(sent_of_type(session, PacketType::RequestSourceCal).size(), 2U) << "asked by name, it is fetched again";
}

TEST(LibreVna, AWriteThatFailsLateStillTakesANewSettingsSequence) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "a short sweep");
  auto const frame = [&] {
    session.sink.request_after_frames(session.sink.received_frames().size() + 1, StopReason::pause);
    EXPECT_TRUE(session.device->acquire(session.sink).has_value());
    return session.sink.received_frames().back().settings_sequence;
  };
  auto const before = frame();
  session.fake->lose_acks = PacketType::Reference;
  EXPECT_FALSE(session.write({{"sweep.start", 1e9}, {"clock.source", text("external")}}).has_value());
  session.fake->lose_acks.reset();
  EXPECT_GT(frame(), before) << "the window has moved";
}

TEST(LibreVna, TwoEntriesOfOneIdActInOrder) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report =
      session.write({{"sweep.points", std::int64_t{11}}, {"sweep.points", std::int64_t{21}}, {"continuous", true}, {"continuous", false}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.at(0).outcome, Outcome::coerced);
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_EQ(std::get<std::int64_t>(read_one(session, "sweep.points")), 21);
  EXPECT_FALSE(std::get<bool>(read_one(session, "continuous")));
  EXPECT_EQ(report->results.at(2).outcome, Outcome::coerced);
  EXPECT_EQ(report->results.at(3).outcome, Outcome::applied);
}

TEST(LibreVna, AnUnlockedPllIsTold) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.fake->source_locked = false;
  EXPECT_EQ(std::get<bool>(read_one(session, "status.pll_unlocked")), true);
}

TEST(LibreVna, ALibreVnaRunArmsOneSweepAndOtherActionsAreRefused) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  EXPECT_TRUE(session.run("single_sweep").has_value());
  auto const unknown = session.run("banana");
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  auto const in_generator = session.run("single_sweep");
  ASSERT_FALSE(in_generator.has_value());
  EXPECT_EQ(in_generator.error().code, Code::invalid_argument);
}

TEST(LibreVna, ARefusedPacketRejectsItsEntriesAndKeepsTheHeldValues) {
  struct Refusal {
    PacketType packet;
    char const *mode;
    Values changes;
  };
  for(Refusal const &refusal :
      {Refusal{.packet = PacketType::Generator,
               .mode = "generator",
               .changes = {{"generator.frequency", 2.5e9}, {"generator.level", -30.0}, {"generator.output", true}}},
       Refusal{
           .packet = PacketType::Reference, .mode = "analyzer", .changes = {{"clock.source", text("external")}, {"reference.output", text("10")}}},
       Refusal{.packet = PacketType::SetIdle, .mode = "analyzer", .changes = {{"mode", text("generator")}}}}) {
    Session session;
    ASSERT_TRUE(session.open()) << session.error.message;
    write_ok(session, {{"mode", text(refusal.mode)}}, "the mode");
    std::vector<Id> ids;
    for(auto const &[id, value] : refusal.changes) {
      ids.push_back(id);
    }
    auto const before = session.device->read(ids, session.sink);
    ASSERT_TRUE(before.has_value());
    session.fake->refuse = refusal.packet;
    auto const report = session.write(refusal.changes);
    ASSERT_TRUE(report.has_value()) << report.error().message;
    for(auto const &result : report->results) {
      EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
      EXPECT_FALSE(result.message.empty()) << result.id;
    }
    EXPECT_FALSE(report->schema_changed);
    auto const after = session.device->read(ids, session.sink);
    ASSERT_TRUE(after.has_value());
    ASSERT_EQ(after->size(), before->size());
    for(std::size_t index = 0; index < after->size(); ++index) {
      auto const &[id, held] = after->at(index);
      auto const &old = before->at(index).second;
      EXPECT_TRUE(std::get_if<double>(&held) != nullptr ? std::get<double>(held) == std::get<double>(old)
                  : std::get_if<bool>(&held) != nullptr ? std::get<bool>(held) == std::get<bool>(old)
                                                        : std::get<std::string>(held) == std::get<std::string>(old))
          << "a refused value stayed in " << id;
    }
    EXPECT_TRUE(report->changed.empty()) << report->changed.front().first;
  }
}

TEST(LibreVna, ALibreVnaAutoRbwFollowsTheSpan) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  EXPECT_TRUE(std::get<bool>(read_one(session, "rbw.auto")));
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "rbw")), 111500.0); // 100 MHz / 100, the device's widest
  auto const narrowed = session.write({{"sweep.span", 2e6}});
  ASSERT_TRUE(narrowed.has_value());
  auto const *reported = find_value(narrowed.value().changed, "rbw");
  ASSERT_TRUE(reported != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*reported), 20e3);
  write_ok(session, {{"sweep.span", 1e3}}, "a tiny span");
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "rbw")), 100.0); // the floor
  write_ok(session, {{"sweep.span", 0.0}}, "zero span");
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "rbw")), 10e3);
  write_ok(session, {{"rbw", 1e3}}, "a written RBW");
  EXPECT_FALSE(std::get<bool>(read_one(session, "rbw.auto")));
  write_ok(session, {{"sweep.span", 2e6}}, "the span");
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "rbw")), 1e3); // it stays
  write_ok(session, {{"rbw.auto", true}}, "auto again");
  EXPECT_DOUBLE_EQ(std::get<double>(read_one(session, "rbw")), 20e3);
}

TEST(LibreVna, ALibreVnaFailedWriteAfterAModeSwitchKeepsTheNewSchema) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  session.fake->lose_acks = PacketType::Generator;
  ASSERT_FALSE(session.write({{"mode", text("generator")}, {"generator.output", true}}).has_value());
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "generator");
  EXPECT_NE(find_parameter(session.device->schema().parameters, "generator.frequency"), nullptr);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.schema_changes, 1); // no write report carried the schema
  session.fake->lose_acks.reset();
  write_ok(session, {{"generator.frequency", 2e9}}, "the generator's own setting");
}

TEST(LibreVna, ALibreVnaFailedReferenceWriteKeepsTheHeldReference) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.fake->lose_acks = PacketType::Reference;
  ASSERT_FALSE(session.write({{"clock.source", text("external")}, {"reference.output", text("10")}}).has_value());
  EXPECT_EQ(std::get<std::string>(read_one(session, "clock.source")), "internal");
  EXPECT_EQ(std::get<std::string>(read_one(session, "reference.output")), "0");
  // The Generator packet fails first: the Reference packet never goes out.
  write_ok(session, {{"mode", text("generator")}}, "the generator");
  session.fake->lose_acks = PacketType::Generator;
  ASSERT_FALSE(session.write({{"generator.frequency", 2e9}, {"clock.source", text("external")}}).has_value());
  EXPECT_EQ(std::get<std::string>(read_one(session, "clock.source")), "internal");
}

} // namespace
