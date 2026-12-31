// The recordings are hardware sessions with three edits: {"dir":"quiet"} lines, each making one 50 ms read time out; the
// `modulation` exchanges after the generator's `level`; the `rbw`, `attenuate` and `sweeptime` exchanges after a mode command.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "fake.hpp"
#include "spy.hpp"
#include "tinysa_internal.hpp"

#include "rfbench/device/plugin.hpp"
#include "rfbench/test_support/lossy_stream.hpp"
#include "rfbench/test_support/quiet_host.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;
using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

// pause_after_checks makes the n-th stop check return pause; pause_after_frames stops acquire once n frames have arrived.
class TestProgress final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(SteadyTime expected_end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    busy_end_times.push_back(expected_end);
    busy_note_log.emplace_back(note);
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if(close_requested.load()) {
      return StopReason::close;
    }
    if(pause_after_frame_count != 0) {
      std::scoped_lock const lock{mutex};
      if(received_frames.size() >= pause_after_frame_count) {
        return StopReason::pause;
      }
    }
    int const checks = ++stop_checks;
    if(close_after_check_count >= 0 && checks >= close_after_check_count) {
      return StopReason::close;
    }
    if(pause_after_check_count >= 0 && checks >= pause_after_check_count) {
      return StopReason::pause;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    std::scoped_lock const lock{mutex};
    changed_values.push_back(std::move(values));
  }
  void schema_changed() override {}

  void pause_after_checks(int count) {
    stop_checks.store(0);
    pause_after_check_count = count;
  }
  void close_after_checks(int count) {
    stop_checks.store(0);
    close_after_check_count = count;
  }
  void pause_after_frames(std::size_t count) { pause_after_frame_count = count; }
  void stop_pausing() {
    pause_after_check_count = -1;
    close_after_check_count = -1;
    pause_after_frame_count = 0;
  }
  void request_close() { close_requested.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return std::vector<std::shared_ptr<Frame const>>{received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::vector<SteadyTime> busy_ends() const {
    std::scoped_lock const lock{mutex};
    return busy_end_times;
  }
  [[nodiscard]] std::vector<std::string> busy_notes() const {
    std::scoped_lock const lock{mutex};
    return busy_note_log;
  }
  [[nodiscard]] std::vector<Values> changes() const {
    std::scoped_lock const lock{mutex};
    return changed_values;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }

private:
  mutable std::mutex mutex;
  std::atomic<bool> close_requested{false};
  mutable std::atomic<int> stop_checks{0};
  std::atomic<int> pause_after_check_count{-1};
  std::atomic<int> close_after_check_count{-1};
  std::atomic<std::size_t> pause_after_frame_count{0};
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<SteadyTime> busy_end_times;
  std::vector<std::string> busy_note_log;
  std::size_t not_busy_calls = 0;
  std::vector<Values> changed_values;
};

// Tells a plugin which level it keeps.
class LoggingHost final : public Host {
public:
  explicit LoggingHost(Level kept) : kept_level{kept} {}

  void log([[maybe_unused]] Level level, std::string message) override {
    std::scoped_lock const lock{mutex};
    logged_lines.push_back(std::move(message));
  }
  [[nodiscard]] Level log_level() const override { return kept_level; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }

  [[nodiscard]] std::vector<std::string> lines() const {
    std::scoped_lock const lock{mutex};
    return logged_lines;
  }

private:
  Level kept_level;
  mutable std::mutex mutex;
  std::vector<std::string> logged_lines;
};

std::vector<std::string> open_logging(char const *name, Level kept);

bool is_traffic(std::string const &line) { return line.starts_with("> ") || line.starts_with("< "); }

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl"); }

std::vector<std::string> open_logging(char const *name, Level kept) {
  auto stream = transport::replay(recording(name));
  EXPECT_TRUE(stream.has_value());
  if(!stream.has_value()) {
    return {};
  }
  LoggingHost host{kept};
  TestProgress progress;
  auto device = open_tinysa(std::move(*stream), host, progress);
  EXPECT_TRUE(device.has_value());
  return host.lines();
}

class Session {
public:
  explicit Session(char const *name) {
    auto stream = transport::replay(recording(name));
    if(!stream.has_value()) {
      open_message = stream.error().message;
      return;
    }
    auto device = open_tinysa(std::move(*stream), host, test_progress);
    if(!device.has_value()) {
      open_message = device.error().message;
      return;
    }
    opened_device = std::move(*device);
  }

  [[nodiscard]] bool ok() const { return opened_device != nullptr; }
  [[nodiscard]] std::string const &message() const { return open_message; }
  Device &device() { return *opened_device; }
  TestProgress &progress() { return test_progress; }

private:
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress test_progress;
  std::unique_ptr<Device> opened_device;
  std::string open_message;
};

std::unique_ptr<Session> open_session(char const *name) {
  auto session = std::make_unique<Session>(name);
  EXPECT_TRUE(session->ok()) << name << ": open failed: " << session->message();
  return session;
}

using rfbench::tinysa_spy::SpyStream;

// For commands no recording holds.
class ScriptedStream final : public transport::Stream {
public:
  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    std::string command{data};
    while(!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    auto const found = answers.find(command);
    pending = found != answers.end() ? std::optional<std::string>{found->second} : std::nullopt;
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(pending.has_value()) {
      // an answer holding the delimiter is several replies, each read on its own
      auto const end = pending->find(delimiter);
      if(end != std::string::npos) {
        std::string out = pending->substr(0, end + delimiter.size());
        pending->erase(0, end + delimiter.size());
        return out;
      }
      std::string out = *pending + std::string{delimiter};
      pending.reset();
      return out;
    }
    if(late.has_value() && silent_reads > 0) {
      --silent_reads;
      if(silent_reads == 0) {
        pending = std::exchange(late, std::nullopt);
      }
    }
    if(read_failure.has_value()) {
      return std::unexpected(transport::Error{.status = *read_failure, .message = "the scripted stream fails"});
    }
    std::this_thread::sleep_for(timeout);
    return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the scripted stream holds no answer"});
  }
  [[nodiscard]] std::string_view waiting() const override { return arrived; }
  void discard_input() override {}

  std::string arrived;                        // the start of an answer that has not ended
  std::map<std::string, std::string> answers; // by command, without its \r
  std::vector<std::string> writes;            // every write, in order
  std::optional<std::string> late;            // comes after `silent_reads` reads without an answer
  int silent_reads = 0;
  std::optional<transport::Status> read_failure; // a read with no answer fails this way instead of timing out

private:
  std::optional<std::string> pending;
};

// Each carries the device's echo of the command; the stream appends the `ch> ` prompt.
std::map<std::string, std::string> open_answers() {
  return {{"", "?\r\n"}, // the sync's empty line: the shell answers `?`
          {"version", "version\r\ntinySA4_v1.4-347\r\n"},
          {"info", "info\r\ntinySA ULTRA+ ZS407\r\n"},
          {"sweep", "sweep\r\n88000000 108000000 450\r\n"},
          {"rbw", "rbw\r\n100kHz\r\n"},
          {"attenuate", "attenuate\r\n30\r\n"},
          {"sweeptime", "sweeptime\r\n192ms\r\n"},
          {"trace", "trace\r\n1: dBm -20.000000000 10.000000000 \r\n"},
          {"vbat", "vbat\r\n4275 mV\r\n"},
          {"status", "status\r\nready\r\n"},
          {"mode low input", "mode low input\r\n"}, // sent before the first setting or scan
          // asked in the generator mode
          {"modulation", "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation|burst|period|ontime|count|trigger|ctcss [value]\r\n"},
          {"modulation ctcss", "modulation ctcss\r\noff\r\n"}};
}

// The product waits 2 s.
constexpr TinySaOptions quick{.command_timeout = 200ms};

struct ScriptedSession {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  ScriptedStream *stream = nullptr;
  std::unique_ptr<Device> device;

  explicit ScriptedSession(TinySaOptions options = quick, std::string const &window = "") {
    auto owned = std::make_unique<ScriptedStream>();
    owned->answers = open_answers();
    if(!window.empty()) {
      owned->answers["sweep"] = "sweep\r\n" + window + "\r\n";
    }
    stream = owned.get();
    auto opened = open_tinysa(std::move(owned), host, progress, options);
    EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
    if(opened.has_value()) {
      device = std::move(*opened);
    }
  }
};

// The recorder's escapes undone; "" for a line without data.
std::string line_data(std::string_view line) {
  auto const data_key = line.find(R"("data":")");
  if(data_key == std::string_view::npos) {
    return {};
  }
  std::string out;
  for(std::size_t i = data_key + 8; i < line.size();) {
    char const current = line[i];
    if(current == '"') {
      break;
    }
    if(current == '\\' && i + 1 < line.size()) {
      char const next = line[i + 1];
      switch(next) {
      case 'r':
        out += '\r';
        break;
      case 'n':
        out += '\n';
        break;
      case 't':
        out += '\t';
        break;
      default:
        out += next;
        break;
      }
      i += 2;
    } else {
      out += current;
      ++i;
    }
  }
  return out;
}

std::vector<std::string> split_tokens(std::string_view command) {
  std::vector<std::string> tokens;
  std::istringstream input{std::string{command}};
  for(std::string token; input >> token;) {
    tokens.push_back(token);
  }
  return tokens;
}

// As the FM-band hardware session writes it.
Values fm_matrix() {
  return {{Id{"sweep.start"}, Value{88e6}},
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
          {Id{"continuous"}, Value{true}}};
}

struct MatrixSession {
  std::unique_ptr<Session> session;
  std::optional<WriteReport> report;
};

MatrixSession open_matrix() {
  MatrixSession matrix;
  matrix.session = open_session("ATinySaSweepsTheFmBand");
  if(!matrix.session->ok()) {
    return matrix;
  }
  auto report = matrix.session->device().write(fm_matrix(), matrix.session->progress());
  if(report.has_value()) {
    matrix.report = std::move(*report);
  } else {
    ADD_FAILURE() << "the matrix write failed: " << report.error().message;
  }
  return matrix;
}

WriteResult const *result_for(WriteReport const &report, std::string_view id) {
  for(auto const &result : report.results) {
    if(result.id == id) {
      return &result;
    }
  }
  return nullptr;
}

TEST(TinySa, TheTinySaModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_TINYSA);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "tinysa");
  auto const found = (*library)->driver().discover(DiscoveryContext{}); // no context ports: the real bus stays untouched
  EXPECT_TRUE(found.empty());
}

TEST(TinySa, AConfiguredAndAnOpenPortAreFoundOnce) {
  std::string const path = "/dev/rfbench_a";
  DiscoveryContext context;
  context.serial_ports = {
      {.path = path, .usb = {.vendor_id = 0x0483, .product_id = 0x5740, .serial = "400", .product = "tinySA4", .manufacturer = ""}}};
  context.configured = {"tinysa:" + path + "?record=a.jsonl"};
  context.open = {"tinysa:" + path};
  auto const found = TinySaDriver{}.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, context.configured.front());
  EXPECT_TRUE(found[0].in_use);
}

TEST(TinySa, ATinySaIsDiscoveredByUsbIdAndProduct) {
#ifdef _WIN32
  GTEST_SKIP() << "the ports come from a made-up sysfs tree; Windows asks SetupAPI";
#endif
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs"); // the fake tree
  ASSERT_FALSE(context.serial_ports.empty());
  TinySaDriver driver;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U) << "only the tinySA4 port matches; the NanoVNA shares the USB ID";
  EXPECT_EQ(found[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(found[0].label, "tinySA4");
  EXPECT_TRUE(found[0].serial.empty()); // the CDC serial is 400 on every unit
  EXPECT_FALSE(found[0].in_use);
}

// Newer firmware enumerates under the tinysa.org ID with a unit serial.
TEST(TinySa, ATinySaWithTheTinysaOrgUsbIdIsDiscoveredWithItsSerial) {
#ifdef _WIN32
  GTEST_SKIP() << "the ports come from a made-up sysfs tree; Windows asks SetupAPI";
#endif
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs-tinysa-org");
  ASSERT_EQ(context.serial_ports.size(), 1U);
  TinySaDriver driver;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(found[0].label, "tinySA4");
  EXPECT_EQ(found[0].serial, "2052305B2039");
}

TEST(TinySa, ATinySaListsAConfiguredAddressByItsSysfsIdentity) {
#ifdef _WIN32
  GTEST_SKIP() << "the ports come from a made-up sysfs tree; Windows asks SetupAPI";
#endif
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs");
  ASSERT_EQ(context.serial_ports.size(), 3U);
  TinySaDriver driver;

  context.configured = {"tinysa:/dev/ttyACM0", "tinysa:/dev/ttyACM1", "sim:analyzer"}; // ttyACM1 is the NanoVNA
  auto const plain = driver.discover(context);
  ASSERT_EQ(plain.size(), 1U);
  EXPECT_EQ(plain[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(plain[0].label, "tinySA4"); // the identity comes from sysfs, not from the address
  EXPECT_TRUE(plain[0].serial.empty());
  EXPECT_FALSE(plain[0].in_use);

  // Stands for /dev/serial/by-id/...; the target need not exist.
  std::error_code ec;
  auto const dir = std::filesystem::path{testing::TempDir()} / ("tinysa-" + std::to_string(std::random_device{}()));
  std::filesystem::create_directories(dir, ec);
  ASSERT_FALSE(ec) << "cannot create " << dir;
  auto const link = dir / "tinysa-link";
  std::filesystem::create_symlink("/dev/ttyACM0", link, ec);
  ASSERT_FALSE(ec) << "cannot create the symlink";

  context.configured = {"tinysa:" + link.string()};
  auto const linked = driver.discover(context);
  ASSERT_EQ(linked.size(), 1U) << "the port is listed under the configured address, not again under its own path";
  EXPECT_EQ(linked[0].address, "tinysa:" + link.string());

  context.configured = {"tinysa:" + link.string(), "tinysa:/dev/ttyACM0"};
  auto const both = driver.discover(context);
  ASSERT_EQ(both.size(), 1U) << "two configured addresses for one port list only the first";
  EXPECT_EQ(both[0].address, "tinysa:" + link.string());

  std::filesystem::remove_all(dir, ec);
}

TEST(TinySa, NoRecordingContainsANeverSendCommand) {
  std::size_t lines = 0;
  for(auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_TINYSA_DATA}) {
    if(!entry.is_regular_file() || entry.path().extension() != ".jsonl") {
      continue;
    }
    std::ifstream file{entry.path()};
    std::string line;
    while(std::getline(file, line)) {
      if(line.find(R"("dir":"tx")") == std::string::npos) {
        continue;
      }
      ++lines;
      auto const command = line_data(line);
      EXPECT_FALSE(rfbench::tinysa_fake::is_never_send(command)) << entry.path().filename() << ": never-send command '" << command << "'";
    }
  }
  EXPECT_GT(lines, 0U) << "the recordings hold no tx lines";
}

TEST(TinySaTrace, ATraceHostSeesEveryExchange) {
  auto const lines = open_logging("ATinySaOpens", Level::trace);
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("> "); }));
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("< "); }));
}

