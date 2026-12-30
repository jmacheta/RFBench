#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using fake::fake;
namespace v = rfbench::plugins::rsa::vendor;

TEST_F(Rsa, ARsaClockSourceWritesReadsBackAndReportsWhatTheDeviceDidNotTake) {
  open();
  Schema const schema_copy = dev().schema(); // schema() returns a copy: keep it alive while a pointer into it is used
  auto const *source = parameter_of(schema_copy, "clock.source");
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(source->access, Access::read_write);
  ASSERT_EQ(source->choices.size(), 4U);
  EXPECT_EQ(source->choices[2].id, "gnss");
  EXPECT_EQ(source->choices[2].tag_value, "vendor:gnss");
  EXPECT_EQ(source->choices[3].tag_value, "vendor:user");
  EXPECT_EQ(parameter_of(dev().schema(), "clock.reference_rate")->access, Access::read);
  auto const initial = values({"clock.source", "clock.reference_rate"});
  EXPECT_EQ(std::get<std::string>(*find(initial, "clock.source")), "internal");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(initial, "clock.reference_rate"))) << "3010 with the internal source: no value";

  fake().clear_calls();
  auto const gnss = written({{Id{"clock.source"}, Value{std::string{"gnss"}}}});
  EXPECT_EQ(result_for(gnss, "clock.source").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetFrequencyReferenceSource(2)"));
  EXPECT_LT(position(fake().calls(), "DEVICE_Stop"), 0) << "nothing runs: no stop";
  EXPECT_EQ(fake().ref_source, v::FRS_GNSS);

  // nothing at the reference input: 3009, the source stays
  fake().ref_source = v::FRS_INTERNAL;
  auto const external = written({{Id{"clock.source"}, Value{std::string{"external"}}}});
  EXPECT_EQ(result_for(external, "clock.source").outcome, Outcome::rejected);
  EXPECT_NE(result_for(external, "clock.source").message.find("(3009)"), std::string::npos);
  EXPECT_EQ(std::get<std::string>(result_for(external, "clock.source").value), "internal");

  // no stored user setting: status 0 and the source stays
  auto const user = written({{Id{"clock.source"}, Value{std::string{"user"}}}});
  EXPECT_EQ(result_for(user, "clock.source").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::string>(result_for(user, "clock.source").value), "internal");

  Probe probe;
  ASSERT_TRUE(dev().run("store_reference", {}, probe).has_value());
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetFreqRefUserSetting(null)"));
  auto const stored = written({{Id{"clock.source"}, Value{std::string{"user"}}}});
  EXPECT_EQ(result_for(stored, "clock.source").outcome, Outcome::applied);

  fake().external_reference_present = true;
  auto const locked = written({{Id{"clock.source"}, Value{std::string{"external"}}}});
  EXPECT_EQ(result_for(locked, "clock.source").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values({"clock.reference_rate"}), "clock.reference_rate"), 10e6);

  EXPECT_EQ(result_for(written({{Id{"clock.source"}, Value{std::string{"nothing"}}}}), "clock.source").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(written({{Id{"clock.source"}, Value{true}}}), "clock.source").outcome, Outcome::rejected);
}

