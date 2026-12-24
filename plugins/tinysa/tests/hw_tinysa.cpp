// The hardware tests: the tinySA on this bench, found by discovery, with recordings for the unit tests. They skip
// unless RFBENCH_HARDWARE=1, and a test whose tinySA is not found skips with a message naming it; with
// RFBENCH_RECORD_DIR set, each records to <dir>/<test>.jsonl. The tests that
// enter the generator mode leave every output off and the analyzer mode on. ATinySaSweepsTheFmBand (advanced, label
// hardware_rf) skips unless RFBENCH_RF_SETUP names the
// setup tinysa_antenna.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;

// The value of one id in a Values, nullptr when absent.
Value const *find_value(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

// Value equality: the variant has no operator== because Table has none.
bool value_equals(Value const &left, Value const &right) {
  if(left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &lhs) -> bool {
        using T = std::decay_t<decltype(lhs)>;
        if constexpr(std::is_same_v<T, device::Table>) {
          auto const &rhs = std::get<device::Table>(right);
          return lhs.columns == rhs.columns && lhs.rows == rhs.rows;
        } else {
          return lhs == std::get<T>(right);
        }
      },
      left);
}
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;

// The commands the open reads with; a recording of an open may hold nothing else.
constexpr std::array<std::string_view, 10> open_reads{"\r",          "version\r",   "info\r",  "sweep\r", "rbw\r",
                                                      "attenuate\r", "sweeptime\r", "trace\r", "vbat\r",  "status\r"};

/**
 * Reads the data of every write of a recording, in order.
 *
 * @param file the recording to read
 *
 * @return the bytes of its "tx" lines; a line that is no JSON object counts as nothing
 */
std::vector<std::string> recording_tx(std::filesystem::path const &file) {
  std::vector<std::string> sent;
  std::ifstream input{file};
  std::string text;
  while(std::getline(input, text)) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_object() && json.value("dir", "") == "tx" && json.contains("data") && json["data"].is_string()) {
      sent.push_back(json["data"].get<std::string>());
    }
  }
  return sent;
}

std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if(value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

// What the device changed by itself or a call reported; also the Progress of plain calls.
class BenchSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {
    {
      std::scoped_lock const lock{mutex};
      busy_end_times.push_back(expected_end);
    }
    condition.notify_all();
  }
  void not_busy() override {
    {
      std::scoped_lock const lock{mutex};
      ++not_busy_calls;
    }
    condition.notify_all();
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if(close_requested.load()) {
      return StopReason::close;
    }
    std::scoped_lock const lock{mutex};
    if(pause_after_frame_count != 0 && received_frames.size() >= pause_after_frame_count) {
      return StopReason::pause;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    {
      std::scoped_lock const lock{mutex};
      received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
    }
    condition.notify_all();
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    {
      std::scoped_lock const lock{mutex};
      changed_values.push_back(std::move(values));
    }
    condition.notify_all();
  }
  void schema_changed() override {}

  void request_close() { close_requested.store(true); }
  void pause_after_frames(std::size_t count) { pause_after_frame_count = count; }

  [[nodiscard]] bool wait_busy(std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [&] { return !busy_end_times.empty(); });
  }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return std::vector<std::shared_ptr<Frame const>>{received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::size_t frame_count() const {
    std::scoped_lock const lock{mutex};
    return received_frames.size();
  }
  [[nodiscard]] std::vector<SteadyTime> busy_ends() const {
    std::scoped_lock const lock{mutex};
    return busy_end_times;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }

private:
  mutable std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> close_requested{false};
  std::size_t pause_after_frame_count = 0;
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<SteadyTime> busy_end_times;
  std::size_t not_busy_calls = 0;
  std::vector<Values> changed_values;
};

// A Host that swallows the log; recordings always carry a path here.
class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// The bench tinySA: found by discovery, opened through the driver so `?record=` works, and reopened after every test.
class TinySaHardware : public ::testing::Test {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const found = discover_tinysa();
    if(found.empty()) {
      GTEST_SKIP() << "no tinySA (USB 0483:5740 or 1781:0a44, product tinySA*) on the bus"; // the basic tier skips when the instrument is absent
    }
    ASSERT_EQ(found.size(), 1U) << "more than one tinySA: which one is the bench unit?";
    port_path = found[0].address.substr(std::strlen("tinysa:"));
  }

  void TearDown() override {
    if(device != nullptr && !restore_settings.empty()) {
      auto const report = device->write(restore_settings, progress); // also after a failed assertion or a skip
      EXPECT_TRUE(report.has_value()) << "restore: " << (report.has_value() ? "" : report.error().message);
    }
    device.reset();
    if(!port_path.has_value()) {
      return;
    }
    // The reopen: its open changes nothing and shows the port answers again.
    auto reopened = open_device(false);
    EXPECT_TRUE(reopened.has_value()) << (reopened.has_value() ? "" : reopened.error().message);
  }

  static std::vector<Found> discover_tinysa() {
    DiscoveryContext context;
    context.serial_ports = transport::list_usb_serial_ports();
    TinySaDriver driver;
    return driver.discover(context);
  }

  // Opens through the driver; with RFBENCH_RECORD_DIR set and `record` asked, to <dir>/<test>.jsonl.
  Result<std::unique_ptr<Device>> open_recorded(char const *test_name) {
    std::string address = "tinysa:" + port_path.value();
    if(auto const dir = record_dir(); dir.has_value()) {
      std::filesystem::create_directories(dir.value());
      address += "?record=" + (dir.value() / (std::string{test_name} + ".jsonl")).string();
    }
    TinySaDriver driver;
    return driver.open(address, host, progress);
  }

  Result<std::unique_ptr<Device>> open_device(bool recorded) {
    if(recorded) {
      return open_recorded(::testing::UnitTest::GetInstance()->current_test_info()->name());
    }
    TinySaDriver driver;
    return driver.open("tinysa:" + port_path.value(), host, progress);
  }

  // Opens the test's recorded session and hands it to the test.
  void open() {
    auto opened = open_device(true);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  // Writes and checks one value came back as the device reports it.
  void expect_write_ok(Values const &changes, char const *what) {
    auto report = device->write(changes, progress);
    ASSERT_TRUE(report.has_value()) << what << ": " << report.error().message;
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  QuietHost host;
  BenchSink progress; // the Progress of open, read, write and run
  std::optional<std::string> port_path;
  std::unique_ptr<Device> device;
  Values restore_settings; // what TearDown writes back before closing: the settings a test changed, as it found them
};

TEST_F(TinySaHardware, ATinySaIsDiscovered) {
  auto const found = discover_tinysa(); // discovery opens no port; the identity is sysfs'
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "tinysa:" + port_path.value());
  EXPECT_TRUE(found[0].label.starts_with("tinySA")) << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  for(auto const &port : transport::list_usb_serial_ports()) {
    if(port.path != port_path.value()) {
      continue;
    }
    bool const stm32_id = port.vendor_id == 0x0483 && port.product_id == 0x5740;
    bool const tinysa_org_id = port.vendor_id == 0x1781 && port.product_id == 0x0a44;
    EXPECT_TRUE(stm32_id || tinysa_org_id) << std::hex << port.vendor_id << ":" << port.product_id;
    EXPECT_TRUE(port.product.starts_with("tinySA"));
    // Under the STM32 ID the USB serial is 400 on every unit and is not reported; the tinysa.org ID carries a unit
    // serial.
    EXPECT_EQ(found[0].serial, tinysa_org_id ? port.serial : "");
  }
}

TEST_F(TinySaHardware, ATinySaOpens) {
  open();
  auto const schema = device->schema();
  EXPECT_NE(schema.device_label.find("tinySA"), std::string::npos) << schema.device_label;
  EXPECT_NE(schema.device_label.find('('), std::string::npos) << "model (firmware)" << schema.device_label;
  for(auto const *id : {"mode", "sweep.start", "sweep.stop", "sweep.points", "rbw", "attenuation", "sweep_time", "preamp", "spur_removal",
                        "ref_level", "display.range", "battery", "status", "continuous"}) {
    EXPECT_TRUE(std::ranges::any_of(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; })) << "no parameter " << id;
  }
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "spectrum");
  ASSERT_EQ(schema.actions.size(), 2U);
  EXPECT_EQ(schema.actions[0].id, "single_sweep");
  EXPECT_EQ(schema.actions[1].id, "screen.capture");

  auto const values = device->read({}, progress); // read({}) after open answers the full schema
  ASSERT_TRUE(values.has_value()) << values.error().message;
  // A pointer, not a default Value: a missing id fails this test, it does not abort the binary on std::get.
  auto find = [&](char const *id) -> Value const * {
    for(auto const &[value_id, value] : *values) {
      if(value_id == id) {
        return &value;
      }
    }
    ADD_FAILURE() << "no value " << id;
    return nullptr;
  };
  // The device prints no mode, so after the open the plugin does not know it; the first acquisition sends the mode it
  // needs and the value appears from then on.
  if(auto const *mode = find("mode"); mode != nullptr) {
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*mode)) << "mode is no monostate after the open";
  }
  if(auto const *battery = find("battery"); battery != nullptr && std::get_if<double>(battery) != nullptr) {
    EXPECT_GT(std::get<double>(*battery), 2.5);
    EXPECT_LT(std::get<double>(*battery), 5.5);
  } else {
    ADD_FAILURE() << "battery is no real";
  }
  if(auto const *rbw = find("rbw"); rbw != nullptr && std::get_if<double>(rbw) != nullptr) {
    EXPECT_GT(std::get<double>(*rbw), 0.0);
  } else {
    ADD_FAILURE() << "rbw is no real";
  }
  if(auto const *status = find("status"); status != nullptr && std::get_if<std::string>(status) != nullptr) {
    EXPECT_FALSE(std::get<std::string>(*status).empty());
  } else {
    ADD_FAILURE() << "status is no text";
  }
}

