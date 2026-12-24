// The rsa plugin on the scripted fake of the vendor library: statuses and values are scripted and every call is logged
// with its arguments. No test needs the analyzer.

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <mutex>
#include <ranges>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/plugin.hpp"

#include "fake_rsa.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using std::views::enumerate;
using SteadyTime = std::chrono::steady_clock::time_point;
using fake::fake;
namespace v = rfbench::plugins::rsa::vendor;

constexpr char const *serial = "B010676";
constexpr std::array<char const *, 7> acquisition_flag_ids_for_test = {"status.adc_overrange", "status.ref_osc_unlock",  "status.low_supply",
                                                                       "status.data_lost",     "status.event_overrange", "status.event_trigger",
                                                                       "status.event_1pps"};

// Records what the plugin tells its caller; stop_requested follows a script.
class Probe final : public Sink {
public:
  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    reported_fractions.push_back(fraction);
    reported_notes.emplace_back(note);
  }
  void busy_until(SteadyTime end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    busy_announcements.emplace_back(end, std::string{note});
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    std::function<StopReason()> script;
    {
      std::scoped_lock const lock{mutex};
      script = stop_script;
    }
    return script ? script() : StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    reported_changes.emplace_back(std::move(values), sequence);
  }
  void schema_changed() override {}

  void script(std::function<StopReason()> script) {
    std::scoped_lock const lock{mutex};
    stop_script = std::move(script);
  }
  // pause once that many frames have arrived in total
  void pause_after_frames(std::size_t count) {
    script([this, count] { return frames().size() >= count ? StopReason::pause : StopReason::none; });
  }
  // pause once the fake has seen that many waits since the log was cleared
  void pause_after_waits(int count) {
    script([count] { return fake().count_of("SPECTRUM_WaitForTraceReady") >= count ? StopReason::pause : StopReason::none; });
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return reported_fractions;
  }
  [[nodiscard]] std::vector<std::string> report_notes() const {
    std::scoped_lock const lock{mutex};
    return reported_notes;
  }
  [[nodiscard]] std::vector<std::pair<SteadyTime, std::string>> busy() const {
    std::scoped_lock const lock{mutex};
    return busy_announcements;
  }
  [[nodiscard]] int not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> changed_values() const {
    std::scoped_lock const lock{mutex};
    return reported_changes;
  }

private:
  mutable std::mutex mutex;
  std::function<StopReason()> stop_script;
  std::vector<Frame> received_frames;
  std::vector<double> reported_fractions;
  std::vector<std::string> reported_notes;
  std::vector<std::pair<SteadyTime, std::string>> busy_announcements;
  std::vector<std::pair<Values, std::uint64_t>> reported_changes;
  int not_busy_calls = 0;
};

class LogHost final : public Host {
public:
  void log(Level level, std::string message) override {
    std::scoped_lock const lock{mutex};
    messages.emplace_back(level, std::move(message));
  }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
  [[nodiscard]] std::size_t count(Level level) const {
    std::scoped_lock const lock{mutex};
    return static_cast<std::size_t>(std::ranges::count_if(messages, [&](auto const &entry) { return entry.first == level; }));
  }

private:
  mutable std::mutex mutex;
  std::vector<std::pair<Level, std::string>> messages;
};

Value const *find(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

bool values_equal_for_test(Value const &first, Value const &second) {
  if(first.index() != second.index()) {
    return false;
  }
  if(auto const *number = std::get_if<double>(&first); number != nullptr) {
    return *number == std::get<double>(second);
  }
  if(auto const *flag = std::get_if<bool>(&first); flag != nullptr) {
    return *flag == std::get<bool>(second);
  }
  if(auto const *integer = std::get_if<std::int64_t>(&first); integer != nullptr) {
    return *integer == std::get<std::int64_t>(second);
  }
  if(auto const *text = std::get_if<std::string>(&first); text != nullptr) {
    return *text == std::get<std::string>(second);
  }
  return true;
}

double real(Values const &values, std::string_view id) {
  auto const *value = find(values, id);
  return value != nullptr && std::holds_alternative<double>(*value) ? std::get<double>(*value) : std::nan("");
}

Parameter const *parameter_of(Schema const &schema, std::string_view id) {
  auto const found = std::ranges::find_if(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; });
  return found == schema.parameters.end() ? nullptr : &*found;
}

WriteResult const &result_for(WriteReport const &report, std::string_view id) {
  for(auto const &result : report.results) {
    if(result.id == id) {
      return result;
    }
  }
  ADD_FAILURE() << "no result for " << id;
  static WriteResult const none{};
  return none;
}

// The call names without their arguments.
std::vector<std::string> names(std::vector<std::string> calls) {
  for(auto &call : calls) {
    call = call.substr(0, call.find('('));
  }
  return calls;
}

bool contains(std::vector<std::string> const &calls, std::string const &prefix) {
  return std::ranges::any_of(calls, [&](std::string const &call) { return call.starts_with(prefix); });
}

std::ptrdiff_t position(std::vector<std::string> const &calls, std::string const &prefix, std::size_t from = 0) {
  for(auto const [position, call] : enumerate(calls)) {
    auto const index = static_cast<std::size_t>(position);
    if(index >= from && call.starts_with(prefix)) {
      return static_cast<std::ptrdiff_t>(index);
    }
  }
  return -1;
}

// The calls that change something: the Sets, Run and Stop, without the Gets and the waits.
std::vector<std::string> mutating(std::vector<std::string> calls) {
  std::erase_if(calls, [](std::string const &call) { return call.find("_Get") != std::string::npos || call.starts_with("SPECTRUM_WaitFor"); });
  return calls;
}

bool wait_for(std::function<bool()> const &condition, std::chrono::milliseconds limit = 5s) {
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!condition()) {
    if(std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

class Rsa : public testing::Test {
protected:
  void SetUp() override {
    fake().reset();
    fake().clock = &clock;
  }
  // wait_until_released first: a disconnect thread of the test must end before the fake is reset
  void TearDown() override {
    device.reset();
    fake().release_all();
    EXPECT_TRUE(wait_until_released(5s));
    fake().reset();
  }

  Result<std::unique_ptr<Device>> open_device(std::string_view serial_number = serial) {
    return open_rsa(fake::make_api(), serial_number, host, probe, clock);
  }
  Device &open() {
    auto opened = open_device();
    EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
    device = std::move(*opened);
    return *device;
  }
  Device &dev() { return *device; }
  Result<WriteReport> write(Values const &changes) { return dev().write(changes, probe); }
  WriteReport written(Values const &changes) {
    auto report = write(changes);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? *report : WriteReport{};
  }
  Values values(std::vector<Id> ids = {}) {
    auto out = dev().read(ids, probe);
    EXPECT_TRUE(out.has_value()) << (out.has_value() ? "" : out.error().message);
    return out.has_value() ? *out : Values{};
  }
  // runs acquire until that many more frames have arrived in total
  Result<void> acquire_until(std::size_t frames) {
    probe.pause_after_frames(frames);
    return dev().acquire(probe);
  }

  ManualClock clock;
  LogHost host;
  Probe probe;
  std::unique_ptr<Device> device;
};

DiscoveryContext usb_context(std::vector<transport::UsbDevice> usb) {
  DiscoveryContext context;
  context.usb = std::move(usb);
  return context;
}

transport::UsbDevice rsa_usb(std::string serial_number = serial, std::string product = "RSA507A") {
  return transport::UsbDevice{
      .vendor_id = 0x0699, .product_id = 0xa500, .serial = std::move(serial_number), .product = std::move(product), .manufacturer = "Tektronix"};
}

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
  ASSERT_TRUE(wait_until_released(5s));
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
  ASSERT_TRUE(wait_until_released(5s));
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
  // The open reads every value with the library's getters and changes nothing — no preset, no default, no output
  // switched off, no stop of a running measurement.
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

// The open switches no output off — a generator or GNSS power the device holds is read, not switched, and no value
// stays on fails the open.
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
  ASSERT_TRUE(wait_until_released(5s));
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
  ASSERT_TRUE(wait_until_released(5s));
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
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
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
  ASSERT_TRUE(wait_until_released(5s));
  EXPECT_EQ(fake().count_of("DEVICE_Disconnect"), 1);
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetEnable")) << "before the outputs step no generator call is made";

  RsaDriver driver{[] -> Result<Api> { return fake::make_api(); }, [] { return std::vector<transport::UsbDevice>{rsa_usb()}; }};
  auto option = driver.open("rsa:B010676?speed=fast", host, probe);
  ASSERT_FALSE(option.has_value());
  EXPECT_EQ(option.error().code, Code::invalid_argument);
  EXPECT_NE(option.error().message.find("speed"), std::string::npos);
  auto absent = driver.open("rsa:ZZZ", host, probe);
  EXPECT_EQ(absent.error().code, Code::invalid_argument) << "sysfs shows no such RSA";
}

// waits until the probe saw a busy note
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

  // cancelled on stop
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
  ASSERT_TRUE(acquire_until(1).has_value()); // the device runs
  fake().gate("DEVICE_Disconnect");
  fake().clear_calls();
  auto const started = std::chrono::steady_clock::now();
  device.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - started, 200ms) << "close does not wait for the disconnect";
  ASSERT_TRUE(wait_for([] { return fake().count_of("DEVICE_Disconnect") == 1; }));
  // Close ends the session only — it stops the plugin's own running acquisition and disconnects; it switches no output
  // off.
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DEVICE_Stop", "DEVICE_Disconnect"}));
  EXPECT_FALSE(wait_until_released(5ms));
  RsaDriver driver; // what a plugin host asks before it ends
  EXPECT_FALSE(static_cast<Driver &>(driver).wait_until_released(5ms));
  EXPECT_EQ(claimed_serial(), (std::optional<std::string>{serial}));
  fake().release("DEVICE_Disconnect");
  EXPECT_TRUE(wait_until_released(5s));
  EXPECT_FALSE(claimed_serial().has_value());

  // a device that never ran is not stopped
  open();
  fake().clear_calls();
  device.reset();
  ASSERT_TRUE(wait_until_released(5s));
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DEVICE_Disconnect"}));
}

TEST_F(Rsa, ARsaWritesAndReadsBackEveryParameter) {
  open();
  struct Row {
    Id id;
    Value value;
    std::string call;
  };
  std::vector<Row> const rows = {
      {"sweep.center", Value{2e9}, "CONFIG_SetCenterFreq(2000000000)"},
      {"sweep.span", Value{5e6}, "SPECTRUM_SetSettings(span=5000000"},
      {"sweep.points", Value{std::int64_t{4001}}, "points=4001"},
      {"rbw", Value{3e3}, "rbw=3000"},
      {"window", Value{std::string{"hann"}}, "window=5"},
      {"ref_level", Value{-30.0}, "CONFIG_SetReferenceLevel(-30)"},
      {"attenuation.auto", Value{false}, "CONFIG_SetAutoAttenuationEnable(0)"},
      {"attenuation", Value{10.0}, "CONFIG_SetRFAttenuator(-10)"},
      {"preamp", Value{true}, "CONFIG_SetRFPreampEnable(1)"},
      {"detector", Value{std::string{"rms"}}, "SPECTRUM_SetTraceType(0,1,2)"},
      {"continuous", Value{false}, ""},
  };
  for(Row const &row : rows) {
    fake().clear_calls();
    auto const report = written({{row.id, row.value}});
    auto const &result = result_for(report, row.id);
    EXPECT_EQ(result.outcome, Outcome::applied) << row.id << ": " << result.message;
    EXPECT_TRUE(values_equal_for_test(result.value, row.value)) << row.id;
    if(!row.call.empty()) {
      EXPECT_TRUE(std::ranges::any_of(fake().calls(), [&](std::string const &call) { return call.find(row.call) != std::string::npos; }))
          << row.id << " did not log " << row.call;
    }
    auto const read_back = values({row.id});
    ASSERT_EQ(read_back.size(), 1U);
    EXPECT_TRUE(values_equal_for_test(read_back[0].second, row.value)) << row.id;
  }
  auto const all = values();
  EXPECT_DOUBLE_EQ(real(all, "sweep.span"), real(all, "sweep.stop") - real(all, "sweep.start"));
  EXPECT_DOUBLE_EQ(real(all, "sweep.start"), 2e9 - 2.5e6);

  // start and stop set center and span
  fake().clear_calls();
  auto const edges = written({{Id{"sweep.start"}, Value{1.0e9}}, {Id{"sweep.stop"}, Value{1.2e9}}});
  EXPECT_EQ(result_for(edges, "sweep.start").outcome, Outcome::applied);
  EXPECT_EQ(result_for(edges, "sweep.stop").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetCenterFreq(1100000000)"));
  EXPECT_NE(fake().calls().at(static_cast<std::size_t>(position(fake().calls(), "SPECTRUM_SetSettings"))).find("span=200000000"), std::string::npos);

  // a coerced RBW
  fake().coerce(4e3, 3e3);
  auto const coerced = written({{Id{"rbw"}, Value{4e3}}});
  EXPECT_EQ(result_for(coerced, "rbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(coerced, "rbw").value), 3e3);

  // the library's few-ppm rounding of an RBW is the value asked for (bench 2026-12-14: 3 kHz reads 2999.98 Hz)
  fake().coerce(3e3, 2999.98062);
  EXPECT_EQ(result_for(written({{Id{"rbw"}, Value{3e3}}}), "rbw").outcome, Outcome::applied);

  // an even point count goes up to the next odd one (RSA_API.h: odd only), and the schema steps by 2
  fake().clear_calls();
  auto const even = written({{Id{"sweep.points"}, Value{std::int64_t{1000}}}});
  EXPECT_EQ(result_for(even, "sweep.points").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(result_for(even, "sweep.points").value), 1001);
  EXPECT_NE(fake().calls().at(static_cast<std::size_t>(position(fake().calls(), "SPECTRUM_SetSettings"))).find("points=1001"), std::string::npos);
  EXPECT_DOUBLE_EQ(parameter_of(dev().schema(), "sweep.points")->ranges.at(0).step, 2.0);
  EXPECT_EQ(parameter_of(dev().schema(), "detector")->choices.at(2).label, "RMS");
}

// Vbw and vbw.enabled go into the one SPECTRUM_SetSettings; the read-back is Spectrum_Settings.vbw (the fake's
// actualVBW reads 0, as the bench's does); a vbw outside minVBW..maxVBW is coerced.
TEST_F(Rsa, ARsaWritesAndReadsBackTheVbw) {
  open();
  EXPECT_EQ(std::get<bool>(*find(values({"vbw.enabled"}), "vbw.enabled")), false);
  fake().clear_calls();
  auto const report = written({{Id{"vbw"}, Value{30e3}}, {Id{"vbw.enabled"}, Value{true}}, {Id{"rbw"}, Value{100e3}}});
  EXPECT_EQ(result_for(report, "vbw").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "vbw.enabled").outcome, Outcome::applied);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetSettings"), 1) << "one call for every sweep entry";
  auto const calls = fake().calls();
  EXPECT_NE(calls.at(static_cast<std::size_t>(position(calls, "SPECTRUM_SetSettings"))).find("vbw=30000 vbw_on=1"), std::string::npos);
  auto const back = values({"vbw", "vbw.enabled"});
  EXPECT_DOUBLE_EQ(real(back, "vbw"), 30e3) << "Spectrum_Settings.vbw, not actualVBW (0)";
  EXPECT_EQ(std::get<bool>(*find(back, "vbw.enabled")), true);
  auto const high = written({{Id{"vbw"}, Value{1e9}}});
  EXPECT_EQ(result_for(high, "vbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(high, "vbw").value), 10e6);
  auto const low = written({{Id{"vbw"}, Value{0.5}}});
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(low, "vbw").value), 1.0);
  fake().clear_calls();
  auto const bad = written({{Id{"vbw"}, Value{std::nan("")}}, {Id{"vbw.enabled"}, Value{std::string{"on"}}}});
  EXPECT_EQ(result_for(bad, "vbw").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(bad, "vbw.enabled").outcome, Outcome::rejected);
  EXPECT_FALSE(contains(fake().calls(), "SPECTRUM_SetSettings"));
  auto const off = written({{Id{"vbw.enabled"}, Value{false}}});
  EXPECT_EQ(result_for(off, "vbw.enabled").outcome, Outcome::applied);
  auto const &schema = dev().schema();
  auto const *const vbw = parameter_of(schema, "vbw");
  ASSERT_NE(vbw, nullptr);
  EXPECT_EQ(vbw->tag, "spectrum.vbw");
  EXPECT_TRUE(vbw->shapes_data);
  EXPECT_DOUBLE_EQ(vbw->ranges.at(0).max, 10e6);
}

// `trace[2]` and `trace[3]` are one SPECTRUM_SetTraceType each; enabling one is a schema change, the stream's channels
// follow, and a frame carries exactly the enabled traces, each read by its own SPECTRUM_GetTrace.
TEST_F(Rsa, ARsaTracesTwoAndThreeAreSchemaChangesAndFramesCarryTheEnabledOnes) {
  open();
  auto const channels = [&] { return dev().schema().streams.at(0).channels; };
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]"}));
  auto const initial = values({"trace[2].enabled", "trace[2].detector", "trace[3].detector"});
  EXPECT_EQ(std::get<bool>(*find(initial, "trace[2].enabled")), false);
  EXPECT_EQ(std::get<std::string>(*find(initial, "trace[2].detector")), "neg_peak");
  EXPECT_EQ(std::get<std::string>(*find(initial, "trace[3].detector")), "rms");

  fake().clear_calls();
  auto const detector_only = written({{Id{"trace[2].detector"}, Value{std::string{"sample"}}}});
  EXPECT_FALSE(detector_only.schema_changed) << "no trace was enabled or disabled";
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(1,0,3)"));

  fake().clear_calls();
  auto const enable =
      written({{Id{"trace[3].enabled"}, Value{true}}, {Id{"trace[3].detector"}, Value{std::string{"peak"}}}, {Id{"trace[2].enabled"}, Value{true}}});
  EXPECT_TRUE(enable.schema_changed);
  EXPECT_EQ(result_for(enable, "trace[3].enabled").outcome, Outcome::applied);
  EXPECT_EQ(result_for(enable, "trace[3].detector").outcome, Outcome::applied);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetTraceType"), 2) << "one call per trace";
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(2,1,0)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetTraceType(1,1,3)"));
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]", "trace[2]", "trace[3]"}));

  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(0,801)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(1,801)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_GetTrace(2,801)"));
  EXPECT_EQ(fake().count_of("SPECTRUM_GetTraceInfo"), 1);
  Frame const frame = probe.frames().at(0);
  ASSERT_EQ(frame.channels.size(), 3U);
  for(auto const [index, expected] : enumerate(std::array<float, 3>{-100.0F, -90.0F, -80.0F})) {
    EXPECT_EQ(frame.channels[static_cast<std::size_t>(index)].id, "trace[" + std::to_string(index + 1) + "]");
    EXPECT_FLOAT_EQ(std::get<std::vector<float>>(frame.channels[static_cast<std::size_t>(index)].data)[0], expected);
  }
  EXPECT_EQ(std::get<bool>(*find(frame.provenance, "trace[2].enabled")), true);

  auto const disable = written({{Id{"trace[2].enabled"}, Value{false}}});
  EXPECT_TRUE(disable.schema_changed);
  EXPECT_EQ(channels(), (std::vector<Id>{"trace[1]", "trace[3]"}));
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_FALSE(contains(fake().calls(), "SPECTRUM_GetTrace(1,")) << "a disabled trace is never read";
  Frame const second = probe.frames().at(1);
  ASSERT_EQ(second.channels.size(), 2U);
  EXPECT_EQ(second.channels[1].id, "trace[3]");
  EXPECT_FLOAT_EQ(std::get<std::vector<float>>(second.channels[1].data)[0], -80.0F);
  EXPECT_FALSE(written({{Id{"trace[2].enabled"}, Value{false}}}).schema_changed) << "no change";
  auto const bad = written({{Id{"trace[2].enabled"}, Value{std::string{"yes"}}}, {Id{"trace[3].detector"}, Value{std::string{"x"}}}});
  EXPECT_EQ(result_for(bad, "trace[2].enabled").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(bad, "trace[3].detector").outcome, Outcome::rejected);
}