TEST_F(Rsa, ARsaGnssReceiverSystemAntennaAndCorrectionsReadAndWrite) {
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "gps.receiver")->access, Access::read_write);
  EXPECT_EQ(parameter_of(dev().schema(), "gnss.antenna_power")->access, Access::read_write);
  EXPECT_EQ(parameter_of(dev().schema(), "gnss.system")->choices.size(), 5U) << "GNSS_NOSYS is not offered";
  auto const off = values({"gps.receiver", "gnss.system"});
  EXPECT_FALSE(std::get<bool>(*find(off, "gps.receiver")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(off, "gnss.system")));

  // the vendor's 107 while the receiver is off
  auto const early = written({{Id{"gnss.system"}, Value{std::string{"gps"}}}});
  EXPECT_EQ(result_for(early, "gnss.system").outcome, Outcome::rejected);
  EXPECT_NE(result_for(early, "gnss.system").message.find("(107)"), std::string::npos);
  // 302 with the internal source and the receiver off
  auto const refused = written({{Id{"gnss.freq_correction"}, Value{std::string{"hold"}}}});
  EXPECT_EQ(result_for(refused, "gnss.freq_correction").outcome, Outcome::rejected);
  EXPECT_NE(result_for(refused, "gnss.freq_correction").message.find("(302)"), std::string::npos);

  fake().clear_calls();
  auto const switched_on = written({{Id{"gps.receiver"}, Value{true}}});
  EXPECT_EQ(result_for(switched_on, "gps.receiver").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "GNSS_SetEnable(1)"));
  EXPECT_TRUE(fake().gnss_enabled);
  auto const reported = [&](std::string_view id) {
    return std::ranges::any_of(switched_on.changed, [&](auto const &entry) { return entry.first == id; });
  };
  EXPECT_TRUE(reported("gps.receiver"));
  EXPECT_TRUE(reported("gnss.system")) << "the system reads gps_glonass once the receiver is on (bench)";
  EXPECT_EQ(std::get<std::string>(*find(values({"gnss.system"}), "gnss.system")), "gps_glonass");

  fake().clear_calls();
  auto const system = written({{Id{"gnss.system"}, Value{std::string{"beidou"}}}});
  EXPECT_EQ(result_for(system, "gnss.system").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "GNSS_SetSatSystem(5)"));
  EXPECT_EQ(std::get<std::string>(*find(values({"gnss.system"}), "gnss.system")), "beidou");

  fake().clear_calls();
  auto const mode = written({{Id{"gnss.freq_correction"}, Value{std::string{"phase_track"}}}, {Id{"gnss.time_align"}, Value{true}}});
  EXPECT_EQ(result_for(mode, "gnss.freq_correction").outcome, Outcome::applied);
  EXPECT_EQ(result_for(mode, "gnss.time_align").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetModeGnssFreqRefCorrection(3)"));
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetEnableGnssTimeRefAlign(1)"));
  fake().correction_state = v::GFRS_PHASETRACKING;
  fake().correction_quality = v::GFRQ_HIGH;
  fake().time_aligned = true;
  auto const status = values({"status.gnss_freq_correction", "status.gnss_freq_quality", "status.gnss_time_aligned", "gnss.freq_correction"});
  EXPECT_EQ(std::get<std::string>(*find(status, "status.gnss_freq_correction")), "phase_tracking");
  EXPECT_EQ(std::get<std::string>(*find(status, "status.gnss_freq_quality")), "high");
  EXPECT_TRUE(std::get<bool>(*find(status, "status.gnss_time_aligned")));
  EXPECT_EQ(std::get<std::string>(*find(status, "gnss.freq_correction")), "phase_track");
  EXPECT_FALSE(contains(fake().calls(), "GNSS_SetAntennaPower"));

  fake().clear_calls();
  auto const antenna = written({{Id{"gnss.antenna_power"}, Value{true}}});
  EXPECT_EQ(result_for(antenna, "gnss.antenna_power").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "GNSS_SetAntennaPower(1)"));
  EXPECT_TRUE(fake().gnss_power);
  EXPECT_EQ(result_for(written({{Id{"gnss.antenna_power"}, Value{false}}}), "gnss.antenna_power").outcome, Outcome::applied);

  EXPECT_EQ(result_for(written({{Id{"gps.receiver"}, Value{false}}}), "gps.receiver").outcome, Outcome::applied);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values({"gnss.system"}), "gnss.system")));
}