TEST_F(TinySaHardware, ATinySaReadsBackAttenuationAndRbw) {
  open();
  expect_write_ok({{Id{"attenuation"}, Value{6.0}}}, "attenuation 6");
  expect_write_ok({{Id{"rbw"}, Value{3000.0}}}, "rbw 3 kHz");
  {
    auto const values = device->read({Id{"attenuation"}, Id{"rbw"}}, progress);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 6.0); // the device itself answers 6
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 3000.0);
  }
  expect_write_ok({{Id{"attenuation.auto"}, Value{true}}, {Id{"rbw.auto"}, Value{true}}}, "back to auto");
  auto const values = device->read({Id{"attenuation"}, Id{"rbw"}}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_GE(std::get<double>(values->at(0).second), 0.0);
  EXPECT_GT(std::get<double>(values->at(1).second), 0.0);

  // The side effect of the model: a window change raises a sweep time that fell under the new span's minimum, and the
  // window-only write reports the raised value in changed. RBW is pinned so both raises are sure: at 3 kHz the device
  // needs about 2 ms per span/RBW step, so 1 MHz holds a fraction of a second and 20 MHz needs seconds.
  expect_write_ok({{Id{"rbw"}, Value{3000.0}}}, "rbw 3 kHz for the raise");
  auto const narrow = device->write({{Id{"sweep.span"}, Value{1e6}}, {Id{"sweep_time"}, Value{0.003}}}, progress);
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  double const narrow_time = [&] {
    for(auto const &result : narrow->results) {
      if(result.id == "sweep_time") {
        return std::get<double>(result.value);
      }
    }
    ADD_FAILURE() << "no sweep_time result";
    return 0.0;
  }();
  EXPECT_GT(narrow_time, 0.003) << "the device raised 3 ms already at the narrow span";
  auto const widen = device->write({{Id{"sweep.span"}, Value{20e6}}}, progress); // window only: the raise must show up
  ASSERT_TRUE(widen.has_value()) << widen.error().message;
  ASSERT_EQ(widen->results.size(), 1U);
  EXPECT_EQ(widen->results[0].outcome, Outcome::applied) << widen->results[0].message;
  bool side_effect_reported = false;
  double widened_time = 0.0;
  for(auto const &[id, value] : widen->changed) {
    if(id == "sweep_time") {
      side_effect_reported = true;
      widened_time = std::get<double>(value);
      EXPECT_GT(widened_time, narrow_time) << "changed carries the raised sweep time, not the old one";
    }
  }
  EXPECT_TRUE(side_effect_reported) << "the window write did not report the raised sweep time it caused";
  auto const reread = device->read({Id{"sweep_time"}}, progress); // the copy is the read truth after the raise
  ASSERT_TRUE(reread.has_value()) << reread.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(reread->at(0).second), widened_time);
}

// The open reads the device's settings and resets none of them — a non-default RBW and attenuation set through the
// plugin survive the close and the next open, which reads them back as the device's. The settings stay as the test left
// them: keeping them is the behaviour under test, and a write back would reset them.
TEST_F(TinySaHardware, ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen) {
  open();
  expect_write_ok({{Id{"rbw"}, Value{30e3}}, {Id{"attenuation"}, Value{10.0}}}, "RBW 30 kHz, attenuation 10 dB");
  auto const before = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_EQ(before->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(before->at(0).second), 30e3);
  EXPECT_DOUBLE_EQ(std::get<double>(before->at(1).second), 10.0);

  device.reset(); // close: the open changed no setting to put back
  auto reopened = open_device(false);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_EQ(after->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(0).second), 30e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(1).second), 10.0) << "the next open reset the attenuation";
}

// The open changes nothing — the non-default RBW and attenuation of the previous write survive the close and the next
// open, and the recording of that open holds no state-changing command: every write of it is one of the reads of the
// open sequence.
TEST_F(TinySaHardware, ATinySaKeepsTheRbwAndAttenuationAndTheOpenChangesNothing) {
  open();
  expect_write_ok({{Id{"rbw"}, Value{30e3}}, {Id{"attenuation"}, Value{10.0}}}, "RBW 30 kHz, attenuation 10 dB");
  device.reset(); // close: the open changed no setting to put back

  std::filesystem::path const recording = std::filesystem::temp_directory_path() / "tinysa_open_recording.jsonl";
  std::filesystem::remove(recording);
  TinySaDriver driver;
  auto reopened = driver.open("tinysa:" + port_path.value() + "?record=" + recording.string(), host, progress);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_EQ(after->size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(0).second), 30e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(after->at(1).second), 10.0) << "the next open reset the attenuation";

  for(std::string const &sent : recording_tx(recording)) {
    EXPECT_NE(std::ranges::find(open_reads, sent), open_reads.end()) << "the open sent a state-changing command: " << sent;
  }
}