TEST(TinySaTrace, AHostBelowTraceSeesNoExchange) {
  auto const lines = open_logging("ATinySaOpens", Level::debug);
  EXPECT_FALSE(std::ranges::any_of(lines, &is_traffic)) << "the plugin built a trace line it need not";
}

TEST(TinySa, ATinySaOpensIntoTheAnalyzer) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const schema = session->device().schema();
  EXPECT_EQ(schema.device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347-gb87432b)"); // the firmware answers its build's git hash
  for(auto const *id : {"mode",          "sweep.start", "sweep.stop",       "sweep.center", "sweep.span", "sweep.points",      "rbw",
                        "rbw.auto",      "attenuation", "attenuation.auto", "sweep_time",   "preamp",     "spur_removal",      "ref_level",
                        "display.range", "enbw_ratio",  "battery",          "status",       "continuous", "calibration.output"}) {
    EXPECT_TRUE(std::ranges::any_of(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; })) << "no parameter " << id;
  }
  EXPECT_TRUE(std::ranges::none_of(schema.parameters, [](Parameter const &parameter) { return parameter.id.starts_with("generator."); }));
  auto const &mode = *std::ranges::find(schema.parameters, Id{"mode"}, &Parameter::id);
  ASSERT_EQ(mode.choices.size(), 2U);
  EXPECT_EQ(mode.choices[0].id, "analyzer");
  EXPECT_EQ(mode.choices[1].id, "generator");
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "spectrum");
  ASSERT_EQ(schema.streams[0].channels.size(), 1U);
  EXPECT_EQ(schema.streams[0].channels[0], "trace[1]");
  ASSERT_EQ(schema.actions.size(), 2U);
  EXPECT_EQ(schema.actions[0].id, "single_sweep");
  EXPECT_EQ(schema.actions[1].id, "screen.capture");

  auto const values = session->device().read({}, session->progress());
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto find = [&](char const *id) -> Value const * { return find_value(*values, id); };
  ASSERT_TRUE(find("mode") != nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find("mode"))); // the open reads no mode: the device prints none
  EXPECT_GT(std::get<double>(*find("battery")), 2.5);
  EXPECT_LT(std::get<double>(*find("battery")), 5.5);
  EXPECT_GT(std::get<double>(*find("rbw")), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find("enbw_ratio")), 1.065);
  EXPECT_EQ(std::get<std::string>(*find("status")), "Resumed");
  EXPECT_TRUE(std::get<bool>(*find("continuous")));
}

// No `output off`, no `mode low input`, no resume of a paused device.
TEST(TinySa, ATinySaOpenSendsNoResetCommand) {
  auto stream = transport::replay(recording("ATinySaOpens"));
  ASSERT_TRUE(stream.has_value()) << stream.error().message;
  auto spy = std::make_unique<SpyStream>(std::move(*stream));
  SpyStream const &log = *spy;
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(spy), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  std::vector<std::string> const reads_only = {"\r",          "sweep\r",     "version\r", "info\r", "rbw\r",
                                               "attenuate\r", "sweeptime\r", "trace\r",   "vbat\r", "status\r"};
  EXPECT_EQ(log.writes, reads_only);
}

// The device prints no RBW or attenuation auto state, no LNA, spur removal, trigger or Ultra settings.
TEST(TinySa, ATinySaOpenReadsTheUnreportedStatesAsNoValue) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const values = session->device().read({}, session->progress());
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto find = [&](char const *id) -> Value const * { return find_value(*values, id); };
  // The open does not read ext_gain; this read does.
  for(auto const *id : {"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level", "display.range", "battery", "ext_gain"}) {
    ASSERT_TRUE(find(id) != nullptr) << "no value for " << id;
    EXPECT_TRUE(std::holds_alternative<double>(*find(id))) << id << " should hold a number";
  }
  ASSERT_TRUE(find("status") != nullptr);
  EXPECT_TRUE(std::holds_alternative<std::string>(*find("status")));
  ASSERT_TRUE(find("trace[1].mode") != nullptr);
  EXPECT_TRUE(std::holds_alternative<std::string>(*find("trace[1].mode"))) << "the trace mode this read queried";
  for(auto const *id : {"rbw.auto", "attenuation.auto", "preamp", "spur_removal", "lna2", "agc", "avoid", "ultra", "trigger.mode", "trigger.level"}) {
    ASSERT_TRUE(find(id) != nullptr) << "no value entry for " << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(id))) << id << " should hold no value";
  }
}

Values short_window(); // defined below with the sessions that write it

// The plugin does not know the device's mode after the open, so the first acquisition sends it.
TEST(TinySa, ATinySaAcquireSendsTheModeOnce) {
  auto stream = transport::replay(recording("ATinySaScansOnceWhenArmed"));
  ASSERT_TRUE(stream.has_value()) << stream.error().message;
  auto spy = std::make_unique<SpyStream>(std::move(*stream));
  SpyStream const &log = *spy;
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  progress.pause_after_frames(1); // one frame ends the call
  auto device = open_tinysa(std::move(spy), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto changes = short_window(); // the recording holds it between the open and the scan
  auto const written = (*device)->write(changes, progress);
  ASSERT_TRUE(written.has_value()) << (written.has_value() ? "" : written.error().message);
  auto const acquired = (*device)->acquire(progress);
  ASSERT_TRUE(acquired.has_value()) << (acquired.has_value() ? "" : acquired.error().message);
  ASSERT_EQ(progress.frames().size(), 1U);
  auto const modes = std::ranges::count(log.writes, std::string{"mode low input\r"});
  EXPECT_EQ(modes, 1) << "the acquisition sent the mode " << modes << " times";
  auto const scan = std::ranges::count_if(log.writes, [](std::string const &write) { return write.starts_with("scanraw "); });
  EXPECT_EQ(scan, 1);
}

TEST(TinySa, ATinySaScanShowsThePointsItHasPrinted) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n"; // and none to the scan
  // 100 dB above -174 dBm and 101 dB: 3200 and 3232 of 1/32 dB; the third point has not come whole
  session.stream->arrived = std::string{"scanraw 88000000 108000000 450\r\n{x\x80\x0Cx\xA0\x0Cx\x80", 41};
  session.progress.pause_after_frames(1);
  session.progress.close_after_checks(100);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_FALSE(frames[0]->complete);
  EXPECT_EQ(frames[0]->swept, 2U);
  EXPECT_EQ(std::get<Grid>(frames[0]->x.points).count, 450U);
  auto const &levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
  ASSERT_EQ(levels.size(), 450U);
  EXPECT_FLOAT_EQ(levels[0], -74.0F);
  EXPECT_FLOAT_EQ(levels[1], -73.0F);
  EXPECT_TRUE(std::isnan(levels[2]));
}

// After a discarded trigger wait the empty block of the old scan stands in front of the new one.
TEST(TinySa, ATinySaEmptyBlockAheadOfARunningScanIsSkipped) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->arrived = std::string{"scanraw 88000000 108000000 450\r\n{}{x\x80\x0Cx\xA0\x0C", 41};
  session.progress.pause_after_frames(1);
  session.progress.close_after_checks(100);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const frames = session.progress.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
  EXPECT_FLOAT_EQ(levels[0], -74.0F);
  EXPECT_FLOAT_EQ(levels[1], -73.0F);
}

TEST(TinySa, ATinySaWithAnImpossibleSweepIsRefused) {
  for(std::string const sweep :
      {"nan 108000000 450", "88000000 inf 450", "108000000 88000000 450", "88000000 108000000 0", "88000000 108000000 1e18"}) {
    auto stream = std::make_unique<ScriptedStream>();
    stream->answers = open_answers();
    stream->answers["sweep"] = "sweep\r\n" + sweep + "\r\n";
    rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
    TestProgress progress;
    EXPECT_FALSE(open_tinysa(std::move(stream), host, progress, quick).has_value()) << sweep;
  }
}

TEST(TinySa, ATinySaSwitchOnWhoseReplyIsLostSwitchesTheOutputOffAgain) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"}, {"output off", "output off\r\n"}}); // no answer to output on
  ScriptedStream *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  ASSERT_TRUE((*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  auto const report = (*device)->write({{Id{"generator.output"}, Value{true}}}, progress);
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::timeout);
  ASSERT_FALSE(spy->writes.empty());
  EXPECT_EQ(spy->writes.back(), "output off\r");
}

