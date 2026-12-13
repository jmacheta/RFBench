// The read, write and run of the plugin (doc/plugins/librevna.md §2c): the window as before, the coercions where the
// GUI's setter clamps, the refusals, the mode switch, the one generator packet, the tracking generator as a copy and
// the shapes_data write that drops the pending cycle. The fake device is scripted from the document, not recorded; no
// hardware is touched here.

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

// The packets of one type the plugin sent.
std::vector<Packet> sent_of_type(Session const &session, PacketType type) {
  std::vector<Packet> found;
  for (Packet const &packet : session.fake->sent_packets()) {
    if (packet.type == type) {
      found.push_back(packet);
    }
  }
  return found;
}

TEST(LibreVna, ALibreVnaWindowEntriesActInRequestOrder) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  // The window acts on the held edges exactly as before: start keeps the stop, center keeps the span, span keeps the
  // center, stop keeps the start — and no packet goes out, the copies carry the window into the next settings packet.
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
  for (auto const &result : report.value().results) {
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
  // The coercions are the clamps of the GUI's setters (librevna.md §2a): IF bandwidth, points, the stimulus level.
  auto const vna = session.write({{"if_bandwidth", 0.001}, {"sweep.points", std::int64_t{1}}, {"generator.level", -90.0}});
  ASSERT_TRUE(vna.has_value());
  for (auto const &result : vna.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const back = session.read({"if_bandwidth", "sweep.points", "generator.level"});
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "if_bandwidth")), 6.0);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(back.value(), "sweep.points")), 2);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.level")), -40.0);
  // The analyzer's RBW, offset and average count.
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  auto const analyzer = session.write({{"rbw", 1.0}, {"generator.offset", 7e9}, {"trace[1].average_count", std::int64_t{0}}});
  ASSERT_TRUE(analyzer.has_value());
  for (auto const &result : analyzer.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const sa_back = session.read({"rbw", "generator.offset", "trace[1].average_count"});
  ASSERT_TRUE(sa_back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(sa_back.value(), "rbw")), 13.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(sa_back.value(), "generator.offset")), 6e9);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(sa_back.value(), "trace[1].average_count")), 1);
}

TEST(LibreVna, ALibreVnaWriteRefusesFaultyEntries) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write({{"banana", 1.0},
                                     {"sweeping", true},
                                     {"mode", true},
                                     {"detector", text("banana")},
                                     {"s_parameters.select", text("other")},
                                     {"rbw", 1e3}});
  ASSERT_TRUE(report.has_value());
  ASSERT_EQ(report.value().results.size(), 6U);
  EXPECT_EQ(report.value().results.at(0).outcome, Outcome::rejected); // unknown parameter
  EXPECT_NE(report.value().results.at(0).message.find("unknown parameter"), std::string::npos);
  EXPECT_EQ(report.value().results.at(1).outcome, Outcome::rejected); // read-only
  EXPECT_EQ(report.value().results.at(2).outcome, Outcome::rejected); // a boolean is not a choice
  EXPECT_EQ(report.value().results.at(3).outcome, Outcome::rejected); // not one of the choices
  EXPECT_EQ(report.value().results.at(4).outcome, Outcome::rejected); // "other" is gone with the GUI's traces
  EXPECT_EQ(report.value().results.at(5).outcome, Outcome::rejected); // the analyzer's id in the network analyzer mode
  // The analyzer refuses a point count other than 1001.
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  auto const points = session.write({{"sweep.points", std::int64_t{500}}});
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points.value().results.front().outcome, Outcome::rejected);
  EXPECT_NE(points.value().results.front().message.find("1001"), std::string::npos);
}

TEST(LibreVna, ALibreVnaModeSwitchSendsSetIdleAndChangesTheSchema) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const report = session.write({{"mode", text("analyzer")}});
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report.value().schema_changed);
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U); // the switch sends SetIdle and nothing else
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "analyzer");
  EXPECT_NE(find_parameter(session.device->schema(), "rbw"), nullptr);
  EXPECT_EQ(find_parameter(session.device->schema(), "if_bandwidth"), nullptr);
  // The tracking generator's enable resets with the mode: on, then away and back, then false.
  write_ok(session, {{"generator.output", true}}, "the tracking generator on");
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U); // the copy sends nothing
  write_ok(session, {{"mode", text("network_analyzer")}}, "the mode away");
  write_ok(session, {{"mode", text("analyzer")}}, "the mode back");
  EXPECT_FALSE(std::get<bool>(read_one(session, "generator.output")));
}