// The advanced tier: the FM band assertion needs the antenna on the RF port, the setup tinysa_antenna.
TEST_F(TinySaHardware, ATinySaSweepsTheFmBand) {
  if(!test_support::rf_setup("tinysa_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=tinysa_antenna is not set (an antenna on the RF port)";
  }
  open();
  // The write carries every parameter once, so the unit tests replay this session byte-exactly. The front end is pinned
  // - the auto attenuator flips between 0 and 30 dB across sessions on the bench unit. At RBW 10 kHz and 0 dB (manual)
  // the FM stations stand 18-25 dB over the -111 dBm median with the deepest points at ~-116 dBm: inside the -120..-10
  // window and clear of the 15 dB assertion. The LNA stays off: its floor would dip below -120 dBm.
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}},
                   {Id{"sweep.stop"}, Value{108e6}},
                   {Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{20e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw"}, Value{10e3}},
                   {Id{"rbw.auto"}, Value{false}},
                   {Id{"attenuation"}, Value{0.0}},
                   {Id{"attenuation.auto"}, Value{false}},
                   {Id{"sweep_time"}, Value{0.5}},
                   {Id{"preamp"}, Value{false}},
                   {Id{"spur_removal"}, Value{std::string{"auto"}}},
                   {Id{"continuous"}, Value{true}}},
                  "the parameter matrix and the FM front end");
  BenchSink sink;
  sink.pause_after_frames(1); // one scan, then acquire returns
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U) << "the scan delivered no frame";
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_DOUBLE_EQ(grid->stop, 108e6);
  ASSERT_GT(grid->count, 10U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  ASSERT_EQ(data->size(), grid->count);

  std::vector<float> levels = *data; // levels plausible: finite, inside -120..-10 dBm
  for(float const level : levels) {
    ASSERT_TRUE(std::isfinite(level)) << level;
    EXPECT_GE(level, -120.0F);
    EXPECT_LE(level, -10.0F);
  }
  std::ranges::sort(levels);
  float const median = levels[levels.size() / 2];
  float const highest = *std::ranges::max_element(*data);
  EXPECT_GE(highest, median + 15.0F) << "no FM station 15 dB above the median of 88-108 MHz";
}

// The display values write and read back; the device rounds the scale up to its ladder, so 80 dB reads back 100. The
// unit test of the same name replays this session. The zero-span window (start equal to stop) gives the level at the
// center frequency against time: the frame's x is in s from 0 to the sweep time the device holds. The unit test of the
// same name replays this session.
TEST_F(TinySaHardware, ATinySaZeroSpanScanHasATimeAxis) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(before->at(0).second);
  double const stop0 = std::get<double>(before->at(1).second);
  auto const points0 = std::get<std::int64_t>(before->at(2).second);
  double const rbw0 = std::get<double>(before->at(3).second);
  double const sweep_time0 = std::get<double>(before->at(4).second);
  restore_settings = {{Id{"sweep.start"}, Value{start0}},
                      {Id{"sweep.stop"}, Value{stop0}},
                      {Id{"sweep.points"}, Value{points0}},
                      {Id{"rbw"}, Value{rbw0}},
                      {Id{"sweep_time"}, Value{sweep_time0}}};

  auto const report = device->write({{Id{"sweep.start"}, Value{100e6}},
                                     {Id{"sweep.stop"}, Value{100e6}},
                                     {Id{"sweep.points"}, Value{std::int64_t{50}}},
                                     {Id{"rbw"}, Value{10e3}},
                                     {Id{"sweep_time"}, Value{0.2}}},
                                    progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  for(auto const &result : report->results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const time_result = std::ranges::find_if(report->results, [](WriteResult const &result) { return result.id == "sweep_time"; });
  ASSERT_NE(time_result, report->results.end());
  double const held_s = std::get<double>(time_result->value); // the device's answer; the frame's x ends there

  BenchSink sink;
  sink.pause_after_frames(1);
  auto const start = std::chrono::steady_clock::now();
  auto const acquired = device->acquire(sink);
  std::println("[M] a zero-span scan of {} s took {:.3f} s", held_s, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U) << "the scan delivered no frame";
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.x.unit, "s");
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, held_s);
  EXPECT_EQ(grid->count, 50U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  ASSERT_EQ(data->size(), 50U);
  for(float const level : *data) {
    EXPECT_TRUE(std::isfinite(level)) << level;
  }
  std::println("[M] zero-span axis 0 to {:.3f} s, {} points", grid->stop, grid->count);
}

// Advanced tier (tinysa_antenna): at an FM station's frequency the zero-span level agrees with the same device's
// spectrum peak. The 300 kHz RBW holds the whole ±75 kHz deviation, so the station's envelope is flat and the zero-span
// median reads its power; a 10 kHz RBW sees the carrier swing in and out and its median sits ~17 dB low. 4 dB covers
// the spectrum's bin quantization and the station's level drift (median 0.5–2.5 dB off, measured 2026-12-13). The
// bench's antenna is not an FM antenna, so the test skips when the band shows no clear station.
TEST_F(TinySaHardware, ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak) {
  if(!test_support::rf_setup("tinysa_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=tinysa_antenna is not set (an antenna on the RF port)";
  }
  open();
  // The settings the test writes, as the session found them (bench rules: leave them as found); the auto states hold no
  // value until a write sets them, so they are not read back here.
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {
      {Id{"sweep.start"}, Value{std::get<double>(before->at(0).second)}},        {Id{"sweep.stop"}, Value{std::get<double>(before->at(1).second)}},
      {Id{"sweep.points"}, Value{std::get<std::int64_t>(before->at(2).second)}}, {Id{"rbw"}, Value{std::get<double>(before->at(3).second)}},
      {Id{"attenuation"}, Value{std::get<double>(before->at(4).second)}},        {Id{"sweep_time"}, Value{std::get<double>(before->at(5).second)}}};
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}},
                   {Id{"sweep.stop"}, Value{108e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw"}, Value{300e3}},
                   {Id{"rbw.auto"}, Value{false}},
                   {Id{"attenuation"}, Value{0.0}},
                   {Id{"attenuation.auto"}, Value{false}},
                   {Id{"sweep_time"}, Value{0.5}}},
                  "the FM band at RBW 300 kHz");
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const spectrum_run = device->acquire(sink);
  ASSERT_TRUE(spectrum_run.has_value()) << spectrum_run.error().message;
  auto const spectrum_frames = sink.frames();
  ASSERT_EQ(spectrum_frames.size(), 1U);
  auto const &spectrum = *spectrum_frames[0];
  auto const *spectrum_grid = std::get_if<Grid>(&spectrum.x.points);
  auto const *spectrum_levels = std::get_if<std::vector<float>>(&spectrum.channels[0].data);
  ASSERT_TRUE(spectrum_grid != nullptr);
  ASSERT_TRUE(spectrum_levels != nullptr);
  auto const peak = std::ranges::max_element(*spectrum_levels);
  auto const peak_index = static_cast<std::size_t>(peak - spectrum_levels->begin());
  double const peak_hz = spectrum_grid->start + ((spectrum_grid->stop - spectrum_grid->start) * static_cast<double>(peak_index) /
                                                 static_cast<double>(spectrum_grid->count - 1));
  double const peak_dbm = *peak;
  std::println("[fm] the spectrum peaks at {:.3f} MHz with {:.1f} dBm", peak_hz / 1e6, peak_dbm);
  if(peak_dbm < -90.0) {
    GTEST_SKIP() << "no clear station on the antenna (the bench's signals are intermittent)";
  }

  // The zero span at the station's frequency, the same RBW and attenuation.
  expect_write_ok({{Id{"sweep.center"}, Value{peak_hz}}, {Id{"sweep.span"}, Value{0.0}}}, "the zero span at the station");
  BenchSink zero_sink;
  zero_sink.pause_after_frames(1);
  auto const zero_run = device->acquire(zero_sink);
  ASSERT_TRUE(zero_run.has_value()) << zero_run.error().message;
  auto const zero_frames = zero_sink.frames();
  ASSERT_EQ(zero_frames.size(), 1U);
  auto const &zero = *zero_frames[0];
  EXPECT_EQ(zero.x.unit, "s");
  auto const *zero_levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_TRUE(zero_levels != nullptr);
  ASSERT_GT(zero_levels->size(), 10U);
  std::vector<float> sorted(zero_levels->begin(), zero_levels->end());
  std::ranges::sort(sorted);
  double const median_dbm = sorted[sorted.size() / 2];
  auto const zero_peak = std::ranges::max_element(*zero_levels);
  std::println("[zero] the zero-span peak at the station is {:.1f} dBm (median {:.1f}) over {} points", *zero_peak, median_dbm, sorted.size());
  EXPECT_LE(std::abs(median_dbm - peak_dbm), 4.0) << "the zero-span median and the spectrum peak disagree by more than 4 dB";
}