TEST(TinySa, ATinySaLostSwitchOnWhoseOffFailsReadsOn) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"}}); // no answer to output on, none to output off
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  ASSERT_TRUE((*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  ASSERT_FALSE((*device)->write({{Id{"generator.output"}, Value{true}}}, progress).has_value());
  auto const read = (*device)->read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(read.has_value());
  ASSERT_EQ(read->size(), 1U);
  EXPECT_TRUE(std::get<bool>(read->front().second));
}

// The reply to `output on` that comes after its time limit is the next thing read.
TEST(TinySa, ATinySaLateReplyToSwitchOnDoesNotConfirmTheSwitchOff) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low output"] = "mode low output\r\n";
  session.stream->answers["output off"] = "output on\r\n"; // the late reply, and none to the off itself
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  ASSERT_FALSE(session.device->write({{Id{"generator.output"}, Value{true}}}, session.progress).has_value());
  auto const read = session.device->read({Id{"generator.output"}}, session.progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_TRUE(std::get<bool>(read->front().second));
}

// An earlier command's reply that comes first is skipped, so no value shifts to the next read.
TEST(TinySa, ATinySaSkipsTheLateReplyOfAnEarlierCommand) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["rbw"] = "attenuate\r\n5\r\nch> {}rbw\r\n30kHz\r\n";
  session.stream->answers["attenuate"] = "attenuate\r\n10\r\n";
  auto const values = session.device->read({Id{"rbw"}, Id{"attenuation"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 30e3);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 10.0);
}

TEST(TinySa, ATinySaGeneratorModeWrites) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"},
                          {"freq 433000000", "freq 433000000\r\n"},
                          {"level -20", "level -20\r\n"},
                          {"level -19", "level -19\r\n"}, // the coerced limit of the write below
                          {"output on", "output on\r\n"},
                          {"output off", "output off\r\n"}});
  ScriptedStream *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::rejected);
  report = (*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "mode")->outcome, Outcome::applied);
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(std::ranges::count(spy->writes, std::string{"mode low output\r"}), 1);
  EXPECT_FALSE((*device)->run("single_sweep", {}, progress).has_value());
  report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}},
                            progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.output")->outcome, Outcome::applied);
  auto const &writes = spy->writes;
  EXPECT_NE(std::ranges::find(writes, std::string{"freq 433000000\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"level -20\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"output on\r"}), writes.end());
  report = (*device)->write({{Id{"generator.level"}, Value{0.0}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(*report, "generator.level")->value), -19.0);
  // No mode command, no scan, no frame.
  auto const sent_before = spy->writes.size();
  auto const acquired = (*device)->acquire(progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_TRUE(progress.frames().empty());
  EXPECT_TRUE(std::all_of(spy->writes.begin() + static_cast<std::ptrdiff_t>(sent_before), spy->writes.end(), [](std::string const &write) {
    return write == "vbat\r";
  })) << "the acquisition sent a command that changes the device";
}

struct GeneratorSession : ScriptedSession {
  GeneratorSession() {
    for(auto const *command :
        {"mode low output", "mode low input", "output off", "modulation off", "modulation am", "modulation fm", "modulation freq 1000",
         "modulation depth 80", "modulation deviation 3000", "levelchange -10", "sweep start 100000000", "sweep stop 200000000", "sweep span 0",
         "sweeptime 2", "freq 433000000", "caloutput off", "caloutput 30", "caloutput 10"}) {
      stream->answers[command] = std::string{command} + "\r\n";
    }
    stream->answers["calc 1"] = "calc 1\r\nOFF\r\n";
    stream->answers["ext_gain"] = "ext_gain\r\n0.0\r\n";
  }
  WriteResult set(char const *id, Value value) {
    auto const report = device->write({{Id{id}, std::move(value)}}, progress);
    EXPECT_TRUE(report.has_value()) << id << ": " << report.error().message;
    return report.has_value() ? report->results.at(0) : WriteResult{};
  }
  Value value(char const *id) {
    auto const values = device->read({Id{id}}, progress);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->at(0).second : Value{};
  }
  [[nodiscard]] std::size_t sent(std::string const &command) const {
    return static_cast<std::size_t>(std::ranges::count(stream->writes, command + "\r"));
  }
};

TEST(TinySa, ATinySaGeneratorSettingsSendTheirCommands) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"am"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.sent("modulation am"), 0U) << "a generator setting was sent in the analyzer mode";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.value("generator.modulation").index(), 0U) << "unknown until written";

  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"am"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"nfm"}}).outcome, Outcome::rejected) << "the Ultra has no NFM";
  EXPECT_EQ(session.set("generator.modulation.frequency", Value{1000.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.depth", Value{80.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.deviation", Value{3000.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.level_change", Value{-10.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.sweep.time", Value{2.0}).outcome, Outcome::coerced) << "the device still prints 192 ms";
  for(auto const *command :
      {"modulation am", "modulation freq 1000", "modulation depth 80", "modulation deviation 3000", "levelchange -10", "sweeptime 2"}) {
    EXPECT_EQ(session.sent(command), 1U) << command;
  }

  session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
  EXPECT_EQ(session.set("generator.sweep.start", Value{100e6}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.sweep.stop", Value{200e6}).outcome, Outcome::applied);
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.span")), 100e6);
  session.stream->answers["sweep"] = "sweep\r\n150000000 150000000 450\r\n";
  EXPECT_EQ(session.set("generator.sweep.span", Value{0.0}).outcome, Outcome::applied);
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.stop")), 150e6) << "the window as the device reports it";
  session.set("generator.frequency", Value{433e6});
  EXPECT_EQ(session.value("generator.sweep.start").index(), 0U) << "one frequency ends the sweep";

  // A mode change resets the device's generator settings; the copies go with them.
  session.set("mode", Value{std::string{"analyzer"}});
  EXPECT_EQ(std::get<double>(session.value("sweep.start")), 88e6) << "the analyzer's window moved";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.value("generator.modulation").index(), 0U);
  EXPECT_EQ(session.value("generator.level_change").index(), 0U);
}

// The firmware answers arguments it does not take with its usage line.
TEST(TinySa, ATinySaUsageReplyRejectsTheSetting) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["modulation fm"] = "modulation fm\r\nusage: modulation off|am\r\n";
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"fm"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.value("generator.modulation").index(), 0U);
}

TEST(TinySa, ATinySaCalibrationOutputIsUnknownUntilWritten) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  EXPECT_EQ(session.value("calibration.output").index(), 0U);
  EXPECT_EQ(session.set("calibration.output", Value{std::string{"5"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.set("calibration.output", Value{std::string{"30"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("caloutput 30"), 1U);
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "30");
  // An off that is not confirmed keeps reading on.
  session.stream->answers.erase("caloutput off");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"off"}}}}, session.progress).has_value());
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "30");
}

TEST(TinySa, ATinySaLostCalibrationSwitchOnSendsOff) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers.erase("caloutput 10");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"10"}}}}, session.progress).has_value());
  EXPECT_EQ(session.stream->writes.back(), "caloutput off\r");
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "off");
  session.stream->answers.erase("caloutput off");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"10"}}}}, session.progress).has_value());
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "10");
}

TEST(TinySa, ATinySaSettingsAndTheModeSwitchNoOutputOn) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  ASSERT_TRUE(session.device->read({}, session.progress).has_value());
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
  for(auto const &[id, value] : Values{{Id{"generator.frequency"}, Value{433e6}},
                                       {Id{"generator.modulation"}, Value{std::string{"am"}}},
                                       {Id{"generator.modulation.frequency"}, Value{1000.0}},
                                       {Id{"generator.modulation.depth"}, Value{80.0}},
                                       {Id{"generator.modulation.deviation"}, Value{3000.0}},
                                       {Id{"generator.level_change"}, Value{-10.0}},
                                       {Id{"generator.sweep.start"}, Value{100e6}},
                                       {Id{"generator.sweep.time"}, Value{2.0}}}) {
    EXPECT_NE(session.set(id.c_str(), value).outcome, Outcome::rejected) << id;
  }
  ASSERT_TRUE(session.device->read({}, session.progress).has_value());
  session.set("mode", Value{std::string{"analyzer"}});
  session.set("continuous", Value{false});
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const writes = session.stream->writes; // the device owns the stream and takes it with it
  session.device.reset();
  for(auto const &write : writes) {
    EXPECT_NE(write, "output on\r");
    EXPECT_TRUE(!write.starts_with("caloutput") || write == "caloutput off\r") << write;
  }
}

// The range the device prints in the generator mode, not the model table's.
TEST(TinySa, ATinySaTakesTheGeneratorLevelRangeFromTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["level"] = "level\r\nusage: level -76..-6\r\n";
  session.stream->answers["level -6"] = "level -6\r\n";
  session.set("mode", Value{std::string{"generator"}});
  auto const schema = session.device->schema();
  auto const level = std::ranges::find(schema.parameters, Id{"generator.level"}, &Parameter::id);
  ASSERT_NE(level, schema.parameters.end());
  EXPECT_DOUBLE_EQ(level->ranges.at(0).min, -76.0);
  EXPECT_DOUBLE_EQ(level->ranges.at(0).max, -6.0);
  auto const result = session.set("generator.level", Value{3.0});
  EXPECT_EQ(result.outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result.value), -6.0);
}

// Each read runs a sweep of the device, reads and resumes.
TEST(TinySa, ATinySaChannelPowerIsReadAfterOneSweepOfTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  for(auto const *command :
      {"measure channel_power 98000000 200000", "measure off", "waitscan 1", "resume", "sweep start 88000000", "sweep stop 108000000"}) {
    answers[command] = std::string{command} + "\r\n";
  }
  answers["channel"] = "channel\r\nchannel[1] : -98.1\r\nchannel[2] : -97.8\r\nchannel[3] : -99.0\r\n";
  EXPECT_EQ(session.value("measurement.channel_power").index(), 0U);
  EXPECT_EQ(session.sent("waitscan 1"), 0U) << "nothing is measured";
  EXPECT_EQ(session.set("measurement", Value{std::string{"channel_power"}}).outcome, Outcome::applied);
  auto const values =
      session.device->read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), -98.1);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), -97.8);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(2).second), -99.0);
  EXPECT_EQ(session.sent("waitscan 1"), 1U);
  EXPECT_EQ(session.sent("resume"), 1U);
  // A failed readout resumes the device all the same.
  answers.erase("channel");
  EXPECT_FALSE(session.device->read(std::vector<Id>{"measurement.channel_power"}, session.progress).has_value());
  EXPECT_EQ(session.sent("resume"), 2U);
  // The wait for the sweep is made from the sweep time, which may be no sane number.
  for(auto const *time : {"inf", "1e300", "-5s"}) {
    answers["sweeptime"] = "sweeptime\r\n" + std::string{time} + "\r\n";
    std::ignore = session.device->read(std::vector<Id>{"sweep_time"}, session.progress);
    double const held = std::get<double>(session.value("sweep_time"));
    EXPECT_TRUE(held >= 0 && held <= 3600) << time << " is held as " << held;
  }
  // `measure off` leaves the measurement's window.
  EXPECT_EQ(session.set("measurement", Value{std::string{"off"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("sweep start 88000000"), 1U);
  EXPECT_EQ(session.value("measurement.channel_power").index(), 0U);
}

TEST(TinySa, ATinySaGeneratesWithEverySetting) {
  auto const session = open_session("ATinySaGeneratesWithEverySetting");
  ASSERT_TRUE(session->ok());
  Device &device = session->device();
  Progress &progress = session->progress();
  ASSERT_TRUE(device.read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  auto const off = device.read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(off.has_value()) << off.error().message;
  EXPECT_FALSE(std::get<bool>(off->at(0).second));
  ASSERT_TRUE(device.write({{Id{"generator.frequency"}, Value{433.92e6}}}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"generator.level"}, Value{-30.0}}}, progress).has_value());
  auto const switched_on = device.write({{Id{"generator.output"}, Value{true}}}, progress);
  ASSERT_TRUE(switched_on.has_value()) << switched_on.error().message;
  EXPECT_EQ(switched_on->results.at(0).outcome, Outcome::applied);
}

TEST(TinySa, ATinySaMeasuresChannelPower) {
  auto const session = open_session("ATinySaMeasuresChannelPower");
  ASSERT_TRUE(session->ok());
  Device &device = session->device();
  Progress &progress = session->progress();
  ASSERT_TRUE(device.read(std::vector<Id>{"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level"}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"sweep.start"}, Value{97.95e6}}, {Id{"sweep.stop"}, Value{98.05e6}}}, progress).has_value());
  auto const switched_on =
      device.write({{Id{"measurement.channel_width"}, Value{200e3}}, {Id{"measurement"}, Value{std::string{"channel_power"}}}}, progress);
  ASSERT_TRUE(switched_on.has_value()) << switched_on.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(switched_on->changed, "attenuation")), 0.0) << "the measurement's attenuation";
  auto const powers = device.read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, progress);
  ASSERT_TRUE(powers.has_value()) << powers.error().message;
  for(auto const &[id, value] : *powers) {
    EXPECT_TRUE(std::holds_alternative<double>(value)) << id;
  }
  EXPECT_TRUE(device.write({{Id{"measurement"}, Value{std::string{"off"}}}}, progress).has_value());
}

TEST(TinySa, ATinySaWritesAndReadsBackTheMatrix) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  struct Expected {
    char const *id;
    Value value;
    bool may_coerce = false;
  };
  // sweep.center derives from start and stop; rbw and attenuation are the device's answers
  for(auto const &[id, value, may_coerce] :
      {Expected{.id = "sweep.start", .value = Value{88e6}}, Expected{.id = "sweep.stop", .value = Value{108e6}},
       Expected{.id = "sweep.center", .value = Value{98e6}}, Expected{.id = "sweep.span", .value = Value{20e6}},
       Expected{.id = "sweep.points", .value = Value{std::int64_t{450}}}, Expected{.id = "rbw", .value = Value{10e3}, .may_coerce = true},
       Expected{.id = "rbw.auto", .value = Value{false}}, Expected{.id = "attenuation", .value = Value{0.0}, .may_coerce = true},
       Expected{.id = "attenuation.auto", .value = Value{false}}, Expected{.id = "preamp", .value = Value{false}},
       Expected{.id = "spur_removal", .value = Value{std::string{"auto"}}}, Expected{.id = "continuous", .value = Value{true}}}) {
    SCOPED_TRACE(id);
    auto const *result = result_for(*matrix.report, id);
    ASSERT_TRUE(result != nullptr);
    if(may_coerce) {
      EXPECT_NE(result->outcome, Outcome::rejected);
    } else {
      EXPECT_EQ(result->outcome, Outcome::applied);
    }
    EXPECT_EQ(result->value, value);
  }
  auto const *sweep_time = result_for(*matrix.report, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr);
  EXPECT_NE(sweep_time->outcome, Outcome::rejected);
  EXPECT_GT(std::get<double>(sweep_time->value), 0.0); // the device raises 0.5 s to its minimum for the span
}

TEST(TinySa, ATraceReplyParsesToReferenceLevelAndScale) {
  auto const bench = parse_trace("1: dBm -20.000000000 10.000000000 ");
  ASSERT_TRUE(bench.has_value());
  EXPECT_DOUBLE_EQ((*bench)[0], -20); // the reference level, the top of the screen
  EXPECT_DOUBLE_EQ((*bench)[1], 10);  // dB per division
  auto const decimal = parse_trace("1: dBm -30.25 0.5");
  ASSERT_TRUE(decimal.has_value());
  EXPECT_DOUBLE_EQ((*decimal)[0], -30.25);
  EXPECT_DOUBLE_EQ((*decimal)[1], 0.5);
  EXPECT_FALSE(parse_trace("").has_value());
  EXPECT_FALSE(parse_trace("1: -20 10").has_value());   // no unit
  EXPECT_FALSE(parse_trace("1: dBm -20").has_value());  // no scale
  EXPECT_FALSE(parse_trace("dBm -20 10").has_value());  // no trace number
  EXPECT_FALSE(parse_trace("1: dBm x 10").has_value()); // not a number
}

