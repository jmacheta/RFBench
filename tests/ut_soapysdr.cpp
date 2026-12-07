// The SoapySDR driver's addresses, profiles and transmit tone, which need no device; the shipped profiles must parse.
#include <cmath>
#include <complex>
#include <fstream>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "soapysdr_profile.hpp"

namespace {

using rfbench::soapysdr::Arguments;

/**
 * Reads a shipped profile.
 *
 * @param name the file name
 *
 * @return the text
 */
[[nodiscard]] std::string shipped(std::string const &name) {
  std::ifstream file{std::string{RFBENCH_SOAPYSDR_PROFILES} + "/" + name};
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

} // namespace

TEST(SoapySdr, ParsesAddresses) {
  auto const pluto = rfbench::soapysdr::parse_address("soapy:driver=plutosdr,uri=ip:libre.local");
  ASSERT_TRUE(pluto.has_value()) << pluto.error();
  EXPECT_EQ(*pluto, (Arguments{{"driver", "plutosdr"}, {"uri", "ip:libre.local"}}));
  auto const lime = rfbench::soapysdr::parse_address("soapy:driver=lime,serial=0009070602503135,channel=1");
  ASSERT_TRUE(lime.has_value());
  EXPECT_EQ(lime->at("channel"), "1");
  EXPECT_FALSE(rfbench::soapysdr::parse_address("tinysa:/dev/ttyACM1").has_value());
  EXPECT_FALSE(rfbench::soapysdr::parse_address("soapy:serial=1").has_value()); // no driver
  EXPECT_FALSE(rfbench::soapysdr::parse_address("soapy:driver=lime,serial").has_value());
  EXPECT_FALSE(rfbench::soapysdr::parse_address("soapy:driver=lime,=1").has_value());
  EXPECT_FALSE(rfbench::soapysdr::parse_address("soapy:driver=lime,channel=x").has_value());
}

TEST(SoapySdr, MakesAddressesOfEnumeratedDevices) {
  using rfbench::soapysdr::make_address;
  EXPECT_EQ(make_address({{"driver", "lime"},
                          {"serial", "0009070602503135"},
                          {"label", "LimeSDR-USB [USB 3.0] 9070602503135"},
                          {"media", "USB 3.0"},
                          {"addr", "1d50:6108"}}),
            "soapy:driver=lime,serial=0009070602503135");
  EXPECT_EQ(make_address({{"driver", "plutosdr"}, {"device", "PlutoSDR"}, {"label", "PlutoSDR #0 usb:3.27.5"}, {"uri", "usb:3.27.5"}}),
            "soapy:driver=plutosdr,uri=usb:3.27.5");
  EXPECT_EQ(make_address({{"driver", "audio"}, {"device_id", "2"}, {"label", "Sound card"}}), "soapy:driver=audio,device_id=2");
  EXPECT_EQ(make_address({{"driver", "remote"}, {"remote", "tcp://host:55132"}, {"remote:driver", "rtlsdr"}, {"serial", "7"}, {"label", "x"}}),
            "soapy:driver=remote,remote=tcp://host:55132,remote:driver=rtlsdr,serial=7");
}

TEST(SoapySdr, ParsesAProfileWithItsHardwareOverrides) {
  constexpr std::string_view text = R"({
    "vendor": "Maker", "sample_rates_hz": [4e6, 2e6], "gain_db": 20, "dc_offset_auto": false, "calibration": "instrument",
    "full_scale": 2.0, "level_accuracy_db": 1.5, "hidden_settings": ["A", "B"], "stream_latency_s": 0.3,
    "antennas": [{"min_hz": 0, "max_hz": 1e9, "antenna": "LOW"}, {"min_hz": 1e9, "max_hz": 6e9, "antenna": "HIGH"}],
    "hardware": {"Box-2": {"gain_db": 30, "antennas": [{"min_hz": 0, "max_hz": 6e9, "antenna": "WIDE"}]}}
  })";
  auto const generic = rfbench::soapysdr::parse_profile(text, "Box-1");
  ASSERT_TRUE(generic.has_value()) << generic.error();
  EXPECT_EQ(generic->vendor, "Maker");
  EXPECT_EQ(generic->sample_rates_hz, (std::vector<double>{4e6, 2e6}));
  EXPECT_EQ(generic->gain_db, 20.0);
  EXPECT_EQ(generic->dc_offset_auto, false);
  EXPECT_EQ(generic->calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(generic->full_scale, 2.0);
  EXPECT_EQ(generic->level_accuracy_db, 1.5);
  EXPECT_EQ(generic->hidden_settings, (std::vector<std::string>{"A", "B"}));
  EXPECT_EQ(generic->stream_latency_s, 0.3);
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->antennas, 100e6), "LOW");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->antennas, 1e9), "HIGH");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->antennas, 7e9), std::nullopt);
  auto const box2 = rfbench::soapysdr::parse_profile(text, "Box-2");
  ASSERT_TRUE(box2.has_value());
  EXPECT_EQ(box2->gain_db, 30.0);
  EXPECT_EQ(box2->vendor, "Maker");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(box2->antennas, 3e9), "WIDE");
}

