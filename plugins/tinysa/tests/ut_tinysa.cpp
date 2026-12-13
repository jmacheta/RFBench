// The tinysa plugin replayed against recorded sessions (doc/plugins/tinysa.md §5): the recordings are hardware sessions;
// the only edits are added {"dir":"quiet"} lines, each making one 50 ms read time out. No hardware is touched here.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/plugin.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;
using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

// The scripted Progress and Sink of the replay: it records busy states and frames; pause_after_checks makes the n-th
// stop check return pause, and pause_after_frames stops acquire once n frames have arrived.
class TestProgress final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    busy_end_times.push_back(expected_end);
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if (close_requested.load()) {
      return StopReason::close;
    }
    if (pause_after_frame_count != 0) {
      std::scoped_lock const lock{mutex};
      if (received_frames.size() >= pause_after_frame_count) {
        return StopReason::pause;
      }
    }
    if (pause_after_check_count >= 0 && ++stop_checks >= pause_after_check_count) {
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
  void pause_after_frames(std::size_t count) { pause_after_frame_count = count; }
  void stop_pausing() {
    pause_after_check_count = -1;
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
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }

private:
  mutable std::mutex mutex;
  std::atomic<bool> close_requested{false};
  mutable std::atomic<int> stop_checks{0};
  std::atomic<int> pause_after_check_count{-1};
  std::atomic<std::size_t> pause_after_frame_count{0};
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<SteadyTime> busy_end_times;
  std::size_t not_busy_calls = 0;
  std::vector<Values> changed_values;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// A host that keeps every line it is given and tells a plugin which level it keeps.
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

/**
 * Opens a recording on a host of one level and gives the lines it logged.
 *
 * @param name the recording
 * @param kept the level the host keeps
 *
 * @return the logged lines
 */
std::vector<std::string> open_logging(char const *name, Level kept);

// Whether a line is the trace of one exchange with the device.
bool is_traffic(std::string const &line) { return line.starts_with("> ") || line.starts_with("< "); }

std::filesystem::path recording(char const *name) {
  return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl");
}

std::vector<std::string> open_logging(char const *name, Level kept) {
  auto stream = transport::replay(recording(name));
  EXPECT_TRUE(stream.has_value());
  if (!stream.has_value()) {
    return {};
  }
  LoggingHost host{kept};
  TestProgress progress;
  auto device = open_tinysa(std::move(*stream), host, progress);
  EXPECT_TRUE(device.has_value());
  return host.lines();
}

// One replayed session: the recording as stream and the device on it.
class Session {
public:
  explicit Session(char const *name) {
    auto stream = transport::replay(recording(name));
    if (!stream.has_value()) {
      open_message = stream.error().message;
      return;
    }
    auto device = open_tinysa(std::move(*stream), host, test_progress);
    if (!device.has_value()) {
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
  QuietHost host;
  TestProgress test_progress;
  std::unique_ptr<Device> opened_device;
  std::string open_message;
};

// Opens a replayed recording; a failed open fails the test.
std::unique_ptr<Session> open_session(char const *name) {
  auto session = std::make_unique<Session>(name);
  EXPECT_TRUE(session->ok()) << name << ": open failed: " << session->message();
  return session;
}

// A stream that logs every write and every reply around a replay, so a test can check what the plugin sent (§5: "sent"
// means the spy's log, as the FSH tests do). The replay itself refuses a write the recording does not hold.
class SpyStream final : public transport::Stream {
public:
  explicit SpyStream(std::unique_ptr<transport::Stream> inner_stream) : inner{std::move(inner_stream)} {}

  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if (reply.has_value()) {
      replies.push_back(*reply);
    }
    return reply;
  }
  void discard_input() override { inner->discard_input(); }

  std::vector<std::string> writes;
  std::vector<std::string> replies;

private:
  std::unique_ptr<transport::Stream> inner;
};

// A stream that answers each written command from a map, for the tests whose commands no recording holds (§5).
class ScriptedStream final : public transport::Stream {
public:
  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    std::string command{data};
    while (!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    auto const found = answers.find(command);
    pending = found != answers.end() ? std::optional<std::string>{found->second} : std::nullopt;
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if (pending.has_value()) {
      std::string out = *pending + std::string{delimiter};
      pending.reset();
      return out;
    }
    std::this_thread::sleep_for(timeout);
    return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the scripted stream holds no answer"});
  }
  void discard_input() override {}

  std::map<std::string, std::string> answers; // the command (without its \r) and the reply it answers with
  std::vector<std::string> writes;            // every write, in order

private:
  std::optional<std::string> pending;
};

[[maybe_unused]] Value const *find_value(Values const &values, std::string_view id) {
  for (auto const &[value_id, value] : values) {
    if (value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

// The `data` of one JSONL line, with the escapes of the recorder undone; "" for a line without data.
std::string line_data(std::string_view line) {
  const auto data_key = line.find(R"("data":")");
  if (data_key == std::string_view::npos) {
    return {};
  }
  std::string out;
  for (std::size_t i = data_key + 8; i < line.size();) {
    const char current = line[i];
    if (current == '"') {
      break;
    }
    if (current == '\\' && i + 1 < line.size()) {
      const char next = line[i + 1];
      switch (next) {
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
  for (std::string token; input >> token;) {
    tokens.push_back(token);
  }
  return tokens;
}

// The never-send table of tinysa.md §2b: a command whose first token is listed, or listed with arguments.
bool is_never_send(std::string_view command) {
  auto const tokens = split_tokens(command);
  if (tokens.empty()) {
    return false;
  }
  static constexpr std::array<char const *, 14> whole = {"saveconfig", "clearconfig", "vbat_offset", "freq_corr",
                                                         "deviceid",   "usart_cfg",   "if1",         "reset",
                                                         "selftest",   "test",        "touchcal",    "touchtest",
                                                         "sd_delete",  "wait"};
  if (std::ranges::find(whole, tokens[0]) != whole.end()) {
    return true;
  }
  bool const has_argument = tokens.size() > 1;
  if (has_argument && (tokens[0] == "if" || tokens[0] == "correction" || tokens[0] == "leveloffset" ||
                       tokens[0] == "caloutput")) {
    return true; // these are never-send only with values (§2b)
  }
  if (tokens[0] == "output" && has_argument && tokens[1] == "on") {
    return true;
  }
  return tokens[0] == "mode" && !tokens.back().empty() && tokens.back() == "output"; // mode ... output
}

// The write of every P3 parameter as the FM-band hardware session performs it; the unit tests replay that session.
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

// Opens the FM session and applies the matrix; the tests then assert one parameter each (§4 rows marked P3).
struct MatrixSession {
  std::unique_ptr<Session> session;
  std::optional<WriteReport> report;
};

MatrixSession open_matrix() {
  MatrixSession matrix;
  matrix.session = open_session("ATinySaSweepsTheFmBand");
  if (!matrix.session->ok()) {
    return matrix;
  }
  auto report = matrix.session->device().write(fm_matrix(), matrix.session->progress());
  if (report.has_value()) {
    matrix.report = std::move(*report);
  } else {
    ADD_FAILURE() << "the matrix write failed: " << report.error().message;
  }
  return matrix;
}

WriteResult const *result_for(WriteReport const &report, std::string_view id) {
  for (auto const &result : report.results) {
    if (result.id == id) {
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

TEST(TinySa, ATinySaIsDiscoveredByUsbIdAndProduct) {
  DiscoveryContext context;
  context.serial_ports =
      transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs"); // the fake tree
  ASSERT_FALSE(context.serial_ports.empty());
  TinySaDriver driver;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U) << "only the tinySA4 port matches; the NanoVNA shares the USB ID (§1)";
  EXPECT_EQ(found[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(found[0].label, "tinySA4");
  EXPECT_TRUE(found[0].serial.empty()); // the CDC serial is 400 on every unit (§1)
  EXPECT_FALSE(found[0].in_use);
}

// §1: newer firmware enumerates under the tinysa.org ID with a unit serial, which discovery reports.
TEST(TinySa, ATinySaWithTheTinysaOrgUsbIdIsDiscoveredWithItsSerial) {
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

// §1: a configured tinysa: address is listed under that exact address when its resolved path is a matching port;
// other ports and other plugins' addresses are not listed, and two configured addresses for one port list the first only.
TEST(TinySa, ATinySaListsAConfiguredAddressByItsSysfsIdentity) {
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs");
  ASSERT_EQ(context.serial_ports.size(), 3U);
  TinySaDriver driver;

  context.configured = {"tinysa:/dev/ttyACM0", "tinysa:/dev/ttyACM1", "sim:analyzer"}; // ttyACM1 is the NanoVNA
  auto const plain = driver.discover(context);
  ASSERT_EQ(plain.size(), 1U);
  EXPECT_EQ(plain[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(plain[0].label, "tinySA4"); // the identity comes from sysfs, not from the address (§1)
  EXPECT_TRUE(plain[0].serial.empty());
  EXPECT_FALSE(plain[0].in_use);

  // A symlink under a fresh directory in testing::TempDir() stands for /dev/serial/by-id/...; the target need not exist (§1).
  std::error_code ec;
  auto const dir = std::filesystem::path{testing::TempDir()} / ("tinysa-" + std::to_string(std::random_device{}()));
  std::filesystem::create_directories(dir, ec);
  ASSERT_FALSE(ec) << "cannot create " << dir;
  auto const link = dir / "tinysa-link";
  std::filesystem::create_symlink("/dev/ttyACM0", link, ec);
  ASSERT_FALSE(ec) << "cannot create the symlink";

  context.configured = {"tinysa:" + link.string()};
  auto const linked = driver.discover(context);
  ASSERT_EQ(linked.size(), 1U) << "the port is listed under the configured address, not again under its own path (§1)";
  EXPECT_EQ(linked[0].address, "tinysa:" + link.string());

  context.configured = {"tinysa:" + link.string(), "tinysa:/dev/ttyACM0"};
  auto const both = driver.discover(context);
  ASSERT_EQ(both.size(), 1U) << "two configured addresses for one port list only the first (§1)";
  EXPECT_EQ(both[0].address, "tinysa:" + link.string());

  std::filesystem::remove_all(dir, ec);
}

TEST(TinySa, NoRecordingContainsANeverSendCommand) {
  std::size_t lines = 0;
  for (auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_TINYSA_DATA}) {
    if (!entry.is_regular_file() || entry.path().extension() != ".jsonl") {
      continue;
    }
    std::ifstream file{entry.path()};
    std::string line;
    while (std::getline(file, line)) {
      if (line.find(R"("dir":"tx")") == std::string::npos) {
        continue;
      }
      ++lines;
      auto const command = line_data(line);
      EXPECT_FALSE(is_never_send(command)) << entry.path().filename() << ": never-send command '" << command << "'";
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
  EXPECT_EQ(schema.device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347-gb87432b)"); // §2b: the firmware answers its build's git hash
  for (auto const *id : {"mode", "sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "rbw",
                         "rbw.auto", "attenuation", "attenuation.auto", "sweep_time", "preamp", "spur_removal",
                         "ref_level", "display.range", "enbw_ratio", "battery", "status", "continuous",
                         "generator.frequency", "generator.level", "generator.output"}) {
    EXPECT_TRUE(std::ranges::any_of(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; }))
        << "no parameter " << id;
  }
  auto const &mode = *std::ranges::find(schema.parameters, Id{"mode"}, &Parameter::id);
  ASSERT_EQ(mode.choices.size(), 2U);
  EXPECT_EQ(mode.choices[0].id, "analyzer");
  EXPECT_EQ(mode.choices[1].id, "generator");
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].id, "spectrum");
  ASSERT_EQ(schema.streams[0].channels.size(), 1U);
  EXPECT_EQ(schema.streams[0].channels[0], "trace[1]");
  ASSERT_EQ(schema.actions.size(), 1U);
  EXPECT_EQ(schema.actions[0].id, "single_sweep");

  auto const values = session->device().read({}, session->progress()); // read({}) answers every readable value (§4.2)
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto find = [&](char const *id) -> Value const * { return find_value(*values, id); };
  ASSERT_TRUE(find("mode") != nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find("mode"))); // the open reads no mode: the device prints none (§2b)
  EXPECT_GT(std::get<double>(*find("battery")), 2.5);
  EXPECT_LT(std::get<double>(*find("battery")), 5.5);
  EXPECT_GT(std::get<double>(*find("rbw")), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find("enbw_ratio")), 1.065);
  EXPECT_EQ(std::get<std::string>(*find("status")), "Resumed");
  EXPECT_TRUE(std::get<bool>(*find("continuous")));
}

// P5z (device model §4, tinysa.md §2b): the open reads the device's settings and changes nothing — no `output off`,
// no `mode low input`, no reset of an RBW, attenuation, LNA or spur state and no resume of a paused device; the
// acquisition sends the mode it needs (§2b).
TEST(TinySa, ATinySaOpenSendsNoResetCommand) {
  auto stream = transport::replay(recording("ATinySaOpens"));
  ASSERT_TRUE(stream.has_value()) << stream.error().message;
  auto spy = std::make_unique<SpyStream>(std::move(*stream));
  SpyStream const &log = *spy;
  QuietHost host;
  TestProgress progress;
  auto device = open_tinysa(std::move(spy), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  std::vector<std::string> const reads_only = {"\r",      "version\r",   "info\r",     "sweep\r",
                                               "rbw\r",   "attenuate\r", "sweeptime\r", "trace\r",
                                               "vbat\r",  "status\r"};
  EXPECT_EQ(log.writes, reads_only);
}

// P5y (tinysa.md §3): the device prints no RBW or attenuation auto state, no LNA and no spur-removal state; the open
// reads what the device reports and answers no value for the rest until a write sets them (device model §4.2).
TEST(TinySa, ATinySaOpenReadsTheUnreportedStatesAsNoValue) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const values = session->device().read({}, session->progress());
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto find = [&](char const *id) -> Value const * { return find_value(*values, id); };
  // The values the device reports hold what the open read (§2b).
  for (auto const *id : {"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level", "display.range", "battery"}) {
    ASSERT_TRUE(find(id) != nullptr) << "no value for " << id;
    EXPECT_TRUE(std::holds_alternative<double>(*find(id))) << id << " should hold a number";
  }
  ASSERT_TRUE(find("status") != nullptr);
  EXPECT_TRUE(std::holds_alternative<std::string>(*find("status")));
  // The states the device does not report hold no value until a write (§3).
  for (auto const *id : {"rbw.auto", "attenuation.auto", "preamp", "spur_removal"}) {
    ASSERT_TRUE(find(id) != nullptr) << "no value entry for " << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(id))) << id << " should hold no value";
  }
}

// P5z (device model §4, tinysa.md §2b): the acquisition sends the mode it needs — `mode low input` — once, because
// the plugin does not know the device is in it after the open; the open's list holds none and the next acquisition
// sends none.
Values short_window(); // defined below with the sessions that write it

TEST(TinySa, ATinySaAcquireSendsTheModeOnce) {
  auto stream = transport::replay(recording("ATinySaScansOnceWhenArmed"));
  ASSERT_TRUE(stream.has_value()) << stream.error().message;
  auto spy = std::make_unique<SpyStream>(std::move(*stream));
  SpyStream const &log = *spy;
  QuietHost host;
  TestProgress progress;
  progress.pause_after_frames(1); // one frame ends the call (§4.5)
  auto device = open_tinysa(std::move(spy), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto changes = short_window(); // the session's write: the recording holds it between the open and the scan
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

// P5z (tinysa.md §4): the generator mode is offered; its writes go to the device in the generator mode and are
// rejected outside it. The scripted replies stand in for the device (no hardware test: its port carries an antenna).
TEST(TinySa, ATinySaGeneratorModeWrites) {
  auto stream = std::make_unique<ScriptedStream>();
  // Each reply carries the device's echo of the command and its lines; the stream appends the `ch> ` prompt.
  stream->answers = {{"", "?\r\n"}, // the sync's empty line: the shell answers `?` (§2b)
                     {"version", "version\r\ntinySA4_v1.4-347\r\n"},
                     {"info", "info\r\ntinySA ULTRA+ ZS407\r\n"},
                     {"sweep", "sweep\r\n88000000 108000000 450\r\n"},
                     {"rbw", "rbw\r\n100kHz\r\n"},
                     {"attenuate", "attenuate\r\n30\r\n"},
                     {"sweeptime", "sweeptime\r\n192ms\r\n"},
                     {"trace", "trace\r\n1: dBm -20.000000000 10.000000000 \r\n"},
                     {"vbat", "vbat\r\n4275 mV\r\n"},
                     {"status", "status\r\nready\r\n"},
                     {"mode low output", "mode low output\r\n"},
                     {"freq 433000000", "freq 433000000\r\n"},
                     {"level -20", "level -20\r\n"},
                     {"level -19", "level -19\r\n"}, // the coerced limit of the write below
                     {"output on", "output on\r\n"},
                     {"output off", "output off\r\n"}};
  ScriptedStream *const spy = stream.get();
  QuietHost host;
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  // Outside the generator mode the generator's entries are rejected and send nothing (§4).
  auto report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::rejected);
  // The mode write switches the device and changes the schema (device model §5).
  report = (*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "mode")->outcome, Outcome::applied);
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(std::ranges::count(spy->writes, std::string{"mode low output\r"}), 1);
  // In the generator mode the entries are sent as the device takes them.
  report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}},
                             {Id{"generator.level"}, Value{-20.0}},
                             {Id{"generator.output"}, Value{true}}},
                            progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.output")->outcome, Outcome::applied);
  auto const &writes = spy->writes;
  EXPECT_NE(std::ranges::find(writes, std::string{"freq 433000000\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"level -20\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"output on\r"}), writes.end());
  // A level outside the device's range is coerced to its limit (device model §4.2).
  report = (*device)->write({{Id{"generator.level"}, Value{0.0}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(*report, "generator.level")->value), -19.0);
}

// One test per P3 parameter: the write's outcome and the value as read back (§4.2).
TEST(TinySa, ATinySaWritesAndReadsBackSweepStart) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep.start");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  ASSERT_TRUE(std::get_if<double>(&result->value) != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 88e6);
}

TEST(TinySa, ATinySaWritesAndReadsBackSweepStop) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep.stop");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 108e6);
}

TEST(TinySa, ATinySaWritesAndReadsBackSweepCenter) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep.center");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied); // the center derives from the window start and stop (§4)
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 98e6);
}

TEST(TinySa, ATinySaWritesAndReadsBackSweepSpan) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep.span");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 20e6);
}

TEST(TinySa, ATinySaWritesAndReadsBackSweepPoints) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep.points");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied); // no device command: the copy and the scan argument move (§4)
  ASSERT_TRUE(std::get_if<std::int64_t>(&result->value) != nullptr);
  EXPECT_EQ(std::get<std::int64_t>(result->value), 450);
}

TEST(TinySa, ATinySaWritesAndReadsBackRbw) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "rbw");
  ASSERT_TRUE(result != nullptr);
  EXPECT_NE(result->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 10e3); // the device's `rbw` answer is the value (§4)
}