// The `{` is exactly points·3 + 1 bytes before the last `}`; before it may stand the `{}` the firmware flushes for an aborted scan.
TEST(TinySa, AParseScanrawIgnoresBytesBeforeTheDataBlock) {
  // Each point the uint16 2688: 2688 / 32 − 174 = −90 dBm. The x byte is skipped.
  std::string block = "{";
  for(int i = 0; i < 5; ++i) {
    block += '\x00';
    block += static_cast<char>(2688U & 0xFFU);
    block += static_cast<char>((2688U >> 8U) & 0xFFU);
  }
  block += '}';
  auto const levels = parse_scanraw("{}\r\nscanraw 100000000 100000000 5\r\n" + block + "\r\nch> ", 5);
  ASSERT_TRUE(levels.has_value()) << (levels.has_value() ? "" : levels.error().message);
  ASSERT_EQ(levels->size(), 5U);
  for(float const level : *levels) {
    EXPECT_FLOAT_EQ(level, -90.0F);
  }
  auto const clean = parse_scanraw(block, 5);
  ASSERT_TRUE(clean.has_value());
  EXPECT_EQ(clean->size(), 5U);
  EXPECT_FALSE(parse_scanraw("no block here", 5).has_value());
  EXPECT_FALSE(parse_scanraw("{}", 5).has_value());             // the flush alone
  EXPECT_FALSE(parse_scanraw(block + "extra}", 5).has_value()); // the last `}` is past the block's length
}

TEST(TinySa, ATinySaCoercesAWindowWithStartAboveStop) {
  auto session = open_session("ATinySaCoercesAWindowWithStartAboveStop");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const start0 = std::get<double>(before->at(0).second);
  auto const stop0 = std::get<double>(before->at(1).second);

  auto const above = session->device().write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, session->progress());
  ASSERT_TRUE(above.has_value()) << above.error().message;
  ASSERT_EQ(above->results.size(), 1U);
  EXPECT_EQ(above->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(above->results[0].value), stop0 + 10e6);
  auto const collapsed = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(collapsed.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(0).second), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(1).second), stop0 + 10e6); // the span is 0, the device's smallest

  auto const below = session->device().write({{Id{"sweep.stop"}, Value{start0}}}, session->progress());
  ASSERT_TRUE(below.has_value()) << below.error().message;
  EXPECT_EQ(below->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(below->results[0].value), start0);
  auto const low = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(low.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(1).second), start0);

  // as the session found it
  auto const restore = session->device().write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, session->progress());
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  auto const back = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), stop0);
}

TEST(TinySa, ATinySaCoercesAPointCountOutsideItsRange) {
  auto session = open_session("ATinySaSweepsTheFmBand");
  ASSERT_TRUE(session->ok());
  auto const report = session->device().write({{Id{"sweep.points"}, Value{std::int64_t{1000}}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 1U);
  EXPECT_EQ(report->results[0].outcome, Outcome::coerced);
  ASSERT_TRUE(std::get_if<std::int64_t>(&report->results[0].value) != nullptr);
  EXPECT_EQ(std::get<std::int64_t>(report->results[0].value), 450); // the model's maximum
  auto const points_back = session->device().read({Id{"sweep.points"}}, session->progress());
  ASSERT_TRUE(points_back.has_value());
  EXPECT_EQ(std::get<std::int64_t>(points_back->at(0).second), 450);
}

// The device rounds the scale up to its ladder: 80 dB reads back 100.
TEST(TinySa, ATinySaWritesAndReadsBackTheDisplayValues) {
  auto session = open_session("ATinySaWritesAndReadsBackTheDisplayValues");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"ref_level"}, Id{"display.range"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const ref0 = std::get<double>(before->at(0).second);
  auto const range0 = std::get<double>(before->at(1).second);

  auto const report = session->device().write({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *ref = result_for(*report, "ref_level");
  auto const *range = result_for(*report, "display.range");
  ASSERT_TRUE(ref != nullptr && range != nullptr);
  EXPECT_EQ(ref->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(ref->value), -30);
  EXPECT_EQ(range->outcome, Outcome::coerced); // 8 rounds up to 10
  EXPECT_DOUBLE_EQ(std::get<double>(range->value), 100);

  // as the session found them
  auto const restore = session->device().write({{Id{"ref_level"}, Value{ref0}}, {Id{"display.range"}, Value{range0}}}, session->progress());
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  auto const *ref_back = result_for(*restore, "ref_level");
  auto const *range_back = result_for(*restore, "display.range");
  ASSERT_TRUE(ref_back != nullptr && range_back != nullptr);
  EXPECT_EQ(ref_back->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(ref_back->value), ref0);
  EXPECT_EQ(range_back->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(range_back->value), range0);
  auto const values = session->device().read({Id{"ref_level"}, Id{"display.range"}}, session->progress());
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), ref0);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), range0);
}

// The device recomputes the auto RBW from the span, and the sweep time from the span and RBW.
TEST(TinySa, ATinySaWindowWriteInRbwAutoReportsTheRecomputedRbwAndSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  auto const wide = session->device().write(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  // The auto RBW moves to 1 kHz and the sweep time to what 1 kHz needs.
  auto const narrow = session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  auto const *rbw = find_value(narrow->changed, "rbw");
  ASSERT_TRUE(rbw != nullptr) << "the window write did not report the RBW the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 1000.0);
  auto const *sweep_time = find_value(narrow->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the window write did not report the sweep time the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*sweep_time), 1.857); // the recorded value at RBW 1 kHz over the 100 kHz span
}

