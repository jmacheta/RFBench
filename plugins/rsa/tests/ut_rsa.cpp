#include "rsa_fixture.hpp"

namespace {

using namespace rsa_test;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using fake::fake;

TEST_F(Rsa, TheRsaModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_RSA);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "rsa");
  EXPECT_TRUE((*library)->driver().discover(DiscoveryContext{}).empty());
}

TEST_F(Rsa, ARsaIsDiscoveredByVendorAndProductString) {
  RsaDriver driver;
  auto context = usb_context({rsa_usb()});
  auto found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "rsa:B010676");
  EXPECT_EQ(found[0].label, "Tektronix RSA507A B010676");
  EXPECT_EQ(found[0].serial, "B010676");
  EXPECT_FALSE(found[0].in_use);

  context = usb_context({transport::UsbDevice{.vendor_id = 0x1234, .product_id = 0xa500, .serial = "X1", .product = "RSA507A", .manufacturer = ""},
                         rsa_usb("X2", "Other"), rsa_usb("", "RSA507A"),
                         transport::UsbDevice{.vendor_id = 0x0699, .product_id = 0x1111, .serial = "X3", .product = "RSA306B", .manufacturer = ""}});
  found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U) << "the product ID is not matched: RSA306B on 0699:1111 is an RSA";
  EXPECT_EQ(found[0].address, "rsa:X3");

  context = usb_context({rsa_usb(), rsa_usb()});
  context.configured = {"rsa:B010676", "rsa:NOTTHERE"};
  found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U) << "a serial twice or configured and found is listed once; a configured one sysfs lacks is not listed";
  EXPECT_EQ(found[0].address, "rsa:B010676");
}

TEST_F(Rsa, ARsaInUseFollowsTheContextAndEveryClaimPhase) {
  RsaDriver driver;
  auto const in_use = [&] {
    auto found = driver.discover(usb_context({rsa_usb()}));
    return found.size() == 1 && found[0].in_use;
  };
  EXPECT_FALSE(in_use());
  auto context = usb_context({rsa_usb()});
  context.open = {"rsa:B010676"};
  EXPECT_TRUE(driver.discover(context)[0].in_use);

  fake().gate("DEVICE_Connect");
  auto connecting = std::async(std::launch::async, [&] { return open_device(); });
  ASSERT_TRUE(wait_for([] { return fake().count_of("DEVICE_Connect") == 1; }));
  EXPECT_TRUE(in_use()) << "connecting";
  fake().release("DEVICE_Connect");
  auto opened = connecting.get();
  ASSERT_TRUE(opened.has_value());
  device = std::move(*opened);
  EXPECT_TRUE(in_use()) << "connected";

  fake().gate("DEVICE_Disconnect");
  device.reset();
  EXPECT_TRUE(in_use()) << "disconnecting";
  fake().release("DEVICE_Disconnect");
  ASSERT_TRUE(wait_until_released(30s));
  EXPECT_FALSE(in_use());
}

TEST_F(Rsa, ARsaDiscoveryCallsNoVendorFunctionAndNeverLoadsTheLibrary) {
  int loads = 0;
  RsaDriver driver{[&]() -> Result<Api> {
                     ++loads;
                     return fake::make_api();
                   },
                   [] { return std::vector<transport::UsbDevice>{rsa_usb()}; }};
  auto context = usb_context({rsa_usb()});
  context.configured = {"rsa:B010676"};
  EXPECT_EQ(driver.discover(context).size(), 1U);
  EXPECT_EQ(loads, 0);
  EXPECT_TRUE(fake().calls().empty());
}