// `unit.power` sends the vendor unit in SPECTRUM_SetSettings and is a schema change; the reference level converts
// between dBm (the API) and the unit at 50 ohm; the frame channel carries the unit symbol.
TEST_F(Rsa, ARsaUnitPowerSendsTheVendorUnitConvertsTheReferenceLevelAndLabelsTheFrame) {
  open();
  struct Row {
    char const *id;
    int vendor;
    double zero_dbm_level; // the reference level 0 dBm in the unit
    double ref_in_unit;    // written in the unit
    double ref_dbm;        // what the library gets
  };
  double const dbmv = (10.0 * std::log10(50.0)) + 30.0;
  std::vector<Row> const rows = {
      {"W", 1, 1e-3, 1e-6, -30.0},
      {"V", 2, std::sqrt(1e-3 * 50.0), 0.1, (10.0 * std::log10(0.01 / 50.0)) + 30.0},
      {"A", 3, std::sqrt(1e-3 / 50.0), 1e-3, (10.0 * std::log10(1e-6 * 50.0)) + 30.0},
      {"dBmV", 4, dbmv, 20.0, 20.0 - dbmv},
      {"dBm", 0, 0.0, -20.0, -20.0},
  };
  EXPECT_EQ(real(values({"ref_level"}), "ref_level"), 0.0);
  for(Row const &row : rows) {
    fake().reference = 0;
    fake().clear_calls();
    auto const report = written({{Id{"unit.power"}, Value{std::string{row.id}}}});
    EXPECT_TRUE(report.schema_changed) << row.id;
    EXPECT_EQ(result_for(report, "unit.power").outcome, Outcome::applied) << row.id;
    auto const calls = fake().calls();
    EXPECT_NE(calls.at(static_cast<std::size_t>(position(calls, "SPECTRUM_SetSettings"))).find("unit=" + std::to_string(row.vendor)),
              std::string::npos)
        << row.id;
    EXPECT_FALSE(contains(calls, "CONFIG_SetReferenceLevel")) << "the unit write leaves the level";
    EXPECT_NEAR(real(values({"ref_level"}), "ref_level"), row.zero_dbm_level, 1e-9) << row.id;
    auto const &schema = dev().schema();
    auto const *const level = parameter_of(schema, "ref_level");
    EXPECT_EQ(level->unit, row.id);
    if(std::string_view{row.id} == "W") {
      EXPECT_NEAR(level->ranges.at(0).max, 1.0, 1e-12);   // +30 dBm
      EXPECT_NEAR(level->ranges.at(0).min, 1e-16, 1e-24); // -130 dBm
    }
    EXPECT_EQ(std::get<std::string>(*find(values({"unit.power"}), "unit.power")), row.id);
    EXPECT_FALSE(written({{Id{"unit.power"}, Value{std::string{row.id}}}}).schema_changed) << "the same unit again";

    auto const level_write = written({{Id{"ref_level"}, Value{row.ref_in_unit}}});
    EXPECT_EQ(result_for(level_write, "ref_level").outcome, Outcome::applied) << row.id;
    EXPECT_NEAR(fake().reference, row.ref_dbm, 1e-9) << row.id;
    EXPECT_NEAR(real(values({"ref_level"}), "ref_level"), row.ref_in_unit, std::abs(row.ref_in_unit) * 1e-9) << row.id;
    ASSERT_TRUE(acquire_until(probe.frames().size() + 1).has_value());
    EXPECT_EQ(probe.frames().back().channels.at(0).unit, row.id);
    EXPECT_EQ(std::get<std::string>(*find(probe.frames().back().provenance, "unit.power")), row.id);
  }
  // a linear unit has no level at or below 0; the unit and the level may come in one write, in request order
  written({{Id{"unit.power"}, Value{std::string{"W"}}}});
  fake().clear_calls();
  auto const bad = written({{Id{"ref_level"}, Value{0.0}}, {Id{"ref_level"}, Value{-1e-3}}});
  EXPECT_EQ(bad.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(bad.results[1].outcome, Outcome::rejected);
  EXPECT_FALSE(contains(fake().calls(), "CONFIG_SetReferenceLevel"));
  auto const clamped = written({{Id{"ref_level"}, Value{1e-30}}});
  EXPECT_EQ(result_for(clamped, "ref_level").outcome, Outcome::coerced) << "below -130 dBm";
  EXPECT_NEAR(fake().reference, -130.0, 1e-9);
  auto const both = written({{Id{"unit.power"}, Value{std::string{"dBm"}}}, {Id{"ref_level"}, Value{-40.0}}});
  EXPECT_EQ(result_for(both, "ref_level").outcome, Outcome::applied);
  EXPECT_NEAR(fake().reference, -40.0, 1e-9);
  EXPECT_FALSE(written({{Id{"ref_level"}, Value{-1.0}}}).schema_changed) << "a negative dBm level is fine";
  auto const unknown = written({{Id{"unit.power"}, Value{std::string{"dBuV"}}}});
  EXPECT_EQ(result_for(unknown, "unit.power").outcome, Outcome::rejected);
  EXPECT_FALSE(unknown.schema_changed);
  EXPECT_NEAR(real(values({"display.range"}), "display.range"), 100.0, 0) << "dB values stay dB";
}

// `generator.frequency` is the read-only center frequency, present with the generator only.
TEST_F(Rsa, ARsaGeneratorFrequencyFollowsTheCenterAndIsAbsentWithoutAGenerator) {
  open();
  EXPECT_DOUBLE_EQ(real(values({"generator.frequency"}), "generator.frequency"), 1.5e9);
  written({{Id{"sweep.center"}, Value{2.25e9}}});
  EXPECT_DOUBLE_EQ(real(values({"generator.frequency"}), "generator.frequency"), 2.25e9);
  auto const &schema = dev().schema();
  auto const *const frequency = parameter_of(schema, "generator.frequency");
  ASSERT_NE(frequency, nullptr);
  EXPECT_EQ(frequency->access, Access::read);
  EXPECT_EQ(frequency->tag, "generator.frequency");
  EXPECT_EQ(frequency->unit, "Hz");
  EXPECT_TRUE(frequency->shapes_data);
  EXPECT_EQ(result_for(written({{Id{"generator.frequency"}, Value{1e9}}}), "generator.frequency").outcome, Outcome::rejected);
  device.reset();
  EXPECT_TRUE(wait_until_released(5s));
  fake().generator_installed = false;
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "generator.frequency"), nullptr);
}

// Unverified on hardware: the five trigger entries send one TRIG_Set each with its vendor enum or number, the read-back
// equals the request; the position is coerced to the plugin's 0-100 before the call.
TEST_F(Rsa, ARsaWritesAndReadsBackTheTrigger) {
  open();
  struct Row {
    Id id;
    Value value;
    std::string call;
  };
  std::vector<Row> const rows = {
      {"trigger.mode", Value{std::string{"normal"}}, "TRIG_SetTriggerMode(1)"},
      {"trigger.source", Value{std::string{"video"}}, "TRIG_SetTriggerSource(1)"},
      {"trigger.slope", Value{std::string{"falling"}}, "TRIG_SetTriggerTransition(2)"},
      {"trigger.level", Value{-35.0}, "TRIG_SetIFPowerTriggerLevel(-35)"},
      {"trigger.position", Value{25.0}, "TRIG_SetTriggerPositionPercent(25)"},
  };
  for(Row const &row : rows) {
    fake().clear_calls();
    auto const report = written({{row.id, row.value}});
    auto const &result = result_for(report, row.id);
    EXPECT_EQ(result.outcome, Outcome::applied) << row.id << ": " << result.message;
    EXPECT_TRUE(values_equal_for_test(result.value, row.value)) << row.id;
    EXPECT_TRUE(contains(fake().calls(), row.call)) << row.id << " did not log " << row.call;
    auto const read_back = values({row.id}); // the five trigger Gets join read(ids)
    ASSERT_EQ(read_back.size(), 1U);
    EXPECT_TRUE(values_equal_for_test(read_back[0].second, row.value)) << row.id;
  }

  // The choice ids map back from the vendor values, including the two that are no shared tag_value.
  fake().clear_calls();
  auto const back = written({{Id{"trigger.mode"}, Value{std::string{"auto"}}},
                             {Id{"trigger.source"}, Value{std::string{"external"}}},
                             {Id{"trigger.slope"}, Value{std::string{"rising"}}}});
  EXPECT_EQ(result_for(back, "trigger.mode").outcome, Outcome::applied);
  EXPECT_EQ(result_for(back, "trigger.source").outcome, Outcome::applied);
  EXPECT_EQ(result_for(back, "trigger.slope").outcome, Outcome::applied);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerMode(0)"));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerSource(0)"));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerTransition(1)"));

  auto const tag_of = [&](std::string_view id, std::string_view choice) -> std::string {
    for(Parameter const &parameter : dev().schema().parameters) {
      if(parameter.id == id) {
        for(Choice const &candidate : parameter.choices) {
          if(candidate.id == choice) {
            return candidate.tag_value;
          }
        }
      }
    }
    return "<no such choice>";
  };
  EXPECT_EQ(tag_of("trigger.mode", "auto"), "auto");
  EXPECT_EQ(tag_of("trigger.mode", "normal"), "normal");
  EXPECT_EQ(tag_of("trigger.source", "video"), "video");
  EXPECT_EQ(tag_of("trigger.source", "time"), "vendor:time");
  EXPECT_EQ(tag_of("trigger.slope", "rising"), "rising");
  EXPECT_EQ(tag_of("trigger.slope", "either"), "vendor:either");

  // A position outside 0-100 is coerced to the nearest limit before the call, and the call carries the limit.
  fake().clear_calls();
  auto const above = written({{Id{"trigger.position"}, Value{150.0}}});
  EXPECT_EQ(result_for(above, "trigger.position").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(above, "trigger.position").value), 100.0);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerPositionPercent(100)"));
  fake().clear_calls();
  auto const below = written({{Id{"trigger.position"}, Value{-5.0}}});
  EXPECT_EQ(result_for(below, "trigger.position").outcome, Outcome::coerced);
  EXPECT_TRUE(contains(fake().calls(), "TRIG_SetTriggerPositionPercent(0)"));

  // An unknown choice, a value of the wrong type and a non-finite level are rejected without a call and a read-back.
  fake().clear_calls();
  auto const rejected =
      written({{Id{"trigger.mode"}, Value{std::string{"single"}}}, {Id{"trigger.slope"}, Value{true}}, {Id{"trigger.level"}, Value{std::nan("")}}});
  EXPECT_EQ(result_for(rejected, "trigger.mode").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(rejected, "trigger.slope").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(rejected, "trigger.level").outcome, Outcome::rejected);
  EXPECT_TRUE(fake().calls().empty());

  // The write stops a pending acquisition like any other vendor-call entry, and its read-back carries the five trigger
  // Gets.
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  fake().ready_after = 0;
  auto const stopped = written({{Id{"trigger.mode"}, Value{std::string{"normal"}}}});
  EXPECT_EQ(result_for(stopped, "trigger.mode").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"DEVICE_Stop", "TRIG_SetTriggerMode(1)"}));
  EXPECT_TRUE(contains(fake().calls(), "TRIG_GetTriggerPositionPercent")) << "the five Gets join the write's read-back";
}

