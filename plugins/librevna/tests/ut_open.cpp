#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;

bool is_read_only(PacketType type) { return type == PacketType::RequestDeviceInfo || type == PacketType::RequestDeviceStatus; }

std::vector<std::string> sent_types(Session const &session) {
  std::vector<std::string> types;
  for(Packet const &packet : session.fake->sent_packets()) {
    types.emplace_back(packet_name(packet.type));
  }
  return types;
}

TEST(LibreVna, ALibreVnaOpenSendsNothingThatChangesState) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  EXPECT_EQ(sent_types(session), (std::vector<std::string>{"RequestDeviceInfo", "RequestDeviceStatus"}));
  for(Packet const &packet : session.fake->sent_packets()) {
    EXPECT_TRUE(is_read_only(packet.type)) << std::string{packet_name(packet.type)};
  }
  EXPECT_TRUE(session.fake->unlisted_packets().empty());
  EXPECT_TRUE(session.fake->never_sent_packets().empty());
  // What a fresh GUI held.
  auto const values = session.read(
      {"mode", "sweep.start", "sweep.stop", "sweep.points", "if_bandwidth", "generator.level", "s_parameters.select", "trace[1].average_count"});
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "sweep.start")), 1e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "sweep.stop")), 6e9);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(values.value(), "sweep.points")), 501);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "if_bandwidth")), 1e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "generator.level")), -40.0);
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "s_parameters.select")), "forward");
  EXPECT_EQ(std::get<std::int64_t>(*find_value(values.value(), "trace[1].average_count")), 1);
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "mode")), "network_analyzer");
  auto const all = session.read_all();
  ASSERT_TRUE(all.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(all.value(), "firmware")), "1.6.5");
  EXPECT_EQ(std::get<std::string>(*find_value(all.value(), "hardware")), "1 Rev.B");
  EXPECT_EQ(session.device->schema().device_label, "LibreVNA 1 Rev.B (firmware 1.6.5)");
}

// The user manual's limit.
TEST(LibreVna, ALibreVnaReportsTenDbmAsItsMaximumInput) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const schema = session.device->schema();
  auto const *found = find_parameter(schema.parameters, "max_input_level");
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->tag, "device.max_input_level");
  EXPECT_EQ(found->access, rfbench::device::Access::read);
  EXPECT_FALSE(found->shapes_data);
  auto const values = session.read({"max_input_level"});
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(values.value(), "max_input_level")), 10.0);
}

TEST(LibreVna, ALibreVnaRefusesADeviceWithAnotherProtocolVersion) {
  Session session;
  session.fake->protocol_version = 13;
  EXPECT_FALSE(session.open());
  EXPECT_EQ(session.error.code, Code::unsupported);
  EXPECT_NE(session.error.message.find("13"), std::string::npos) << session.error.message;
  EXPECT_NE(session.error.message.find("14"), std::string::npos) << session.error.message;
  EXPECT_NE(session.error.message.find("1.6.5"), std::string::npos) << session.error.message;
  EXPECT_TRUE(session.device == nullptr);
}

TEST(LibreVna, AnOlderProtocolWithAShorterDeviceInfoIsNamedToo) {
  Session session;
  session.fake->protocol_version = 12;
  session.fake->info_bytes = 40;
  EXPECT_FALSE(session.open());
  EXPECT_EQ(session.error.code, Code::unsupported) << session.error.message;
}