// The trigger fires when the level crosses it. At the median of the device's own noise, with the input attenuated, the
// noise crosses it all the time, so the frame comes at once whatever the input carries.
TEST_F(TinySaHardware, ATinySaZeroSpanVideoTriggerAtTheNoiseLevelFiresAtOnce) {
  open();
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"sweep.start"}, before->at(0).second},  {Id{"sweep.stop"}, before->at(1).second},
                      {Id{"sweep.points"}, before->at(2).second}, {Id{"rbw"}, before->at(3).second},
                      {Id{"attenuation"}, before->at(4).second},  {Id{"sweep_time"}, before->at(5).second},
                      {Id{"trigger.mode"}, Value{"auto"}}};
  expect_write_ok({{Id{"sweep.center"}, Value{100e6}},
                   {Id{"sweep.span"}, Value{0.0}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"attenuation"}, Value{31.0}},
                   {Id{"trigger.mode"}, Value{"auto"}}},
                  "the zero span on the device's noise");
  BenchSink free_running;
  free_running.pause_after_frames(1);
  ASSERT_TRUE(device->acquire(free_running).has_value());
  ASSERT_EQ(free_running.frames().size(), 1U);
  auto noise = std::get<std::vector<float>>(free_running.frames()[0]->channels[0].data);
  std::ranges::sort(noise);
  double const median_dbm = noise.at(noise.size() / 2);
  std::println("[trig] the noise is {:.1f} to {:.1f} dBm, median {:.1f}", noise.front(), noise.back(), median_dbm);
  expect_write_ok({{Id{"trigger.level"}, Value{median_dbm}}, {Id{"trigger.mode"}, Value{"normal"}}}, "the trigger at the noise's median");
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const start = std::chrono::steady_clock::now();
  auto const run = device->acquire(sink);
  double const elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::println("[trig] the triggered zero-span frame arrived after {:.3f} s", elapsed);
  ASSERT_TRUE(run.has_value()) << run.error().message;
  ASSERT_EQ(sink.frames().size(), 1U) << "the triggered zero-span scan delivered no frame";
  EXPECT_LE(elapsed, 10.0) << "the trigger did not fire within 10 s";
  expect_write_ok({{Id{"trigger.mode"}, Value{"auto"}}}, "trigger back to auto");
}

TEST_F(TinySaHardware, ATinySaWritesAndReadsBackTheDisplayValues) {
  open();
  auto const before = device->read({Id{"ref_level"}, Id{"display.range"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const ref0 = std::get<double>(before->at(0).second);
  double const range0 = std::get<double>(before->at(1).second);

  auto const report = device->write({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 2U);
  EXPECT_EQ(report->results[0].outcome, Outcome::applied) << report->results[0].message; // the level reads back unchanged
  EXPECT_DOUBLE_EQ(std::get<double>(report->results[0].value), -30);
  EXPECT_EQ(report->results[1].outcome, Outcome::coerced) << report->results[1].message; // scale 8 rounds up to 10
  EXPECT_DOUBLE_EQ(std::get<double>(report->results[1].value), 100);

  // The settings go back to what the session found (bench rules: leave them as found).
  auto const restore = device->write({{Id{"ref_level"}, Value{ref0}}, {Id{"display.range"}, Value{range0}}}, progress);
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = device->read({Id{"ref_level"}, Id{"display.range"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), ref0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), range0);
}

// Every setting written and read back, the unit tests replaying it one setting at a time. The session records; the
// fixture's restore_settings writes the found values (and the safe defaults the device reports none of) back in its
// teardown, also after a failed assertion or a skip — a leftover ext_gain 100 would shift every later scan by −100 dB.
TEST_F(TinySaHardware, ATinySaWritesAndReadsBackTheControlSettings) {
  open();
  auto const before =
      device->read({Id{"ext_gain"}, Id{"lna2"}, Id{"agc"}, Id{"avoid"}, Id{"ultra"}, Id{"trace[1].mode"}, Id{"trigger.level"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"ext_gain"}, before->at(0).second}, // the device reports these two: back as found
                      {Id{"trace[1].mode"}, before->at(5).second},
                      {Id{"lna2"}, Value{"auto"}},
                      {Id{"agc"}, Value{"auto"}},
                      {Id{"avoid"}, Value{"auto"}},
                      {Id{"ultra"}, Value{"off"}},
                      {Id{"trigger.mode"}, Value{"auto"}}}; // the device reports none: safe defaults
  // One setting: write it, read it back, check the result and the value the read answers.
  auto const check = [&](Id const &id, Value const &value, Outcome wanted, Value const &back_wanted) {
    auto const report = device->write({{id, value}}, progress);
    ASSERT_TRUE(report.has_value()) << id << ": " << report.error().message;
    ASSERT_EQ(report->results.size(), 1U) << id;
    EXPECT_EQ(report->results[0].outcome, wanted) << id << ": " << report->results[0].message;
    EXPECT_TRUE(value_equals(report->results[0].value, back_wanted)) << id << ": wrote " << report->results[0].message;
    auto const back = device->read({id}, progress);
    ASSERT_TRUE(back.has_value()) << id << ": " << back.error().message;
    EXPECT_TRUE(value_equals(back->at(0).second, back_wanted)) << id << " reads back differently";
  };
  check(Id{"ext_gain"}, Value{5.0}, Outcome::applied, Value{5.0});
  check(Id{"ext_gain"}, Value{150.0}, Outcome::coerced, Value{100.0}); // the device takes any number; the plugin clamps
  check(Id{"lna2"}, Value{"3"}, Outcome::applied, Value{"3"});
  check(Id{"lna2"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"agc"}, Value{"2"}, Outcome::applied, Value{"2"});
  check(Id{"agc"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"avoid"}, Value{"on"}, Outcome::applied, Value{"on"});
  check(Id{"avoid"}, Value{"auto"}, Outcome::applied, Value{"auto"});
  check(Id{"ultra"}, Value{"on"}, Outcome::applied, Value{"on"});
  check(Id{"ultra"}, Value{"off"}, Outcome::applied, Value{"off"});
  check(Id{"trace[1].mode"}, Value{"maxh"}, Outcome::applied, Value{"maxh"});
  check(Id{"trace[1].mode"}, Value{"off"}, Outcome::applied, Value{"off"});
  check(Id{"trigger.level"}, Value{-30.0}, Outcome::applied, Value{-30.0});
  check(Id{"trigger.mode"}, Value{"normal"}, Outcome::applied, Value{"normal"});
  check(Id{"trigger.mode"}, Value{"auto"}, Outcome::applied, Value{"auto"});
}

// The device's own channel power: switched on over a window, read after a sweep of the device and switched off. The levels
// are whatever the input sees; only their presence is checked. The unit test of the same name replays this session.
TEST_F(TinySaHardware, ATinySaMeasuresChannelPower) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"measurement"}, Value{std::string{"off"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"sweep.start"}, Value{97.95e6}}, {Id{"sweep.stop"}, Value{98.05e6}}}, "the window");
  expect_write_ok({{Id{"measurement.channel_width"}, Value{200e3}}, {Id{"measurement"}, Value{std::string{"channel_power"}}}}, "channel power on");
  auto const powers = device->read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, progress);
  ASSERT_TRUE(powers.has_value()) << powers.error().message;
  for(auto const &[id, value] : *powers) {
    ASSERT_TRUE(std::holds_alternative<double>(value)) << id;
    EXPECT_LT(std::get<double>(value), 0.0) << id;
    EXPECT_GT(std::get<double>(value), -200.0) << id;
  }
  expect_write_ok({{Id{"measurement"}, Value{std::string{"off"}}}}, "channel power off");
}