TEST_F(Rsa, ARsaSweepEntriesApplyInOrderAndAnInvalidOneRejectsAllWithoutACall) {
  open();
  auto report = written({{Id{"sweep.span"}, Value{1e6}}, {Id{"sweep.center"}, Value{3e9}}});
  auto const now = values({"sweep.start", "sweep.stop"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.start"), 3e9 - 5e5) << "the center keeps the span";
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied);

  report = written({{Id{"sweep.center"}, Value{3e9}}, {Id{"sweep.span"}, Value{2e6}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.stop"}), "sweep.stop"), 3e9 + 1e6) << "the span keeps the center";

  // A derived window the library cannot hold, and a non-finite entry, reject every sweep entry without a call; a
  // written value outside its own range is coerced instead (ARsaCoercesNumbersOutsideTheirRanges).
  auto const rejected_without_call = [&](Values const &changes, std::vector<Id> const &ids) {
    fake().clear_calls();
    auto const sweep_report = written(changes);
    for(auto const &id : ids) {
      EXPECT_EQ(result_for(sweep_report, id).outcome, Outcome::rejected) << id;
    }
    EXPECT_FALSE(contains(mutating(fake().calls()), "SPECTRUM_Set")) << "no sweep call";
    EXPECT_FALSE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq")) << "no sweep call";
    EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  };
  rejected_without_call({{Id{"sweep.start"}, Value{1e3}}, {Id{"sweep.stop"}, Value{5e3}}}, {"sweep.start", "sweep.stop"});
  rejected_without_call({{Id{"sweep.start"}, Value{0.0}}, {Id{"sweep.stop"}, Value{7.6e9}}}, {"sweep.start", "sweep.stop"});
  rejected_without_call({{Id{"sweep.start"}, Value{std::nan("")}}}, {"sweep.start"});
  rejected_without_call({{Id{"sweep.span"}, Value{-1e6}}}, {"sweep.span"}); // a negative span has no edge to keep

  // an invalid sweep does not stop the other entries
  fake().clear_calls();
  report = written({{Id{"sweep.start"}, Value{1e3}}, {Id{"sweep.stop"}, Value{5e3}}, {Id{"ref_level"}, Value{-20.0}}});
  EXPECT_EQ(result_for(report, "sweep.start").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "sweep.stop").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::applied);

  // a center and span whose start falls below 0 are sent
  fake().clear_calls();
  report = written({{Id{"sweep.center"}, Value{1e6}}, {Id{"sweep.span"}, Value{4e6}}});
  EXPECT_TRUE(contains(fake().calls(), "CONFIG_SetCenterFreq(1000000)"));
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetSettings(span=4000000"));
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::applied);
}

// A number outside a parameter's range is coerced to the nearest limit, and the result carries the value applied; the
// device then holds that value.
TEST_F(Rsa, ARsaCoercesNumbersOutsideTheirRanges) {
  open();
  // A written sweep value outside its own range is clamped; the sweep call goes out with the clamped value. The order
  // keeps every derived window inside the library's center and span ranges.
  fake().clear_calls();
  auto const start = written({{Id{"sweep.start"}, Value{-1e9}}});
  EXPECT_EQ(result_for(start, "sweep.start").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(start, "sweep.start").value), 0.0);
  auto const center = written({{Id{"sweep.center"}, Value{8e9}}});
  EXPECT_EQ(result_for(center, "sweep.center").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(center, "sweep.center").value), 7.5e9);
  fake().clear_calls();
  auto const span = written({{Id{"sweep.span"}, Value{8e9}}});
  EXPECT_EQ(result_for(span, "sweep.span").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(span, "sweep.span").value), 7.5e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "SPECTRUM_SetSettings(span=7500000000"));

  // An RBW above the maximum is coerced to it.
  auto const rbw = written({{Id{"rbw"}, Value{2e7}}});
  EXPECT_EQ(result_for(rbw, "rbw").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(rbw, "rbw").value), 1e7);

  // A reference level above +30 dBm is coerced to it.
  auto const ref = written({{Id{"ref_level"}, Value{40.0}}});
  EXPECT_EQ(result_for(ref, "ref_level").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(ref, "ref_level").value), 30.0);

  // A display range above 200 dB is coerced to the limit; it is plugin-side and makes no vendor call.
  fake().clear_calls();
  auto const range = written({{Id{"display.range"}, Value{201.0}}});
  EXPECT_EQ(result_for(range, "display.range").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(range, "display.range").value), 200.0);
  EXPECT_TRUE(mutating(fake().calls()).empty());
}

// An edge entry that would leave start above stop is coerced: the written edge wins, the other moves toward it, the
// span is minSpan; the sweep call is sent. The library holds exactly this window.
TEST_F(Rsa, ARsaCoercesAWindowWithStartAboveStop) {
  open();
  // A start above the stop collapses the window onto the written start, span minSpan (the fake's 1000 Hz).
  fake().clear_calls();
  auto const above = written({{Id{"sweep.start"}, Value{2e9}}});
  EXPECT_EQ(result_for(above, "sweep.start").outcome, Outcome::coerced) << result_for(above, "sweep.start").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(above, "sweep.start").value), 2e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq(2000000500)")) << "the sweep call is sent";
  EXPECT_TRUE(contains(mutating(fake().calls()), "SPECTRUM_SetSettings(span=1000"));
  auto const now = values({"sweep.start", "sweep.stop", "sweep.span"});
  EXPECT_DOUBLE_EQ(real(now, "sweep.start"), 2e9);
  EXPECT_DOUBLE_EQ(real(now, "sweep.stop"), 2e9 + 1000);
  EXPECT_DOUBLE_EQ(real(now, "sweep.span"), 1000);

  // A stop below the start collapses the window onto the written stop.
  ASSERT_EQ(written({{Id{"sweep.center"}, Value{3e9}}, {Id{"sweep.span"}, Value{2e6}}}).results.size(), 2U);
  fake().clear_calls();
  auto const below = written({{Id{"sweep.stop"}, Value{1e9}}});
  EXPECT_EQ(result_for(below, "sweep.stop").outcome, Outcome::coerced) << result_for(below, "sweep.stop").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(below, "sweep.stop").value), 1e9);
  EXPECT_TRUE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq(999999500)"));
  auto const low = values({"sweep.start", "sweep.stop", "sweep.span"});
  EXPECT_DOUBLE_EQ(real(low, "sweep.start"), 1e9 - 1000);
  EXPECT_DOUBLE_EQ(real(low, "sweep.stop"), 1e9);
  EXPECT_DOUBLE_EQ(real(low, "sweep.span"), 1000);

  // A coerced window whose center falls outside the library's ranges rejects every sweep entry.
  fake().clear_calls();
  auto const outside = written({{Id{"sweep.start"}, Value{7.5e9 + 4}}}); // inside the edge range, past the max center
  EXPECT_EQ(result_for(outside, "sweep.start").outcome, Outcome::rejected) << result_for(outside, "sweep.start").message;
  EXPECT_FALSE(contains(mutating(fake().calls()), "SPECTRUM_Set")) << "no sweep call";
  EXPECT_FALSE(contains(mutating(fake().calls()), "CONFIG_SetCenterFreq")) << "no sweep call";
}

// The display range is plugin-side: the default 100, a write that makes no vendor call, and a value outside 10-200
// coerced to the limit.
TEST_F(Rsa, ARsaWritesDisplayRangeWithoutAVendorCall) {
  open();
  auto const initial = values({"display.range"});
  ASSERT_EQ(initial.size(), 1U);
  EXPECT_DOUBLE_EQ(real(initial, "display.range"), 100); // the default

  fake().clear_calls();
  auto const report = written({{Id{"display.range"}, Value{50.0}}});
  EXPECT_EQ(result_for(report, "display.range").outcome, Outcome::applied) << result_for(report, "display.range").message;
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "display.range").value), 50.0);
  EXPECT_TRUE(fake().calls().empty()) << "the display range makes no vendor call";
  auto const now = values({"display.range"});
  EXPECT_DOUBLE_EQ(real(now, "display.range"), 50.0);

  fake().clear_calls();
  auto const outside = written({{Id{"display.range"}, Value{201.0}}});
  EXPECT_EQ(result_for(outside, "display.range").outcome, Outcome::coerced);
  EXPECT_TRUE(fake().calls().empty()) << "the coerced write makes no vendor call";
  auto const back = values({"display.range"});
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 200.0); // the limit applied
}

// A second `generator.output: true` while the output is already on changes nothing: the display range stands in the
// read and out of `changed` (the no-call op is dispatched by its entry id).
TEST_F(Rsa, ARsaWritingGeneratorOutputOnAgainKeepsTheDisplayRange) {
  open();
  written({{Id{"generator.level"}, Value{-25.0}}});
  auto report = written({{Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  written({{Id{"display.range"}, Value{50.0}}});
  fake().clear_calls();
  report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  EXPECT_TRUE(fake().calls().empty()) << "the output is already on: no vendor call, no read-back";
  EXPECT_DOUBLE_EQ(real(values({"display.range"}), "display.range"), 50.0);
  EXPECT_EQ(find(report.changed, "display.range"), nullptr) << "the display range did not change";
}

TEST_F(Rsa, ARsaAttenuationWrittenWhileAutoIsOnSwitchesAutoOff) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"attenuation"}, Value{10.0}}});
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"CONFIG_SetAutoAttenuationEnable(0)", "CONFIG_SetRFAttenuator(-10)"}));
  EXPECT_DOUBLE_EQ(fake().attenuator, -10.0);
  EXPECT_FALSE(std::get<bool>(*find(report.changed, "attenuation.auto")));
  EXPECT_EQ(parameter_of(dev().schema(), "attenuation.auto")->label, "Attenuation auto");

  // the later entry wins: auto switched on and then a value leaves auto off
  report = written({{Id{"attenuation.auto"}, Value{true}}, {Id{"attenuation"}, Value{20.0}}});
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "attenuation.auto").outcome, Outcome::coerced);
}

TEST_F(Rsa, ARsaTakesAWholeNumberForARealParameter) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{std::int64_t{1000000000}}}, {Id{"attenuation"}, Value{std::int64_t{10}}}});
  EXPECT_EQ(result_for(report, "sweep.center").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "attenuation").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake().attenuator, -10.0);
}

TEST_F(Rsa, ARsaIqCenterIsComparedAsAFrequency) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  fake().center_error = 500.0; // 5e-7 off, inside the tolerance of other reals
  auto const report = written({{Id{"iq.center"}, Value{1.0e9}}});
  EXPECT_EQ(result_for(report, "iq.center").outcome, Outcome::coerced);
}