TEST_F(Rsa, ARsaMissingLibraryIsUnsupportedAndNamesEveryCandidate) {
  auto loaded = load_vendor_library({"/nonexistent/one/libRSA_API.so", "/nonexistent/two/libRSA_API.so"});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, Code::unsupported);
  EXPECT_NE(loaded.error().message.find("/nonexistent/one/"), std::string::npos) << loaded.error().message;
  EXPECT_NE(loaded.error().message.find("/nonexistent/two/"), std::string::npos) << loaded.error().message;
  EXPECT_NE(loaded.error().message.find("install it from tek.com"), std::string::npos);

  int dummy = 0;
  auto const missing = resolve_api([&](char const *name) -> void * { return std::string{name} == "TRKGEN_SetEnable" ? nullptr : &dummy; });
  ASSERT_FALSE(missing.has_value());
  EXPECT_NE(missing.error().find("TRKGEN_SetEnable"), std::string::npos);
  EXPECT_TRUE(resolve_api([&](char const *) -> void * { return &dummy; }).has_value());

  int loads = 0;
  bool fail_load = true;
  RsaDriver driver{[&]() -> Result<Api> {
                     ++loads;
                     if(fail_load) {
                       return std::unexpected{Error{.code = Code::unsupported, .message = "no library", .id = {}}};
                     }
                     return fake::make_api();
                   },
                   [] { return std::vector<transport::UsbDevice>{rsa_usb()}; }};
  EXPECT_EQ(driver.open("rsa:B010676", host, probe).error().code, Code::unsupported);
  EXPECT_EQ(driver.open("rsa:B010676", host, probe).error().code, Code::unsupported);
  EXPECT_EQ(loads, 2) << "a failed load is tried again";
  fail_load = false;
  auto first = driver.open("rsa:B010676", host, probe);
  ASSERT_TRUE(first.has_value()) << first.error().message;
  first->reset();
  ASSERT_TRUE(wait_until_released(30s));
  auto second = driver.open("rsa:B010676", host, probe);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(loads, 3) << "a successful load is kept";
}

TEST_F(Rsa, ARsaRefusesLibraryVersion2_0_0096) {
  fake().version = "2.0.0096";
  auto opened = open_device();
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::unsupported);
  EXPECT_NE(opened.error().message.find("2.0.0096 is not supported"), std::string::npos);
  EXPECT_FALSE(claimed_serial().has_value());
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DEVICE_GetAPIVersion"}));
  fake().version = "5.6.0295";
  EXPECT_TRUE(open_device().has_value());
}

TEST_F(Rsa, ARsaOpensIntoTheAnalyzer) {
  open();
  std::vector<std::string> const expected = {"DEVICE_GetAPIVersion",
                                             "DEVICE_Search",
                                             "DEVICE_Connect",
                                             "DEVICE_GetInfo",
                                             "TRKGEN_GetHwInstalled",
                                             "GNSS_GetHwInstalled",
                                             "CONFIG_GetMinCenterFreq",
                                             "CONFIG_GetMaxCenterFreq",
                                             "SPECTRUM_GetLimits",
                                             "IQBLK_GetMinIQBandwidth",
                                             "IQBLK_GetMaxIQBandwidth",
                                             "IQSTREAM_GetMinAcqBandwidth",
                                             "IQSTREAM_GetMaxAcqBandwidth",
                                             "CONFIG_GetCenterFreq",
                                             "SPECTRUM_GetSettings",
                                             "CONFIG_GetReferenceLevel",
                                             "CONFIG_GetAutoAttenuationEnable",
                                             "CONFIG_GetRFAttenuator",
                                             "CONFIG_GetRFPreampEnable",
                                             "SPECTRUM_GetTraceType",
                                             "SPECTRUM_GetTraceType",
                                             "SPECTRUM_GetTraceType",
                                             "TRIG_GetTriggerMode",
                                             "TRIG_GetTriggerSource",
                                             "TRIG_GetTriggerTransition",
                                             "TRIG_GetIFPowerTriggerLevel",
                                             "TRIG_GetTriggerPositionPercent",
                                             "TRKGEN_GetEnable",
                                             "DEVICE_GetOverTemperatureStatus",
                                             "ALIGN_GetWarmupStatus",
                                             "ALIGN_GetAlignmentNeeded",
                                             "GNSS_GetAntennaPower",
                                             "CONFIG_GetFrequencyReferenceSource",
                                             "CONFIG_GetExternalRefFrequency",
                                             "GNSS_GetEnable",
                                             "CONFIG_GetModeGnssFreqRefCorrection",
                                             "CONFIG_GetStatusGnssFreqRefCorrection",
                                             "CONFIG_GetEnableGnssTimeRefAlign",
                                             "CONFIG_GetStatusGnssTimeRefAlign",
                                             "REFTIME_GetReferenceTimeSource",
                                             "POWER_GetStatus"};
  EXPECT_EQ(names(fake().calls()), expected);
  auto const calls = fake().calls();
  EXPECT_EQ(calls[2], "DEVICE_Connect(1)");
  EXPECT_EQ(dev().schema().device_label, "Tektronix RSA507A B010676 (firmware FW 3.4)");
  EXPECT_EQ(written({{Id{"continuous"}, Value{true}}}).settings_sequence, 1U);
  EXPECT_EQ(claimed_serial(), (std::optional<std::string>{serial}));
}

