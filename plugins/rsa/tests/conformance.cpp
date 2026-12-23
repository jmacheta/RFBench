// The conformance suite on the RSA507A's offline device: the scripted fake of the vendor library (fake_rsa.hpp). The fake's
// call log is every vendor call with its arguments, and the fixture reads it.

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "fake_rsa.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace {

// A closed device's disconnect runs on a thread of its own, which calls the fake until it ends (rsa_device.cpp); the suite
// waits for it before the fake is reset or read, and when the test binary ends.
void settle() {
  if(rfbench::plugins::rsa::disconnect_pending()) { // an open device would be waited for to no end
    (void)rfbench::plugins::rsa::wait_until_released(std::chrono::seconds{5});
  }
}

class Settle final : public testing::Environment {
public:
  void TearDown() override { settle(); }
};

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::plugins::rsa::fake::fake;
using rfbench::plugins::rsa::fake::make_api;

// The getters of the vendor library and the connection calls: they read, or change nothing the user sees.
std::vector<rfbench::conformance::ReadOnlyCommand> read_only_commands() {
  std::vector<rfbench::conformance::ReadOnlyCommand> commands;
  commands.push_back({"DEVICE_Connect(1)", "the connection call; it changes no parameter"});
  commands.push_back({"SPECTRUM_GetTraceType(0)", "a getter of the vendor library"});
  commands.push_back({"SPECTRUM_GetTraceType(1)", "a getter of the vendor library"});
  commands.push_back({"SPECTRUM_GetTraceType(2)", "a getter of the vendor library"});
  for(char const *name : {"DEVICE_Disconnect",
                          "DEVICE_GetAPIVersion",
                          "DEVICE_Search",
                          "DEVICE_GetErrorString",
                          "DEVICE_GetEventStatus",
                          "DEVICE_GetInfo",
                          "DEVICE_GetOverTemperatureStatus",
                          "POWER_GetStatus",
                          "REFTIME_GetReferenceTimeSource",
                          "SPECTRUM_GetLimits",
                          "IQBLK_GetMinIQBandwidth",
                          "IQBLK_GetMaxIQBandwidth",
                          "IQSTREAM_GetMinAcqBandwidth",
                          "IQSTREAM_GetMaxAcqBandwidth",
                          "SPECTRUM_GetSettings",
                          "SPECTRUM_GetTraceInfo",
                          "ALIGN_GetAlignmentNeeded",
                          "ALIGN_GetWarmupStatus",
                          "CONFIG_GetAutoAttenuationEnable",
                          "CONFIG_GetCenterFreq",
                          "CONFIG_GetEnableGnssTimeRefAlign",
                          "CONFIG_GetExternalRefFrequency",
                          "CONFIG_GetFrequencyReferenceSource",
                          "CONFIG_GetMaxCenterFreq",
                          "CONFIG_GetMinCenterFreq",
                          "CONFIG_GetModeGnssFreqRefCorrection",
                          "CONFIG_GetReferenceLevel",
                          "CONFIG_GetRFAttenuator",
                          "CONFIG_GetRFPreampEnable",
                          "CONFIG_GetStatusGnssFreqRefCorrection",
                          "CONFIG_GetStatusGnssTimeRefAlign",
                          "GNSS_GetAntennaPower",
                          "GNSS_GetEnable",
                          "GNSS_GetHwInstalled",
                          "GNSS_GetNavMessageData",
                          "GNSS_GetSatSystem",
                          "TRIG_GetIFPowerTriggerLevel",
                          "TRIG_GetTriggerMode",
                          "TRIG_GetTriggerPositionPercent",
                          "TRIG_GetTriggerSource",
                          "TRIG_GetTriggerTransition",
                          "TRKGEN_GetEnable",
                          "TRKGEN_GetHwInstalled",
                          "TRKGEN_GetOutputLevel"}) {
    commands.push_back({name, "a getter of the vendor library"});
  }
  return commands;
}