// The last sentence of a read wins; a sentence split across two reads is joined.
TEST_F(Rsa, ARsaPositionComesFromTheGgaSentencesOfTheNavMessageBuffer) {
  open();
  for(std::string_view const id : {"position.latitude", "position.longitude", "position.altitude", "position.fix", "position.satellites"}) {
    Schema const schema_copy = dev().schema(); // schema() returns a copy: keep it alive while a pointer into it is used
    auto const *parameter = parameter_of(schema_copy, id);
    ASSERT_NE(parameter, nullptr) << id;
    EXPECT_EQ(parameter->access, Access::read) << id;
    EXPECT_EQ(parameter->tag, "device.position") << id;
    EXPECT_FALSE(parameter->shapes_data) << id;
  }
  EXPECT_EQ(parameter_of(dev().schema(), "position.latitude")->unit, "°");
  EXPECT_EQ(parameter_of(dev().schema(), "position.altitude")->unit, "m");
  EXPECT_EQ(parameter_of(dev().schema(), "position.satellites")->type, Type::integer);
  auto const position_ids = std::vector<Id>{"position.latitude", "position.longitude", "position.altitude", "position.fix", "position.satellites"};

  fake().clear_calls();
  auto const idle = values(position_ids);
  EXPECT_FALSE(contains(fake().calls(), "GNSS_GetNavMessageData"));
  EXPECT_EQ(std::get<std::string>(*find(idle, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(idle, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(idle, "position.satellites")));

  fake().gnss_enabled = true;
  // quality 0: no fix
  fake().nav_bytes = "$GPGGA,235947.000,0000.0000,N,00000.0000,E,0,00,99.99,0.0,M,0.0,M,,*63\r\n";
  auto const none = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(none, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(none, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(none, "position.satellites")));

  // the NMEA example of the standard
  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
  auto const fixed = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(fixed, "position.fix")), "gps");
  EXPECT_NEAR(real(fixed, "position.latitude"), 48.0 + (7.038 / 60.0), 1e-9);
  EXPECT_NEAR(real(fixed, "position.longitude"), 11.0 + (31.0 / 60.0), 1e-9);
  EXPECT_DOUBLE_EQ(real(fixed, "position.altitude"), 545.4);
  EXPECT_EQ(std::get<std::int64_t>(*find(fixed, "position.satellites")), 8);
  Schema const schema_copy = dev().schema(); // schema() returns a copy: keep it alive while a pointer into it is used
  auto const *fix_parameter = parameter_of(schema_copy, "position.fix");
  ASSERT_NE(fix_parameter, nullptr);
  EXPECT_EQ(fix_parameter->choices.front().tag_value, "none");
  EXPECT_EQ(fix_parameter->choices[1].tag_value, "vendor:gps");

  // another talker and kind, a bad checksum and a partial line change nothing
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "gps");
  fake().nav_bytes = "$GPGLL,4916.45,N,12311.12,W,225444,A*31\r\n$GPGGA,134658.00,5106.9792,S,11402.3003,W,2,09,1.0,1048.47,M,-16.27,M,08,AAAA*00\r\n"
                     "$GPGGA,134658.00,5106.9792,S,114";
  EXPECT_DOUBLE_EQ(real(values(position_ids), "position.altitude"), 545.4);
  // the rest of the split sentence; the quality names dgps
  fake().nav_bytes = "02.3003,W,2,09,1.0,1048.47,M,-16.27,M,08,AAAA*7D\r\n";
  auto const joined = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(joined, "position.fix")), "dgps");
  EXPECT_NEAR(real(joined, "position.latitude"), -(51.0 + (6.9792 / 60.0)), 1e-9);
  EXPECT_NEAR(real(joined, "position.longitude"), -(114.0 + (2.3003 / 60.0)), 1e-9);
  EXPECT_DOUBLE_EQ(real(joined, "position.altitude"), 1048.47);
  EXPECT_EQ(std::get<std::int64_t>(*find(joined, "position.satellites")), 9);

  // the last sentence wins, and a GGA without a fix takes the fix away
  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n"
                     "$GNGGA,092750.000,5321.6802,N,00630.3372,W,1,8,1.03,61.7,M,55.2,M,,*68\r\n";
  auto const latest = values(position_ids);
  EXPECT_NEAR(real(latest, "position.latitude"), 53.0 + (21.6802 / 60.0), 1e-9);
  EXPECT_NEAR(real(latest, "position.longitude"), -(6.0 + (30.3372 / 60.0)), 1e-9);
  fake().nav_bytes = "$GPGGA,235947.000,0000.0000,N,00000.0000,E,0,00,99.99,0.0,M,0.0,M,,*63\r\n";
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "none");

  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "gps");
  fake().gnss_enabled = false;
  auto const gone = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(gone, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(gone, "position.latitude")));
}