// `max_input_level` is the data sheet's rule of the attenuation and the center the device holds; a write that moves the
// rule's inputs reports the new value.
TEST_F(Rsa, ARsaMaximumInputFollowsTheAttenuationAndTheCenter) {
  open();
  auto const maximum = [&] { return std::get<double>(values({Id{"max_input_level"}}).at(0).second); };
  EXPECT_DOUBLE_EQ(maximum(), 20.0) << "auto attenuation reads 0 dB at open";
  auto report = written({{Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, Value{30.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 33.0);
  EXPECT_DOUBLE_EQ(maximum(), 33.0);
  report = written({{Id{"attenuation"}, Value{10.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 20.0);
  report = written({{Id{"attenuation"}, Value{20.0}}});
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more: the boundary itself reads 33";
  report = written({{Id{"sweep.center"}, Value{10e6}}});
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "a center of 10 MHz or more: the boundary itself reads 33";
  report = written({{Id{"sweep.center"}, Value{5e6}}, {Id{"attenuation"}, Value{30.0}}});
  ASSERT_NE(find(report.changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "max_input_level")), 13.0) << "below 10 MHz the lowest rating applies";
  auto const &parameters = dev().schema().parameters;
  auto const found = std::ranges::find(parameters, Id{"max_input_level"}, &Parameter::id);
  ASSERT_NE(found, parameters.end());
  EXPECT_EQ(found->tag, "device.max_input_level");
  EXPECT_EQ(found->access, Access::read);
  EXPECT_FALSE(found->shapes_data);
}

TEST_F(Rsa, ARsaWriteSendsSetSettingsAfterSetCenterFreqWhateverTheEntryOrder) {
  open();
  fake().clear_calls();
  written({{Id{"sweep.points"}, Value{std::int64_t{1001}}}, {Id{"sweep.span"}, Value{1e6}}, {Id{"sweep.center"}, Value{3e9}}});
  auto const &calls = fake().calls();
  auto const center = position(calls, "CONFIG_SetCenterFreq");
  auto const settings = position(calls, "SPECTRUM_SetSettings");
  ASSERT_GE(center, 0);
  ASSERT_GE(settings, 0);
  EXPECT_LT(center, settings);
}

TEST_F(Rsa, ARsaWriteStopsTheDeviceBeforeTheFirstSetCallAndSendsOneSetSettings) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value()); // spectrum enabled, device running
  fake().clear_calls();
  auto const report = written({{Id{"ref_level"}, Value{-20.0}},
                               {Id{"sweep.span"}, Value{1e6}},
                               {Id{"rbw"}, Value{1e3}},
                               {Id{"preamp"}, Value{true}},
                               {Id{"sweep.points"}, Value{std::int64_t{1001}}}});
  auto const calls = mutating(fake().calls());
  ASSERT_EQ(calls.size(), 4U);
  EXPECT_EQ(calls[0], "DEVICE_Stop");
  EXPECT_EQ(calls[1], "CONFIG_SetReferenceLevel(-20)");
  EXPECT_EQ(calls[2], "SPECTRUM_SetSettings(span=1000000 rbw=1000 points=1001 window=0 vbw=0 vbw_on=0 unit=0)")
      << "one call, at the first sweep entry";
  EXPECT_EQ(calls[3], "CONFIG_SetRFPreampEnable(1)");
  EXPECT_FALSE(fake().running);

  // a level written while the output is off makes no Stop
  ASSERT_TRUE(acquire_until(2).has_value());
  ASSERT_TRUE(fake().running);
  fake().clear_calls();
  written({{Id{"generator.level"}, Value{-25.0}}});
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_TRUE(fake().running);
  (void)report;
}

TEST_F(Rsa, ARsaSetSettingsStatuses1101_1103_1104RejectOnlyTheirEntries) {
  open();
  Values const all = {{Id{"sweep.points"}, Value{std::int64_t{4001}}},
                      {Id{"rbw"}, Value{1e3}},
                      {Id{"sweep.span"}, Value{1e6}},
                      {Id{"sweep.start"}, Value{1.4e9}},
                      {Id{"sweep.stop"}, Value{1.6e9}}};
  auto const rejected_ids = [&](int status) {
    fake().fail("SPECTRUM_SetSettings", status);
    auto const report = written(all);
    std::set<Id> ids;
    for(auto const &result : report.results) {
      if(result.outcome == Outcome::rejected) {
        ids.insert(result.id);
        EXPECT_NE(result.message.find("(" + std::to_string(status) + ")"), std::string::npos) << result.message;
      }
    }
    return ids;
  };
  EXPECT_EQ(rejected_ids(1101), (std::set<Id>{"sweep.points"}));
  EXPECT_EQ(rejected_ids(1103), (std::set<Id>{"rbw", "sweep.span"}));
  EXPECT_EQ(rejected_ids(1104), (std::set<Id>{"sweep.span", "sweep.start", "sweep.stop"}));
  EXPECT_EQ(rejected_ids(302), (std::set<Id>{"sweep.points", "rbw", "sweep.span", "sweep.start", "sweep.stop"}));
  EXPECT_EQ(rejected_ids(3004), (std::set<Id>{"sweep.points", "rbw", "sweep.span", "sweep.start", "sweep.stop"}));

  // the other calls of the write are still made
  fake().fail("CONFIG_SetReferenceLevel", 302);
  fake().clear_calls();
  auto const report = written({{Id{"ref_level"}, Value{-20.0}}, {Id{"preamp"}, Value{true}}});
  EXPECT_EQ(result_for(report, "ref_level").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "preamp").outcome, Outcome::applied);

  // these statuses end the write with the mapped Error
  for(auto const &[status, code] : std::vector<std::pair<int, Code>>{{3001, Code::timeout}, {101, Code::disconnected}}) {
    fake().fail("SPECTRUM_SetSettings", status);
    auto const failed = write(all);
    ASSERT_FALSE(failed.has_value()) << status;
    EXPECT_EQ(failed.error().code, code) << status;
  }
}

TEST_F(Rsa, ARsaWriteReportsSideEffectsAndRaisesTheSettingsSequenceOncePerChangingWrite) {
  open();
  auto report = written({{Id{"ref_level"}, Value{-10.0}}});
  EXPECT_EQ(report.settings_sequence, 2U);
  EXPECT_NE(find(report.changed, "ref_level"), nullptr);
  ASSERT_NE(find(report.changed, "attenuation"), nullptr) << "the automatic attenuator follows the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "attenuation")), 6.0);

  report = written({{Id{"sweep.center"}, Value{2e9}}});
  EXPECT_EQ(report.settings_sequence, 3U);
  EXPECT_NE(find(report.changed, "sweep.start"), nullptr);
  EXPECT_NE(find(report.changed, "sweep.stop"), nullptr);

  report = written({{Id{"continuous"}, Value{false}}});
  EXPECT_EQ(report.settings_sequence, 3U) << "continuous does not shape data";
  EXPECT_NE(find(report.changed, "continuous"), nullptr);

  report = written({{Id{"sweep.center"}, Value{2e9}}});
  EXPECT_EQ(report.settings_sequence, 3U) << "no value changed";
  EXPECT_TRUE(report.changed.empty());
}

TEST_F(Rsa, ARsaWritesToReadOnlyParametersAreRejected) {
  open();
  fake().clear_calls();
  auto const report = written({{Id{"info.model"}, Value{std::string{"x"}}},
                               {Id{"status.warmed_up"}, Value{false}},
                               {Id{"status.adc_overrange"}, Value{false}},
                               {Id{"clock.reference_rate"}, Value{10e6}},
                               {Id{"position.latitude"}, Value{1.0}},
                               {Id{"position.fix"}, Value{std::string{"gps"}}},
                               {Id{"max_input_level"}, Value{10.0}}});
  EXPECT_EQ(report.results.size(), 7U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_EQ(result.message, "read-only") << result.id;
  }
  EXPECT_EQ(result_for(written({{Id{"no.such"}, Value{1.0}}}), "no.such").message, "unknown parameter");
  EXPECT_TRUE(mutating(fake().calls()).empty());
}

TEST_F(Rsa, ARsaReadsStatusInfoAndGnssValues) {
  fake().over_temperature = true;
  fake().warmed_up = false;
  open();
  auto const all = values();
  EXPECT_EQ(std::get<std::string>(*find(all, "info.model")), "RSA507A");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.serial")), serial);
  EXPECT_EQ(std::get<std::string>(*find(all, "info.firmware")), "FW 3.4");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.fpga")), "FPGA 1");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.hardware")), "HW 2");
  EXPECT_EQ(std::get<std::string>(*find(all, "info.api_version")), "1.0.0014");
  EXPECT_EQ(std::get<std::string>(*find(all, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(*find(all, "status.over_temperature")));
  EXPECT_FALSE(std::get<bool>(*find(all, "status.warmed_up")));
  EXPECT_TRUE(std::get<bool>(*find(all, "status.alignment_needed")));
  EXPECT_FALSE(std::get<bool>(*find(all, "generator.output")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(all, "generator.level")));

  fake().clear_calls();
  fake().fail("GNSS_GetAntennaPower", 107);
  EXPECT_FALSE(std::get<bool>(*find(values({"gnss.antenna_power"}), "gnss.antenna_power")));
  fake().fail("GNSS_GetAntennaPower", 106);
  EXPECT_FALSE(std::get<bool>(*find(values({"gnss.antenna_power"}), "gnss.antenna_power")));

  fake().clear_calls();
  values({"status.warmed_up"});
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"ALIGN_GetWarmupStatus"})) << "only the Gets the ids need";
  auto unknown = dev().read(std::vector<Id>{"nothing"}, probe);
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST_F(Rsa, ARsaGeneratorRulesForLevelAndSwitchOn) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::rejected);
  EXPECT_NE(result_for(report, "generator.output").message.find("set generator.level first"), std::string::npos);
  EXPECT_TRUE(mutating(fake().calls()).empty());

  // A level above -3 dBm is applied as the device takes it — the plugin adds no limit of its own; NaN is rejected.
  for(double level : {-2.9, 0.0}) {
    report = written({{Id{"generator.level"}, Value{level}}});
    EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::applied) << level;
    EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "generator.level").value), level);
  }
  report = written({{Id{"generator.level"}, Value{std::nan("")}}});
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::rejected);
  EXPECT_TRUE(mutating(fake().calls()).empty());

  // a level while off is kept, with no call
  report = written({{Id{"generator.level"}, Value{-25.0}}});
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::applied);
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_DOUBLE_EQ(real(values({"generator.level"}), "generator.level"), -25.0);

  // enable before level
  report = written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::applied);
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)"}));
  EXPECT_TRUE(fake().generator_on);

  // -43.1 is sent and coerced to the library's clamp
  fake().clear_calls();
  report = written({{Id{"generator.level"}, Value{-43.1}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetOutputLevel(-43.1)"}));
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "generator.level").value), -43.0);

  // on, -25, off, on: the level kept while off is used
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_FALSE(fake().generator_on);
  written({{Id{"generator.level"}, Value{-25.0}}});
  fake().clear_calls();
  written({{Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)"}));
  EXPECT_DOUBLE_EQ(fake().generator_level, -25.0);
  EXPECT_TRUE(real(values({"generator.level"}), "generator.level") == -25.0);

  // a switch off is always sent
  fake().clear_calls();
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(0)"}));
}

TEST_F(Rsa, ARsaFailedGeneratorLevelSwitchesTheOutputOffAgainAndRejects) {
  open();
  fake().fail("TRKGEN_SetOutputLevel", 302);
  fake().clear_calls();
  auto const report = written({{Id{"generator.level"}, Value{-25.0}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"TRKGEN_SetEnable(1)", "TRKGEN_SetOutputLevel(-25)", "TRKGEN_SetEnable(0)"}));
  EXPECT_EQ(result_for(report, "generator.level").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "generator.output").outcome, Outcome::rejected);
  EXPECT_FALSE(fake().generator_on);
  auto const now = values({"generator.output", "generator.level"});
  EXPECT_FALSE(std::get<bool>(*find(now, "generator.output")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(now, "generator.level"))) << "the rejected level was not kept";

  // the cleanup is made also when the failing status ends the write
  fake().fail("TRKGEN_SetOutputLevel", 3001);
  fake().clear_calls();
  written({{Id{"generator.level"}, Value{-25.0}}});
  auto const ended = write({{Id{"generator.output"}, Value{true}}});
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::timeout);
  EXPECT_EQ(mutating(fake().calls()).back(), "TRKGEN_SetEnable(0)");
  EXPECT_FALSE(fake().generator_on);
}

// A removed device, met at any call of a write, a read or an acquisition: the operation ends in an error or rejects an
// entry, and never reports success.
TEST_F(Rsa, ARsaRemovedDeviceAtAnyVendorCallFailsTheOperation) {
  Values const changes{{Id{"sweep.center"}, Value{1.0e9}},    {Id{"sweep.span"}, Value{10.0e6}},      {Id{"rbw"}, Value{100.0e3}},
                       {Id{"ref_level"}, Value{-30.0}},       {Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, Value{10.0}},
                       {Id{"generator.level"}, Value{-25.0}}, {Id{"generator.output"}, Value{true}}};
  auto const run_one = [&](std::string const &operation) -> bool { // true when it succeeded in full
    if(operation == "read") {
      return dev().read(std::vector<Id>{}, probe).has_value();
    }
    if(operation == "acquire") {
      return acquire_until(probe.frames().size() + 1).has_value();
    }
    auto const report = write(changes);
    return report.has_value() && std::ranges::none_of(report->results, [](WriteResult const &result) { return result.outcome == Outcome::rejected; });
  };
  for(std::string const operation : {"write", "read", "acquire"}) {
    device.reset();
    ASSERT_TRUE(wait_until_released(5s));
    fake().reset();
    fake().clock = &clock;
    open();
    fake().clear_calls();
    ASSERT_TRUE(run_one(operation)) << operation;
    std::set<std::string> functions;
    for(std::string const &call : fake().calls()) {
      functions.insert(call.substr(0, call.find('(')));
    }
    ASSERT_FALSE(functions.empty()) << operation;
    for(std::string const &function : functions) {
      device.reset();
      ASSERT_TRUE(wait_until_released(5s));
      fake().reset();
      fake().clock = &clock;
      open();
      fake().fail(function, static_cast<int>(v::errorDisconnectedDeviceRemoved));
      EXPECT_FALSE(run_one(operation)) << operation << " succeeded although " << function << " found the device removed";
    }
  }
}

TEST_F(Rsa, ARsaGeneratorStaysOnAcrossAWriteOfASpectrumSetting) {
  open();
  written({{Id{"generator.level"}, Value{-25.0}}});
  written({{Id{"generator.output"}, Value{true}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().clear_calls();
  written({{Id{"sweep.span"}, Value{1e6}}, {Id{"rbw"}, Value{1e3}}});
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetEnable"));
  EXPECT_FALSE(contains(fake().calls(), "TRKGEN_SetOutputLevel"));
  EXPECT_TRUE(fake().generator_on);
  EXPECT_TRUE(std::get<bool>(*find(values({"generator.output"}), "generator.output")));
}

TEST_F(Rsa, ARsaTraceBecomesAFrameWithProvenanceSequenceAndFlags) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value());
  auto frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 1U);
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 1.5e9 - 20e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.5e9 + 20e6);
  EXPECT_EQ(grid.count, 801U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const &data = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 801U);
  EXPECT_FLOAT_EQ(data[0], -100.0F);
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.center"), 1.5e9);
  EXPECT_NE(find(frame.provenance, "rbw"), nullptr);
  EXPECT_NE(find(frame.provenance, "generator.output"), nullptr);
  EXPECT_EQ(find(frame.provenance, "continuous"), nullptr) << "only shapes_data values";
  EXPECT_EQ(std::get<std::int64_t>(*find(frame.info, "acq_status")), 0);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap || frame.overload || frame.uncalibrated);
  EXPECT_FALSE(frame.device_sweep_count.has_value());
  EXPECT_LE(frame.time_start, frame.time);
  EXPECT_EQ(fake().count_of("SPECTRUM_SetEnable(1)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_Run"), 1);

  struct Case {
    std::uint16_t status;
    bool gap, overload, uncalibrated;
    int info;
  };
  std::size_t total = 1;
  for(Case const status_case : {Case{.status = 0x1, .gap = false, .overload = true, .uncalibrated = false, .info = 1},
                                Case{.status = 0x2, .gap = false, .overload = false, .uncalibrated = true, .info = 2},
                                Case{.status = 0x20, .gap = true, .overload = false, .uncalibrated = false, .info = 0x20},
                                Case{.status = 0x10, .gap = false, .overload = false, .uncalibrated = false, .info = 0x10},
                                Case{.status = 0xFFCC, .gap = false, .overload = false, .uncalibrated = false, .info = 0x00}}) {
    fake().trace_info.acqDataStatus = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    Frame const delivered = probe.frames().back();
    EXPECT_EQ(delivered.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(delivered.overload, status_case.overload) << status_case.status;
    EXPECT_EQ(delivered.uncalibrated, status_case.uncalibrated) << status_case.status;
    EXPECT_EQ(std::get<std::int64_t>(*find(delivered.info, "acq_status")), status_case.info) << "masked with 0x33: " << status_case.status;
  }
  fake().trace_info.acqDataStatus = 0x10;
  ASSERT_TRUE(acquire_until(++total).has_value());
  EXPECT_EQ(host.count(Level::warning), 1U) << "LOW_SUPPLY_VOLTAGE is logged once per open";
}

TEST_F(Rsa, ARsaWaitsInSlicesOfAtMost40MsAndStopsPausesOrCancelsWithinOne) {
  open();
  fake().ready_after = 1000;
  fake().clear_calls();
  probe.pause_after_waits(3);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady(40)"), 3);
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 3);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_TRUE(probe.frames().empty());

  // the second acquire call continues the same acquisition
  fake().ready_after = 5;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "pause keeps the acquisition";
  EXPECT_EQ(probe.frames().size(), 1U);

  // close: cancelled within one slice
  fake().ready_after = 1000;
  fake().clear_calls();
  std::atomic<bool> closing{false};
  probe.script([&] {
    if(fake().count_of("SPECTRUM_WaitForTraceReady") >= 2) {
      closing = true;
    }
    return closing ? StopReason::close : StopReason::none;
  });
  auto const closed = dev().acquire(probe);
  ASSERT_FALSE(closed.has_value());
  EXPECT_EQ(closed.error().code, Code::cancelled);
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 2) << "no wait after the stop request";

  // idle returns at once and leaves the acquisition pending
  fake().clear_calls();
  probe.script([] { return StopReason::idle; });
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 0);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0);
}

TEST_F(Rsa, ARsaReadDuringAnAcquisitionKeepsTheHeldFrameAndAcquireDeliversItFirst) {
  open();
  fake().ready_after = 3;
  fake().clear_calls();
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  ASSERT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  fake().clear_calls();
  probe.script({});
  auto const read = values({"sweep.center"});
  EXPECT_DOUBLE_EQ(real(read, "sweep.center"), 1.5e9);
  auto const calls = fake().calls();
  ASSERT_GE(calls.size(), 5U);
  EXPECT_EQ(names(calls), (std::vector<std::string>{"SPECTRUM_WaitForTraceReady", "SPECTRUM_WaitForTraceReady", "SPECTRUM_WaitForTraceReady",
                                                    "SPECTRUM_GetTrace", "SPECTRUM_GetTraceInfo", "DEVICE_GetEventStatus", "DEVICE_GetEventStatus",
                                                    "DEVICE_GetEventStatus", "CONFIG_GetCenterFreq"}))
      << "no other call while the acquisition is pending";
  EXPECT_TRUE(probe.frames().empty());

  // a write that leaves the data as it is keeps the held frame, with its own grid and provenance
  EXPECT_EQ(written({{Id{"display.range"}, Value{80.0}}}).settings_sequence, 1U);
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].settings_sequence, 1U);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames[0].x.points).start, 1.5e9 - 20e6);
  EXPECT_DOUBLE_EQ(real(frames[0].provenance, "sweep.span"), 40e6);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0) << "the held frame needed no new acquisition";
}

TEST_F(Rsa, ARsaWriteThatShapesTheDataDropsTheHeldFrame) {
  open();
  fake().ready_after = 3;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  values({"sweep.center"}); // finishes the acquisition: the frame is held
  EXPECT_EQ(written({{Id{"sweep.span"}, Value{1e6}}}).settings_sequence, 2U);
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].settings_sequence, 2U);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames[0].x.points).start, 1.5e9 - 5e5);
}