TEST(TinySa, ATinySaWritesAndReadsBackRbwAuto) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "rbw.auto");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  EXPECT_FALSE(std::get<bool>(result->value));
}

TEST(TinySa, ATinySaWritesAndReadsBackAttenuation) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "attenuation");
  ASSERT_TRUE(result != nullptr);
  EXPECT_NE(result->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(result->value), 0.0); // read back from `attenuate` (§4)
}

TEST(TinySa, ATinySaWritesAndReadsBackAttenuationAuto) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "attenuation.auto");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  EXPECT_FALSE(std::get<bool>(result->value));
}

TEST(TinySa, ATinySaWritesAndReadsBackSweepTime) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "sweep_time");
  ASSERT_TRUE(result != nullptr);
  EXPECT_NE(result->outcome, Outcome::rejected);
  EXPECT_GT(std::get<double>(result->value), 0.0); // the device raises 0.5 s to its minimum for the span (§4)
}

TEST(TinySa, ATinySaWritesAndReadsBackPreamp) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "preamp");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied); // the device reports no LNA state; the copy answers (§3)
  EXPECT_FALSE(std::get<bool>(result->value));
}

TEST(TinySa, ATinySaWritesAndReadsBackSpurRemoval) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "spur_removal");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied);
  EXPECT_EQ(std::get<std::string>(result->value), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackContinuous) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  auto const *result = result_for(*matrix.report, "continuous");
  ASSERT_TRUE(result != nullptr);
  EXPECT_EQ(result->outcome, Outcome::applied); // no device command: acquire decides the scanning (§4)
  EXPECT_TRUE(std::get<bool>(result->value));
}