TEST(SoapySdr, AnEmptyProfileKeepsTheDefaults) {
  auto const profile = rfbench::soapysdr::parse_profile("{}", "");
  ASSERT_TRUE(profile.has_value());
  EXPECT_EQ(profile->calibration, RFBENCH_CALIBRATION_RELATIVE);
  EXPECT_EQ(profile->full_scale, 1.0);
  EXPECT_TRUE(std::isnan(profile->level_accuracy_db));
  EXPECT_FALSE(profile->gain_db.has_value());
  EXPECT_TRUE(profile->sample_rates_hz.empty());
  EXPECT_TRUE(std::isnan(profile->usable_bandwidth_fraction));
  EXPECT_TRUE(std::isnan(profile->settle_time_s));
  EXPECT_FALSE(profile->stream_latency_s.has_value());
  EXPECT_FALSE(profile->tx_full_scale_dbm.has_value()) << "the transmit level is unknown without the profile's fact";
  EXPECT_TRUE(profile->tx_antennas.empty());
}

TEST(SoapySdr, ParsesTheTransmitFactsIncludingTheirOverrides) {
  constexpr std::string_view text = R"({
    "tx_full_scale_dbm": 12.5,
    "tx_antennas": [{"min_hz": 0, "max_hz": 1e9, "antenna": "BAND1"}, {"min_hz": 1e9, "max_hz": 6e9, "antenna": "BAND2"}],
    "hardware": {"Box-2": {"tx_full_scale_dbm": 0, "tx_antennas": [{"min_hz": 0, "max_hz": 6e9, "antenna": "TX"}]}}
  })";
  auto const generic = rfbench::soapysdr::parse_profile(text, "Box-1");
  ASSERT_TRUE(generic.has_value()) << generic.error();
  EXPECT_EQ(generic->tx_full_scale_dbm, 12.5);
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->tx_antennas, 100e6), "BAND1");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->tx_antennas, 2.4e9), "BAND2");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(generic->tx_antennas, 7e9), std::nullopt);
  auto const box2 = rfbench::soapysdr::parse_profile(text, "Box-2");
  ASSERT_TRUE(box2.has_value());
  EXPECT_EQ(box2->tx_full_scale_dbm, 0.0);
  EXPECT_EQ(rfbench::soapysdr::antenna_for(box2->tx_antennas, 3e9), "TX");
  EXPECT_FALSE(rfbench::soapysdr::parse_profile(R"({"tx_antennas": [{"min_hz": 0}]})", "").has_value());
}

TEST(SoapySdr, TheTransmitToneIsWhatTheDriverPromises) {
  using rfbench::soapysdr::tx_tone_fill;
  using rfbench::soapysdr::tx_tone_offset_hz;
  EXPECT_EQ(tx_tone_offset_hz(2e6), 250e3) << "an eighth of the sample rate, away from the LO's leakage and the IQ image";
  std::vector<std::complex<float>> samples(2 * rfbench::soapysdr::tx_tone_period);
  tx_tone_fill(samples);
  EXPECT_EQ(samples.front(), std::complex<float>(0.5F, 0.0F));
  EXPECT_EQ(samples[rfbench::soapysdr::tx_tone_period], samples.front()) << "the period repeats, so every block of the writer is alike";
  std::complex<double> correlation{};
  double power = 0.0;
  for(std::size_t index = 0; index < samples.size(); ++index) {
    EXPECT_NEAR(std::abs(samples[index]), 0.5, 1e-6) << "a constant amplitude";
    auto const twiddle = std::exp(
        std::complex<double>{0.0, -2.0 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(rfbench::soapysdr::tx_tone_period)});
    correlation += static_cast<std::complex<double>>(samples[index]) * twiddle; // only the tone's own frequency survives
    power += std::norm(samples[index]);
  }
  EXPECT_GT(std::abs(correlation), 0.9 * static_cast<double>(samples.size()) * 0.5)
      << "one tone, at a period of " << rfbench::soapysdr::tx_tone_period;
  EXPECT_NEAR(power / static_cast<double>(samples.size()), 0.25, 1e-6) << "a quarter of full scale in power";
}

TEST(SoapySdr, MapsTheTransmitLevelToTheGainAndBack) {
  using rfbench::soapysdr::tx_tone_gain_db;
  using rfbench::soapysdr::tx_tone_level_dbm;
  EXPECT_NEAR(tx_tone_level_dbm(30.0, 30.0, 10.0), 10.0 + (20.0 * std::log10(0.5)), 1e-9) << "the full-scale fact, minus the tone's power";
  EXPECT_NEAR(tx_tone_level_dbm(20.0, 30.0, 10.0), tx_tone_level_dbm(30.0, 30.0, 10.0) - 10.0, 1e-9) << "one dB of gain, one dB of level";
  EXPECT_NEAR(tx_tone_gain_db(tx_tone_level_dbm(17.5, 30.0, 10.0), 30.0, 10.0), 17.5, 1e-9);
  EXPECT_NEAR(tx_tone_level_dbm(tx_tone_gain_db(-20.0, 30.0, 10.0), 30.0, 10.0), -20.0, 1e-9);
}