TEST_F(Rsa, ARsaOpenSwitchesNoOutputOff) {
  fake().generator_on = true;
  fake().gnss_power_on = true;
  open();
  auto const calls = fake().calls();
  EXPECT_FALSE(contains(calls, "TRKGEN_SetEnable"));
  EXPECT_FALSE(contains(calls, "GNSS_SetAntennaPower"));
  EXPECT_TRUE(fake().generator_on);
  EXPECT_TRUE(fake().gnss_power);
  auto const all = values();
  EXPECT_TRUE(std::get<bool>(*find(all, "generator.output")));
  EXPECT_TRUE(std::get<bool>(*find(all, "gnss.antenna_power")));
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));
}

TEST_F(Rsa, ARsaWithoutGeneratorAndGnssOpensWithoutTheirCallsAndRows) {
  fake().generator_installed = false;
  fake().gnss_installed = false;
  open();
  auto const calls = fake().calls();
  EXPECT_FALSE(contains(calls, "TRKGEN_SetEnable"));
  EXPECT_FALSE(contains(calls, "TRKGEN_GetEnable"));
  EXPECT_FALSE(contains(calls, "GNSS_SetAntennaPower"));
  EXPECT_FALSE(contains(calls, "GNSS_GetAntennaPower"));
  for(auto const &parameter : dev().schema().parameters) {
    EXPECT_FALSE(parameter.id.starts_with("generator.") || parameter.id.starts_with("gnss.") || parameter.id.starts_with("gps.") ||
                 parameter.id.starts_with("position.") || parameter.id.starts_with("status.gnss_"))
        << parameter.id;
  }
  EXPECT_FALSE(contains(calls, "GNSS_GetEnable"));
  EXPECT_FALSE(contains(calls, "CONFIG_GetModeGnssFreqRefCorrection"));
  EXPECT_FALSE(contains(calls, "GNSS_GetNavMessageData"));
  EXPECT_NE(parameter_of(dev().schema(), "clock.source"), nullptr) << "the reference source is no GNSS function";
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetEnable")) << "no generator call on the close thread either";
}

TEST_F(Rsa, ARsaSecondOpenIsBusyAndNamesTheOpenSerial) {
  open();
  fake().devices.push_back({"OTHER1", "RSA507A", 2});
  auto second = open_device("OTHER1");
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, Code::busy);
  EXPECT_NE(second.error().message.find(serial), std::string::npos);
  EXPECT_EQ(fake().count_of("DEVICE_Connect"), 1);
}

TEST_F(Rsa, ARsaFailedOpenReleasesTheClaimAndDisconnectsWhenItCameAfterTheConnect) {
  auto unknown = open_device("NOSUCH");
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::disconnected);
  EXPECT_NE(unknown.error().message.find("no RSA with the serial number NOSUCH"), std::string::npos);
  EXPECT_FALSE(claimed_serial().has_value());
  EXPECT_EQ(fake().count_of("DEVICE_Connect"), 0);

  fake().fail("DEVICE_Connect", 3004);
  auto refused = open_device();
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::device_error);
  EXPECT_FALSE(claimed_serial().has_value());
  EXPECT_EQ(fake().count_of("DEVICE_Disconnect"), 0) << "no connection to close";

  fake().info_serial = "SOMEONEELSE";
  auto other = open_device();
  ASSERT_FALSE(other.has_value());
  EXPECT_EQ(other.error().code, Code::device_error);
  EXPECT_NE(other.error().message.find("SOMEONEELSE"), std::string::npos);
  EXPECT_NE(other.error().message.find(serial), std::string::npos);
  ASSERT_TRUE(wait_until_released(30s));
  EXPECT_EQ(fake().count_of("DEVICE_Disconnect"), 1);
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetEnable")) << "before the outputs step no generator call is made";

  RsaDriver driver{[] -> Result<Api> { return fake::make_api(); }, [] { return std::vector<transport::UsbDevice>{rsa_usb()}; }};
  auto option = driver.open("rsa:B010676?speed=fast", host, probe);
  ASSERT_FALSE(option.has_value());
  EXPECT_EQ(option.error().code, Code::invalid_argument);
  EXPECT_NE(option.error().message.find("speed"), std::string::npos);
  auto absent = driver.open("rsa:ZZZ", host, probe);
  EXPECT_EQ(absent.error().code, Code::disconnected) << "sysfs shows no such RSA";
}