// The `trace` reply parse of tinysa.md §2, as a pure function (§5).
TEST(TinySa, ATraceReplyParsesToReferenceLevelAndScale) {
  auto const bench = parse_trace("1: dBm -20.000000000 10.000000000 ");
  ASSERT_TRUE(bench.has_value());
  EXPECT_DOUBLE_EQ((*bench)[0], -20); // the reference level, the top of the screen
  EXPECT_DOUBLE_EQ((*bench)[1], 10);  // the scale in dB per division
  auto const decimal = parse_trace("1: dBm -30.25 0.5");
  ASSERT_TRUE(decimal.has_value());
  EXPECT_DOUBLE_EQ((*decimal)[0], -30.25);
  EXPECT_DOUBLE_EQ((*decimal)[1], 0.5);
  EXPECT_FALSE(parse_trace("").has_value());
  EXPECT_FALSE(parse_trace("1: -20 10").has_value());  // no unit
  EXPECT_FALSE(parse_trace("1: dBm -20").has_value()); // no scale
  EXPECT_FALSE(parse_trace("dBm -20 10").has_value()); // no trace number
  EXPECT_FALSE(parse_trace("1: dBm x 10").has_value()); // not a number
}

// §2b: a window entry that would leave start above stop is coerced onto the written edge with span 0; the hardware
// session of the same name holds the writes and the restore the unit test replays.
TEST(TinySa, ATinySaCoercesAWindowWithStartAboveStop) {
  auto session = open_session("ATinySaCoercesAWindowWithStartAboveStop");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const start0 = std::get<double>(before->at(0).second);
  auto const stop0 = std::get<double>(before->at(1).second);

  // A start above the stop collapses the window onto the written start (§2b).
  auto const above = session->device().write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, session->progress());
  ASSERT_TRUE(above.has_value()) << above.error().message;
  ASSERT_EQ(above->results.size(), 1U);
  EXPECT_EQ(above->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(above->results[0].value), stop0 + 10e6);
  auto const collapsed = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(collapsed.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(0).second), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(1).second), stop0 + 10e6); // the span is 0, the device's smallest

  // A stop below the start collapses it onto the written stop.
  auto const below = session->device().write({{Id{"sweep.stop"}, Value{start0}}}, session->progress());
  ASSERT_TRUE(below.has_value()) << below.error().message;
  EXPECT_EQ(below->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(below->results[0].value), start0);
  auto const low = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(low.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(1).second), start0);

  // The window goes back to what the session found (§5: the hardware test restores it).
  auto const restore = session->device().write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}},
                                               session->progress());
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for (auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  auto const back = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), stop0);
}