TEST_F(Rsa, ARsaStatusPollReportsAPositionThatArrived) {
  fake().gnss_enabled = true;
  open();
  written({{Id{"continuous"}, Value{false}}});
  clock.advance(10s);
  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
  EXPECT_TRUE(dev().acquire(probe).has_value());
  auto const changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "gps");
  EXPECT_NE(find(changed[0].first, "position.latitude"), nullptr);
  EXPECT_EQ(find(changed[0].first, "gps.receiver"), nullptr) << "only what differs";
}

TEST_F(Rsa, ARsaReadsTheReferenceTimeSource) {
  open();
  EXPECT_EQ(std::get<std::string>(*find(values({"status.reference_time_source"}), "status.reference_time_source")), "system");
  fake().clear_calls();
  fake().reference_time = v::RTSRC_GNSS;
  EXPECT_EQ(std::get<std::string>(*find(values({"status.reference_time_source"}), "status.reference_time_source")), "gnss");
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"REFTIME_GetReferenceTimeSource"}));
  EXPECT_EQ(parameter_of(dev().schema(), "status.reference_time_source")->access, Access::read);
}

// The bench's device answers 3502.
TEST_F(Rsa, ARsaPowerRowsExistOnlyWhenPowerStatusAnswersAtOpen) {
  open();
  EXPECT_TRUE(contains(fake().calls(), "POWER_GetStatus"));
  for(auto const &parameter : dev().schema().parameters) {
    EXPECT_FALSE(parameter.id.starts_with("status.battery_") || parameter.id == "status.external_power") << parameter.id;
  }
  fake().clear_calls();
  values();
  EXPECT_FALSE(contains(fake().calls(), "POWER_GetStatus")) << "no power Get on a unit that answered 3502";
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));

  fake().power_status = v::noError;
  fake().power_info = v::POWER_INFO{.externalPowerPresent = true,
                                    .batteryPresent = true,
                                    .batteryChargeLevel = 73.5,
                                    .batteryCharging = true,
                                    .batteryOverTemperature = false,
                                    .batteryHardwareError = true};
  open();
  auto const all = values();
  EXPECT_TRUE(std::get<bool>(*find(all, "status.external_power")));
  EXPECT_TRUE(std::get<bool>(*find(all, "status.battery_present")));
  EXPECT_DOUBLE_EQ(real(all, "status.battery_level"), 73.5);
  EXPECT_TRUE(std::get<bool>(*find(all, "status.battery_charging")));
  EXPECT_FALSE(std::get<bool>(*find(all, "status.battery_over_temperature")));
  EXPECT_TRUE(std::get<bool>(*find(all, "status.battery_error")));
  EXPECT_EQ(parameter_of(dev().schema(), "status.battery_level")->unit, "%");
  fake().power_info.batteryChargeLevel = 20;
  EXPECT_DOUBLE_EQ(real(values({"status.battery_level"}), "status.battery_level"), 20.0);
  EXPECT_EQ(result_for(written({{Id{"status.battery_level"}, Value{1.0}}}), "status.battery_level").outcome, Outcome::rejected);
}

TEST_F(Rsa, ARsaPowerStatusOfAnotherFailureLeavesTheRowsOutAndADisconnectFailsTheOpen) {
  fake().power_status = 3603;
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "status.battery_present"), nullptr);
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));
  fake().power_status = 3101;
  auto const failed = open_device();
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::disconnected);
  ASSERT_TRUE(wait_until_released(30s));
}

} // namespace