// The limits bound what a write is clamped to: reversed ones, or a range without the start window, are refused.
TEST(LibreVna, ALibreVnaOpenRefusesLimitsNothingFitsIn) {
  std::vector<std::pair<char const *, void (*)(FakeDevice &)>> const cases{
      {"frequency", [](FakeDevice &fake) { fake.min_freq_hz = 2000000; }},
      {"frequency", [](FakeDevice &fake) { fake.max_freq_hz = 1000000000; }},
      {"RBW", [](FakeDevice &fake) { fake.min_rbw_hz = fake.max_rbw_hz + 1; }},
      {"IF bandwidth", [](FakeDevice &fake) { fake.min_ifbw_hz = fake.max_ifbw_hz + 1; }},
      {"level", [](FakeDevice &fake) { fake.cdbm_min = 100; }},
      {"points", [](FakeDevice &fake) { fake.max_points = 1; }},
  };
  for(auto const &[limit, spoil] : cases) {
    Session session;
    spoil(*session.fake);
    EXPECT_FALSE(session.open()) << limit;
    EXPECT_EQ(session.error.code, Code::unsupported) << limit;
    EXPECT_NE(session.error.message.find(limit), std::string::npos) << session.error.message;
  }
}

TEST(LibreVna, ALibreVnaOpenRefusesAnotherHardware) {
  Session hardware;
  hardware.fake->hardware_version = 2;
  EXPECT_FALSE(hardware.open());
  EXPECT_EQ(hardware.error.code, Code::unsupported);

  Session ports;
  ports.fake->num_ports = 1;
  EXPECT_FALSE(ports.open());
  EXPECT_EQ(ports.error.code, Code::unsupported);
}

TEST(LibreVna, ALibreVnaOpenPropagatesLinkFailures) {
  Session busy;
  busy.fake->fail_send = Error{.code = Code::busy, .message = "librevna: claiming the interface: Device or resource busy", .id = ""};
  EXPECT_FALSE(busy.open());
  EXPECT_EQ(busy.error.code, Code::busy);

  Session gone;
  gone.fake->fail_send = Error{.code = Code::disconnected, .message = "librevna: sending RequestDeviceInfo: no such device", .id = ""};
  EXPECT_FALSE(gone.open());
  EXPECT_EQ(gone.error.code, Code::disconnected);

  Session deaf;
  deaf.fake->fail_receive = Error{.code = Code::io_error, .message = "librevna: receiving: input/output error", .id = ""};
  EXPECT_FALSE(deaf.open());
  EXPECT_EQ(deaf.error.code, Code::io_error);
}

TEST(LibreVna, ALibreVnaOpenCancelsCleanly) {
  Session session;
  session.sink.request(StopReason::cancel);
  EXPECT_FALSE(session.open());
  EXPECT_EQ(session.error.code, Code::cancelled);
  EXPECT_TRUE(session.device == nullptr);
  for(Packet const &packet : session.fake->sent_packets()) {
    EXPECT_TRUE(is_read_only(packet.type));
  }
}