TEST(SoapySdr, RefusesMalformedProfiles) {
  using rfbench::soapysdr::parse_profile;
  EXPECT_FALSE(parse_profile("not json", "").has_value());
  EXPECT_FALSE(parse_profile("[]", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"gain": 3})", "").has_value()) << "an unknown member is a typo";
  EXPECT_FALSE(parse_profile(R"({"gain_db": "high"})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"calibration": "user"})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"full_scale": 0})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"usable_bandwidth_fraction": 1.5})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"dc_exclusion_hz": -1})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"stream_latency_s": -1})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"stream_latency_s": "slow"})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"hidden_settings": "A"})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"antennas": [{"min_hz": 0}]})", "").has_value());
  EXPECT_FALSE(parse_profile(R"({"hardware": {"X": {"hardware": {}}}})", "X").has_value());
}

TEST(SoapySdr, TheShippedProfilesParse) {
  auto const lime = rfbench::soapysdr::parse_profile(shipped("lime.json"), "LimeSDR-USB");
  ASSERT_TRUE(lime.has_value()) << lime.error();
  EXPECT_EQ(lime->calibration, RFBENCH_CALIBRATION_RELATIVE);
  EXPECT_FALSE(lime->sample_rates_hz.empty());
  EXPECT_EQ(rfbench::soapysdr::antenna_for(lime->antennas, 100e6), "LNAW");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(lime->antennas, 2.4e9), "LNAW");
  EXPECT_EQ(lime->hidden_settings, (std::vector<std::string>{"SAVE_CONFIG", "LOAD_CONFIG"}));
  EXPECT_EQ(lime->usable_bandwidth_fraction, 0.8);
  EXPECT_EQ(lime->settle_time_s, 0.002);
  EXPECT_EQ(lime->tx_full_scale_dbm, 10.0);
  EXPECT_EQ(rfbench::soapysdr::antenna_for(lime->tx_antennas, 100e6), "BAND1");
  EXPECT_EQ(rfbench::soapysdr::antenna_for(lime->tx_antennas, 2.4e9), "BAND2");
  auto const pluto = rfbench::soapysdr::parse_profile(shipped("plutosdr.json"), "ADALM-PLUTO");
  ASSERT_TRUE(pluto.has_value()) << pluto.error();
  EXPECT_FALSE(pluto->sample_rates_hz.empty());
  EXPECT_EQ(pluto->tx_full_scale_dbm, 7.0);
  EXPECT_EQ(pluto->stream_latency_s, 0.15) << "the LibreSDR over USB holds about 130 ms of samples";
  EXPECT_FALSE(lime->stream_latency_s.has_value()) << "the LimeSDR's latency is unknown, and its module does not tell one";
}

TEST(SoapySdr, WritesAndReadsTheTextOfASetting) {
  using rfbench::soapysdr::setting_text;
  using rfbench::soapysdr::setting_value;
  rfbench::driver::ValueText texts;
  EXPECT_EQ(setting_text(setting_value(texts, RFBENCH_VALUE_BOOL, "true")), "true");
  EXPECT_FALSE(setting_value(texts, RFBENCH_VALUE_BOOL, "false").boolean);
  EXPECT_TRUE(setting_value(texts, RFBENCH_VALUE_BOOL, "1").boolean);
  EXPECT_EQ(setting_value(texts, RFBENCH_VALUE_INTEGER, "-4").integer, -4);
  EXPECT_EQ(setting_value(texts, RFBENCH_VALUE_INTEGER, "many").integer, 0);
  EXPECT_EQ(setting_value(texts, RFBENCH_VALUE_NUMBER, "-1.000000").number, -1.0);
  EXPECT_TRUE(std::isnan(setting_value(texts, RFBENCH_VALUE_NUMBER, "").number));
  EXPECT_STREQ(setting_value(texts, RFBENCH_VALUE_CHOICE, "LNAW").text, "LNAW");
  EXPECT_EQ(setting_text(setting_value(texts, RFBENCH_VALUE_NUMBER, "0.5")), "0.5");
  EXPECT_EQ(setting_text(setting_value(texts, RFBENCH_VALUE_INTEGER, "16")), "16");
  EXPECT_EQ(setting_text(setting_value(texts, RFBENCH_VALUE_TEXT, "file.cfg")), "file.cfg");
  EXPECT_EQ(std::string{setting_value(texts, RFBENCH_VALUE_TEXT, std::string(300, 'x')).text}.size(), 300U) << "the whole text is kept";
}