TEST_F(Rsa, ARsaFailedWaitOfAReadClearsTheBusyState) {
  open();
  written({{Id{"sweep.span"}, Value{1e9}}}); // 4 s expected: a read announces busy
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  fake().fail("SPECTRUM_WaitForTraceReady", v::errorTransfer);
  auto const cleared = probe.not_busy_count();
  auto const announced = probe.busy().size();
  EXPECT_FALSE(dev().read(std::vector<Id>{"sweep.center"}, probe).has_value());
  EXPECT_EQ(probe.busy().size(), announced + 1);
  EXPECT_EQ(probe.not_busy_count(), cleared + 1);
}

TEST_F(Rsa, ARsaWriteDuringAnAcquisitionStopsItAndDropsTheFrame) {
  open();
  fake().ready_after = 1000;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  fake().ready_after = 0;
  written({{Id{"ref_level"}, Value{-20.0}}});
  EXPECT_EQ(mutating(fake().calls())[0], "DEVICE_Stop");
  EXPECT_TRUE(probe.frames().empty());
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(probe.frames().size(), 1U) << "the aborted acquisition's frame is not delivered";
  EXPECT_EQ(probe.frames()[0].settings_sequence, 2U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "a new acquisition after the clear";
  EXPECT_EQ(fake().count_of("DEVICE_Run"), 1) << "the device runs again";
}

TEST_F(Rsa, ARsaStoppedAcquiresOnlyWhenArmedPollsStatusEveryTenSecondsAndSingleSweepClearsTheFlag) {
  open();
  written({{Id{"continuous"}, Value{false}}});
  fake().clear_calls();
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().calls().empty()) << "not armed and no poll due";
  clock.advance(10s);
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().calls(),
            (std::vector<std::string>{"DEVICE_GetOverTemperatureStatus", "ALIGN_GetWarmupStatus", "ALIGN_GetAlignmentNeeded", "GNSS_GetEnable",
                                      "CONFIG_GetModeGnssFreqRefCorrection", "CONFIG_GetStatusGnssFreqRefCorrection",
                                      "CONFIG_GetEnableGnssTimeRefAlign", "CONFIG_GetStatusGnssTimeRefAlign", "REFTIME_GetReferenceTimeSource"}))
      << "the status Gets, the receiver and its corrections and the reference time; no power Get without power rows";
  EXPECT_TRUE(probe.changed_values().empty());
  clock.advance(9s);
  fake().clear_calls();
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().calls().empty());
  clock.advance(1s);
  fake().over_temperature = true;
  EXPECT_TRUE(dev().acquire(probe).has_value());
  auto const changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "status.over_temperature")));
  EXPECT_EQ(changed[0].first.size(), 1U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 0);

  // single sweep: one frame, then the flag is clear
  auto const result = dev().run("single_sweep", {}, probe);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->empty());
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(probe.frames().size(), 1U);
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  probe.script({});
  EXPECT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the flag was cleared by the frame";
  EXPECT_EQ(probe.frames().size(), 1U);

  // armed with continuous on, the flag holds over to the stop: one more frame after continuous goes off
  written({{Id{"continuous"}, Value{true}}});
  EXPECT_TRUE(dev().run("single_sweep", {}, probe).has_value());
  written({{Id{"continuous"}, Value{false}}});
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_EQ(dev().run("nothing", {}, probe).error().code, Code::invalid_argument);
}

TEST_F(Rsa, ARsaEstimateAndBusyFollowTheRules) {
  open();
  auto const base = probe.busy().size(); // the open announced its connect
  auto const base_not_busy = probe.not_busy_count();
  // the first estimate: 1 s + 3 s * 40 MHz / 1 GHz = 1.12 s; 60 not-ready waits are 2.4 s
  fake().ready_after = 60;
  ASSERT_TRUE(acquire_until(1).has_value());
  auto reports = probe.reports();
  auto const first_count = reports.size();
  ASSERT_GE(reports.size(), 8U);
  EXPECT_NEAR(reports.front(), 0.28 / 1.12, 0.01);
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction <= 0.99; })) << "never 1";
  EXPECT_DOUBLE_EQ(reports.back(), 0.99);
  EXPECT_LE(reports.size(), 10U) << "one report per 250 ms";

  // the next one expects the last duration plus 20 %: 2.4 s * 1.2 = 2.88 s
  fake().ready_after = 60;
  ASSERT_TRUE(acquire_until(2).has_value());
  reports = probe.reports();
  EXPECT_NEAR(reports[first_count], 0.28 / 2.88, 0.01) << "the first report of the second acquisition";

  // a write changes the sequence: the estimate is the first one again
  written({{Id{"sweep.span"}, Value{1e9}}});
  EXPECT_EQ(probe.busy().size(), base);

  // busy for a read of an acquisition expected to take 1 s + 3 s = 4 s
  fake().ready_after = 120; // 4.8 s
  probe.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(probe.busy().size(), base) << "acquire never calls busy_until";
  auto const reads_start = clock.now();
  probe.script({});
  values({"sweep.center"});
  auto const busy = probe.busy();
  ASSERT_GE(busy.size(), base + 2);
  EXPECT_EQ(busy[base].second, "waiting for an acquisition");
  EXPECT_GT(busy[base].first, reads_start + 3s) << "the first end is t0 + estimate";
  EXPECT_LE(busy[base].first, reads_start + 4s);
  EXPECT_GT(busy[base + 1].first, busy[base].first) << "the extension passes the first end";
  EXPECT_EQ(probe.not_busy_count(), base_not_busy + 1);
  EXPECT_EQ(fake().count_of("SPECTRUM_GetTrace("), 1);

  // none for a short wait
  probe.script({});
  written({{Id{"sweep.span"}, Value{40e6}}});
  Probe quiet;
  fake().ready_after = 10; // 0.4 s of an expected 1.12 s
  quiet.pause_after_waits(1);
  fake().clear_calls();
  ASSERT_TRUE(dev().acquire(quiet).has_value());
  quiet.script({});
  EXPECT_TRUE(dev().read(std::vector<Id>{"sweep.center"}, quiet).has_value());
  EXPECT_TRUE(quiet.busy().empty());
  EXPECT_EQ(quiet.not_busy_count(), 0);
}

TEST_F(Rsa, ARsaAcquisitionOfTenMinutesEndsInATimeoutAndKeepsTheAcquisitionPending) {
  open();
  fake().ready_after = 100000;
  fake().clear_calls();
  auto const start = clock.now();
  auto const timed_out = dev().acquire(probe);
  ASSERT_FALSE(timed_out.has_value());
  EXPECT_EQ(timed_out.error().code, Code::timeout);
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  EXPECT_GE(clock.now() - start, 10min); // the acquisition ran to its ten minutes on the clock
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1);
  EXPECT_TRUE(probe.frames().empty());

  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the same acquisition is waited for again";
  EXPECT_EQ(probe.frames().size(), 1U);
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
}

// A triggered acquisition that waits stays responsive: acquire returns without a frame after the trigger wait slice and
// the next call waits for the same acquisition; a read ends it with DEVICE_Stop instead of waiting.
TEST_F(Rsa, ARsaTriggeredAcquisitionWaitsWithoutBlockingAndAReadEndsIt) {
  open();
  ASSERT_EQ(written({{Id{"trigger.mode"}, Value{"normal"}}}).results.at(0).outcome, Outcome::applied);
  fake().ready_after = 100000;
  fake().clear_calls();
  auto const start = clock.now();
  ASSERT_TRUE(dev().acquire(probe).has_value()) << "a trigger wait is not an error";
  EXPECT_LT(clock.now() - start, 10s) << "acquire returned within the trigger wait slice";
  EXPECT_TRUE(probe.frames().empty());
  EXPECT_EQ(probe.report_notes().back(), "waiting for trigger") << "past its estimate the wait is reported as a trigger wait";
  EXPECT_TRUE(std::isnan(probe.reports().back()));
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the same acquisition is waited for again";
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));

  fake().clear_calls();
  auto const read = values({"sweep.center"});
  EXPECT_DOUBLE_EQ(real(read, "sweep.center"), 1.5e9);
  EXPECT_TRUE(contains(fake().calls(), "DEVICE_Stop")) << "the read ended the waiting acquisition";
  EXPECT_EQ(fake().count_of("SPECTRUM_WaitForTraceReady"), 0) << "the read did not wait for the trigger";

  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_EQ(fake().count_of("SPECTRUM_AcquireTrace"), 1) << "the next acquire armed a new acquisition";
}

TEST_F(Rsa, ARsaTraceOfAnotherPointCountIsADeviceError) {
  open();
  fake().trace_points = 800;
  auto const result = acquire_until(1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::device_error);
  EXPECT_NE(result.error().message.find("RSA SPECTRUM_GetTrace returned 800 points, not 801"), std::string::npos) << result.error().message;
  EXPECT_TRUE(probe.frames().empty());
}

TEST_F(Rsa, ARsaVendorStatusesMapToErrorCodes) {
  open();
  struct Row {
    int status;
    Code code;
  };
  std::vector<Row> const rows = {
      {101, Code::disconnected},      {3101, Code::disconnected},     {3102, Code::disconnected},    {3103, Code::disconnected},
      {3104, Code::disconnected},     {3106, Code::disconnected},     {102, Code::unsupported},      {3105, Code::unsupported},
      {3001, Code::timeout},          {3002, Code::io_error},         {302, Code::invalid_argument}, {1101, Code::invalid_argument},
      {1103, Code::invalid_argument}, {1104, Code::invalid_argument}, {106, Code::device_error},     {107, Code::device_error},
      {103, Code::device_error},      {3004, Code::device_error},     {1102, Code::device_error}};
  for(Row const &row : rows) {
    fake().fail("CONFIG_GetCenterFreq", row.status);
    auto const read = dev().read(std::vector<Id>{"sweep.center"}, probe);
    ASSERT_FALSE(read.has_value()) << row.status;
    EXPECT_EQ(read.error().code, row.code) << row.status;
    EXPECT_EQ(read.error().id, "sweep.center");
    EXPECT_EQ(read.error().message,
              "RSA CONFIG_GetCenterFreq failed: " + std::string{fake::Calls::DEVICE_GetErrorString(static_cast<vendor::ReturnStatus>(row.status))} +
                  " (" + std::to_string(row.status) + ")");
  }
  // inside write: the rejecting set rejects, the end set ends the write, other statuses reject with the vendor text
  for(Row const &row : rows) {
    fake().fail("CONFIG_SetReferenceLevel", row.status);
    auto const report = write({{Id{"ref_level"}, Value{-20.0}}});
    bool const ends = row.code == Code::disconnected || row.code == Code::unsupported || row.code == Code::timeout || row.code == Code::io_error;
    if(ends) {
      ASSERT_FALSE(report.has_value()) << row.status;
      EXPECT_EQ(report.error().code, row.code) << row.status;
    } else {
      ASSERT_TRUE(report.has_value()) << row.status;
      EXPECT_EQ(report->results[0].outcome, Outcome::rejected) << row.status;
      EXPECT_NE(report->results[0].message.find("(" + std::to_string(row.status) + ")"), std::string::npos);
    }
  }
}

// The source reads and writes through the vendor enum; what the bench's device did with a source it could not take
// (2026-12-14) is the fake's behavior.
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

  // no stored user setting: status 0 and the source reads back internal
  auto const user = written({{Id{"clock.source"}, Value{std::string{"user"}}}});
  EXPECT_EQ(result_for(user, "clock.source").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::string>(result_for(user, "clock.source").value), "internal");

  fake().external_reference_present = true;
  auto const locked = written({{Id{"clock.source"}, Value{std::string{"external"}}}});
  EXPECT_EQ(result_for(locked, "clock.source").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values({"clock.reference_rate"}), "clock.reference_rate"), 10e6);

  EXPECT_EQ(result_for(written({{Id{"clock.source"}, Value{std::string{"nothing"}}}}), "clock.source").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(written({{Id{"clock.source"}, Value{true}}}), "clock.source").outcome, Outcome::rejected);
}

// The receiver switch, the satellite system (no value while the receiver is off: 107), the antenna power as a write,
// and the two corrections with their status values.
TEST_F(Rsa, ARsaGnssReceiverSystemAntennaAndCorrectionsReadAndWrite) {
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "gps.receiver")->access, Access::read_write);
  EXPECT_EQ(parameter_of(dev().schema(), "gnss.antenna_power")->access, Access::read_write);
  EXPECT_EQ(parameter_of(dev().schema(), "gnss.system")->choices.size(), 5U) << "GNSS_NOSYS is not offered";
  auto const off = values({"gps.receiver", "gnss.system"});
  EXPECT_FALSE(std::get<bool>(*find(off, "gps.receiver")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(off, "gnss.system")));

  // a system write while the receiver is off: the vendor's 107 rejects it
  auto const early = written({{Id{"gnss.system"}, Value{std::string{"gps"}}}});
  EXPECT_EQ(result_for(early, "gnss.system").outcome, Outcome::rejected);
  EXPECT_NE(result_for(early, "gnss.system").message.find("(107)"), std::string::npos);
  // the correction mode is refused with 302 with the internal source and the receiver off (bench)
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

  // the receiver off again: the system has no value and a position goes
  EXPECT_EQ(result_for(written({{Id{"gps.receiver"}, Value{false}}}), "gps.receiver").outcome, Outcome::applied);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values({"gnss.system"}), "gnss.system")));
}

// The position comes from the GGA sentences of GNSS_GetNavMessageData: the fix is none until a GGA reports a quality
// above 0, the last sentence of a read wins, a sentence split across two reads is joined, and a bad checksum or another
// sentence is ignored.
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

  // receiver off: no call of the buffer, no fix
  fake().clear_calls();
  auto const idle = values(position_ids);
  EXPECT_FALSE(contains(fake().calls(), "GNSS_GetNavMessageData"));
  EXPECT_EQ(std::get<std::string>(*find(idle, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(idle, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(idle, "position.satellites")));

  fake().gnss_enabled = true;
  // quality 0: still none; the satellites carry no value either
  fake().nav_bytes = "$GPGGA,235947.000,0000.0000,N,00000.0000,E,0,00,99.99,0.0,M,0.0,M,,*63\r\n";
  auto const none = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(none, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(none, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(none, "position.satellites")));

  // a fix; the NMEA example of the standard (north, east)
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

  // no new bytes: the position stays; a sentence of another talker and kind, a bad checksum and a partial line change nothing
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "gps");
  fake().nav_bytes = "$GPGLL,4916.45,N,12311.12,W,225444,A*31\r\n$GPGGA,134658.00,5106.9792,S,11402.3003,W,2,09,1.0,1048.47,M,-16.27,M,08,AAAA*00\r\n"
                     "$GPGGA,134658.00,5106.9792,S,114";
  EXPECT_DOUBLE_EQ(real(values(position_ids), "position.altitude"), 545.4);
  // the rest of the split sentence arrives: south and west are negative, the quality names dgps
  fake().nav_bytes = "02.3003,W,2,09,1.0,1048.47,M,-16.27,M,08,AAAA*7D\r\n";
  auto const joined = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(joined, "position.fix")), "dgps");
  EXPECT_NEAR(real(joined, "position.latitude"), -(51.0 + (6.9792 / 60.0)), 1e-9);
  EXPECT_NEAR(real(joined, "position.longitude"), -(114.0 + (2.3003 / 60.0)), 1e-9);
  EXPECT_DOUBLE_EQ(real(joined, "position.altitude"), 1048.47);
  EXPECT_EQ(std::get<std::int64_t>(*find(joined, "position.satellites")), 9);

  // two sentences in one read: the last wins, and a GGA without a fix takes the fix away
  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n"
                     "$GNGGA,092750.000,5321.6802,N,00630.3372,W,1,8,1.03,61.7,M,55.2,M,,*68\r\n";
  auto const latest = values(position_ids);
  EXPECT_NEAR(real(latest, "position.latitude"), 53.0 + (21.6802 / 60.0), 1e-9);
  EXPECT_NEAR(real(latest, "position.longitude"), -(6.0 + (30.3372 / 60.0)), 1e-9);
  fake().nav_bytes = "$GPGGA,235947.000,0000.0000,N,00000.0000,E,0,00,99.99,0.0,M,0.0,M,,*63\r\n";
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "none");

  // switching the receiver off clears a fix
  fake().nav_bytes = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
  EXPECT_EQ(std::get<std::string>(*find(values(position_ids), "position.fix")), "gps");
  fake().gnss_enabled = false;
  auto const gone = values(position_ids);
  EXPECT_EQ(std::get<std::string>(*find(gone, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(gone, "position.latitude")));
}