TEST(LibreVna, ALibreVnaOpenObservesWhatTheDeviceIsDoing) {
  Session vna;
  vna.fake->left_sweep = LeftSweep::vna;
  ASSERT_TRUE(vna.open()) << vna.error.message;
  EXPECT_EQ(std::get<std::string>(read_one(vna, "mode")), "network_analyzer");
  EXPECT_TRUE(std::get<bool>(read_one(vna, "sweeping")));

  Session analyzer;
  analyzer.fake->left_sweep = LeftSweep::sa;
  ASSERT_TRUE(analyzer.open()) << analyzer.error.message;
  EXPECT_EQ(std::get<std::string>(read_one(analyzer, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(read_one(analyzer, "sweeping")));

  Session idle;
  ASSERT_TRUE(idle.open()) << idle.error.message;
  EXPECT_EQ(std::get<std::string>(read_one(idle, "mode")), "network_analyzer");
  EXPECT_FALSE(std::get<bool>(read_one(idle, "sweeping")));
}

TEST(LibreVna, ALibreVnaOpenBuildsTheSchemaForItsMode) {
  Session analyzer;
  analyzer.fake->left_sweep = LeftSweep::sa;
  ASSERT_TRUE(analyzer.open()) << analyzer.error.message;
  auto const schema = analyzer.device->schema();
  EXPECT_NE(find_parameter(schema.parameters, "rbw"), nullptr);
  EXPECT_NE(find_parameter(schema.parameters, "detector"), nullptr);
  EXPECT_NE(find_parameter(schema.parameters, "trace[1].mode"), nullptr);
  EXPECT_EQ(find_parameter(schema.parameters, "if_bandwidth"), nullptr);
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams.front().id, "spectrum");
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"trace[1]"}));
  for(char const *id : {"signal_id", "dft_mode", "apply_receiver_correction", "apply_source_correction", "trace[2].enabled", "acquisition.limit",
                        "temperature.source", "temperature.lo", "temperature.cpu", "clock.source", "reference.output", "frequency.correction",
                        "calibration.source", "calibration.receiver"}) {
    EXPECT_NE(find_parameter(schema.parameters, id), nullptr) << id;
  }

  Session vna;
  ASSERT_TRUE(vna.open()) << vna.error.message;
  auto const vna_schema = vna.device->schema();
  EXPECT_NE(find_parameter(vna_schema.parameters, "if_bandwidth"), nullptr);
  EXPECT_NE(find_parameter(vna_schema.parameters, "s_parameters.select"), nullptr);
  ASSERT_EQ(vna_schema.streams.size(), 1U);
  EXPECT_EQ(vna_schema.streams.front().id, "s_parameters");
  EXPECT_EQ(vna_schema.streams.front().channels, (std::vector<std::string>{"s11", "s21"}));
  for(char const *id : {"sweep.spacing", "sweep.type", "sweep.stimulus_frequency", "sweep.power_start", "sweep.power_stop", "sweep.fixed_power",
                        "sweep.suppress_peaks", "dwell_time", "acquisition.limit", "clock.source"}) {
    EXPECT_NE(find_parameter(vna_schema.parameters, id), nullptr) << id;
  }
  EXPECT_EQ(find_parameter(vna_schema.parameters, "signal_id"), nullptr); // the analyzer's id
  // The GUI's defaults.
  EXPECT_TRUE(std::get<bool>(*find_value(analyzer.read({}).value(), "signal_id")));
  EXPECT_TRUE(std::get<bool>(*find_value(analyzer.read({}).value(), "dft_mode")));
  EXPECT_TRUE(std::get<bool>(*find_value(analyzer.read({}).value(), "apply_receiver_correction")));
  EXPECT_FALSE(std::get<bool>(*find_value(analyzer.read({}).value(), "apply_source_correction")));
  EXPECT_FALSE(std::get<bool>(*find_value(analyzer.read({}).value(), "trace[2].enabled")));
  EXPECT_EQ(std::get<std::int64_t>(*find_value(vna.read({}).value(), "acquisition.limit")), 0);
  EXPECT_EQ(std::get<std::string>(*find_value(vna.read({}).value(), "clock.source")), "internal");
  EXPECT_EQ(std::get<std::string>(*find_value(vna.read({}).value(), "reference.output")), "0");
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(vna.read({}).value(), "sweep.stimulus_frequency")), 1e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(vna.read({}).value(), "sweep.power_start")), -30.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(vna.read({}).value(), "sweep.power_stop")), -10.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(vna.read({}).value(), "dwell_time")), 0.0);
}

// The device drops the data packet when its transmit FIFO is full (FW usb.c:244).
TEST(LibreVna, ARequestWhoseDataPacketIsDroppedIsSentOnceMore) {
  Session session;
  session.fake->drop_first_data = PacketType::RequestDeviceInfo;
  ASSERT_TRUE(session.open()) << session.error.message;
  EXPECT_EQ(std::ranges::count(sent_types(session), std::string{"RequestDeviceInfo"}), 2);
  EXPECT_EQ(std::get<std::string>(read_one(session, "mode")), "network_analyzer");
}

TEST(LibreVna, ALibreVnaCloseSendsNothing) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const before = session.fake->sent_packets().size();
  session.device.reset();
  EXPECT_EQ(session.fake->sent_packets().size(), before);
}

} // namespace