// The device sets the sweep time from the span and the new RBW.
TEST(TinySa, ATinySaRbwWriteReportsTheRecomputedSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  auto const wide = session->device().write(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  auto const narrow = session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  // The sweep time falls below half a second.
  auto const report = session->device().write({{Id{"rbw"}, Value{100e3}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *sweep_time = find_value(report->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the RBW write did not report the sweep time the device recomputed";
  EXPECT_LT(std::get<double>(*sweep_time), 0.5);
}

// What the busy and runner sessions start with.
Values bounded_batch(double rbw_hz, double sweep_time_s, double start_hz, double stop_hz) {
  return {
      {Id{"sweep.start"}, Value{start_hz}}, {Id{"sweep.stop"}, Value{stop_hz}}, {Id{"rbw"}, Value{rbw_hz}}, {Id{"sweep_time"}, Value{sweep_time_s}}};
}

Value const *provenance_value(Frame const &frame, std::string_view id) {
  for(auto const &[value_id, value] : frame.provenance) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

TEST(TinySa, ATinySaScanBecomesAFrameWithProvenanceAndSequence) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  EXPECT_EQ(matrix.report->settings_sequence, 2U); // the matrix moved shaping values: the counter moved once
  Session &session = *matrix.session;
  session.progress().pause_after_frames(1);
  auto const acquired = session.device().acquire(session.progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 2U); // the sequence current when the sweep started
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_DOUBLE_EQ(grid->stop, 108e6);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  EXPECT_EQ(data->size(), grid->count);
  EXPECT_TRUE(frame.complete); // the recording holds all 450 points
  auto const *rbw = provenance_value(frame, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.center")), 98e6);
  EXPECT_FALSE(std::get<bool>(*provenance_value(frame, "preamp")));
  EXPECT_EQ(std::get<std::string>(*provenance_value(frame, "mode")), "analyzer");
  EXPECT_TRUE(provenance_value(frame, "continuous") == nullptr); // continuous is not shapes_data
  EXPECT_TRUE(provenance_value(frame, "battery") == nullptr);
}

TEST(TinySa, ATinySaZeroSpanScanHasATimeAxis) {
  auto session = open_session("ATinySaZeroSpanScanHasATimeAxis");
  ASSERT_TRUE(session->ok());
  // the hardware test read these five values before its write, and the replay holds the queries
  auto const before =
      session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"sweep_time"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const batch = session->device().write({{Id{"sweep.start"}, Value{100e6}},
                                              {Id{"sweep.stop"}, Value{100e6}},
                                              {Id{"sweep.points"}, Value{std::int64_t{50}}},
                                              {Id{"rbw"}, Value{10e3}},
                                              {Id{"sweep_time"}, Value{0.2}}},
                                             session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  // The device's answer; the frame's x ends there.
  auto const time_result = std::ranges::find_if(batch->results, [](WriteResult const &result) { return result.id == "sweep_time"; });
  ASSERT_NE(time_result, batch->results.end());
  double const held_s = std::get<double>(time_result->value);
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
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
  EXPECT_EQ(data->size(), 50U);
  for(float const level : *data) {
    EXPECT_TRUE(std::isfinite(level)) << level;
  }
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.center")), 100e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.span")), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep_time")), held_s);
}

TEST(TinySa, ATinySaLongScanReportsBusy) {
  auto session = open_session("ATinySaScanLongerThanTenSecondsReportsBusy");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(bounded_batch(3e3, 12.0, 88e6, 108e6), session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  auto const before = std::chrono::steady_clock::now();
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const busy_ends = session->progress().busy_ends();
  ASSERT_FALSE(busy_ends.empty()) << "an estimate over 2 s announces busy before the scan";
  auto const first = busy_ends[0] - before;
  EXPECT_GE(first, 27.97s); // the device's sweeptime 23.31 s × 1.2 + 0.5 s = 28.47 s, ±0.5 s
  EXPECT_LE(first, 28.97s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const *grid = std::get_if<Grid>(&frames[0]->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_GT(session->progress().not_busy_count(), 0U) << "reading the scan's output clears busy";
}

// A copy of the FM session with 120 quiet lines between the scan command and its output: 6 s, past the 5.49 s estimate.
TEST(TinySa, ATinySaScanPastItsEstimateExtendsBusy) {
  auto session = open_session("ATinySaSweepsTheFmBand.quiet");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(fm_matrix(), session->progress()); // raises 0.5 s to the device's 4.159 s
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  auto const before = std::chrono::steady_clock::now();
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const busy_ends = session->progress().busy_ends();
  ASSERT_GE(busy_ends.size(), 2U) << "the 120 quiet slices run the scan past its announced end";
  EXPECT_GT(busy_ends[1], busy_ends[0]) << "past the announced end the plugin announces 50 % more";
  auto const estimate = busy_ends[0] - before;
  EXPECT_GE(estimate, 4.99s); // 4.159 s × 1.2 + 0.5 s = 5.49 s, ±0.5 s
  EXPECT_LE(estimate, 5.99s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(session->progress().not_busy_count(), 1U) << "reading the scan's output clears busy once";
}

// The session's own batch write, then the two full reads a runner makes.
std::unique_ptr<Session> open_runner_to_scan(std::unique_ptr<Session> session) {
  auto const batch = session->device().write(bounded_batch(3e3, 2.0, 98e6, 98.1e6), session->progress());
  EXPECT_TRUE(batch.has_value()) << (batch.has_value() ? "" : batch.error().message);
  auto const first_read = session->device().read({}, session->progress()); // at the runner's start
  EXPECT_TRUE(first_read.has_value());
  auto const second_read = session->device().read({}, session->progress()); // again when watching begins
  EXPECT_TRUE(second_read.has_value());
  return session;
}

Values short_window() {
  return {{Id{"sweep.center"}, Value{98e6}},
          {Id{"sweep.span"}, Value{1e6}},
          {Id{"sweep.points"}, Value{std::int64_t{200}}},
          {Id{"rbw.auto"}, Value{true}},
          {Id{"sweep_time"}, Value{0.1}}};
}

TEST(TinySa, ATinySaShortScanAfterALongOneClearsBusy) {
  auto session = open_session("ATinySaScanLongerThanTenSecondsReportsBusy");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(bounded_batch(3e3, 12.0, 88e6, 108e6), session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  session->progress().pause_after_frames(1);
  auto const long_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(long_scan.has_value()) << long_scan.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  auto const busy_after_long = session->progress().busy_ends().size();
  ASSERT_GT(busy_after_long, 0U) << "the long scan announced busy";
  ASSERT_EQ(session->progress().not_busy_count(), 1U) << "reading the long scan's output clears busy";

  auto const window = session->device().write(short_window(), session->progress());
  ASSERT_TRUE(window.has_value()) << window.error().message;
  session->progress().pause_after_frames(2);
  auto const short_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(short_scan.has_value()) << short_scan.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(std::get<Grid>(frames[1]->x.points).count, 200U);
  EXPECT_EQ(session->progress().busy_ends().size(), busy_after_long)
      << "new settings: estimate 462 ms × 1.2 + 0.5 s = 1.05 s, not the long scan's duration: no busy";
  EXPECT_EQ(session->progress().not_busy_count(), 1U);
}

TEST(TinySa, ATinySaWriteDuringAScanWaitsForItsEndAndDropsThePendingFrame) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  // The acquire loop checks twice before a scan and once per read slice: check 4 sends scan 2 and check 6 pauses within it.
  session->progress().pause_after_checks(6);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const not_busy_before = session->progress().not_busy_count();
  auto const report = session->device().write({{Id{"rbw"}, Value{1000.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(session->progress().not_busy_count(), not_busy_before + 1) << "the write clears busy when it has read the pending scan's output";
  EXPECT_EQ(report->settings_sequence, 3U); // session batch moved 1 to 2, this write to 3; the frame drops
  auto const *rbw = result_for(*report, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_NE(rbw->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(rbw->value), 1e3);
  session->progress().pause_after_frames(2);
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[1]->settings_sequence, 3U); // the new scan, not the dropped pending one
  auto const *provenance = provenance_value(*frames[1], "rbw");
  ASSERT_TRUE(provenance != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance), 1e3);
}

TEST(TinySa, ATinySaReadDuringAScanKeepsItsFrameForTheNextAcquire) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(6); // pause mid-scan-2 - it stays pending
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const values = session->device().read({Id{"mode"}}, session->progress()); // read finishes the pending scan
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<std::string>(values->at(0).second), "analyzer");
  // a second command finds no scan running and leaves the kept frame
  ASSERT_TRUE(session->device().read({Id{"mode"}}, session->progress()).has_value());
  session->progress().pause_after_checks(2); // acquire delivers the kept frame, then stops before a new scan
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[1]->settings_sequence, 2U); // the finished pending scan keeps the sequence it was sent under
  auto const *provenance = provenance_value(*frames[1], "rbw");
  ASSERT_TRUE(provenance != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance), 3e3); // the kept frame was taken under the old settings
}

TEST(TinySa, ATinySaStoppedScansOnlyWhenArmed) {
  auto session = open_session("ATinySaScansOnceWhenArmed");
  ASSERT_TRUE(session->ok());
  auto changes = short_window();
  changes.emplace_back(Id{"continuous"}, Value{false}); // no command: continuous is the plugin's copy
  auto const written = session->device().write(changes, session->progress());
  ASSERT_TRUE(written.has_value()) << written.error().message;
  auto const stopped = session->device().acquire(session->progress());
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message; // stopped: acquire returns without a scan
  EXPECT_TRUE(session->progress().frames().empty());
  auto const armed = session->device().run("single_sweep", {}, session->progress());
  ASSERT_TRUE(armed.has_value()) << armed.error().message;             // arming sends nothing
  auto const scanned = session->device().acquire(session->progress()); // no pause: it returns on its own
  ASSERT_TRUE(scanned.has_value()) << scanned.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
  // The recording ends after the one scan: a second `scanraw` would fail the replay.
  auto const again = session->device().acquire(session->progress());
  ASSERT_TRUE(again.has_value()) << "the arming was used up: " << again.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
}

// The last session's pending scan output with its prompt, then an endless binary stream that stops at the first `\r`.
class DrainStream final : public transport::Stream {
public:
  // Read as an answer it would desync the stream.
  DrainStream() : buffer("stale scan output\r\nch> ") {}
  transport::Result<void> write(std::string_view data) override {
    if(data == "\r") {
      streaming = false;
      buffer += "?\r\nch> "; // the shell answers the empty line; the binary stream has stopped
    } else {
      buffer += answers[answer_index++];
    }
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto const pos = buffer.find(delimiter);
    if(pos != std::string::npos) {
      std::string out = buffer.substr(0, pos + delimiter.size());
      buffer.erase(0, pos + delimiter.size());
      return out;
    }
    if(streaming) {
      buffer.append(64, '\x7f'); // the running binary stream: input arrives, never a prompt
    }
    std::this_thread::sleep_for(timeout);
    return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the fake stream holds no prompt"});
  }
  void discard_input() override {}

private:
  bool streaming = true;
  std::string buffer;
  std::size_t answer_index = 0;
  // In the order the driver sends the commands.
  std::vector<std::string> answers{"sweep\r\n88000000 108000000 450\r\nch> ",
                                   "version\r\ntinySA4_v1.4-347\r\nch> ",
                                   "info\r\ntinySA ULTRA+ ZS407\r\nch> ",
                                   "rbw\r\n100kHz\r\nch> ",
                                   "attenuate\r\n30\r\nch> ",
                                   "sweeptime\r\n192ms\r\nch> ",
                                   "trace\r\n1: dBm -20.000000000 10.000000000 \r\nch> ",
                                   "vbat\r\n4275 mV\r\nch> ",
                                   "status\r\nready\r\nch> "};
};

TEST(TinySa, ATinySaDrainsPendingInputAtOpen) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<DrainStream>(), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  EXPECT_EQ((*device)->schema().device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347)");
}

// +6 dBm on an Ultra and +10 dBm on the Basic.
TEST(TinySa, ATinySaReportsTheMaximumInputOfItsModel) {
  for(auto const &[version, info, expected_dbm] :
      {std::tuple{"tinySA4_v1.4-347", "tinySA ULTRA+ ZS407", 6.0}, std::tuple{"tinySA_v0.1-123", "tinySA", 10.0}}) {
    auto stream = std::make_unique<ScriptedStream>();
    stream->answers = open_answers();
    stream->answers["version"] = std::string{"version\r\n"} + version + "\r\n";
    stream->answers["info"] = std::string{"info\r\n"} + info + "\r\n";
    stream->answers["sweep"] = "sweep\r\n88000000 108000000 290\r\n";
    rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
    TestProgress progress;
    auto device = open_tinysa(std::move(stream), host, progress);
    ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
    auto const &parameters = (*device)->schema().parameters;
    auto const found = std::ranges::find(parameters, Id{"max_input_level"}, &Parameter::id);
    ASSERT_NE(found, parameters.end());
    EXPECT_EQ(found->tag, "device.max_input_level");
    EXPECT_EQ(found->access, Access::read);
    EXPECT_FALSE(found->shapes_data);
    auto const values = (*device)->read({Id{"max_input_level"}}, progress);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), expected_dbm) << info;
  }
}

// It rides the first reply after the discard, ahead of a value or on its own line.
TEST(TinySa, ATinySaStripsTheFlushedEmptyBlockFromAReply) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers["version"] = "version\r\n{}tinySA4_v1.4-347\r\n";
  stream->answers["info"] = "info\r\n{}\r\ntinySA ULTRA+ ZS407\r\n";
  stream->answers["sweep"] = "sweep\r\n{}88000000 108000000 450\r\n";
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  EXPECT_EQ((*device)->schema().device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347)");
  auto const values = (*device)->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 88e6);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 108e6);
}

// The shell starts anew with the port and answers while the scan of the session before still prints.
TEST(TinySa, AnOpenSkipsTheRestOfAnAbandonedScan) {
  for(char const *const first :
      {"sweep\r\nx\x08\xBCx\n\x15x}\x16}88000000 108000000 450\r\n", "x\x08\xBCx\n\x15}sweep\r\n88000000 108000000 450\r\n"}) {
    auto stream = std::make_unique<ScriptedStream>();
    stream->answers = open_answers();
    stream->answers["sweep"] = first;
    rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
    TestProgress progress;
    auto device = open_tinysa(std::move(stream), host, progress, quick);
    ASSERT_TRUE(device.has_value()) << device.error().message;
    auto const values = (*device)->read({Id{"sweep.start"}}, progress);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 88e6);
  }
}

TEST(TinySa, ATinySaRejectsTheControlWritesWithoutSendingAnything) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  ScriptedStream const *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto const open_writes = spy->writes.size();
  struct Case {
    Id id;
    Value value;
    char const *message;
  };
  std::vector<Case> const cases = {{Id{"ext_gain"}, Value{std::string{"x"}}, "a finite number is required"},
                                   {Id{"ext_gain"}, Value{std::nan("")}, "a finite number is required"},
                                   {Id{"lna2"}, Value{std::string{"8"}}, "not one of the choices"},
                                   {Id{"agc"}, Value{true}, "not one of the choices"},
                                   {Id{"avoid"}, Value{std::string{"maybe"}}, "not one of the choices"},
                                   {Id{"ultra"}, Value{std::string{"start"}}, "not one of the choices"},
                                   {Id{"trace[1].mode"}, Value{std::string{"bogus"}}, "not one of the choices"},
                                   {Id{"trigger.mode"}, Value{std::string{"bogus"}}, "not one of the choices"},
                                   {Id{"trigger.level"}, Value{std::nan("")}, "a finite number is required"}};
  for(auto const &item : cases) {
    auto report = (*device)->write({{item.id, item.value}}, progress);
    ASSERT_TRUE(report.has_value()) << report.error().message;
    auto const *result = result_for(*report, item.id);
    EXPECT_EQ(result->outcome, Outcome::rejected) << item.id;
    EXPECT_EQ(result->message, item.message) << item.id;
  }
  EXPECT_EQ(spy->writes.size(), open_writes) << "a rejected entry sends nothing";
}

TEST(TinySa, ATinySaTheControlParametersCarryTheirTags) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const tag_of = [&](std::string_view id) -> std::string {
    for(auto const &parameter : session->device().schema().parameters) {
      if(parameter.id == id) {
        return parameter.tag;
      }
    }
    return "<no such parameter>";
  };
  EXPECT_EQ(tag_of("trigger.mode"), "spectrum.trigger");
  EXPECT_EQ(tag_of("trigger.level"), "spectrum.trigger");
  EXPECT_EQ(tag_of("trace[1].mode"), ""); // the scanned levels do not carry the mode
  EXPECT_EQ(tag_of("ext_gain"), "");
  EXPECT_EQ(tag_of("lna2"), "");
  EXPECT_EQ(tag_of("agc"), "");
  EXPECT_EQ(tag_of("avoid"), "");
  EXPECT_EQ(tag_of("ultra"), "");
}

// As the hardware test writes them: every setting twice but trigger.level.
struct ControlWrite {
  Id id;
  Value value;
};
// NOLINTNEXTLINE(cert-err58-cpp): a throw at the start of the test program ends it, which reports it
std::array<ControlWrite, 15> const control_writes = {{
    {.id = Id{"ext_gain"}, .value = Value{5.0}},
    {.id = Id{"ext_gain"}, .value = Value{150.0}},
    {.id = Id{"lna2"}, .value = Value{"3"}},
    {.id = Id{"lna2"}, .value = Value{"auto"}},
    {.id = Id{"agc"}, .value = Value{"2"}},
    {.id = Id{"agc"}, .value = Value{"auto"}},
    {.id = Id{"avoid"}, .value = Value{"on"}},
    {.id = Id{"avoid"}, .value = Value{"auto"}},
    {.id = Id{"ultra"}, .value = Value{"on"}},
    {.id = Id{"ultra"}, .value = Value{"off"}},
    {.id = Id{"trace[1].mode"}, .value = Value{"maxh"}},
    {.id = Id{"trace[1].mode"}, .value = Value{"off"}},
    {.id = Id{"trigger.level"}, .value = Value{-30.0}},
    {.id = Id{"trigger.mode"}, .value = Value{"normal"}},
    {.id = Id{"trigger.mode"}, .value = Value{"auto"}},
}};

struct ControlStep {
  Id id;
  Result<WriteReport> report;
  Result<Values> back;
};

// Replays the control session up to the last write of `setting`; the steps before it keep the recording aligned.
std::vector<ControlStep> replay_control_writes_up_to(Session &session, Id const &setting) {
  std::size_t through = 0;
  for(std::size_t i = 0; i < control_writes.size(); ++i) {
    if(control_writes[i].id == setting) {
      through = i;
    }
  }
  std::vector<ControlStep> steps;
  auto const before = session.device().read(
      {Id{"ext_gain"}, Id{"lna2"}, Id{"agc"}, Id{"avoid"}, Id{"ultra"}, Id{"trace[1].mode"}, Id{"trigger.level"}}, session.progress());
  (void)before; // the read-before only aligns the replay with the recording
  for(std::size_t i = 0; i <= through; ++i) {
    auto const &[id, value] = control_writes[i];
    auto report = session.device().write({{id, value}}, session.progress());
    auto back = session.device().read({id}, session.progress());
    steps.push_back(ControlStep{.id = id, .report = std::move(report), .back = std::move(back)});
  }
  return steps;
}

std::vector<ControlStep const *> control_steps_for(std::vector<ControlStep> const &steps, Id const &id) {
  std::vector<ControlStep const *> out;
  for(auto const &step : steps) {
    if(step.id == id) {
      out.push_back(&step);
    }
  }
  return out;
}

TEST(TinySa, ATinySaWritesAndReadsBackExtGain) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"ext_gain"});
  auto const steps = control_steps_for(all, Id{"ext_gain"});
  ASSERT_EQ(steps.size(), 2U);
  ASSERT_TRUE(steps[0]->report.has_value()) << steps[0]->report.error().message;
  EXPECT_EQ(steps[0]->report->results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(steps[0]->report->results[0].value), 5.0);
  ASSERT_TRUE(steps[0]->back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(steps[0]->back->at(0).second), 5.0);
  ASSERT_TRUE(steps[1]->report.has_value()) << steps[1]->report.error().message;
  EXPECT_EQ(steps[1]->report->results[0].outcome, Outcome::coerced) << "150 clamps to 100";
  EXPECT_DOUBLE_EQ(std::get<double>(steps[1]->report->results[0].value), 100.0);
  ASSERT_TRUE(steps[1]->back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(steps[1]->back->at(0).second), 100.0);
}

TEST(TinySa, ATinySaWritesAndReadsBackLna2) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"lna2"});
  auto const steps = control_steps_for(all, Id{"lna2"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied); // the device prints none; the copy answers
    ASSERT_TRUE(step->back.has_value());
    EXPECT_EQ(std::get<std::string>(step->report->results[0].value), std::get<std::string>(step->back->at(0).second));
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "3");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackAgc) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"agc"});
  auto const steps = control_steps_for(all, Id{"agc"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "2");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackAvoid) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"avoid"});
  auto const steps = control_steps_for(all, Id{"avoid"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "on");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackUltra) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"ultra"});
  auto const steps = control_steps_for(all, Id{"ultra"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "on");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "off");
}