// Every generator setting and both RF outputs, on the device: each entry is taken, and the outputs end off. The unit test
// of the same name replays this session.
TEST_F(TinySaHardware, ATinySaGeneratesWithEverySetting) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"calibration.output"}, Value{std::string{"off"}}}, {Id{"mode"}, Value{std::string{"analyzer"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"mode"}, Value{std::string{"generator"}}}}, "the generator mode");
  auto const off = device->read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(off.has_value()) << off.error().message;
  EXPECT_FALSE(std::get<bool>(off->at(0).second)) << "entering the mode switches nothing on";
  expect_write_ok({{Id{"generator.frequency"}, Value{433.92e6}}}, "the frequency");
  expect_write_ok({{Id{"generator.level"}, Value{-30.0}}}, "the level");
  expect_write_ok({{Id{"generator.output"}, Value{true}}}, "the output on");
  for(auto const &entry : Values{{Id{"generator.modulation"}, Value{std::string{"am"}}},
                                 {Id{"generator.modulation.frequency"}, Value{1000.0}},
                                 {Id{"generator.modulation.depth"}, Value{50.0}},
                                 {Id{"generator.modulation"}, Value{std::string{"fm"}}},
                                 {Id{"generator.modulation.deviation"}, Value{5000.0}},
                                 {Id{"generator.modulation"}, Value{std::string{"off"}}},
                                 {Id{"generator.level_change"}, Value{10.0}},
                                 {Id{"generator.level_change"}, Value{0.0}},
                                 {Id{"generator.sweep.start"}, Value{433e6}},
                                 {Id{"generator.sweep.stop"}, Value{434e6}},
                                 {Id{"generator.sweep.time"}, Value{1.0}}}) {
    expect_write_ok({entry}, entry.first.c_str());
  }
  auto const sweep = device->read(std::vector<Id>{"generator.sweep.start", "generator.sweep.stop", "generator.sweep.time"}, progress);
  ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(0).second), 433e6);
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(1).second), 434e6);
  EXPECT_DOUBLE_EQ(std::get<double>(sweep->at(2).second), 1.0);
  expect_write_ok({{Id{"generator.output"}, Value{false}}}, "the output off");
  expect_write_ok({{Id{"calibration.output"}, Value{std::string{"30"}}}}, "the calibration output on");
  expect_write_ok({{Id{"calibration.output"}, Value{std::string{"off"}}}}, "the calibration output off");
}