TEST(LibreVna, ALibreVnaGeneratorWriteSendsOnePacketWithAllFourValues) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  auto const &fake = *session.fake;
  write_ok(session, {{"generator.frequency", 433.92e6}, {"generator.level", -30.0}, {"generator.port", text("port2")},
                     {"generator.output", true}},
           "the generator on");
  EXPECT_EQ(fake.generator_sends, 1); // one packet with all four values, the packet is the setter
  EXPECT_EQ(fake.generator_frequency, 433920000U);
  EXPECT_EQ(fake.generator_cdbm, -3000);
  EXPECT_EQ(fake.generator_port, 2);
  EXPECT_TRUE(fake.generator_amplitude_correction);
  // The output off keeps the port in the copy and sends port 0.
  write_ok(session, {{"generator.output", false}}, "the generator off");
  EXPECT_EQ(fake.generator_sends, 2);
  EXPECT_EQ(fake.generator_port, 0);
  EXPECT_EQ(std::get<std::string>(read_one(session, "generator.port")), "port2");
  // A frequency write while the output is off sends one packet with the copied values and port 0.
  write_ok(session, {{"generator.frequency", 500e6}}, "the frequency");
  EXPECT_EQ(fake.generator_sends, 3);
  EXPECT_EQ(fake.generator_frequency, 500000000U);
  EXPECT_EQ(fake.generator_port, 0);
  EXPECT_EQ(fake.generator_cdbm, -3000);
}

TEST(LibreVna, ALibreVnaTrackingGeneratorStaysACopyUntilTheSweep) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  write_ok(session, {{"generator.output", true}, {"generator.level", -20.0}, {"generator.offset", 1e6},
                     {"generator.port", text("port2")}},
           "the tracking generator");
  EXPECT_EQ(session.fake->generator_sends, 0); // the tracking generator lives inside the settings packet
  auto const back = session.read({"generator.output", "generator.level", "generator.offset", "generator.port"});
  ASSERT_TRUE(back.has_value());
  EXPECT_TRUE(std::get<bool>(*find_value(back.value(), "generator.output")));
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.level")), -20.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(back.value(), "generator.offset")), 1e6);
  EXPECT_EQ(std::get<std::string>(*find_value(back.value(), "generator.port")), "port2");
  // The sweep that follows carries it in the settings packet.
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
  // The frame that follows carries four channels; the settings packet carries the two stages.
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames.front().channels.size(), 4U);
  EXPECT_EQ(session.fake->stage_count, 2);
  auto const same = session.write({{"s_parameters.select", text("full")}});
  ASSERT_TRUE(same.has_value());
  EXPECT_FALSE(same.value().schema_changed); // the value did not change
  write_ok(session, {{"s_parameters.select", text("forward")}}, "forward again");
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s11", "s21"}));
}

TEST(LibreVna, ALibreVnaContinuousWriteSendsNothing) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const before = session.fake->sent_packets().size();
  auto const report = session.write({{"continuous", false}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().results.front().outcome, Outcome::applied);
  EXPECT_FALSE(report.value().schema_changed);
  EXPECT_EQ(session.fake->sent_packets().size(), before); // the copy sends nothing
  EXPECT_FALSE(std::get<bool>(read_one(session, "continuous")));
  EXPECT_EQ(report.value().settings_sequence, 1U); // no shapes_data value changed: the sequence stays
}

TEST(LibreVna, ALibreVnaShapesWriteDropsThePendingCycleWithSetIdle) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5; // the cycle generates five points and then goes silent
  pause_mid_cycle(session, 5, session.sink);
  // The paused cycle is pending and the device keeps sweeping: no SetIdle went out.
  EXPECT_TRUE(sent_of_type(session, PacketType::SetIdle).empty());
  EXPECT_TRUE(session.fake->device_sweeping());
  // The shapes_data write drops it with SetIdle, and the next acquire starts a fresh cycle with the new settings.
  session.sink.request(StopReason::none);
  write_ok(session, {{"if_bandwidth", 20e3}}, "the IF bandwidth");
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  EXPECT_FALSE(session.fake->device_sweeping());
  session.fake->budget = -1;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(sent_of_type(session, PacketType::SweepSettings).size(), 2U); // the fresh cycle's settings packet
  ASSERT_EQ(session.sink.received_frames().size(), 1U);
}

// The device drops a packet when its transmit FIFO is full, an Ack with it (FW usb.c:244); the command sends the packet
// once more and the second Ack answers it.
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
  EXPECT_EQ(session.fake->sent_packets().size(), before); // the copies answer, nothing is asked
  auto const status = session.read({"status.adc_overload"});
  ASSERT_TRUE(status.has_value());
  EXPECT_FALSE(std::get<bool>(status.value().front().second));
  EXPECT_EQ(session.fake->sent_packets().size(), before + 1U); // RequestDeviceStatus
  // The status packet updates the copy: an overloaded input reads back true.
  session.fake->adc_overload = true;
  auto const overloaded = session.read({"status.adc_overload"});
  ASSERT_TRUE(overloaded.has_value());
  EXPECT_TRUE(std::get<bool>(overloaded.value().front().second));
  // read({}) asks for the status too, and an unknown id is refused without a packet.
  auto const everything = session.read_all();
  ASSERT_TRUE(everything.has_value());
  EXPECT_EQ(session.fake->sent_packets().size(), before + 3U);
  auto const unknown = session.read({"banana"});
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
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

} // namespace