TEST(TinySa, ATinySaWritesAndReadsBackCalcMode) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"trace[1].mode"});
  auto const steps = control_steps_for(all, Id{"trace[1].mode"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied); // the device reads the mode back
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "maxh");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "off");
}

TEST(TinySa, ATinySaWritesAndReadsBackTriggerModeAndLevel) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const steps = replay_control_writes_up_to(*session, Id{"trigger.mode"});
  auto const level = control_steps_for(steps, Id{"trigger.level"});
  auto const mode = control_steps_for(steps, Id{"trigger.mode"});
  ASSERT_EQ(level.size(), 1U);
  ASSERT_EQ(mode.size(), 2U);
  ASSERT_TRUE(level[0]->report.has_value()) << level[0]->report.error().message;
  EXPECT_EQ(level[0]->report->results[0].outcome, Outcome::applied); // the device reports none; the copy answers
  EXPECT_DOUBLE_EQ(std::get<double>(level[0]->back->at(0).second), -30.0);
  for(auto const *step : mode) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(mode[0]->back->at(0).second), "normal");
  EXPECT_EQ(std::get<std::string>(mode[1]->back->at(0).second), "auto");
}

// The recording holds no reply for the zero-span `scanraw`: the device waits for its trigger.
std::unique_ptr<Session> open_zero_span_waiting() {
  auto session = open_session("ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait");
  if(!session->ok()) {
    return session;
  }
  auto const before = session->device().read(
      {Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, session->progress());
  auto const wrote = session->device().write({{Id{"sweep.center"}, Value{100e6}},
                                              {Id{"sweep.span"}, Value{0.0}},
                                              {Id{"sweep_time"}, Value{0.1}},
                                              {Id{"trigger.level"}, Value{60.0}},
                                              {Id{"trigger.mode"}, Value{"normal"}}},
                                             session->progress());
  auto const first = session->device().read({}, session->progress());  // the runner's read at its start
  auto const second = session->device().read({}, session->progress()); // and again when the watch begins
  // Reported so that a failure names the step.
  EXPECT_TRUE(before.has_value()) << (before.has_value() ? "" : before.error().message);
  EXPECT_TRUE(wrote.has_value()) << (wrote.has_value() ? "" : wrote.error().message);
  EXPECT_TRUE(first.has_value()) << (first.has_value() ? "" : first.error().message);
  EXPECT_TRUE(second.has_value()) << (second.has_value() ? "" : second.error().message);
  return session;
}

TEST(TinySa, ATinySaZeroSpanTriggerWaitReportsWaitingForTrigger) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(50); // past the 2 s threshold the wait is announced; pause after it
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 0U) << "a waiting scan delivered a frame";
  auto const notes = session->progress().busy_notes();
  auto const ends = session->progress().busy_ends();
  ASSERT_FALSE(notes.empty()) << "the wait was never announced";
  EXPECT_EQ(notes.back(), "waiting for trigger");
  EXPECT_EQ(ends.back(), SteadyTime::max()) << "the wait has no end";
}

TEST(TinySa, ATinySaWriteDuringAZeroSpanTriggerWaitDiscardsThePendingScan) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(50);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 0U) << "the waiting scan delivered a frame";
  session->progress().stop_pausing();
  auto const report = session->device().write({{Id{"trigger.mode"}, Value{"auto"}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 1U);
  EXPECT_EQ(report->results[0].outcome, Outcome::applied) << "the discarded scan blocked the write";
  EXPECT_EQ(std::get<std::string>(report->results[0].value), "auto");
}

// It discards the scan once the announced end passes.
TEST(TinySa, ATinySaWriteEarlyInAZeroSpanTriggerScanDoesNotWaitForTheTrigger) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(10);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_TRUE(session->progress().busy_notes().empty()) << "the pause came after the wait was announced";
  session->progress().stop_pausing();
  session->progress().close_after_checks(200); // bounds the test: a write that waits for the trigger ends cancelled
  auto const report = session->device().write({{Id{"trigger.mode"}, Value{"auto"}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::applied);
}

TEST(TinySa, ATinySaTriggerThatCameLateDoesNotLengthenTheNextWait) {
  ScriptedSession session{quick, "100000000 100000000 1"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers["trigger normal"] = "trigger normal\r\n";
  ASSERT_TRUE(session.device->write({{Id{"trigger.mode"}, Value{std::string{"normal"}}}}, session.progress).has_value());
  session.stream->late = "scanraw 100000000 100000000 1\r\n{x\x01\x01}";
  session.stream->silent_reads = 50; // 2.5 s
  session.progress.pause_after_checks(75);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
  EXPECT_EQ(std::ranges::count(session.progress.busy_notes(), std::string{"scanning"}), 0)
      << "the wait for the trigger counts as the scan's duration";
}

TEST(TinySa, ATinySaCloseDuringAZeroSpanTriggerWaitReturnsAtOnce) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().close_after_checks(50); // the close lands during the wait, after the 2 s announcement
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_FALSE(acquired.has_value()) << "the close during the wait did not end acquire";
  EXPECT_EQ(acquired.error().code, Code::cancelled);
  auto const notes = session->progress().busy_notes();
  ASSERT_FALSE(notes.empty()) << "the wait was never announced before the close";
  EXPECT_EQ(notes.back(), "waiting for trigger");
}

TEST(TinySa, ATinySaRefusesToOpenADeviceItCannotUnderstand) {
  for(auto const &[command, reply, code] :
      {std::tuple{"version", "version\r\nnanoVNA 1.0\r\n", Code::unsupported}, std::tuple{"sweep", "sweep\r\n88000000\r\n", Code::device_error},
       std::tuple{"trace", "trace\r\nV 1 2\r\n", Code::device_error}}) {
    auto stream = std::make_unique<ScriptedStream>();
    stream->answers = open_answers();
    stream->answers[command] = reply;
    rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
    TestProgress progress;
    auto const device = open_tinysa(std::move(stream), host, progress);
    ASSERT_FALSE(device.has_value()) << command;
    EXPECT_EQ(device.error().code, code) << command;
  }
}

TEST(TinySa, ATinySaWriteOrReadThatFailsHalfWayStillMovesTheSettingsSequence) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const sequence = [&] { return session.device->write({}, session.progress).value().settings_sequence; };
  auto const at_open = sequence();
  session.stream->answers["attenuate 10"] = "attenuate 10\r\n";
  session.stream->answers["attenuate"] = "attenuate\r\n10\r\n";
  EXPECT_FALSE(session.device->write({{Id{"attenuation"}, Value{10.0}}, {Id{"ext_gain"}, Value{5.0}}}, session.progress).has_value());
  EXPECT_EQ(sequence(), at_open + 1);
  session.stream->answers["rbw"] = "rbw\r\n10kHz\r\n"; // from the front panel
  session.stream->answers.erase("vbat");
  EXPECT_FALSE(session.device->read(std::vector<Id>{"rbw", "battery"}, session.progress).has_value());
  EXPECT_EQ(sequence(), at_open + 2);
}

TEST(TinySa, ATinySaRejectsUnusableValuesWithoutSendingAnything) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  double const infinity = std::numeric_limits<double>::infinity();
  Values const bad{{Id{"sweep.start"}, Value{std::string{"low"}}},
                   {Id{"sweep.stop"}, Value{infinity}},
                   {Id{"sweep.span"}, Value{-1.0}},
                   {Id{"sweep.points"}, Value{10.5}},
                   {Id{"rbw"}, Value{-1.0}},
                   {Id{"rbw.auto"}, Value{1.0}},
                   {Id{"attenuation"}, Value{std::string{"x"}}},
                   {Id{"attenuation.auto"}, Value{1.0}},
                   {Id{"sweep_time"}, Value{infinity}},
                   {Id{"ref_level"}, Value{std::string{"x"}}},
                   {Id{"display.range"}, Value{infinity}},
                   {Id{"preamp"}, Value{std::string{"x"}}},
                   {Id{"spur_removal"}, Value{std::string{"maybe"}}},
                   {Id{"ext_gain"}, Value{infinity}},
                   {Id{"lna2"}, Value{true}},
                   {Id{"trace[1].mode"}, Value{std::string{"nope"}}},
                   {Id{"trigger.mode"}, Value{std::string{"external"}}},
                   {Id{"trigger.level"}, Value{infinity}},
                   {Id{"continuous"}, Value{1.0}},
                   {Id{"mode"}, Value{std::string{"high"}}},
                   {Id{"generator.frequency"}, Value{std::string{"x"}}},
                   {Id{"generator.level"}, Value{infinity}},
                   {Id{"generator.output"}, Value{1.0}}};
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  auto const sent_before = session.stream->writes.size();
  for(auto const &entry : bad) {
    auto const report = session.device->write({entry}, session.progress);
    ASSERT_TRUE(report.has_value()) << entry.first << ": " << report.error().message;
    EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected) << entry.first;
    EXPECT_FALSE(report->results.at(0).message.empty()) << entry.first;
    EXPECT_TRUE(report->changed.empty()) << entry.first;
  }
  EXPECT_EQ(session.stream->writes.size(), sent_before) << "a rejected value reached the device";
}

TEST(TinySa, ATinySaBurstSettingsSendTheirCommandsOnlyUnderBurst) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  for(auto const *command : {"modulation burst", "modulation period 0.002", "modulation ontime 0.0005", "modulation ontime 0.000999",
                             "modulation period 0.001", "modulation count 3", "modulation trigger"}) {
    session.stream->answers[command] = std::string{command} + "\r\n";
  }
  session.set("mode", Value{std::string{"generator"}});
  auto const has_trigger = [&] { return std::ranges::contains(session.device->schema().actions, Id{"generator.burst_trigger"}, &Action::id); };
  EXPECT_FALSE(has_trigger()) << "a trigger without burst";
  EXPECT_FALSE(session.device->run("generator.burst_trigger", {}, session.progress).has_value());

  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"burst"}}).outcome, Outcome::applied);
  EXPECT_TRUE(has_trigger());
  EXPECT_EQ(session.set("generator.modulation.period", Value{2e-3}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.on_time", Value{5e-4}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.count", Value{std::int64_t{3}}).outcome, Outcome::applied);
  // the on time ends a microsecond inside the period, whichever of the two is written
  EXPECT_EQ(session.set("generator.modulation.period", Value{1e-3}).outcome, Outcome::applied);
  auto const clamped = session.set("generator.modulation.on_time", Value{5e-3});
  EXPECT_EQ(clamped.outcome, Outcome::coerced);
  EXPECT_NEAR(std::get<double>(clamped.value), 999e-6, 1e-12);
  EXPECT_TRUE(session.device->run("generator.burst_trigger", {}, session.progress).has_value());
  for(auto const *command : {"modulation burst", "modulation period 0.002", "modulation ontime 0.0005", "modulation count 3",
                             "modulation ontime 0.000999", "modulation trigger"}) {
    EXPECT_EQ(session.sent(command), 1U) << command;
  }
}

TEST(TinySa, ATinySaFirmwareWithoutBurstOffersNone) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation"] = "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation\r\n";
  session.set("mode", Value{std::string{"generator"}});
  Schema const schema = session.device->schema();
  EXPECT_FALSE(std::ranges::contains(schema.parameters, Id{"generator.modulation.period"}, &Parameter::id));
  EXPECT_FALSE(std::ranges::contains(schema.parameters, Id{"generator.modulation.ctcss"}, &Parameter::id));
  EXPECT_EQ(session.sent("modulation ctcss"), 0U);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"burst"}}).outcome, Outcome::rejected);
}

TEST(TinySa, ATinySaCtcssToneIsReadBack) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation ctcss on"] = "modulation ctcss on\r\n";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_FALSE(std::get<bool>(session.value("generator.modulation.ctcss")));
  session.stream->answers["modulation ctcss"] = "modulation ctcss\r\non\r\n";
  auto const result = session.set("generator.modulation.ctcss", Value{true});
  EXPECT_EQ(result.outcome, Outcome::applied);
  EXPECT_TRUE(std::get<bool>(result.value));
  EXPECT_EQ(session.sent("modulation ctcss on"), 1U);
}

// Never sent bare: without a number it is one sample.
TEST(TinySa, ATinySaRepeatAndDirectSendTheirCommands) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  for(auto const *command : {"repeat 8", "direct on", "direct start 965000000", "direct stop 985000000"}) {
    session.stream->answers[command] = std::string{command} + "\r\n";
  }
  auto const report = session.device->write(
      {{Id{"repeat"}, Value{std::int64_t{8}}}, {Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{965e6}}, {Id{"direct.stop"}, Value{985e6}}},
      session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  for(auto const *command : {"repeat 8", "direct on", "direct start 965000000", "direct stop 985000000"}) {
    EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{command} + "\r"), 1) << command;
  }
  auto const read = session.device->read(std::vector<Id>{"repeat", "direct"}, session.progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"repeat\r"}), 0);
}