// The burst keying, its trigger and the CTCSS tone, on the device's output: each entry is taken, and the output ends off.
TEST_F(TinySaHardware, ATinySaGeneratesBurstsAndACtcssTone) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"generator.output"}, Value{false}}, {Id{"mode"}, Value{std::string{"analyzer"}}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"mode"}, Value{std::string{"generator"}}}}, "the generator mode");
  auto const ctcss = device->read({Id{"generator.modulation.ctcss"}}, progress);
  ASSERT_TRUE(ctcss.has_value()) << ctcss.error().message;
  auto const was = std::get<bool>(ctcss->at(0).second); // the device keeps it in its configuration
  expect_write_ok({{Id{"generator.frequency"}, Value{433.92e6}}}, "the frequency");
  expect_write_ok({{Id{"generator.level"}, Value{-30.0}}}, "the level");
  expect_write_ok({{Id{"generator.output"}, Value{true}}}, "the output on");
  for(auto const &entry : Values{{Id{"generator.modulation"}, Value{std::string{"burst"}}},
                                 {Id{"generator.modulation.period"}, Value{10e-3}},
                                 {Id{"generator.modulation.on_time"}, Value{2.5e-3}},
                                 {Id{"generator.modulation.count"}, Value{std::int64_t{5}}}}) {
    expect_write_ok({entry}, entry.first.c_str());
  }
  auto const triggered = device->run("generator.burst_trigger", {}, progress);
  EXPECT_TRUE(triggered.has_value()) << triggered.error().message;
  expect_write_ok({{Id{"generator.modulation"}, Value{std::string{"fm"}}}}, "FM");
  expect_write_ok({{Id{"generator.modulation.frequency"}, Value{88.5}}}, "a CTCSS tone");
  expect_write_ok({{Id{"generator.modulation.ctcss"}, Value{!was}}}, "the 1 kHz tone");
  auto const back = device->read({Id{"generator.modulation.ctcss"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(std::get<bool>(back->at(0).second), !was) << "as the device prints it";
  expect_write_ok({{Id{"generator.modulation.ctcss"}, Value{was}}}, "the tone as it was");
  expect_write_ok({{Id{"generator.modulation"}, Value{std::string{"off"}}}}, "the modulation off");
  expect_write_ok({{Id{"generator.output"}, Value{false}}}, "the output off");
}

// The screen as a PNG, and a scan after it. With RFBENCH_RECORD_DIR the picture is written there to be looked at.
TEST_F(TinySaHardware, ATinySaCapturesItsScreenAndKeepsScanning) {
  open();
  expect_write_ok({{Id{"continuous"}, Value{false}}}, "stopped");
  restore_settings = {{Id{"continuous"}, Value{true}}};
  auto const scan_once = [&] {
    BenchSink sink;
    std::jthread const guard{[&](std::stop_token const &stop) {
      for(int i = 0; i < 200 && !stop.stop_requested(); ++i) {
        std::this_thread::sleep_for(100ms);
      }
      sink.request_close();
    }};
    EXPECT_TRUE(device->run("single_sweep", {}, progress).has_value());
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.frame_count();
  };
  EXPECT_EQ(scan_once(), 1U);
  auto const captured = device->run("screen.capture", {}, progress);
  ASSERT_TRUE(captured.has_value()) << captured.error().message;
  auto const &png = std::get<Bytes>(captured->at(0).second);
  ASSERT_GT(png.size(), 480U * 320U * 3U);
  EXPECT_EQ(std::to_integer<char>(png[1]), 'P');
  if(auto const dir = record_dir(); dir.has_value()) {
    std::ofstream out{dir.value() / "screen.png", std::ios::binary};
    std::ranges::transform(png, std::ostreambuf_iterator<char>{out}, [](std::byte byte) { return std::to_integer<char>(byte); });
  }
  EXPECT_EQ(scan_once(), 1U) << "the device keeps measuring after a capture";
}

// More samples a point make the scan longer; the direct path is switched on and off again.
TEST_F(TinySaHardware, ATinySaAveragesSamplesPerPointAndSwitchesTheDirectPath) {
  open();
  auto const before = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "continuous"}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"repeat"}, Value{std::int64_t{1}}}, {Id{"direct"}, Value{false}}};
  restore_settings.insert(restore_settings.end(), before->begin(), before->end());
  expect_write_ok({{Id{"sweep.start"}, Value{965e6}}, {Id{"sweep.stop"}, Value{985e6}}, {Id{"continuous"}, Value{false}}}, "the direct band");
  auto const seconds_of = [&](Values const &changes) {
    expect_write_ok(changes, "the setting");
    BenchSink sink;
    sink.pause_after_frames(1);
    EXPECT_TRUE(device->run("single_sweep", {}, progress).has_value());
    EXPECT_TRUE(device->acquire(sink).has_value());
    auto const frames = sink.frames();
    EXPECT_EQ(frames.size(), 1U);
    return frames.empty() ? 0.0 : std::chrono::duration<double>(frames.front()->time - frames.front()->time_start).count();
  };
  double const once = seconds_of({{Id{"repeat"}, Value{std::int64_t{1}}}});
  double const sixteen = seconds_of({{Id{"repeat"}, Value{std::int64_t{16}}}});
  EXPECT_GT(sixteen, 2 * once) << once << " s and " << sixteen << " s";
  expect_write_ok({{Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{965e6}}, {Id{"direct.stop"}, Value{985e6}}}, "direct on");
}

// A window entry that would leave start above stop is coerced onto the written edge with span 0. The unit test of the
// same name replays this session.
TEST_F(TinySaHardware, ATinySaCoercesAWindowWithStartAboveStop) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(before->at(0).second);
  double const stop0 = std::get<double>(before->at(1).second);

  auto const above = device->write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, progress);
  ASSERT_TRUE(above.has_value()) << above.error().message;
  ASSERT_EQ(above->results.size(), 1U);
  EXPECT_EQ(above->results[0].outcome, Outcome::coerced) << above->results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above->results[0].value), stop0 + 10e6);
  auto const collapsed = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(collapsed.has_value()) << collapsed.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(0).second), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(1).second), stop0 + 10e6); // the span is 0, the device's smallest

  auto const below = device->write({{Id{"sweep.stop"}, Value{start0}}}, progress);
  ASSERT_TRUE(below.has_value()) << below.error().message;
  ASSERT_EQ(below->results.size(), 1U);
  EXPECT_EQ(below->results[0].outcome, Outcome::coerced) << below->results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below->results[0].value), start0);
  auto const low = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(low.has_value()) << low.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(1).second), start0);

  // The window goes back to what the session found (bench rules: leave them as found).
  auto const restore = device->write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, progress);
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), stop0);
}