// The status poll of the stopped device reads the buffer and reports a position that arrived.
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

// The power rows exist only when POWER_GetStatus succeeds at open; the bench's 3502 leaves them out and the open
// succeeds.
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
  ASSERT_TRUE(wait_until_released(5s));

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

// A failure of POWER_GetStatus of the disconnected kind fails the open; any other status leaves the rows out.
TEST_F(Rsa, ARsaPowerStatusOfAnotherFailureLeavesTheRowsOutAndADisconnectFailsTheOpen) {
  fake().power_status = 3603;
  open();
  EXPECT_EQ(parameter_of(dev().schema(), "status.battery_present"), nullptr);
  device.reset();
  ASSERT_TRUE(wait_until_released(5s));
  fake().power_status = 3101;
  auto const failed = open_device();
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::disconnected);
  ASSERT_TRUE(wait_until_released(5s));
}

// Every frame updates the flags of its acqDataStatus and the event status; a change goes to Sink::changed, a repeat
// does not, and frame.info keeps acq_status.
TEST_F(Rsa, ARsaAcquisitionFlagsAndEventsFollowEveryFrameAndAreReportedWhenTheyChange) {
  open();
  for(char const *const id : acquisition_flag_ids_for_test) {
    Schema const schema_copy = dev().schema(); // schema() returns a copy: keep it alive while a pointer into it is used
    auto const *parameter = parameter_of(schema_copy, id);
    ASSERT_NE(parameter, nullptr) << id;
    EXPECT_EQ(parameter->access, Access::read) << id;
    EXPECT_EQ(parameter->type, Type::boolean) << id;
  }
  ASSERT_TRUE(acquire_until(1).has_value());
  EXPECT_TRUE(probe.changed_values().empty()) << "all false at open and on the first frame";

  fake().trace_info.acqDataStatus = 0x11;
  fake().events[0] = true;
  fake().events[2] = true;
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(0)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(1)"), 1);
  EXPECT_EQ(fake().count_of("DEVICE_GetEventStatus(2)"), 1);
  auto const read = values({"status.adc_overrange", "status.ref_osc_unlock", "status.low_supply", "status.data_lost", "status.event_overrange",
                            "status.event_trigger", "status.event_1pps"});
  EXPECT_TRUE(std::get<bool>(*find(read, "status.adc_overrange")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.ref_osc_unlock")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.low_supply")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.data_lost")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.event_overrange")));
  EXPECT_FALSE(std::get<bool>(*find(read, "status.event_trigger")));
  EXPECT_TRUE(std::get<bool>(*find(read, "status.event_1pps")));
  auto changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(changed[0].first.size(), 4U);
  EXPECT_EQ(changed[0].second, 1U) << "no settings sequence rises";
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "status.adc_overrange")));
  EXPECT_EQ(std::get<std::int64_t>(*find(probe.frames().back().info, "acq_status")), 0x11);

  // the same again: no report; then the flags fall
  ASSERT_TRUE(acquire_until(3).has_value());
  EXPECT_EQ(probe.changed_values().size(), 1U);
  fake().trace_info.acqDataStatus = 0x22;
  fake().events[0] = fake().events[2] = false;
  fake().events[1] = true;
  ASSERT_TRUE(acquire_until(4).has_value());
  changed = probe.changed_values();
  ASSERT_EQ(changed.size(), 2U);
  EXPECT_FALSE(std::get<bool>(*find(changed[1].first, "status.adc_overrange")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.ref_osc_unlock")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.data_lost")));
  EXPECT_TRUE(std::get<bool>(*find(changed[1].first, "status.event_trigger")));
  EXPECT_FALSE(std::get<bool>(*find(changed[1].first, "status.event_1pps")));
}

// A read that finishes a pending acquisition takes the frame's flags too; the held frame's delivery reports them.
TEST_F(Rsa, ARsaFlagsOfAFrameFinishedByAReadAreReportedWhenItsFrameIsDelivered) {
  open();
  fake().ready_after = 3;
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().trace_info.acqDataStatus = 0x1;
  probe.script({});
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange")));
  EXPECT_TRUE(probe.changed_values().empty());
  fake().ready_after = 0;
  ASSERT_TRUE(acquire_until(1).has_value());
  ASSERT_EQ(probe.changed_values().size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(probe.changed_values()[0].first, "status.adc_overrange")));
}

// The align action stops the acquisition like a write, announces the deaf time, runs the alignment and reads the status
// back; it is not cancellable and carries the confirmation text.
TEST_F(Rsa, ARsaAlignStopsTheAcquisitionRunsTheAlignmentAndReadsTheStatusBack) {
  open();
  auto const schema = dev().schema();
  auto const found = std::ranges::find_if(schema.actions, [](Action const &action) { return action.id == "align"; });
  ASSERT_NE(found, schema.actions.end());
  EXPECT_EQ(found->label, "Align");
  EXPECT_EQ(found->prompt, "Runs the internal alignment (about 2 s); the acquisition stops while it runs.");
  EXPECT_FALSE(found->cancellable);
  EXPECT_TRUE(std::get<bool>(*find(values({"status.alignment_needed"}), "status.alignment_needed")));

  fake().ready_after = 1000000; // an acquisition stays pending
  probe.pause_after_waits(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.script({});
  fake().clear_calls();
  auto const busy_before = probe.busy().size();
  auto const not_busy_before = probe.not_busy_count();
  auto const result = dev().run("align", {}, probe);
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_TRUE(result->empty());
  EXPECT_EQ(names(fake().calls()), (std::vector<std::string>{"DEVICE_Stop", "ALIGN_RunAlignment", "DEVICE_GetOverTemperatureStatus",
                                                             "ALIGN_GetWarmupStatus", "ALIGN_GetAlignmentNeeded"}));
  EXPECT_EQ(fake().alignments, 1);
  ASSERT_EQ(probe.busy().size(), busy_before + 1);
  EXPECT_EQ(probe.busy().back().second, "aligning the analyzer");
  EXPECT_EQ(probe.not_busy_count(), not_busy_before + 1);
  EXPECT_FALSE(std::get<bool>(*find(values({"status.alignment_needed"}), "status.alignment_needed")));

  // stopped and nothing pending: no stop; a failure of the call is the call's error
  fake().clear_calls();
  EXPECT_TRUE(dev().run("align", {}, probe).has_value());
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop"));
  fake().fail("ALIGN_RunAlignment", 3004);
  auto const failed = dev().run("align", {}, probe);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::device_error);
  EXPECT_EQ(probe.not_busy_count(), not_busy_before + 3) << "busy ends on a failure too";
}

// ---- zero span from the IQ block ----