// The screen's bytes may hold the prompt: the reply ends at its length.
TEST(TinySa, ATinySaScreenCaptureIsAPngOfTheScreen) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  std::string pixels(std::size_t{480} * 320 * 2, '\0');
  pixels[0] = '\xF8'; // the first pixel is pure red
  pixels.replace(1000, 4, "ch> ");
  session.stream->answers["capture"] = "capture\r\n" + pixels;
  auto const result = session.device->run("screen.capture", {}, session.progress);
  ASSERT_TRUE(result.has_value()) << result.error().message;
  ASSERT_EQ(result->size(), 1U);
  EXPECT_EQ(result->at(0).first, "screen.png");
  auto const &png = std::get<Bytes>(result->at(0).second);
  auto const byte = [&](std::size_t index) { return std::to_integer<unsigned>(png.at(index)); };
  EXPECT_EQ(byte(1), 'P');
  EXPECT_EQ((byte(18) * 256) + byte(19), 480U);
  EXPECT_EQ((byte(22) * 256) + byte(23), 320U);
  // signature 8, IHDR 25, the data chunk's length and type 8, the zlib header 2, the block header 5, the first row's filter 1
  EXPECT_EQ(byte(49), 255U);
  EXPECT_EQ(byte(50), 0U);
  EXPECT_EQ(byte(51), 0U);
}

TEST(TinySa, ATinySaCommandTheDeviceDoesNotKnowRejectsItsEntry) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["rbw 10"] = "rbw 10\r\n?\r\n";
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  auto const report = session.device->write({{Id{"rbw"}, Value{10e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected);
  EXPECT_FALSE(report->results.at(0).message.empty());
  EXPECT_TRUE(report->changed.empty());
}

TEST(TinySa, ATinySaDeviceSilentOnTheSecondWindowEdgeTimesOutWithTheWindowReadBack) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep stop 100000000"] = "sweep stop 100000000\r\n"; // the start edge gets no answer
  session.stream->answers["sweep"] = "sweep\r\n88000000 100000000 450\r\n";     // what the device holds after it
  auto const report = session.device->write({{Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{100e6}}}, session.progress);
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::timeout);
  auto const values = session.device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 88e6);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 100e6);
}

// The scan of the open's window; the data block holds its 450 points.
constexpr char const *open_window_scan = "scanraw 88000000 108000000 450";

std::string scan_reply() {
  std::string reply = std::string{open_window_scan} + "\r\n{";
  for(int point = 0; point < 450; ++point) {
    reply += std::string{"x\x00\x10", 3};
  }
  return reply + "}";
}

TEST(TinySa, ATinySaUnpluggedDuringAScanEndsAcquireAsDisconnected) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->read_failure = transport::Status::disconnected;
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::disconnected);
  EXPECT_TRUE(session.progress.frames().empty());
}

TEST(TinySa, ATinySaFirstScanReportsTheModeItSet) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const reported = session.progress.changes();
  std::string mode;
  for(auto const &[id, value] : reported | std::views::join) {
    if(auto const *text = std::get_if<std::string>(&value); id == "mode" && text != nullptr) {
      mode = *text;
    }
  }
  EXPECT_EQ(mode, "analyzer");
}

// The generator mode answers `sweep` with its own window, 10 MHz to 10 MHz; the analyzer's comes back with its mode.
TEST(TinySa, ATinySaOpenedInItsGeneratorModeTakesTheAnalyzersWindow) {
  for(bool const written : {true, false}) {
    ScriptedSession session{quick, "10000000 10000000 450"};
    ASSERT_NE(session.device, nullptr);
    session.stream->answers["mode low input"] = "mode low input\r\n";
    session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
    if(written) {
      ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
    } else {
      session.stream->answers["scanraw 100000000 200000000 450"] =
          "scanraw 100000000 200000000 450\r\n" + scan_reply().substr(scan_reply().find('{'));
      session.progress.pause_after_frames(1);
      auto const acquired = session.device->acquire(session.progress);
      ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
      auto const reported = session.progress.changes();
      EXPECT_TRUE(std::ranges::any_of(reported | std::views::join, [](auto const &change) { return change.first == "sweep.start"; }));
    }
    auto const read = session.device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, session.progress);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(0).second), 100e6);
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(1).second), 200e6);
  }
}

TEST(TinySa, ATinySaScanSkipsTheLateReplyOfAnEarlierCommand) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = "rbw 10\r\nch> " + scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

TEST(TinySa, ATinySaMalformedScanOutputIsADeviceErrorAndTheNextScanRuns) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = std::string{open_window_scan} + "\r\n{short}";
  auto const failed = session.device->acquire(session.progress);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::device_error);
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

// The limit is three of the scan's estimates when that is longer.
TEST(TinySa, ATinySaScanThatNeverAnswersIsGivenUpAndTheNextOneRuns) {
  ScriptedSession session{TinySaOptions{.command_timeout = 200ms, .scan_limit = 100ms}};
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  auto const failed = session.device->acquire(session.progress);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::timeout);
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

// The device resets its RBW and attenuation with a mode change.
TEST(TinySa, ATinySaReadsTheRbwAndAttenuationAgainAfterAModeCommand) {
  for(bool const written : {true, false}) {
    ScriptedSession session;
    ASSERT_NE(session.device, nullptr);
    session.stream->answers["mode low input"] = "mode low input\r\n";
    session.stream->answers["rbw"] = "rbw\r\n850kHz\r\n";
    session.stream->answers["attenuate"] = "attenuate\r\n0\r\n";
    Values changed;
    if(written) {
      auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
      ASSERT_TRUE(report.has_value()) << report.error().message;
      changed = report->changed;
    } else {
      session.stream->answers[open_window_scan] = scan_reply();
      session.progress.pause_after_frames(1);
      auto const acquired = session.device->acquire(session.progress);
      ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
      auto const changes = session.progress.changes();
      ASSERT_EQ(changes.size(), 1U);
      changed = changes[0];
      auto const frames = session.progress.frames();
      ASSERT_EQ(frames.size(), 1U);
      EXPECT_EQ(std::get<double>(*provenance_value(*frames[0], "rbw")), 850e3);
    }
    auto const *rbw = find_value(changed, "rbw");
    auto const *attenuation = find_value(changed, "attenuation");
    ASSERT_TRUE(rbw != nullptr && attenuation != nullptr) << written;
    EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 850e3);
    EXPECT_DOUBLE_EQ(std::get<double>(*attenuation), 0.0);
  }
}

TEST(TinySa, ATinySaChannelWidthShapesNoDataUntilItIsMeasured) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const report = session.device->write({{Id{"measurement.channel_width"}, Value{100e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->settings_sequence, 1U);
}

TEST(TinySa, ATinySaRefusedMeasureCommandRejectsTheChannelWidth) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers["measure channel_power 98000000 200000"] = "measure channel_power 98000000 200000\r\n";
  session.stream->answers["measure channel_power 98000000 100000"] = "measure channel_power 98000000 100000\r\nusage: measure off|channel_power\r\n";
  ASSERT_TRUE(session.device->write({{Id{"measurement"}, Value{std::string{"channel_power"}}}}, session.progress).has_value());
  auto const report = session.device->write({{Id{"measurement.channel_width"}, Value{100e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.front().outcome, Outcome::rejected);
  auto const values = session.device->read({Id{"measurement.channel_width"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 200e3);
}

TEST(TinySa, ATinySaStoppedReportsWhatTheFrontPanelChanged) {
  ScriptedSession session{TinySaOptions{.vbat_every = 100ms}};
  ASSERT_NE(session.device, nullptr);
  auto const stopped = session.device->write({{Id{"continuous"}, Value{false}}}, session.progress);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  session.stream->answers["vbat"] = "vbat\r\n4100 mV\r\n";
  session.stream->answers["trace"] = "trace\r\n1: dBm -30.000000000 5.000000000 \r\n";
  std::this_thread::sleep_for(150ms);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const changes = session.progress.changes();
  ASSERT_EQ(changes.size(), 1U);
  auto const *battery = find_value(changes[0], "battery");
  auto const *level = find_value(changes[0], "ref_level");
  auto const *range = find_value(changes[0], "display.range");
  ASSERT_TRUE(battery != nullptr && level != nullptr && range != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*battery), 4.1);
  EXPECT_DOUBLE_EQ(std::get<double>(*level), -30.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*range), 50.0);
}

TEST(TinySa, ATinySaPollInTheGeneratorModeReportsTheBatteryAlone) {
  ScriptedSession session{TinySaOptions{.command_timeout = 200ms, .vbat_every = 100ms}};
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low output"] = "mode low output\r\n";
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  session.stream->answers["vbat"] = "vbat\r\n4100 mV\r\n";
  session.stream->answers["trace"] = "trace\r\n1: dBm -30.000000000 5.000000000 \r\n";
  std::this_thread::sleep_for(150ms);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const changes = session.progress.changes();
  ASSERT_EQ(changes.size(), 1U);
  ASSERT_EQ(changes[0].size(), 1U);
  EXPECT_EQ(changes[0][0].first, "battery");
}

std::vector<Id> parameter_ids(Device &device) {
  std::vector<Id> ids;
  for(auto const &parameter : device.schema().parameters) {
    ids.push_back(parameter.id);
  }
  return ids;
}

TEST(TinySa, ATinySaSchemaHoldsOnlyWhatItsModeHas) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  auto const analyzer = parameter_ids(*session.device);
  auto const same = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
  ASSERT_TRUE(same.has_value()) << same.error().message;
  EXPECT_FALSE(same->schema_changed) << "the schema of an unknown mode is the analyzer's";
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(parameter_ids(*session.device), (std::vector<Id>{"mode",
                                                             "generator.frequency",
                                                             "generator.level",
                                                             "generator.output",
                                                             "generator.modulation",
                                                             "generator.modulation.frequency",
                                                             "generator.modulation.depth",
                                                             "generator.modulation.deviation",
                                                             "generator.modulation.ctcss",
                                                             "generator.modulation.period",
                                                             "generator.modulation.on_time",
                                                             "generator.modulation.count",
                                                             "generator.sweep.start",
                                                             "generator.sweep.stop",
                                                             "generator.sweep.span",
                                                             "generator.sweep.time",
                                                             "generator.level_change",
                                                             "calibration.output",
                                                             "battery",
                                                             "status"}));
  ASSERT_EQ(session.device->schema().actions.size(), 1U);
  EXPECT_EQ(session.device->schema().actions[0].id, "screen.capture");
  EXPECT_TRUE(session.device->schema().streams.empty());
  auto const ran = session.device->run("single_sweep", {}, session.progress);
  ASSERT_FALSE(ran.has_value());
  EXPECT_EQ(ran.error().code, Code::invalid_argument);
  EXPECT_FALSE(session.device->read({Id{"rbw"}}, session.progress).has_value());
  auto const back = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_TRUE(back->schema_changed);
  EXPECT_EQ(parameter_ids(*session.device), analyzer);
}

TEST(TinySa, ATinySaTellsOfTheNewSchemaWhateverFollowsTheMode) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation"] = "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation [value]\r\n";
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}, {Id{"generator.modulation"}, Value{std::string{"am"}}}},
                                            session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_TRUE(report->schema_changed);
}

TEST(TinySa, ATinySaRejectedEntryCarriesTheHeldValue) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const report = session.device->write(
      {{Id{"attenuation"}, Value{std::string{"x"}}}, {Id{"enbw_ratio"}, Value{2.0}}, {Id{"generator.level"}, Value{-20.0}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 3U);
  EXPECT_EQ(std::get<double>(report->results[0].value), 30.0);
  EXPECT_EQ(report->results[1].message, "read-only");
  EXPECT_EQ(std::get<double>(report->results[1].value), 1.065);
  EXPECT_EQ(report->results[2].message, "unknown parameter");
  EXPECT_EQ(report->results[2].value.index(), 0U);
}

TEST(TinySa, ATinySaWindowFollowsTheModeWrittenBeforeIt) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep start 90000000"] = "sweep start 90000000\r\n";
  session.stream->answers["sweep stop 108000000"] = "sweep stop 108000000\r\n";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.set("sweep.start", Value{90e6}).message, "unknown parameter");
  EXPECT_EQ(session.sent("sweep start 90000000"), 0U);
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}, {Id{"sweep.start"}, Value{90e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("sweep start 90000000"), 1U);
}

// Opened in the generator mode, the device tells that mode's one frequency.
TEST(TinySa, ATinySaPlansTheWindowOnceTheAnalyzersIsKnown) {
  ScriptedSession session{quick, "10000000 10000000 450"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers["sweep"] = "sweep\r\n0 900000000 450\r\n";
  for(char const *const command : {"sweep start 50000000", "sweep stop 900000000", "sweep stop 50000000"}) {
    answers[command] = std::string{command} + "\r\n";
  }
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}, {Id{"sweep.start"}, Value{50e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"sweep stop 50000000\r"}), 0);
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"sweep stop 900000000\r"}), 1);
}

TEST(TinySa, ATinySaAsksForTheWindowAgainWhenTheFirstQueryFailed) {
  ScriptedSession session{quick, "10000000 10000000 450"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers.erase("sweep");
  EXPECT_FALSE(session.device->acquire(session.progress).has_value());
  answers["sweep"] = "sweep\r\n0 900000000 450\r\n";
  session.progress.pause_after_checks(20);
  EXPECT_TRUE(session.device->acquire(session.progress).has_value());
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"scanraw 0 900000000 450\r"}), 1);
}