// The device recomputes the auto RBW from the span and the sweep time from the span and RBW; the writes read them back
// and they land in changed. The unit tests replay the recorded session.
TEST_F(TinySaHardware, ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime) {
  open();
  // The wide window with RBW auto: the device picks 100 kHz. The shortest sweep time hands it to the device, which runs
  // max(sweep time, what span and RBW need): a longer one left by an earlier session would hide the recomputation.
  expect_write_ok(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      "the wide window");
  // Narrow to 98.0–98.1 MHz: the auto RBW moves to 1 kHz and the sweep time to what 1 kHz needs; both differ from the
  // copies the wide write read back, so changed carries them.
  auto const narrow = device->write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, progress);
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  auto const *rbw = find_value(narrow->changed, "rbw");
  ASSERT_TRUE(rbw != nullptr) << "the window write did not report the RBW the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 1000.0);
  auto const *sweep_time = find_value(narrow->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the window write did not report the sweep time the device recomputed";
  EXPECT_GT(std::get<double>(*sweep_time), 0.0);
  // RBW 100 kHz by hand: the device sets the sweep time from the span and the RBW — below half a second at this span.
  auto const report = device->write({{Id{"rbw"}, Value{100e3}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *time = find_value(report->changed, "sweep_time");
  ASSERT_TRUE(time != nullptr) << "the RBW write did not report the sweep time the device recomputed";
  EXPECT_LT(std::get<double>(*time), 0.5);
}

TEST_F(TinySaHardware, ATinySaScanLongerThanTenSecondsReportsBusy) {
  open();
  expect_write_ok({{Id{"sweep.start"}, Value{93e6}}, {Id{"sweep.stop"}, Value{103e6}}, {Id{"rbw"}, Value{3000.0}}, {Id{"sweep_time"}, Value{12.0}}},
                  "a sweep over ten seconds"); // the device takes max(sweeptime, span/RBW): 10 MHz at 3 kHz needs ~14 s
  auto const start = std::chrono::steady_clock::now();
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const scan_seconds = std::chrono::duration<double>(frames[0]->time - frames[0]->time_start).count();
  EXPECT_GT(scan_seconds, 10.0) << "the scan was " << scan_seconds << " s: not longer than ten seconds";
  auto const busy_ends = sink.busy_ends();
  ASSERT_FALSE(busy_ends.empty()) << "a long scan reports busy";
  EXPECT_GE(busy_ends[0] - start, 10s) << "the first busy_until is the estimate from the device's sweeptime";
  EXPECT_LE(busy_ends[0] - start, 25s);
  auto const furthest = *std::ranges::max_element(busy_ends);
  EXPECT_GT(std::chrono::duration<double>(furthest - start).count(), 10.0) << "busy ended too early";
  auto const not_busy_after_long = sink.not_busy_count();
  EXPECT_GT(not_busy_after_long, 0U) << "the scan's end clears busy";

  // A short scan after the long one: new settings, so its estimate is the device's sweeptime 462 ms × 1.2 + 0.5 s, not
  // the long scan's duration.
  expect_write_ok({{Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{1e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{200}}},
                   {Id{"rbw.auto"}, Value{true}},
                   {Id{"sweep_time"}, Value{0.1}}},
                  "a short sweep");
  sink.pause_after_frames(2);
  auto const short_acquired = device->acquire(sink);
  ASSERT_TRUE(short_acquired.has_value()) << short_acquired.error().message;
  ASSERT_EQ(sink.frame_count(), 2U);
  EXPECT_EQ(sink.busy_ends().size(), busy_ends.size()) << "the short scan announced busy";
  EXPECT_EQ(sink.not_busy_count(), not_busy_after_long);
}

TEST_F(TinySaHardware, ATinySaScansOnceWhenArmed) {
  open();
  expect_write_ok({{Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{1e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{200}}},
                   {Id{"rbw.auto"}, Value{true}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"continuous"}, Value{false}}},
                  "a short stopped sweep");
  BenchSink sink;
  std::jthread guard{[&](std::stop_token const &stop) { // acquire must return by itself; this only bounds a failure
    for(int i = 0; i < 200 && !stop.stop_requested(); ++i) {
      std::this_thread::sleep_for(100ms);
    }
    sink.request_close();
  }};
  auto const stopped = device->acquire(sink);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  EXPECT_EQ(sink.frame_count(), 0U) << "stopped: acquire returns without a scan";
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const scanned = device->acquire(sink);
  guard.request_stop();
  ASSERT_TRUE(scanned.has_value()) << scanned.error().message;
  EXPECT_EQ(sink.frame_count(), 1U) << "an armed acquire delivers exactly one frame and returns";
}

TEST_F(TinySaHardware, ACloseDuringAThirtySecondScanReturnsWithin200MsAndTheNextOpenWaits) {
  open();
  // 30 s: the device takes max(sweeptime, span/RBW) — with RBW 30 kHz on 20 MHz the floor is 2 s, so 30 s holds.
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{30e3}}, {Id{"sweep_time"}, Value{30.0}}},
                  "a 30 s sweep");
  BenchSink sink;
  Result<void> acquired = Result<void>{};
  std::thread scanner([&] { acquired = device->acquire(sink); });
  ASSERT_TRUE(sink.wait_busy(10000ms)) << "the 30 s scan never announced busy";
  std::this_thread::sleep_for(5000ms); // the scan runs; the device is deaf
  auto const close_start = std::chrono::steady_clock::now();
  sink.request_close();
  scanner.join();
  auto const close_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - close_start).count();
  EXPECT_LE(close_ms, 200) << "close took " << close_ms << " ms";
  ASSERT_FALSE(acquired.has_value()) << "acquire on close answers cancelled";
  EXPECT_EQ(acquired.error().code, Code::cancelled);

  device.reset(); // the destructor does not read and does not wait for the deaf device
  auto const reopen_start = std::chrono::steady_clock::now();
  auto reopened = open_device(false);
  auto const reopen_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - reopen_start).count();
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  std::println("reopen after close during a scan: {:.2f} s", reopen_seconds);
  // Firmware that stays deaf until the scan ends makes the open wait; then it reports busy_until(max) after 2 s without
  // a prompt. Firmware that answers at once (tinysa.org ID, 2026-12) opens within 2 s.
  if(reopen_seconds > 2.5) {
    EXPECT_GT(reopen_seconds, 15.0) << "the next open neither answered at once nor waited for the scan to end";
    auto const ends = progress.busy_ends();
    EXPECT_TRUE(std::ranges::find(ends, SteadyTime::max()) != ends.end()) << "the waiting open did not report busy_until(max)";
  }
  auto const battery = reopened.value()->read({Id{"battery"}}, progress); // and the reopened device answers
  EXPECT_TRUE(battery.has_value()) << battery.error().message;
  device = std::move(*reopened);
}

// What the runner reports, watched for frames, values and the absence of unresponsive.
class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    bump("schema");
  }
  void values(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    {
      std::scoped_lock const lock{mutex};
      value_events.push_back(std::move(values));
    }
    condition.notify_all();
  }
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      ++received_frames;
      frame_times.push_back(std::chrono::steady_clock::now());
      last_frame = std::move(frame);
    }
    condition.notify_all();
  }
  void busy(std::optional<SteadyTime> until, std::string note) override {
    {
      std::scoped_lock const lock{mutex};
      ++busy_events;
      busy_log.emplace_back(until, std::move(note));
    }
    condition.notify_all();
  }
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> since) override { unresponsive_reported.store(true); }
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {}
  void closed([[maybe_unused]] std::optional<Error> reason) override { bump("closed"); }

  void bump(char const *kind) {
    {
      std::scoped_lock const lock{mutex};
      if(kind == std::string_view{"schema"}) {
        ++schema_count;
      } else if(kind == std::string_view{"busy"}) {
        ++busy_events;
      } else {
        ++close_events;
      }
    }
    condition.notify_all();
  }

  [[nodiscard]] std::size_t frame_count() {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }

  // The gaps between the arrivals of consecutive frames, in seconds.
  [[nodiscard]] std::vector<double> frame_intervals() {
    std::scoped_lock const lock{mutex};
    std::vector<double> out;
    for(std::size_t i = 1; i < frame_times.size(); ++i) {
      out.push_back(std::chrono::duration<double>(frame_times[i] - frame_times[i - 1]).count());
    }
    return out;
  }

  // The predicate of wait_for runs under mutex, so waiting for frames reads received_frames here; a predicate that called
  // frame_count() would re-lock the non-reentrant mutex and hang.
  [[nodiscard]] bool wait_frames(std::size_t wanted, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [this, wanted] { return received_frames >= wanted; });
  }

  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout = 10000ms) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, std::forward<Predicate>(predicate));
  }

  [[nodiscard]] bool saw_value(Id const &id, Value const &wanted) {
    std::scoped_lock const lock{mutex};
    for(auto const &event : value_events) {
      for(auto const &[value_id, value] : event) {
        if(value_id == id && value_equals(value, wanted)) {
          return true;
        }
      }
    }
    return false;
  }

  // The number of "waiting for trigger" busy events with no end (time_point::max), so a test can see the wait announce.
  // No lock: a wait_for predicate runs under the recorder's mutex and must not re-lock it.
  [[nodiscard]] std::size_t trigger_wait_count_locked() {
    std::size_t count = 0;
    for(auto const &[until, note] : busy_log) {
      if(note == "waiting for trigger" && until.has_value() && *until == SteadyTime::max()) {
        ++count;
      }
    }
    return count;
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> unresponsive_reported{false};
  std::size_t schema_count = 0;
  std::size_t received_frames = 0;
  std::size_t busy_events = 0;
  std::size_t close_events = 0;
  std::vector<std::pair<std::optional<SteadyTime>, std::string>> busy_log;
  std::vector<Values> value_events;
  std::vector<SteadyTime> frame_times;
  std::shared_ptr<Frame const> last_frame;
};