std::vector<Fixture> fixtures() {
  static rfbench::device::SteadyClock const clock;
  [[maybe_unused]] static bool const settled = [] {
    testing::AddGlobalTestEnvironment(new Settle);
    return true;
  }();

  Fixture fixture;
  fixture.label = "rsa";
  fixture.name = "rsa";
  fixture.golden = "rsa";
  fixture.module = RFBENCH_UT_MODULE_RSA;
  fixture.open = [](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    settle();
    fake().reset();
    fake().settings.vbw = 1000.0; // the fake starts with VBW 0, outside the range the library reports
    return rfbench::plugins::rsa::open_rsa(make_api(), "B010676", host, progress, clock);
  };
  fixture.sent = [] {
    settle();
    return fake().calls();
  };
  fixture.read_only = read_only_commands();
  fixture.x_units = {{"spectrum", "Hz"}};
  fixture.shapes_data_deviations = {{"ref_level", true, "ref_level sets the input range"}};
  fixture.safe_writes = {
      {"attenuation.auto", Value{false}, std::nullopt, "an in-range write the device accepts"},
      {"attenuation", Value{10.0}, std::nullopt, "an in-range write the device accepts"},
      {"rbw", Value{100.0e3}, Value{1.0e12}, "an in-range write the device accepts"},
      {"ref_level", Value{-30.0}, std::nullopt, "an in-range write the device accepts"},
  };
  fixture.opt_outs = {{Check::stop, "cancel", "no long-running action: single_sweep arms and returns, align is not long-running"}};
  // The same fake switched to its IQ mode, so that the checks of an iq stream and its frames run on the plugin.
  Fixture iq_mode = fixture;
  iq_mode.label = "rsa_iq";
  iq_mode.golden = "";
  iq_mode.open = [open = fixture.open](Check check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    auto device = open(check, host, progress);
    if(device.has_value()) {
      EXPECT_TRUE((*device)->write({{"mode", Value{std::string{"iq"}}}}, progress).has_value());
    }
    return device;
  };
  iq_mode.x_units = {{"rx", "s"}};
  iq_mode.settings_sequence = 2; // the mode write
  iq_mode.level_unit = rfbench::conformance::LevelUnit{.unit = "dBm", .doc = "rsa.md: ref_level and the IQ samples are referred to dBm"};
  iq_mode.safe_writes = {{"iq.center", Value{200.0e6}, std::nullopt, "an in-range write the device accepts"}};
  iq_mode.opt_outs.push_back({Check::open_close, "", "the mode write of this fixture sends setters; open is checked by the rsa fixture"});

  // And in its DPX mode, with the spectrogram, so that the three streams and their 2-D frames run through the checks.
  Fixture dpx_mode = fixture;
  dpx_mode.label = "rsa_dpx";
  dpx_mode.golden = "";
  dpx_mode.open = [open = fixture.open](Check check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    auto device = open(check, host, progress);
    if(device.has_value()) {
      EXPECT_TRUE((*device)->write({{"mode", Value{std::string{"dpx"}}}}, progress).has_value());
      EXPECT_TRUE((*device)->write({{"dpx.spectrogram", Value{true}}}, progress).has_value());
    }
    return device;
  };
  dpx_mode.x_units = {{"spectrum", "Hz"}, {"persistence", "Hz"}, {"spectrogram", "Hz"}};
  dpx_mode.settings_sequence = 3; // the two writes
  dpx_mode.level_unit = rfbench::conformance::LevelUnit{.unit = "dBm", .doc = "rsa.md: ref_level and the DPX levels are in dBm"};
  dpx_mode.safe_writes = {
      {"sweep.span", Value{20.0e6}, Value{1.0e12}, "the device accepts it and coerces out-of-range values"},
      {"dpx.persistence", Value{2.0}, Value{1.0e9}, "the device accepts it and coerces out-of-range values"},
  };
  dpx_mode.opt_outs.push_back({Check::open_close, "", "the mode write of this fixture sends setters; open is checked by the rsa fixture"});

  return {fixture, iq_mode, dpx_mode};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