// The device has one sweep time.
TEST(TinySa, ATinySaReadOfTheGeneratorSweepTimeAsksTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["sweeptime"] = "sweeptime\r\n3s\r\n";
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.time")), 3.0);
}

TEST(TinySa, ATinySaModeWriteThatResetsAKnownSettingMovesTheSettingsSequence) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const sequence = [&](Values const &changes) {
    auto const report = (*device)->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << report.error().message;
    return report.has_value() ? report->settings_sequence : 0;
  };
  sequence({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const before = sequence({{Id{"rbw.auto"}, Value{true}}});
  // `mode low input` again: the device picks the RBW's state anew
  EXPECT_GT(sequence({{Id{"mode"}, Value{std::string{"analyzer"}}}}), before);
}

// What a write sends and in which order, one write after the other on one device.
TEST(TinySa, ATinySaWritesSendTheirCommandsInOrder) {
  auto const log = std::make_shared<std::vector<std::string>>();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(log), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const sent = [&](Values const &changes) {
    log->clear();
    auto const report = (*device)->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << report.error().message;
    std::string out;
    for(auto const &command : *log) {
      out += (out.empty() ? "" : "; ") + command;
    }
    std::string rejected;
    for(auto const &result : report.has_value() ? report->results : std::vector<WriteResult>{}) {
      if(result.outcome == Outcome::rejected) {
        rejected += " !" + result.id;
      }
    }
    return out + rejected;
  };
  auto const word = [](char const *text) { return Value{std::string{text}}; };
  struct Step {
    Values changes;
    std::string_view commands;
  };
  std::vector<Step> const steps{
      {{{Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{100e6}}},
       "mode low input; sweep stop 100000000; sweep start 90000000; rbw; attenuate; sweeptime"},
      {{{Id{"sweep.start"}, Value{120e6}}, {Id{"sweep.stop"}, Value{130e6}}}, "sweep stop 130000000; sweep start 120000000; rbw; sweeptime"},
      {{{Id{"rbw"}, Value{11e3}}, {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{98e6}}},
       "sweep start 97000000; sweep stop 99000000; rbw 10; sweeptime 0.5; rbw; sweeptime"},
      {{{Id{"sweep.span"}, Value{-1.0}}, {Id{"sweep.start"}, Value{90e6}}}, " !sweep.span !sweep.start"},
      {{{Id{"sweep.points"}, Value{std::int64_t{200}}}, {Id{"continuous"}, Value{true}}}, ""},
      {{{Id{"rbw.auto"}, Value{true}}}, "rbw auto; rbw; sweeptime"},
      {{{Id{"rbw.auto"}, Value{false}}}, "rbw 100; rbw; sweeptime"},
      {{{Id{"attenuation"}, Value{3.4}}}, "attenuate 3; attenuate"},
      {{{Id{"attenuation.auto"}, Value{true}}}, "attenuate auto; attenuate"},
      {{{Id{"attenuation.auto"}, Value{false}}}, "attenuate 30; attenuate"},
      {{{Id{"sweep_time"}, Value{0.25}}}, "sweeptime 0.25; sweeptime"},
      {{{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{60.0}}}, "trace reflevel -30; trace scale 6; trace"},
      {{{Id{"preamp"}, Value{true}}}, "lna on"},
      {{{Id{"spur_removal"}, word("off")}}, "spur off"},
      {{{Id{"ext_gain"}, Value{3.0}}}, "ext_gain 3; ext_gain"},
      {{{Id{"lna2"}, word("3")}}, "lna2 3"},
      {{{Id{"agc"}, word("auto")}}, "agc auto"},
      {{{Id{"avoid"}, word("on")}}, "avoid on"},
      {{{Id{"ultra"}, word("off")}}, "ultra off"},
      {{{Id{"repeat"}, Value{std::int64_t{4}}}}, "repeat 4; sweeptime"},
      {{{Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{9e8}}, {Id{"direct.stop"}, Value{1e9}}},
       "direct on; direct start 900000000; direct stop 1000000000"},
      {{{Id{"trigger.mode"}, word("normal")}, {Id{"trigger.level"}, Value{-40.0}}}, "trigger -40; trigger normal"},
      {{{Id{"trace[1].mode"}, word("maxh")}}, "calc 1 maxh; calc 1"},
      {{{Id{"calibration.output"}, word("10")}}, "caloutput 10"},
      {{{Id{"measurement"}, word("channel_power")}}, "measure channel_power 98000000 200000; rbw; attenuate; sweeptime; trace"},
      {{{Id{"measurement.channel_width"}, Value{1e5}}}, "measure channel_power 98000000 100000; rbw; sweeptime"},
      {{{Id{"sweep.center"}, Value{99e6}}}, "sweep stop 100000000; sweep start 98000000; measure channel_power 99000000 100000; rbw; sweeptime"},
      {{{Id{"measurement"}, word("off")}}, "measure off; sweep start 98000000; sweep stop 100000000"},
      {{{Id{"measurement.channel_width"}, Value{2e5}}}, ""},
      {{{Id{"sweep.start"}, Value{95e6}}, {Id{"mode"}, word("generator")}, {Id{"generator.frequency"}, Value{433e6}}},
       "mode low output; level; modulation; modulation ctcss; freq 433000000; rbw; attenuate; sweeptime !sweep.start"},
      {{{Id{"generator.level"}, Value{-30.0}}, {Id{"generator.output"}, Value{true}}}, "level -30; output on"},
      {{{Id{"generator.output"}, Value{false}}}, "output off"},
      {{{Id{"generator.output"}, Value{true}}, {Id{"generator.level"}, Value{-30.0}}}, "level -30; output on"},
      {{{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.output"}, Value{false}}}, "output off; freq 433000000"},
      {{{Id{"calibration.output"}, word("30")}, {Id{"generator.level"}, Value{-30.0}}}, "level -30; caloutput 30"},
      {{{Id{"generator.modulation"}, word("burst")}}, "modulation burst"},
      {{{Id{"generator.modulation.period"}, Value{2e-3}},
        {Id{"generator.modulation.on_time"}, Value{5e-4}},
        {Id{"generator.modulation.count"}, Value{std::int64_t{3}}}},
       "modulation period 0.002; modulation count 3; modulation ontime 0.0005"},
      {{{Id{"generator.modulation.on_time"}, Value{5e-3}}, {Id{"generator.modulation.period"}, Value{1e-2}}},
       "modulation period 0.01; modulation ontime 0.005"},
      {{{Id{"generator.modulation.period"}, Value{1e-3}}, {Id{"generator.modulation.on_time"}, Value{5e-4}}},
       "modulation ontime 0.0005; modulation period 0.001"},
      {{{Id{"generator.modulation"}, word("fm")}}, "modulation fm"},
      {{{Id{"generator.modulation.frequency"}, Value{1000.4}},
        {Id{"generator.modulation.deviation"}, Value{3000.0}},
        {Id{"generator.modulation.ctcss"}, Value{true}}},
       "modulation freq 1000; modulation deviation 3000; modulation ctcss on; modulation ctcss"},
      {{{Id{"generator.modulation.depth"}, Value{80.0}}}, "modulation depth 80"},
      {{{Id{"generator.sweep.start"}, Value{1e8}},
        {Id{"generator.sweep.stop"}, Value{2e8}},
        {Id{"generator.sweep.span"}, Value{5e7}},
        {Id{"generator.sweep.time"}, Value{2.0}}},
       "sweep start 100000000; sweep; sweep stop 200000000; sweep; sweep span 50000000; sweep; sweeptime 2; sweeptime"},
      {{{Id{"generator.level_change"}, Value{-10.5}}}, "levelchange -10.5"},
      {{{Id{"sweep.start"}, Value{90e6}}, {Id{"calibration.output"}, word("off")}}, "caloutput off !sweep.start"},
      {{{Id{"generator.output"}, Value{false}}, {Id{"mode"}, word("analyzer")}, {Id{"sweep.start"}, Value{91e6}}, {Id{"sweep.stop"}, Value{92e6}}},
       "output off; mode low input; sweep start 91000000; sweep stop 92000000; rbw; attenuate; sweeptime"},
  };
  for(auto const &step : steps) {
    EXPECT_EQ(sent(step.changes), step.commands) << step.changes.front().first;
  }
}

TEST(TinySa, ATinySaRefusesAWindowEntryThatFailsTheCheckAlone) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep stop 100000000"] = "sweep stop 100000000\r\n";
  session.stream->answers["sweep start 88000000"] = "sweep start 88000000\r\n";
  auto const report = session.device->write({{Id{"sweep.start"}, Value{std::string{"low"}}}, {Id{"sweep.stop"}, Value{100e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected);
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(report->results.at(1).value), 100e6);
}

TEST(TinySa, ATinySaScreenThatDoesNotComeIsATimeout) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const result = session.device->run("screen.capture", {}, session.progress);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::timeout);
}

TEST(TinySa, ALostConnectionIsReportedWhereverItHappens) {
  rfbench::test_support::lose_the_connection_everywhere(
      recording("ATinySaScansOnceWhenArmed"),
      [](auto stream, auto &host, auto &progress) { return rfbench::plugins::tinysa::open_tinysa(std::move(stream), host, progress); },
      [](auto &device, auto &sink) -> rfbench::device::Result<void> {
        auto const written = device.write({{"sweep.center", Value{98e6}},
                                           {"sweep.span", Value{1e6}},
                                           {"sweep.points", Value{std::int64_t{200}}},
                                           {"rbw.auto", Value{true}},
                                           {"sweep_time", Value{0.1}}},
                                          sink);
        return written.has_value() ? device.acquire(sink) : std::unexpected(written.error());
      });
}

TEST(TinySa, ATinySaBasicScreenIs320By240) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto const log = std::make_shared<std::vector<std::string>>();
  auto device = open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(log, true), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const results = (*device)->run("screen.capture", {}, progress);
  ASSERT_TRUE(results.has_value()) << results.error().message;
  auto const &png = std::get<std::vector<std::byte>>(results->front().second);
  ASSERT_GT(png.size(), 24U);
  auto const word = [&](std::size_t at) { return std::to_integer<int>(png[at]) * 256 + std::to_integer<int>(png[at + 1]); };
  EXPECT_EQ(word(18), 320); // the PNG's IHDR
  EXPECT_EQ(word(22), 240);
}

TEST(TinySa, ATinySaGeneratorOutputEndsWithItsMode) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto stream = std::make_unique<rfbench::tinysa_fake::FakeTinySa>();
  auto *const fake = stream.get();
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const write = [&](char const *id, Value value) { ASSERT_TRUE((*device)->write({{Id{id}, std::move(value)}}, progress).has_value()); };
  write("mode", std::string{"generator"});
  write("generator.output", true);
  write("mode", std::string{"analyzer"});
  write("mode", std::string{"generator"});
  EXPECT_FALSE(fake->emitting());
  auto const read = (*device)->read(std::vector<Id>{"generator.output"}, progress);
  ASSERT_TRUE(read.has_value());
  EXPECT_FALSE(std::get<bool>(read->at(0).second));
}

TEST(TinySa, ATinySaSwitchOnAfterAModeTripWhoseReplyIsLostSendsOff) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["output on"] = "output on\r\n";
  session.set("generator.output", Value{true});
  session.set("mode", Value{std::string{"analyzer"}});
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers.erase("output on");
  EXPECT_FALSE(session.device->write({{Id{"generator.output"}, Value{true}}}, session.progress).has_value());
  EXPECT_EQ(session.stream->writes.back(), "output off\r");
}

// The fake starts as a device that was left a generator: no mode is read, so the write sends it first.
TEST(TinySa, ATinySaLeftInTheGeneratorModeGetsItsModeBeforeTheFirstSetting) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  for(Values const &changes : {Values{{Id{"preamp"}, true}}, Values{{Id{"sweep.stop"}, 100e6}}}) {
    auto const log = std::make_shared<std::vector<std::string>>();
    auto stream = std::make_unique<rfbench::tinysa_fake::FakeTinySa>(log);
    ASSERT_TRUE(stream->write("mode low output\r").has_value());
    stream->discard_input();
    auto device = open_tinysa(std::move(stream), host, progress, quick);
    ASSERT_TRUE(device.has_value()) << device.error().message;
    log->clear();
    ASSERT_TRUE((*device)->write(changes, progress).has_value());
    ASSERT_FALSE(log->empty());
    EXPECT_EQ(log->front(), "mode low input") << changes[0].first;
    auto const start = (*device)->read(std::vector<Id>{"sweep.start"}, progress);
    ASSERT_TRUE(start.has_value());
    EXPECT_DOUBLE_EQ(std::get<double>(start->at(0).second), 0.0) << "the analyzer's window, not the generator's 10 MHz";
  }
}

// The device may have taken it: the next scan sends its mode again.
TEST(TinySa, ATinySaLostReplyToTheGeneratorModeSendsTheAnalyzerModeAgain) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  EXPECT_FALSE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  auto const before = std::ranges::count(session.stream->writes, std::string{"mode low input\r"});
  session.progress.close_after_checks(20);
  auto const acquired = session.device->acquire(session.progress); // no answer to the scan
  EXPECT_FALSE(acquired.has_value());
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"mode low input\r"}), before + 1);
}

} // namespace