bool busy_noted(Probe const &probe, std::string_view note) {
  return wait_for([&] { return std::ranges::any_of(probe.busy(), [&](auto const &entry) { return entry.second == note; }); });
}

TEST_F(Rsa, ARsaOpenReportsBusyForTheConnectAndTheWaitForThePreviousDisconnect) {
  open();
  fake().gate("DEVICE_Disconnect");
  device.reset();
  ASSERT_TRUE(wait_for([] { return fake().count_of("DEVICE_Disconnect") == 1; }));

  Probe waiting;
  auto opening = std::async(std::launch::async, [&] { return open_rsa(fake::make_api(), serial, host, waiting, clock); });
  ASSERT_TRUE(busy_noted(waiting, "waiting for the previous disconnect"));
  EXPECT_EQ(fake().count_of("DEVICE_Search"), 1) << "only the first open searched";
  fake().release("DEVICE_Disconnect");
  auto opened = opening.get();
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  EXPECT_TRUE(std::ranges::any_of(waiting.busy(), [](auto const &entry) { return entry.second == "connecting to the analyzer"; }));
  EXPECT_GE(waiting.not_busy_count(), 2);

  fake().gate("DEVICE_Disconnect");
  device.reset();
  ASSERT_TRUE(wait_for([] { return fake().count_of("DEVICE_Disconnect") == 2; }));
  Probe cancelling;
  std::atomic<bool> stop{false};
  cancelling.script([&] { return stop ? StopReason::cancel : StopReason::none; });
  auto cancelled = std::async(std::launch::async, [&] { return open_rsa(fake::make_api(), serial, host, cancelling, clock); });
  ASSERT_TRUE(busy_noted(cancelling, "waiting for the previous disconnect"));
  stop = true;
  auto const cancel_result = cancelled.get();
  ASSERT_FALSE(cancel_result.has_value());
  EXPECT_EQ(cancel_result.error().code, Code::cancelled);
  EXPECT_GE(cancelling.not_busy_count(), 1);

  // busy after 30 s on the injected clock
  Probe patient;
  auto timed_out = std::async(std::launch::async, [&] { return open_rsa(fake::make_api(), serial, host, patient, clock); });
  ASSERT_TRUE(busy_noted(patient, "waiting for the previous disconnect"));
  clock.advance(31s);
  auto const timeout_result = timed_out.get();
  ASSERT_FALSE(timeout_result.has_value());
  EXPECT_EQ(timeout_result.error().code, Code::busy);
  EXPECT_NE(timeout_result.error().message.find("has not finished"), std::string::npos);
  fake().release("DEVICE_Disconnect");
}

TEST_F(Rsa, ARsaCloseReturnsBeforeTheDisconnectEndsAndRunsStopDisconnectOnTheThread) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().gate("DEVICE_Disconnect");
  fake().clear_calls();
  auto const started = std::chrono::steady_clock::now();
  device.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - started, rfbench::test_support::latency(200ms)) << "close does not wait for the disconnect";
  ASSERT_TRUE(wait_for([] { return fake().count_of("DEVICE_Disconnect") == 1; }));
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DEVICE_Stop", "DEVICE_Disconnect"}));
  EXPECT_FALSE(wait_until_released(5ms));
  RsaDriver driver; // what a plugin host asks before it ends
  EXPECT_FALSE(static_cast<Driver &>(driver).wait_until_released(5ms));
  EXPECT_EQ(claimed_serial(), (std::optional<std::string>{serial}));
  fake().release("DEVICE_Disconnect");
  EXPECT_TRUE(wait_until_released(30s));
  EXPECT_FALSE(claimed_serial().has_value());

  // a device that never ran is not stopped
  open();
  fake().clear_calls();
  device.reset();
  ASSERT_TRUE(wait_until_released(30s));
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DEVICE_Disconnect"}));
}

} // namespace