TEST_F(Rsa, ARsaSpanZeroIsZeroSpanItsWindowIsTheCenterAndItConfiguresTheIqBlock) {
  open();
  fake().clear_calls();
  auto report = written({{Id{"rbw"}, Value{100e3}}, {Id{"sweep.span"}, Value{0.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const state = values({"sweep.span", "sweep.start", "sweep.stop", "sweep.center", "sweep_time"});
  EXPECT_DOUBLE_EQ(real(state, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(state, "sweep.start"), 1.5e9);
  EXPECT_DOUBLE_EQ(real(state, "sweep.stop"), 1.5e9);
  EXPECT_DOUBLE_EQ(real(state, "sweep_time"), 0.1);
  auto const calls = fake().calls();
  EXPECT_GE(position(calls, "IQBLK_SetIQBandwidth(100000)"), 0) << "the bandwidth is the RBW";
  EXPECT_GE(position(calls, "IQBLK_SetIQRecordLength(21875"), 0) << "0.1 s at 218.75 kS/s";
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(report.schema_changed);

  // Edges that meet are zero span too, and a span between 0 and minSpan is coerced up.
  report = written({{Id{"sweep.span"}, Value{40e6}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 40e6);
  report = written({{Id{"sweep.start"}, Value{1e9}}, {Id{"sweep.stop"}, Value{1e9}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(values({"sweep.center"}), "sweep.center"), 1e9);
  report = written({{Id{"sweep.span"}, Value{500.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 1e3);
}

TEST_F(Rsa, ARsaZeroSpanFrameIsTheLevelAgainstTimeOfOneIqBlockReducedByEachTracesDetector) {
  open();
  fake().iq_levels_dbm = {-60.0, -50.0, -40.0, -30.0}; // every group of points holds all four levels
  written({{Id{"rbw"}, Value{1e6}},
           {Id{"sweep.span"}, Value{0.0}},
           {Id{"sweep_time"}, Value{19224.0 / 1.75e6}},
           {Id{"trace[2].enabled"}, Value{true}},
           {Id{"trace[3].enabled"}, Value{true}}});
  fake().clear_calls();
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.x.unit, "s");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 19224.0 / 1.75e6) << "19224 samples (24 per point) at 1.75 MS/s: the sweep time";
  EXPECT_EQ(grid.count, 801U);
  ASSERT_EQ(frame.channels.size(), 3U);
  double const rms_dbm = 10.0 * std::log10((1e-6 + 1e-5 + 1e-4 + 1e-3) / 4.0); // the mean of the powers in mW: 24 samples a point, six of each level
  std::array<double, 3> const expected = {-30.0, -60.0, rms_dbm};              // the fake's detectors: positive peak, negative peak, RMS
  for(auto const [index, channel] : enumerate(frame.channels)) {
    EXPECT_EQ(channel.unit, "dBm");
    auto const &data = std::get<std::vector<float>>(channel.data);
    ASSERT_EQ(data.size(), 801U);
    EXPECT_TRUE(std::ranges::all_of(data, [&](float level) {
      return std::abs(static_cast<double>(level) - expected[static_cast<std::size_t>(index)]) < 0.01;
    })) << channel.id;
  }
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep_time"), 19224.0 / 1.75e6);
  auto const calls = fake().calls();
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(contains(calls, "SPECTRUM_GetTrace"));
  EXPECT_EQ(fake().count_of("IQBLK_AcquireIQData"), 1);
  EXPECT_EQ(fake().count_of("IQBLK_GetIQData"), 1);
  EXPECT_EQ(fake().count_of("IQBLK_FinishedIQData"), 1);
  EXPECT_FALSE(fake().spectrum_enabled) << "the library aborts an IQ block with the spectrum measurement enabled";

  // The unit of the vertical axis applies to the levels.
  written({{Id{"unit.power"}, Value{"W"}}});
  probe.pause_after_frames(2);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const watts = probe.frames().back();
  EXPECT_EQ(watts.channels[0].unit, "W");
  EXPECT_NEAR(std::get<std::vector<float>>(watts.channels[0].data)[0], 1e-6F, 1e-9F);
}

TEST_F(Rsa, ARsaZeroSpanSweepTimeSetsTheRecordAndIsCoercedIntoItsRange) {
  open();
  written({{Id{"rbw"}, Value{1e6}}, {Id{"sweep.span"}, Value{0.0}}});
  fake().clear_calls();
  auto report = written({{Id{"sweep_time"}, Value{0.5}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_GE(position(fake().calls(), "IQBLK_SetIQRecordLength(875000"), 0) << "0.5 s at 1.75 MS/s";
  report = written({{Id{"sweep_time"}, Value{10.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 2.2);
  report = written({{Id{"sweep_time"}, Value{0.0}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 0.001);
  auto const wrong_type = write({{Id{"sweep_time"}, Value{"long"}}});
  ASSERT_TRUE(wrong_type.has_value());
  EXPECT_FALSE(wrong_type->results.at(0).outcome == Outcome::applied);

  // A record shorter than the points gives fewer points; the bandwidth floor is the library's 100 Hz.
  written({{Id{"rbw"}, Value{10.0}}});
  EXPECT_GE(position(fake().calls(), "IQBLK_SetIQBandwidth(100)"), 0);
  ASSERT_TRUE(acquire_until(1).has_value());
  auto const grid = std::get<Grid>(probe.frames().back().x.points);
  EXPECT_EQ(grid.count, 2U) << "1 ms at 213.6 S/s is under one sample: the shortest record, two samples";

  // The sweep time of a spectrum sweep is kept without a vendor call.
  written({{Id{"sweep.span"}, Value{40e6}}});
  fake().clear_calls();
  report = written({{Id{"sweep_time"}, Value{0.3}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_TRUE(mutating(fake().calls()).empty());
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), 0.3);
}

TEST_F(Rsa, ARsaZeroSpanFlagsFollowTheIqBlockStatusAndTheSpectrumComesBackWithASpan) {
  open();
  written({{Id{"sweep.span"}, Value{0.0}}});
  struct Case {
    std::uint32_t status;
    bool gap, overload, uncalibrated;
  };
  std::size_t total = 0;
  for(Case const status_case : {Case{.status = v::IQBLK_STATUS_INPUT_OVERRANGE, .gap = false, .overload = true, .uncalibrated = false},
                                Case{.status = v::IQBLK_STATUS_FREQREF_UNLOCKED, .gap = false, .overload = false, .uncalibrated = true},
                                Case{.status = v::IQBLK_STATUS_ACQ_SYS_ERROR, .gap = true, .overload = false, .uncalibrated = false},
                                Case{.status = v::IQBLK_STATUS_DATA_XFER_ERROR, .gap = true, .overload = false, .uncalibrated = false}}) {
    fake().iq_status = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    auto const frame = probe.frames().back();
    EXPECT_EQ(frame.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(frame.overload, status_case.overload) << status_case.status;
    EXPECT_EQ(frame.uncalibrated, status_case.uncalibrated) << status_case.status;
  }
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange")) == false) << "the last block had no overrange";

  fake().clear_calls();
  written({{Id{"sweep.span"}, Value{40e6}}});
  ASSERT_TRUE(acquire_until(++total).has_value());
  auto const frame = probe.frames().back();
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(real(frame.provenance, "sweep.span"), 40e6);
  auto const calls = fake().calls();
  EXPECT_GE(position(calls, "SPECTRUM_SetEnable(1)"), 0) << "the spectrum measurement is enabled again";
  EXPECT_TRUE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_FALSE(contains(calls, "IQBLK_AcquireIQData"));
}

// ---- the IQ mode ----

TEST_F(Rsa, ARsaIqModeIsAModeWriteThatSwapsTheSpectrumForTheIqStreamAndBack) {
  open();
  auto const opened = dev().schema();
  auto const *const mode = parameter_of(opened, "mode");
  ASSERT_NE(mode, nullptr);
  EXPECT_EQ(mode->access, Access::read_write);
  EXPECT_EQ(mode->choices.size(), 3U);
  EXPECT_EQ(parameter_of(dev().schema(), "iq.center"), nullptr);

  ASSERT_TRUE(acquire_until(1).has_value()); // the spectrum is running
  fake().clear_calls();
  auto const bad = written({{Id{"mode"}, Value{std::string{"vna"}}}});
  EXPECT_EQ(result_for(bad, "mode").outcome, Outcome::rejected);
  EXPECT_FALSE(bad.schema_changed);
  EXPECT_TRUE(fake().running) << "a rejected mode changes nothing";

  auto const report = written({{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.center"}, Value{2e9}}});
  EXPECT_EQ(result_for(report, "mode").outcome, Outcome::applied);
  EXPECT_EQ(result_for(report, "iq.center").outcome, Outcome::applied) << "the other entries are validated in the target mode";
  EXPECT_TRUE(report.schema_changed);
  EXPECT_FALSE(fake().running) << "the mode change stops the device";
  EXPECT_EQ(std::get<std::string>(*find(values({"mode"}), "mode")), "iq");
  auto const &schema = dev().schema();
  for(char const *id :
      {"iq.center", "iq.sample_rate", "iq.bandwidth", "ref_level", "preamp", "trigger.mode", "generator.level", "status.adc_overrange"}) {
    EXPECT_NE(parameter_of(schema, id), nullptr) << id;
  }
  for(char const *id :
      {"sweep.span", "sweep.points", "rbw", "window", "vbw", "unit.power", "detector", "trace[2].enabled", "sweep_time", "continuous"}) {
    EXPECT_EQ(parameter_of(schema, id), nullptr) << id;
  }
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "rx");
  EXPECT_EQ(schema.streams[0].kind, StreamKind::iq);
  EXPECT_EQ(schema.streams[0].channels, std::vector<Id>{"rx[1]"});
  EXPECT_EQ(parameter_of(schema, "iq.sample_rate")->allowed.size(), 13U);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.sample_rate")->allowed.front(), 56e6 / 4096);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.sample_rate")->allowed.back(), 56e6);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.bandwidth")->ranges.at(0).min, 9765.625);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "iq.bandwidth")->ranges.at(0).max, 40e6);
  EXPECT_DOUBLE_EQ(real(values({"iq.center"}), "iq.center"), 2e9);
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 56e6);
  EXPECT_NE(dev().read({{Id{"sweep.span"}}}, probe).has_value(), true) << "a spectrum id is no parameter of the IQ mode";
  EXPECT_EQ(result_for(written({{Id{"sweep.span"}, Value{1e6}}}), "sweep.span").outcome, Outcome::rejected);
  EXPECT_FALSE(dev().run("single_sweep", {}, probe).has_value());

  fake().clear_calls();
  auto const back = written({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  EXPECT_TRUE(back.schema_changed);
  EXPECT_NE(parameter_of(dev().schema(), "sweep.span"), nullptr);
  EXPECT_EQ(parameter_of(dev().schema(), "iq.center"), nullptr);
  EXPECT_EQ(dev().schema().streams.at(0).id, "spectrum");
  EXPECT_FALSE(written({{Id{"mode"}, Value{std::string{"analyzer"}}}}).schema_changed) << "no change";
}

TEST_F(Rsa, ARsaIqStreamDeliversCf32BlocksWithXFromTheTimestampsAndStopsTheStreamOnIdle) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  fake().clear_calls();
  fake().stream_block = 2048;
  fake().iq_levels_dbm = {-50.0};
  probe.script([this] { return probe.frames().size() >= 3 ? StopReason::idle : StopReason::none; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 3U);
  auto const calls = fake().calls();
  EXPECT_LT(position(calls, "DEVICE_Run"), position(calls, "IQSTREAM_Start")) << "the device runs before the stream starts";
  EXPECT_GE(position(calls, "IQSTREAM_SetOutputConfiguration(0,0)"), 0) << "to the client, as float32";
  EXPECT_FALSE(contains(calls, "SPECTRUM_AcquireTrace"));
  EXPECT_EQ(calls.back(), "IQSTREAM_Stop") << "idle ends the stream";
  EXPECT_FALSE(fake().streaming);
  double const rate = 56e6;
  for(auto const [position_in_run, frame] : enumerate(frames)) {
    EXPECT_EQ(frame.stream, "rx");
    EXPECT_EQ(frame.x.unit, "s");
    auto const &grid = std::get<Grid>(frame.x.points);
    EXPECT_EQ(grid.count, 2048U);
    EXPECT_NEAR(grid.start, static_cast<double>(position_in_run) * 2048 / rate, 1e-12) << "x counts from the first block";
    EXPECT_NEAR(grid.stop - grid.start, 2048 / rate, 1e-12);
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "rx[1]");
    EXPECT_EQ(frame.channels[0].unit, "V");
    auto const &samples = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
    ASSERT_EQ(samples.size(), 2048U);
    double const watts = std::norm(samples[7]) / 100.0;
    EXPECT_NEAR((10.0 * std::log10(watts)) + 30.0, -50.0, 1e-3) << "(I2 + Q2) / (2 x 50 ohm)";
    EXPECT_FALSE(frame.gap);
    EXPECT_FALSE(frame.overload);
    EXPECT_DOUBLE_EQ(real(frame.provenance, "iq.sample_rate"), rate);
  }
  EXPECT_FALSE(contains(fake().calls(), "DEVICE_Stop")) << "idle stops only the stream";
}

TEST_F(Rsa, ARsaIqStreamKeepsRunningOnPauseAndTheNextBlockCarriesTheGapAndCloseIsCancelled) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_TRUE(fake().streaming) << "a pause leaves the hardware stream running";
  EXPECT_EQ(fake().count_of("IQSTREAM_Stop"), 0);
  fake().stream_status = v::IQSTRM_STATUS_XFER_DISCONTINUITY; // the samples lost while nobody read
  ASSERT_TRUE(acquire_until(3).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Start"), 1) << "the next acquire continues the stream";
  EXPECT_FALSE(probe.frames().at(1).gap);
  EXPECT_TRUE(probe.frames().at(2).gap);

  probe.script([] { return StopReason::close; });
  auto const closed = dev().acquire(probe);
  ASSERT_FALSE(closed.has_value());
  EXPECT_EQ(closed.error().code, Code::cancelled);
}

TEST_F(Rsa, ARsaSwitchesTheSpectrumOffBeforeTheFirstIqCallWhateverTheLibraryHolds) {
  open();
  fake().spectrum_enabled = true; // the library is process-global: an earlier session left it on
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value()) << "the fake fails IQSTREAM_Start with the spectrum on";
  EXPECT_EQ(fake().count_of("SPECTRUM_SetEnable(0)"), 1);
}

TEST_F(Rsa, ARsaSwitchesTheSpectrumOffInTheFirstZeroSpanWriteWhateverTheLibraryHolds) {
  open();
  fake().spectrum_enabled = true;
  written({{Id{"rbw"}, Value{1e6}}, {Id{"sweep.span"}, Value{0.0}}});
  EXPECT_FALSE(fake().spectrum_enabled);
  ASSERT_TRUE(acquire_until(1).has_value());
}

TEST_F(Rsa, ARsaZeroSpanSweepTimeReadsBackTheRecordTheSweepRunsUnder) {
  open();
  auto const report = written({{Id{"rbw"}, Value{100.0}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.001}}});
  double const applied = 2.0 / fake::Calls::iq_rate_of(100.0);
  EXPECT_DOUBLE_EQ(real(values({"sweep_time"}), "sweep_time"), applied) << "1 ms is under one sample: the shortest record, two samples";
  EXPECT_EQ(result_for(report, "sweep_time").outcome, Outcome::coerced);
}

TEST_F(Rsa, ARsaAlignAfterAFailedIqReadStopsTheStreamAndTheStreamRestarts) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().fail("IQSTREAM_GetIQData", 3004);
  probe.script({});
  EXPECT_FALSE(dev().acquire(probe).has_value());
  fake().clear_calls();
  ASSERT_TRUE(dev().run("align", {}, probe).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Stop"), 1) << "align ends the stream through stop_run";
  EXPECT_FALSE(fake().streaming);
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_EQ(fake().count_of("IQSTREAM_Start"), 1) << "the stream starts again";
}

TEST_F(Rsa, ARsaIqStreamEntriesSetTheBandwidthAndTheRateThroughOneCall) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  ASSERT_TRUE(fake().running);
  fake().clear_calls();
  auto report = written({{Id{"iq.sample_rate"}, Value{7e6}}});
  EXPECT_EQ(result_for(report, "iq.sample_rate").outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values({"iq.bandwidth"}), "iq.bandwidth"), 5e6) << "the widest bandwidth of the rate, 5/7 of it";
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"IQSTREAM_Stop", "DEVICE_Stop", "IQSTREAM_SetAcqBandwidth(5000000)"}))
      << "the stream a pause left running stops first";
  EXPECT_TRUE(report.schema_changed == false);
  EXPECT_NE(report.settings_sequence, 0U);

  report = written({{Id{"iq.sample_rate"}, Value{5e6}}});
  EXPECT_EQ(result_for(report, "iq.sample_rate").outcome, Outcome::coerced) << "the nearest rate of 56 MS/s / 2^N";
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(report, "iq.sample_rate").value), 7e6);

  fake().clear_calls();
  report = written({{Id{"iq.bandwidth"}, Value{1e6}}, {Id{"iq.sample_rate"}, Value{3.5e6}}, {Id{"iq.center"}, Value{3e9}}});
  EXPECT_EQ(mutating(fake().calls()), (std::vector<std::string>{"IQSTREAM_SetAcqBandwidth(2500000)", "CONFIG_SetCenterFreq(3000000000)"}))
      << "one bandwidth call, at the first of its entries, the later of the two winning";
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::coerced) << "the bandwidth the rate's entry left is not the one asked for";
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 3.5e6);

  report = written({{Id{"iq.bandwidth"}, Value{1.0}}});
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values({"iq.bandwidth"}), "iq.bandwidth"), 9765.625) << "coerced to the library's lowest";
  EXPECT_DOUBLE_EQ(real(values({"iq.sample_rate"}), "iq.sample_rate"), 56e6 / 4096);
  report = written({{Id{"iq.bandwidth"}, Value{std::string{"wide"}}}});
  EXPECT_EQ(result_for(report, "iq.bandwidth").outcome, Outcome::rejected);
}

TEST_F(Rsa, ARsaIqStreamFlagsFollowTheNonStickyStatusBitsAndASettingsChangeRestartsX) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  struct Case {
    std::uint32_t status;
    bool gap, overload;
  };
  std::size_t total = 0;
  for(Case const status_case : {Case{.status = v::IQSTRM_STATUS_OVERRANGE, .gap = false, .overload = true},
                                Case{.status = v::IQSTRM_STATUS_XFER_DISCONTINUITY, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_IBUFFOVFLOW, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_OBUFFOVFLOW, .gap = true, .overload = false},
                                Case{.status = v::IQSTRM_STATUS_IBUFF75PCT | v::IQSTRM_STATUS_OBUFF75PCT, .gap = false, .overload = false},
                                Case{.status = 0x40020000U, .gap = false, .overload = false}}) { // the sticky bits are the run's, not the block's
    fake().stream_status = status_case.status;
    ASSERT_TRUE(acquire_until(++total).has_value());
    auto const frame = probe.frames().back();
    EXPECT_EQ(frame.gap, status_case.gap) << status_case.status;
    EXPECT_EQ(frame.overload, status_case.overload) << status_case.status;
  }
  fake().stream_status = v::IQSTRM_STATUS_OVERRANGE;
  ASSERT_TRUE(acquire_until(++total).has_value());
  EXPECT_TRUE(std::get<bool>(*find(values({"status.adc_overrange"}), "status.adc_overrange"))) << "the block's overrange is a status value";

  auto const before = probe.frames().back();
  EXPECT_GT(std::get<Grid>(before.x.points).start, 0.0);
  auto const report = written({{Id{"iq.center"}, Value{2e9}}});
  ASSERT_TRUE(acquire_until(++total).has_value());
  auto const after = probe.frames().back();
  EXPECT_NE(after.settings_sequence, before.settings_sequence);
  EXPECT_EQ(after.settings_sequence, report.settings_sequence);
  EXPECT_DOUBLE_EQ(std::get<Grid>(after.x.points).start, 0.0) << "the stream restarts and x starts again at 0";
}

TEST_F(Rsa, ARsaIqStreamSeesTheMissingBlocksOfAGapInX) {
  open();
  written({{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(acquire_until(1).has_value());
  fake().stream_ticks += 112000000; // one second of ticks lost between two blocks
  ASSERT_TRUE(acquire_until(2).has_value());
  auto const frames = probe.frames();
  double const first_end = std::get<Grid>(frames[0].x.points).stop;
  EXPECT_NEAR(std::get<Grid>(frames[1].x.points).start - first_end, 1.0, 1e-6) << "x follows the timestamp, so a lost second shows";
}

} // namespace

// ---- the recordings of tests/data: each states its settings and level in a JSON beside it ----

namespace {

// ---- the DPX mode ----

std::vector<std::string> stream_ids(Schema const &schema) {
  std::vector<std::string> out;
  std::ranges::transform(schema.streams, std::back_inserter(out), &Stream::id);
  return out;
}

float value_at(Frame const &frame, std::size_t channel, std::size_t index) {
  return std::get<std::vector<float>>(frame.channels.at(channel).data).at(index);
}

std::vector<Frame> of_stream(std::vector<Frame> const &frames, std::string_view stream) {
  std::vector<Frame> out;
  std::ranges::copy_if(frames, std::back_inserter(out), [&](Frame const &frame) { return frame.stream == stream; });
  return out;
}

TEST_F(Rsa, ARsaDpxModeConfiguresTheDpxWithTheSpectrumOffAndSwapsTheSchema) {
  open();
  ASSERT_TRUE(acquire_until(1).has_value()); // the spectrum is running
  fake().clear_calls();
  auto const report = written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  EXPECT_EQ(result_for(report, "mode").outcome, Outcome::applied);
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(mutating(fake().calls()),
            (std::vector<std::string>{"DEVICE_Stop", "SPECTRUM_SetEnable(0)", "DPX_SetParameters(10000000,100000,801,1,0,0,-100,0,1,0)",
                                      "DPX_Configure(1,0)", "DPX_SetSpectrumTraceType(0,2)", "DPX_SetSpectrumTraceType(1,3)",
                                      "DPX_SetSpectrumTraceType(2,0)"}));
  auto const schema = dev().schema();
  EXPECT_EQ(stream_ids(schema), (std::vector<std::string>{"spectrum", "persistence"}));
  auto const *const rbw = parameter_of(schema, "rbw");
  ASSERT_NE(rbw, nullptr);
  EXPECT_DOUBLE_EQ(rbw->ranges.at(0).min, 999.881);
  EXPECT_DOUBLE_EQ(rbw->ranges.at(0).max, 5e6);
  EXPECT_DOUBLE_EQ(parameter_of(schema, "sweep.span")->ranges.at(0).max, 40e6);
  for(char const *gone : {"sweep.start", "detector", "trigger.mode", "continuous", "unit.power"}) {
    EXPECT_EQ(parameter_of(schema, gone), nullptr) << gone;
  }
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 10e6);
  EXPECT_EQ(dev().run("single_sweep", {}, probe).error().code, Code::invalid_argument);

  // and back: the analyzer's own span is as it was, the spectrum is enabled again
  fake().clear_calls();
  written({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 40e6);
  ASSERT_TRUE(acquire_until(2).has_value());
  EXPECT_TRUE(contains(fake().calls(), "SPECTRUM_SetEnable(1)"));
}

TEST_F(Rsa, ARsaDpxFramesAreTheTracesInDbmAndTheTwoImagesOfTheRecording) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"dpx.spectrogram"}, Value{true}}});
  fake().clear_calls();
  probe.pause_after_frames(3);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const calls = mutating(fake().calls());
  ASSERT_GE(calls.size(), 2U);
  EXPECT_EQ(calls.at(calls.size() - 1), "DPX_FinishFrameBuffer");
  EXPECT_TRUE(contains(calls, "DPX_SetSogramParameters(0.1,0.001,0,-100)"));
  EXPECT_TRUE(contains(calls, "DPX_SetSogramTraceType(1)"));
  auto const order = fake().calls();
  auto const position = [&](std::string const &call) { return std::ranges::find(order, call) - order.begin(); };
  EXPECT_LT(position("DPX_SetEnable(1)"), position("DEVICE_Run"));

  auto const frames = probe.frames();
  ASSERT_EQ(frames.size(), 3U);
  Frame const &spectrum = frames.at(0);
  EXPECT_EQ(spectrum.stream, "spectrum");
  EXPECT_EQ(spectrum.channels.size(), 3U);
  EXPECT_EQ(spectrum.channels.at(0).unit, "dBm");
  auto const &frequencies = std::get<Grid>(spectrum.x.points);
  EXPECT_DOUBLE_EQ(frequencies.start, 1.5e9 - 5e6);
  EXPECT_DOUBLE_EQ(frequencies.stop, 1.5e9 + 5e6);
  EXPECT_EQ(frequencies.count, 801U);
  EXPECT_NEAR(value_at(spectrum, 0, 400), -49.6, 0.1) << "max hold";
  EXPECT_LT(value_at(spectrum, 1, 400), value_at(spectrum, 0, 400)) << "min";
  EXPECT_DOUBLE_EQ(real(spectrum.provenance, "sweep.span"), 10e6);
  EXPECT_EQ(std::get<std::string>(*find(spectrum.provenance, "mode")), "dpx");

  Frame const &persistence = frames.at(1);
  EXPECT_EQ(persistence.stream, "persistence");
  ASSERT_TRUE(persistence.y.has_value());
  auto const &levels = std::get<Grid>(persistence.y->points);
  EXPECT_DOUBLE_EQ(levels.start, 0.0);
  EXPECT_DOUBLE_EQ(levels.stop, -100.0);
  EXPECT_EQ(levels.count, 201U);
  auto const &bitmap = std::get<std::vector<float>>(persistence.channels.at(0).data);
  ASSERT_EQ(bitmap.size(), 801U * 201U);
  std::size_t peak = 0;
  for(std::size_t row = 0; row < 201; ++row) {
    if(bitmap[(row * 801) + 400] > bitmap[(peak * 801) + 400]) {
      peak = row;
    }
  }
  EXPECT_EQ(peak, 75U) << "the tone's row of the recording";

  Frame const &spectrogram = frames.at(2);
  EXPECT_EQ(spectrogram.stream, "spectrogram");
  EXPECT_EQ(std::get<Grid>(spectrogram.x.points).count, 267U);
  ASSERT_TRUE(spectrogram.y.has_value());
  auto const &times = std::get<std::vector<double>>(spectrogram.y->points);
  ASSERT_EQ(times.size(), 20U) << "the valid lines only";
  EXPECT_DOUBLE_EQ(times.at(0), 0.0);
  EXPECT_NEAR(times.at(1), -0.1, 1e-6);
  EXPECT_EQ(std::get<std::vector<float>>(spectrogram.channels.at(0).data).size(), 267U * 20U);
  // the recorded byte of the tone's column scaled to the levels 0 to -100 dBm
  auto const recorded = fake::DpxRecording::get().sogram.at(133);
  EXPECT_NEAR(value_at(spectrogram, 0, 133), -100.0 + (recorded * 100.0 / 254.0), 1e-3);
  EXPECT_GT(value_at(spectrogram, 0, 133), value_at(spectrogram, 0, 10) + 20.0F);
}

TEST_F(Rsa, ARsaDpxImagesComeAtMostEvery100MsAndTheTracesWithEveryFrame) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(4); // the clock stands still: ready at once
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(of_stream(probe.frames(), "persistence").size(), 1U);
  EXPECT_EQ(of_stream(probe.frames(), "spectrum").size(), 3U);

  clock.advance(100ms);
  probe.pause_after_frames(6);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(of_stream(probe.frames(), "persistence").size(), 2U);
}

TEST_F(Rsa, ARsaDpxKeepsRunningOnPauseStopsOnIdleAndCloseIsCancelled) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_TRUE(fake().running);
  EXPECT_TRUE(fake().dpx.enabled);
  fake().clear_calls();
  probe.pause_after_frames(probe.frames().size() + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_FALSE(contains(fake().calls(), "DPX_SetEnable(1)")) << "the run goes on";

  fake().clear_calls();
  probe.script([] { return StopReason::idle; });
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DPX_SetEnable(0)", "DEVICE_Stop"}));
  probe.script([] { return StopReason::close; });
  EXPECT_EQ(dev().acquire(probe).error().code, Code::cancelled);

  // a close while the DPX runs: the DPX is disabled, the device stopped, then disconnected
  probe.pause_after_frames(probe.frames().size() + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  device.reset();
  ASSERT_TRUE(wait_until_released(2s));
  EXPECT_EQ(fake().calls(), (std::vector<std::string>{"DPX_SetEnable(0)", "DEVICE_Stop", "DEVICE_Disconnect"}));
}

TEST_F(Rsa, ARsaDpxWritesStopTheRunReconfigureAndCoerceIntoTheRanges) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  fake().clear_calls();
  auto report = written({{Id{"sweep.span"}, Value{100e3}}, {Id{"rbw"}, Value{1e6}}});
  auto calls = mutating(fake().calls());
  EXPECT_EQ(calls.at(0), "DPX_SetEnable(0)");
  EXPECT_EQ(calls.at(1), "DEVICE_Stop");
  EXPECT_TRUE(contains(calls, "DPX_SetParameters(100000,312000,801,1,0,0,-100,0,1,0)"));
  EXPECT_EQ(result_for(report, "rbw").outcome, Outcome::coerced);
  EXPECT_TRUE(report.schema_changed) << "the RBW range follows the span";
  EXPECT_EQ(report.settings_sequence, 3U);
  EXPECT_DOUBLE_EQ(parameter_of(dev().schema(), "rbw")->ranges.at(0).max, 312e3);

  report = written({{Id{"sweep.span"}, Value{100e6}},
                    {Id{"sweep.points"}, Value{std::int64_t{900}}},
                    {Id{"dpx.points_per_pixel"}, Value{std::int64_t{4}}},
                    {Id{"dpx.persistence"}, Value{100.0}},
                    {Id{"dpx.persistence.infinite"}, Value{true}},
                    {Id{"trace[2].mode"}, Value{std::string{"min_hold"}}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "sweep.span"), 40e6);
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(result_for(report, "sweep.points").value), 801);
  EXPECT_EQ(std::get<std::int64_t>(result_for(report, "dpx.points_per_pixel").value), 3);
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.persistence"), 60.0);
  EXPECT_TRUE(contains(fake().calls(), "DPX_SetSpectrumTraceType(1,4)"));
  EXPECT_EQ(fake().dpx.points_per_pixel, 3);
  EXPECT_TRUE(fake().dpx.infinite);

  // the written level wins, the other keeps 1 dB
  report = written({{Id{"dpx.level_top"}, Value{-120.0}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.level_bottom"), -121.0);
  report = written({{Id{"dpx.level_bottom"}, Value{-10.0}}});
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.level_top"), -9.0);

  // a center write moves the frames' axis
  written({{Id{"sweep.center"}, Value{2e9}}, {Id{"sweep.span"}, Value{10e6}}});
  auto const before = probe.frames().size();
  probe.pause_after_frames(before + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_DOUBLE_EQ(std::get<Grid>(probe.frames().at(before).x.points).start, 2e9 - 5e6);

  // wrong types and names
  report = written({{Id{"trace[1].mode"}, Value{std::string{"view"}}},
                    {Id{"dpx.spectrogram"}, Value{1.0}},
                    {Id{"dpx.persistence"}, Value{true}},
                    {Id{"dpx.points_per_pixel"}, Value{2.6}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
  }
}

TEST_F(Rsa, ARsaDpxSpectrogramIsAStreamWhileItIsOn) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  auto report = written({{Id{"dpx.spectrogram"}, Value{true}},
                         {Id{"dpx.spectrogram.line_time"}, Value{1e-6}},
                         {Id{"dpx.spectrogram.detector"}, Value{std::string{"average"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_DOUBLE_EQ(real(report.changed, "dpx.spectrogram.line_time"), 0.001);
  EXPECT_EQ(fake().dpx.sogram_type, 0);
  EXPECT_EQ(stream_ids(dev().schema()), (std::vector<std::string>{"spectrum", "persistence", "spectrogram"}));
  report = written({{Id{"dpx.spectrogram"}, Value{false}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(stream_ids(dev().schema()), (std::vector<std::string>{"spectrum", "persistence"}));
}

TEST_F(Rsa, ARsaDpxConfigurationTheLibraryRefusesRejectsItsEntriesAndKeepsTheSettings) {
  open();
  fake().fail("DPX_Configure", v::errorParameter);
  Probe progress;
  auto const refused = dev().write({{"mode", Value{std::string{"dpx"}}}}, progress);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(std::get<std::string>(values({"mode"}).at(0).second), "analyzer") << "the mode stays";

  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().fail("DPX_SetParameters", v::errorParameter);
  auto const report = written({{Id{"sweep.span"}, Value{20e6}}, {Id{"dpx.persistence"}, Value{5.0}}});
  EXPECT_EQ(result_for(report, "sweep.span").outcome, Outcome::rejected);
  EXPECT_EQ(result_for(report, "dpx.persistence").outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(real(values({"sweep.span"}), "sweep.span"), 10e6);
}

TEST_F(Rsa, ARsaDpxBufferOfAnotherSizeIsADeviceErrorAndStillGivenBack) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().dpx_bitmap_width_off = 1;
  auto const acquired = dev().acquire(probe);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::device_error);
  EXPECT_EQ(fake().count_of("DPX_FinishFrameBuffer"), 1);
  EXPECT_TRUE(probe.frames().empty());
}

TEST_F(Rsa, ARsaDpxFlagsFollowTheFrameAndNoFrameForTenMinutesIsATimeout) {
  open();
  written({{Id{"mode"}, Value{std::string{"dpx"}}}});
  fake().dpx_status = v::AcqDataStatus_ADC_OVERRANGE | v::AcqDataStatus_ADC_DATA_LOST;
  probe.pause_after_frames(2);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  for(auto const &frame : probe.frames()) {
    EXPECT_TRUE(frame.overload) << frame.stream;
    EXPECT_TRUE(frame.gap) << frame.stream;
  }
  EXPECT_TRUE(std::get<bool>(values({"status.adc_overrange"}).at(0).second));

  fake().dpx_ready_after = 1000000;
  probe.script({});
  auto const timed_out = dev().acquire(probe);
  ASSERT_FALSE(timed_out.has_value());
  EXPECT_EQ(timed_out.error().code, Code::timeout);
}

} // namespace

namespace {

std::string slurp(std::string const &name) {
  std::ifstream file{std::string{RFBENCH_RSA_TEST_DATA} + "/" + name, std::ios::binary};
  return std::string{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

// The number after "key": in a flat JSON object, NaN when the key is absent or null.
double json_number(std::string const &text, std::string const &key) {
  auto const found = text.find("\"" + key + "\":");
  if(found == std::string::npos) {
    return std::nan("");
  }
  auto const start = text.find_first_not_of(' ', found + key.size() + 3);
  return std::strtod(text.c_str() + start, nullptr);
}

} // namespace

TEST(RsaRecordings, EveryIqCaptureHasItsStatedSettingsAndLevel) {
  for(char const *name : {"iq_tone_n4", "iq_noise_n4", "iq_tone_n9", "iq_noise_n9"}) {
    std::string const json = slurp(std::string{name} + ".json");
    ASSERT_FALSE(json.empty()) << name;
    std::string const data = slurp(std::string{name} + ".cf32");
    auto const count = static_cast<std::size_t>(json_number(json, "samples"));
    ASSERT_EQ(data.size(), count * sizeof(std::complex<float>)) << name << ": the file holds the stated samples";
    double const rate = json_number(json, "sample_rate_hz");
    EXPECT_DOUBLE_EQ(rate, std::string{name}.ends_with("n4") ? 56e6 / 16 : 56e6 / 512) << name;
    EXPECT_NEAR(json_number(json, "bandwidth_hz") * 7.0 / 5.0, rate, 1e-3) << name << ": the widest bandwidth of the rate";
    EXPECT_DOUBLE_EQ(json_number(json, "center_hz"), 1e9) << name;
    EXPECT_DOUBLE_EQ(json_number(json, "block_status_flags"), 0.0) << name << ": no flagged block in the capture";
    std::vector<std::complex<float>> samples(count);
    std::memcpy(samples.data(), data.data(), data.size());
    double watts = 0;
    std::complex<double> sum = 0;
    for(auto const &sample : samples) {
      watts += std::norm(sample) / 100.0;
      sum += std::complex<double>{sample};
    }
    double const mean_dbm = (10.0 * std::log10(watts / static_cast<double>(count))) + 30.0;
    double const dc_dbm = (10.0 * std::log10(std::norm(sum / static_cast<double>(count)) / 100.0)) + 30.0;
    EXPECT_NEAR(mean_dbm, json_number(json, "measured_mean_power_dbm"), 0.01) << name;
    EXPECT_NEAR(dc_dbm, json_number(json, "measured_dc_power_dbm"), 0.01) << name;
    if(json.find("\"generator_on\": true") != std::string::npos) {
      EXPECT_LE(json_number(json, "generator_level_dbm"), -20.0) << name;
      EXPECT_NEAR(mean_dbm, json_number(json, "expected_tone_dbm"), json_number(json, "tone_tolerance_db"))
          << name << ": the tone at the loopback's level";
      EXPECT_NEAR(dc_dbm, mean_dbm, 0.5) << name << ": the tone is at the center, all of the power is DC";
    } else {
      EXPECT_LT(mean_dbm, -65.0) << name << ": the generator off leaves the noise";
      EXPECT_LT(dc_dbm, mean_dbm - 20.0) << name << ": noise has no DC line";
    }
  }
}

TEST(RsaRecordings, TheDpxCaptureHasItsStatedShapeAndTheToneAtItsLevel) {
  std::string const json = slurp("dpx_cw_span10M_rbw100k_w801.json");
  std::string const data = slurp("dpx_cw_span10M_rbw100k_w801.traces.f32");
  ASSERT_FALSE(json.empty());
  auto const length = static_cast<std::size_t>(json_number(json, "trace_length"));
  auto const traces = static_cast<std::size_t>(json_number(json, "num_traces"));
  EXPECT_EQ(length, 801U);
  EXPECT_EQ(traces, 3U);
  EXPECT_DOUBLE_EQ(json_number(json, "bitmap_size"), json_number(json, "bitmap_width") * json_number(json, "bitmap_height"));
  EXPECT_DOUBLE_EQ(json_number(json, "bitmap_height"), 201.0);
  ASSERT_EQ(data.size(), length * traces * sizeof(float));
  std::vector<float> values(length * traces);
  std::memcpy(values.data(), data.data(), data.size());
  auto const peak = static_cast<std::size_t>(json_number(json, "tone_index"));
  for(std::size_t trace = 0; trace < traces; ++trace) {
    auto const first = values.begin() + static_cast<std::ptrdiff_t>(trace * length);
    EXPECT_EQ(static_cast<std::size_t>(std::ranges::max_element(first, first + static_cast<std::ptrdiff_t>(length)) - first), peak)
        << "trace " << trace << " peaks at the center";
  }
  double const peak_dbm = (10.0 * std::log10(static_cast<double>(values[peak]))) + 30.0; // the max hold trace is in W
  EXPECT_NEAR(peak_dbm, json_number(json, "expected_tone_dbm"), json_number(json, "tone_tolerance_db"));
  EXPECT_LT((10.0 * std::log10(static_cast<double>(values[length + 100]))) + 30.0, peak_dbm - 30.0)
      << "the min trace away from the tone is the noise floor";
}