TEST_F(TinySaHardware, ATinySaFrameIntervalIsWithinTenPercentOfItsSweep) {
  open();
  expect_write_ok({{Id{"sweep.start"}, Value{90e6}},
                   {Id{"sweep.stop"}, Value{110e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw.auto"}, Value{true}}, // not the narrow RBW an earlier test left
                   {Id{"sweep_time"}, Value{0.2}}},
                  "the 90-110 MHz window at 0.2 s");
  // One bare scanraw through the plugin: its frame lasts from the command's write to the output's read.
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const bare = sink.frames();
  ASSERT_EQ(bare.size(), 1U) << "the bare scanraw delivered no frame";
  double const bare_s = std::chrono::duration<double>(bare[0]->time - bare[0]->time_start).count();
  ASSERT_GT(bare_s, 0.0);
  std::println("[M] one bare scanraw took {:.3f} s", bare_s);

  // Then 5 frames in a runner: the mean interval is at most 1.1 × that time.
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  ASSERT_TRUE(recorder.wait_frames(5, 30000ms)) << "fewer than 5 frames in the runner";
  auto const all = recorder.frame_intervals();
  ASSERT_GE(all.size(), 4U);
  std::vector<double> const intervals(all.begin(), all.begin() + 4); // a 6th frame may already have arrived
  double const mean = std::ranges::fold_left(intervals, 0.0, std::plus<>{}) / static_cast<double>(intervals.size());
  std::println("[M] the mean frame interval is {:.3f} s", mean);
  EXPECT_LE(mean, 1.1 * bare_s) << "the mean frame interval is more than 10 % over the bare scanraw";
  runner->close();
}

TEST_F(TinySaHardware, ATinySaRunsInARunnerForSixtySeconds) {
  open();
  // Keep every scan of the 60 s short and order-independent: a 100 kHz window needs 0.4 s even at RBW 1 kHz, so the
  // manual 2 s sweep time rules and no scan can run past the test's timeout. (the device takes max(sweeptime,
  // span/RBW).)
  expect_write_ok({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}, {Id{"rbw"}, Value{3000.0}}, {Id{"sweep_time"}, Value{2.0}}},
                  "the bounded scan setup");
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);

  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  ASSERT_TRUE(recorder.wait_frames(1, 15000ms)) << "no frame while watched";

  // A write during a scan: it pauses acquire, waits for the scan's end and brings its values.
  std::atomic<int> write_state{0}; // 0 pending, 1 ok, 2 failed
  runner->write({{Id{"rbw"}, Value{1000.0}}}, [&](Result<WriteReport> report) { write_state.store(report.has_value() ? 1 : 2); });
  ASSERT_TRUE(recorder.wait_for([&] { return write_state.load() != 0; }, 30000ms)) << "the write never finished";
  ASSERT_EQ(write_state.load(), 1) << "the write during a scan failed";

  auto const elapsed_at = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  // Continuous off for the last 45 s of the 60 s run: after 15 s acquire scans only when armed.
  while(elapsed_at() < 15.0) {
    std::this_thread::sleep_for(100ms);
  }
  std::atomic<int> off_state{0};
  runner->write({{Id{"continuous"}, Value{false}}}, [&](Result<WriteReport> report) { off_state.store(report.has_value() ? 1 : 2); });
  ASSERT_TRUE(recorder.wait_for([&] { return off_state.load() != 0; }, 30000ms)) << "the continuous write never finished";
  ASSERT_EQ(off_state.load(), 1);

  while(elapsed_at() < 55.0) { // the off stretch: no new frames come
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(recorder.frame_count(), 2U) << "frames during the watched run";
  EXPECT_FALSE(recorder.unresponsive_reported.load()) << "the runner reported the device unresponsive";
  EXPECT_TRUE(recorder.saw_value(Id{"rbw"}, Value{1000.0})) << "the write's values did not arrive";
  std::this_thread::sleep_for(3000ms); // let a scan that was pending when continuous went off finish and deliver
  auto const frames_after_off = recorder.frame_count();
  std::this_thread::sleep_for(4000ms); // stopped: acquire brings no new frames
  EXPECT_EQ(recorder.frame_count(), frames_after_off) << "frames come after continuous off";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.close_events >= 1; }, 5000ms)) << "close did not end the runner";
}

// A zero-span scan under trigger.mode normal waits for its trigger, the wait is reported as busy_until(max, "waiting
// for trigger"), a write during the wait discards the scan, and a close during the wait returns at once. The unit tests
// replay this session; the fixture's restore_settings writes trigger.mode auto back.
TEST_F(TinySaHardware, ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait) {
  open();
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"sweep.start"}, before->at(0).second},  {Id{"sweep.stop"}, before->at(1).second},
                      {Id{"sweep.points"}, before->at(2).second}, {Id{"rbw"}, before->at(3).second},
                      {Id{"attenuation"}, before->at(4).second},  {Id{"sweep_time"}, before->at(5).second},
                      {Id{"trigger.mode"}, Value{"auto"}}}; // the device reports no trigger state: the restore writes auto
  // The zero span at 100 MHz, a trigger level above every level the antenna can bring, and mode normal.
  expect_write_ok({{Id{"sweep.center"}, Value{100e6}},
                   {Id{"sweep.span"}, Value{0.0}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"trigger.level"}, Value{60.0}},
                   {Id{"trigger.mode"}, Value{"normal"}}},
                  "the zero span waiting for its trigger");
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  device = nullptr; // the runner owns the device now; the reopen at the end hands it back for the restore
  // (1) The watch: the busy "waiting for trigger" with no end, and no frame. The predicate runs under the recorder's
  // mutex, so it reads the busy log without re-locking it. From here on the steps are EXPECT, not ASSERT: a failure
  // must still reach the reopen of (5), so the teardown restores trigger.mode auto (the device reports no trigger state).
  runner->watch();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.trigger_wait_count_locked() > 0; }, 15000ms)) << "the wait never announced";
  EXPECT_EQ(recorder.frame_count(), 0U) << "a waiting scan delivered a frame";
  // (2) While the device still waits, the write of trigger.mode auto through the runner: the runner pauses the acquire,
  // the write discards the waiting scan, `trigger auto` reaches the device, and the write applies without a frame.
  std::atomic<int> auto_state{0};
  runner->write({{Id{"trigger.mode"}, Value{"auto"}}}, [&](Result<WriteReport> report) { auto_state.store(report.has_value() ? 1 : 2); });
  EXPECT_TRUE(recorder.wait_for([&] { return auto_state.load() != 0; }, 30000ms)) << "the write never finished";
  EXPECT_EQ(auto_state.load(), 1) << "the write during the wait failed";
  EXPECT_EQ(recorder.frame_count(), 0U) << "the discarded scan delivered a frame";
  // (3) trigger.mode normal again: the next scan waits and the busy announces again.
  std::atomic<int> normal_state{0};
  runner->write({{Id{"trigger.mode"}, Value{"normal"}}}, [&](Result<WriteReport> report) { normal_state.store(report.has_value() ? 1 : 2); });
  EXPECT_TRUE(recorder.wait_for([&] { return normal_state.load() != 0; }, 30000ms)) << "the write never finished";
  EXPECT_EQ(normal_state.load(), 1);
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.trigger_wait_count_locked() >= 2; }, 15000ms)) << "the wait did not announce again";
  // (4) The close during that wait returns at once.
  auto const close_start = std::chrono::steady_clock::now();
  runner->close();
  double const close_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - close_start).count();
  std::println("[trig] the close during the wait took {:.3f} s", close_s);
  EXPECT_LE(close_s, 0.2) << "the close during the wait did not return within 200 ms";
  // (5) The reopen; the fixture's teardown writes restore_settings (trigger.mode auto) to this device.
  auto reopened = open_device(false);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);
}

} // namespace