// Device model §4.2: a point count outside the model's range is coerced to the limit; the write sends no device command
// (the copy and the scan argument move, §4).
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

// §4: the display values write and read back; the device rounds the scale up to its ladder, so 80 dB reads back 100 (§2).
TEST(TinySa, ATinySaWritesAndReadsBackTheDisplayValues) {
  auto session = open_session("ATinySaWritesAndReadsBackTheDisplayValues");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"ref_level"}, Id{"display.range"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const ref0 = std::get<double>(before->at(0).second);
  auto const range0 = std::get<double>(before->at(1).second);

  auto const report = session->device().write({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}},
                                              session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *ref = result_for(*report, "ref_level");
  auto const *range = result_for(*report, "display.range");
  ASSERT_TRUE(ref != nullptr && range != nullptr);
  EXPECT_EQ(ref->outcome, Outcome::applied); // the device reads the level back unchanged (§2)
  EXPECT_DOUBLE_EQ(std::get<double>(ref->value), -30);
  EXPECT_EQ(range->outcome, Outcome::coerced); // the device rounds the scale 8 up to 10 (§2)
  EXPECT_DOUBLE_EQ(std::get<double>(range->value), 100);

  // What the session read at its start goes back, and reads back (§5).
  auto const restore = session->device().write({{Id{"ref_level"}, Value{ref0}}, {Id{"display.range"}, Value{range0}}},
                                               session->progress());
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

// §2b: the device recomputes the auto RBW from the span and the sweep time from the span and RBW; a window write in
// RBW auto reads both back and they land in changed (device model §4.2). The hardware session of the same name records it.
TEST(TinySa, ATinySaWindowWriteInRbwAutoReportsTheRecomputedRbwAndSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  // The wide window with RBW auto and the shortest sweep time (the device's own then), as the hardware test writes it.
  auto const wide =
      session->device().write({{Id{"sweep.start"}, Value{88e6}},
                               {Id{"sweep.stop"}, Value{108e6}},
                               {Id{"rbw.auto"}, Value{true}},
                               {Id{"sweep_time"}, Value{0.003}}},
                              session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  // Narrow to 98.0–98.1 MHz: the auto RBW moves to 1 kHz and the sweep time to what 1 kHz needs; both differ from the
  // copies the wide write read back, so changed carries them.
  auto const narrow =
      session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  auto const *rbw = find_value(narrow->changed, "rbw");
  ASSERT_TRUE(rbw != nullptr) << "the window write did not report the RBW the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 1000.0);
  auto const *sweep_time = find_value(narrow->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the window write did not report the sweep time the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*sweep_time), 1.857); // the recorded value at RBW 1 kHz over the 100 kHz span
}

// §2b: an rbw write reads the sweep time back — the device sets it from the span and the new RBW — and it lands in changed.
TEST(TinySa, ATinySaRbwWriteReportsTheRecomputedSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  auto const wide =
      session->device().write({{Id{"sweep.start"}, Value{88e6}},
                               {Id{"sweep.stop"}, Value{108e6}},
                               {Id{"rbw.auto"}, Value{true}},
                               {Id{"sweep_time"}, Value{0.003}}},
                              session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  auto const narrow =
      session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  // RBW 100 kHz by hand at the 100 kHz span: the device sets the sweep time below half a second (bench, 2026-12-12).
  auto const report = session->device().write({{Id{"rbw"}, Value{100e3}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *sweep_time = find_value(report->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the RBW write did not report the sweep time the device recomputed";
  EXPECT_LT(std::get<double>(*sweep_time), 0.5);
}

// The write batch the busy and runner sessions start with, replayed byte-exactly.
Values bounded_batch(double rbw_hz, double sweep_time_s, double start_hz, double stop_hz) {
  return {{Id{"sweep.start"}, Value{start_hz}},
          {Id{"sweep.stop"}, Value{stop_hz}},
          {Id{"rbw"}, Value{rbw_hz}},
          {Id{"sweep_time"}, Value{sweep_time_s}}};
}

Value const *provenance_value(Frame const &frame, std::string_view id) {
  for (auto const &[value_id, value] : frame.provenance) {
    if (value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

TEST(TinySa, ATinySaScanBecomesAFrameWithProvenanceAndSequence) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  EXPECT_EQ(matrix.report->settings_sequence, 2U); // the matrix moved shaping values: the counter moved once (§6.1)
  Session &session = *matrix.session;
  session.progress().pause_after_frames(1);
  auto const acquired = session.device().acquire(session.progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 2U); // the sequence current when the sweep started (§6.1)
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
  EXPECT_TRUE(frame.complete); // the recording holds all 450 points (§2b)
  auto const *rbw = provenance_value(frame, "rbw");
  ASSERT_TRUE(rbw != nullptr); // every shapes_data value travels with the frame (§6.2)
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.center")), 98e6);
  EXPECT_FALSE(std::get<bool>(*provenance_value(frame, "preamp")));
  EXPECT_EQ(std::get<std::string>(*provenance_value(frame, "mode")), "analyzer");
  EXPECT_TRUE(provenance_value(frame, "continuous") == nullptr); // continuous is not shapes_data (§4)
  EXPECT_TRUE(provenance_value(frame, "battery") == nullptr);
}

// Q3: the zero-span session (start equal to stop) gives the frame's x in s from 0 to the sweep time the device holds
// (device model §6); the unit test replays the hardware session of the same name.
TEST(TinySa, ATinySaZeroSpanScanHasATimeAxis) {
  auto session = open_session("ATinySaZeroSpanScanHasATimeAxis");
  ASSERT_TRUE(session->ok());
  // the session's own start state: the hardware test read these five values before its write, and the replay holds the
  // read's queries (§5: the unit test replays the session byte-exactly)
  auto const before =
      session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"sweep_time"}},
                             session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const batch = session->device().write({{Id{"sweep.start"}, Value{100e6}},
                                              {Id{"sweep.stop"}, Value{100e6}},
                                              {Id{"sweep.points"}, Value{std::int64_t{50}}},
                                              {Id{"rbw"}, Value{10e3}},
                                              {Id{"sweep_time"}, Value{0.2}}},
                                             session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  // the device's answer to the sweep time write; the frame's x ends there (§2b)
  auto const time_result = std::ranges::find_if(batch->results,
                                                [](WriteResult const &result) { return result.id == "sweep_time"; });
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
  for (float const level : *data) {
    EXPECT_TRUE(std::isfinite(level)) << level;
  }
  // the provenance carries the sweep's settings as always (§6.2)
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
  ASSERT_FALSE(busy_ends.empty()) << "an estimate over 2 s announces busy before the scan (§2b)";
  auto const first = busy_ends[0] - before;
  EXPECT_GE(first, 27.97s); // the estimate is the device's sweeptime 23.31 s × 1.2 + 0.5 s = 28.47 s, ±0.5 s (§2b)
  EXPECT_LE(first, 28.97s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const *grid = std::get_if<Grid>(&frames[0]->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_GT(session->progress().not_busy_count(), 0U) << "reading the scan's output clears busy (§2b)";
}

// A copy of the FM session with 120 quiet lines between the scan command and its output: the 6 s of quiet slices run
// past the 5.49 s estimate, so the plugin announces 50 % more and then delivers the frame (§2b).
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
  ASSERT_GE(busy_ends.size(), 2U) << "the 120 quiet slices run the scan past its announced end (§2b)";
  EXPECT_GT(busy_ends[1], busy_ends[0]) << "past the announced end the plugin announces 50 % more (§2b)";
  auto const estimate = busy_ends[0] - before;
  EXPECT_GE(estimate, 4.99s); // the estimate is the device's raised sweeptime 4.159 s × 1.2 + 0.5 s = 5.49 s, ±0.5 s (§2b)
  EXPECT_LE(estimate, 5.99s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(session->progress().not_busy_count(), 1U) << "reading the scan's output clears busy once (§2b)";
}

// The runner session, driven past its setup: the session's own batch write, then the two full reads a runner makes
// (start, and watch beginning).
std::unique_ptr<Session> open_runner_to_scan(std::unique_ptr<Session> session) {
  auto const batch =
      session->device().write(bounded_batch(3e3, 2.0, 98e6, 98.1e6), session->progress()); // the session's own setup
  EXPECT_TRUE(batch.has_value()) << (batch.has_value() ? "" : batch.error().message);
  auto const first_read = session->device().read({}, session->progress()); // the runner reads all values at start and
  EXPECT_TRUE(first_read.has_value());
  auto const second_read = session->device().read({}, session->progress()); // again when watching begins (§8)
  EXPECT_TRUE(second_read.has_value());
  return session;
}

// The short window both sessions of ATinySaScanLongerThanTenSecondsReportsBusy and ATinySaScansOnceWhenArmed write.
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
  ASSERT_GT(busy_after_long, 0U) << "the long scan announced busy (§2b)";
  ASSERT_EQ(session->progress().not_busy_count(), 1U) << "reading the long scan's output clears busy (§2b)";

  auto const window = session->device().write(short_window(), session->progress());
  ASSERT_TRUE(window.has_value()) << window.error().message;
  session->progress().pause_after_frames(2);
  auto const short_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(short_scan.has_value()) << short_scan.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(std::get<Grid>(frames[1]->x.points).count, 200U);
  EXPECT_EQ(session->progress().busy_ends().size(), busy_after_long)
      << "new settings: estimate 462 ms × 1.2 + 0.5 s = 1.05 s, not the long scan's duration: no busy (§2b)";
  EXPECT_EQ(session->progress().not_busy_count(), 1U);
}

TEST(TinySa, ATinySaWriteDuringAScanWaitsForItsEndAndDropsThePendingFrame) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  // The acquire loop checks twice before a scan starts and once per read slice: checks 1..3 are scan 1, check 4
  // sends scan 2, and check 6 pauses mid-scan-2 - the scan stays pending (§2b).
  session->progress().pause_after_checks(6);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const not_busy_before = session->progress().not_busy_count();
  auto const report = session->device().write({{Id{"rbw"}, Value{1000.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(session->progress().not_busy_count(), not_busy_before + 1)
      << "the write clears busy when it has read the pending scan's output (§2b end, §4.5)";
  EXPECT_EQ(report->settings_sequence, 3U); // session batch moved 1 to 2, this write to 3; the frame drops (§6.1, §2b)
  auto const *rbw = result_for(*report, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_NE(rbw->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(rbw->value), 1e3);
  session->progress().pause_after_frames(2);
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[1]->settings_sequence, 3U); // the next frame is the new scan, not the dropped pending one (§2b)
  auto const *provenance = provenance_value(*frames[1], "rbw");
  ASSERT_TRUE(provenance != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance), 1e3);
}

TEST(TinySa, ATinySaReadDuringAScanKeepsItsFrameForTheNextAcquire) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(6); // pause mid-scan-2 - it stays pending (§2b)
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const values = session->device().read({Id{"mode"}}, session->progress()); // read finishes the pending scan
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<std::string>(values->at(0).second), "analyzer");
  session->progress().pause_after_checks(2); // acquire delivers the kept frame, then stops before a new scan
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message; // no scan is sent: the kept frame comes first (§2b)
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
  changes.emplace_back(Id{"continuous"}, Value{false}); // no command: continuous is the plugin's copy (§4)
  auto const written = session->device().write(changes, session->progress());
  ASSERT_TRUE(written.has_value()) << written.error().message;
  auto const stopped = session->device().acquire(session->progress());
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message; // stopped: acquire returns without a scan (§4.5)
  EXPECT_TRUE(session->progress().frames().empty());
  auto const armed = session->device().run("single_sweep", {}, session->progress());
  ASSERT_TRUE(armed.has_value()) << armed.error().message; // arming sends nothing (§4.4)
  auto const scanned = session->device().acquire(session->progress()); // no pause: it returns on its own (§4.5)
  ASSERT_TRUE(scanned.has_value()) << scanned.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
  // The recording ends after the one scan: a second `scanraw` line would fail on the replay.
  auto const again = session->device().acquire(session->progress());
  ASSERT_TRUE(again.has_value()) << "the arming was used up: " << again.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
}

// The fake stream of ATinySaDrainsPendingInputAtOpen (§5): the last session's pending scan output ending in its
// `ch> ` prompt, then an endless binary stream that stops at the first `\r`; after that the stream answers the open's
// commands in order.
class DrainStream final : public transport::Stream {
public:
  // What the last session left pending (§3), ending with its prompt: read as an answer it would desync the stream.
  DrainStream() : buffer("stale scan output\r\nch> ") {}
  transport::Result<void> write(std::string_view data) override {
    if (data == "\r") {
      streaming = false;
      buffer += "?\r\nch> "; // the shell answers the empty line; the binary stream has stopped (§2b)
    } else {
      buffer += answers[answer_index++];
    }
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto const pos = buffer.find(delimiter);
    if (pos != std::string::npos) {
      std::string out = buffer.substr(0, pos + delimiter.size());
      buffer.erase(0, pos + delimiter.size());
      return out;
    }
    if (streaming) {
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
  // the answers of the open sequence of §2b, in the order the driver sends them (P5z: the open sends reads only)
  std::vector<std::string> answers{"version\r\ntinySA4_v1.4-347\r\nch> ",
                                          "info\r\ntinySA ULTRA+ ZS407\r\nch> ",
                                          "sweep\r\n88000000 108000000 450\r\nch> ",
                                          "rbw\r\n100kHz\r\nch> ",
                                          "attenuate\r\n30\r\nch> ",
                                          "sweeptime\r\n192ms\r\nch> ",
                                          "trace\r\n1: dBm -20.000000000 10.000000000 \r\nch> ",
                                          "vbat\r\n4275 mV\r\nch> ",
                                          "status\r\nready\r\nch> "};
};

TEST(TinySa, ATinySaDrainsPendingInputAtOpen) {
  QuietHost host;
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<DrainStream>(), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  EXPECT_EQ((*device)->schema().device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347)");
}

} // namespace
