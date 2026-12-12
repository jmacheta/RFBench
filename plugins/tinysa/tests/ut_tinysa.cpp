// The tinysa plugin replayed against recorded sessions (doc/plugins/tinysa.md §5): the recordings are hardware sessions;
// the only edits are added {"dir":"quiet"} lines, each making one 50 ms read time out. No hardware is touched here.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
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

#include "tinysa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;
using steady_time = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

// The scripted Progress and Sink of the replay: it records busy states and frames; pause_after_checks makes the n-th
// stop check return pause, and pause_after_frames stops acquire once n frames have arrived.
class TestProgress final : public Sink {
public:
  void report(double, std::string_view) override {}
  void busy_until(steady_time expected_end, std::string_view) override {
    std::lock_guard lock{mutex_};
    busy_ends_.push_back(expected_end);
  }
  void not_busy() override {
    std::lock_guard lock{mutex_};
    ++not_busy_count_;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if (close_.load()) {
      return StopReason::close;
    }
    if (pause_after_frames_ != 0) {
      std::lock_guard lock{mutex_};
      if (frames_.size() >= pause_after_frames_) {
        return StopReason::pause;
      }
    }
    if (pause_after_checks_ >= 0 && ++stop_checks_ >= pause_after_checks_) {
      return StopReason::pause;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::lock_guard lock{mutex_};
    frames_.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, std::uint64_t) override {
    std::lock_guard lock{mutex_};
    changed_.push_back(std::move(values));
  }
  void schema_changed() override {}

  void pause_after_checks(int count) {
    stop_checks_.store(0);
    pause_after_checks_ = count;
  }
  void pause_after_frames(std::size_t count) { pause_after_frames_ = count; }
  void stop_pausing() {
    pause_after_checks_ = -1;
    pause_after_frames_ = 0;
  }
  void request_close() { close_.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::lock_guard lock{mutex_};
    return std::vector<std::shared_ptr<Frame const>>{frames_.begin(), frames_.end()};
  }
  [[nodiscard]] std::vector<steady_time> busy_ends() const {
    std::lock_guard lock{mutex_};
    return busy_ends_;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::lock_guard lock{mutex_};
    return not_busy_count_;
  }

private:
  mutable std::mutex mutex_;
  std::atomic<bool> close_{false};
  mutable std::atomic<int> stop_checks_{0};
  std::atomic<int> pause_after_checks_{-1};
  std::atomic<std::size_t> pause_after_frames_{0};
  std::vector<std::shared_ptr<Frame>> frames_;
  std::vector<steady_time> busy_ends_;
  std::size_t not_busy_count_ = 0;
  std::vector<Values> changed_;
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// A host that keeps every line it is given and tells a plugin which level it keeps.
class LoggingHost final : public Host {
public:
  explicit LoggingHost(Level kept) : kept_{kept} {}

  void log(Level, std::string message) override {
    std::lock_guard lock{mutex_};
    lines_.push_back(std::move(message));
  }
  [[nodiscard]] Level log_level() const override { return kept_; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }

  [[nodiscard]] std::vector<std::string> lines() const {
    std::lock_guard lock{mutex_};
    return lines_;
  }

private:
  Level kept_;
  mutable std::mutex mutex_;
  std::vector<std::string> lines_;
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
  if (!stream) {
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
    if (!stream) {
      message_ = stream.error().message;
      return;
    }
    auto device = open_tinysa(std::move(*stream), host_, progress_);
    if (!device) {
      message_ = device.error().message;
      return;
    }
    device_ = std::move(*device);
  }

  [[nodiscard]] bool ok() const { return device_ != nullptr; }
  [[nodiscard]] std::string const &message() const { return message_; }
  Device &device() { return *device_; }
  TestProgress &progress() { return progress_; }

private:
  QuietHost host_;
  TestProgress progress_;
  std::unique_ptr<Device> device_;
  std::string message_;
};

// Opens a replayed recording; a failed open fails the test.
std::unique_ptr<Session> open_session(char const *name) {
  auto session = std::make_unique<Session>(name);
  EXPECT_TRUE(session->ok()) << name << ": open failed: " << session->message();
  return session;
}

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
  const auto data_key = line.find("\"data\":\"");
  if (data_key == std::string_view::npos) {
    return {};
  }
  std::string out;
  for (std::size_t i = data_key + 8; i < line.size();) {
    const char c = line[i];
    if (c == '"') {
      break;
    }
    if (c == '\\' && i + 1 < line.size()) {
      const char next = line[i + 1];
      out += next == 'r' ? '\r' : next == 'n' ? '\n' : next == 't' ? '\t' : next;
      i += 2;
    } else {
      out += c;
      ++i;
    }
  }
  return out;
}

std::vector<std::string> split_tokens(std::string_view command) {
  std::vector<std::string> tokens;
  std::istringstream in{std::string{command}};
  for (std::string token; in >> token;) {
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
  if (std::find(whole.begin(), whole.end(), tokens[0]) != whole.end()) {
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
  if (report) {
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
  ASSERT_EQ(found.size(), 1u) << "only the tinySA4 port matches; the NanoVNA shares the USB ID (§1)";
  EXPECT_EQ(found[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(found[0].label, "tinySA4");
  EXPECT_TRUE(found[0].serial.empty()); // the CDC serial is 400 on every unit (§1)
  EXPECT_FALSE(found[0].in_use);
}

// §1: newer firmware enumerates under the tinysa.org ID with a unit serial, which discovery reports.
TEST(TinySa, ATinySaWithTheTinysaOrgUsbIdIsDiscoveredWithItsSerial) {
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs-tinysa-org");
  ASSERT_EQ(context.serial_ports.size(), 1u);
  TinySaDriver driver;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].address, "tinysa:/dev/ttyACM0");
  EXPECT_EQ(found[0].label, "tinySA4");
  EXPECT_EQ(found[0].serial, "2052305B2039");
}

// §1: a configured tinysa: address is listed under that exact address when its resolved path is a matching port;
// other ports and other plugins' addresses are not listed, and two configured addresses for one port list the first only.
TEST(TinySa, ATinySaListsAConfiguredAddressByItsSysfsIdentity) {
  DiscoveryContext context;
  context.serial_ports = transport::list_usb_serial_ports(std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / "sysfs");
  ASSERT_EQ(context.serial_ports.size(), 3u);
  TinySaDriver driver;

  context.configured = {"tinysa:/dev/ttyACM0", "tinysa:/dev/ttyACM1", "sim:analyzer"}; // ttyACM1 is the NanoVNA
  auto const plain = driver.discover(context);
  ASSERT_EQ(plain.size(), 1u);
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
  ASSERT_EQ(linked.size(), 1u) << "the port is listed under the configured address, not again under its own path (§1)";
  EXPECT_EQ(linked[0].address, "tinysa:" + link.string());

  context.configured = {"tinysa:" + link.string(), "tinysa:/dev/ttyACM0"};
  auto const both = driver.discover(context);
  ASSERT_EQ(both.size(), 1u) << "two configured addresses for one port list only the first (§1)";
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
      if (line.find("\"dir\":\"tx\"") == std::string::npos) {
        continue;
      }
      ++lines;
      auto const command = line_data(line);
      EXPECT_FALSE(is_never_send(command)) << entry.path().filename() << ": never-send command '" << command << "'";
    }
  }
  EXPECT_GT(lines, 0u) << "the recordings hold no tx lines";
}

TEST(TinySaTrace, ATraceHostSeesEveryExchange) {
  auto const lines = open_logging("ATinySaOpens", Level::trace);
  EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [](std::string const &line) { return line.starts_with("> "); }));
  EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [](std::string const &line) { return line.starts_with("< "); }));
}

TEST(TinySaTrace, AHostBelowTraceSeesNoExchange) {
  auto const lines = open_logging("ATinySaOpens", Level::debug);
  EXPECT_FALSE(std::any_of(lines.begin(), lines.end(), &is_traffic)) << "the plugin built a trace line it need not";
}

TEST(TinySa, ATinySaOpensIntoTheAnalyzer) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const schema = session->device().schema();
  EXPECT_EQ(schema.device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347-gb87432b)"); // §2b: the firmware answers its build's git hash
  for (auto const *id : {"mode", "sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "rbw",
                         "rbw.auto", "attenuation", "attenuation.auto", "sweep_time", "preamp", "spur_removal",
                         "ref_level", "display.range", "enbw_ratio", "battery", "status", "continuous"}) {
    EXPECT_TRUE(std::any_of(schema.parameters.begin(), schema.parameters.end(),
                            [&](Parameter const &p) { return p.id == id; }))
        << "no parameter " << id;
  }
  ASSERT_EQ(schema.streams.size(), 1u);
  EXPECT_EQ(schema.streams[0].id, "spectrum");
  ASSERT_EQ(schema.streams[0].channels.size(), 1u);
  EXPECT_EQ(schema.streams[0].channels[0], "trace[1]");
  ASSERT_EQ(schema.actions.size(), 1u);
  EXPECT_EQ(schema.actions[0].id, "single_sweep");

  auto const values = session->device().read({}, session->progress()); // read({}) answers every readable value (§4.2)
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto find = [&](char const *id) -> Value const * { return find_value(*values, id); };
  ASSERT_TRUE(find("mode") != nullptr);
  EXPECT_EQ(std::get<std::string>(*find("mode")), "analyzer"); // §2a: the analyzer only in P3
  EXPECT_GT(std::get<double>(*find("battery")), 2.5);
  EXPECT_LT(std::get<double>(*find("battery")), 5.5);
  EXPECT_GT(std::get<double>(*find("rbw")), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find("enbw_ratio")), 1.065);
  EXPECT_EQ(std::get<std::string>(*find("status")), "Resumed");
  EXPECT_TRUE(std::get<bool>(*find("continuous")));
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
  ASSERT_EQ(above->results.size(), 1u);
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
  ASSERT_EQ(report->results.size(), 1u);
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
  EXPECT_EQ(matrix.report->settings_sequence, 2u); // the matrix moved shaping values: the counter moved once (§6.1)
  Session &session = *matrix.session;
  session.progress().pause_after_frames(1);
  auto const acquired = session.device().acquire(session.progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress().frames();
  ASSERT_EQ(frames.size(), 1u);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 2u); // the sequence current when the sweep started (§6.1)
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_DOUBLE_EQ(grid->stop, 108e6);
  ASSERT_EQ(frame.channels.size(), 1u);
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
  ASSERT_EQ(frames.size(), 1u);
  auto const *grid = std::get_if<Grid>(&frames[0]->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_GT(session->progress().not_busy_count(), 0u) << "reading the scan's output clears busy (§2b)";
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
  ASSERT_GE(busy_ends.size(), 2u) << "the 120 quiet slices run the scan past its announced end (§2b)";
  EXPECT_GT(busy_ends[1], busy_ends[0]) << "past the announced end the plugin announces 50 % more (§2b)";
  auto const estimate = busy_ends[0] - before;
  EXPECT_GE(estimate, 4.99s); // the estimate is the device's raised sweeptime 4.159 s × 1.2 + 0.5 s = 5.49 s, ±0.5 s (§2b)
  EXPECT_LE(estimate, 5.99s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(session->progress().not_busy_count(), 1u) << "reading the scan's output clears busy once (§2b)";
}

// The runner session, driven past its setup: the session's own batch write, then the two full reads a runner makes
// (start, and watch beginning).
std::unique_ptr<Session> open_runner_to_scan(std::unique_ptr<Session> session) {
  auto const batch =
      session->device().write(bounded_batch(3e3, 2.0, 98e6, 98.1e6), session->progress()); // the session's own setup
  EXPECT_TRUE(batch.has_value()) << (batch ? "" : batch.error().message);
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
  ASSERT_EQ(session->progress().frames().size(), 1u);
  auto const busy_after_long = session->progress().busy_ends().size();
  ASSERT_GT(busy_after_long, 0u) << "the long scan announced busy (§2b)";
  ASSERT_EQ(session->progress().not_busy_count(), 1u) << "reading the long scan's output clears busy (§2b)";

  auto const window = session->device().write(short_window(), session->progress());
  ASSERT_TRUE(window.has_value()) << window.error().message;
  session->progress().pause_after_frames(2);
  auto const short_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(short_scan.has_value()) << short_scan.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(std::get<Grid>(frames[1]->x.points).count, 200u);
  EXPECT_EQ(session->progress().busy_ends().size(), busy_after_long)
      << "new settings: estimate 462 ms × 1.2 + 0.5 s = 1.05 s, not the long scan's duration: no busy (§2b)";
  EXPECT_EQ(session->progress().not_busy_count(), 1u);
}

TEST(TinySa, ATinySaWriteDuringAScanWaitsForItsEndAndDropsThePendingFrame) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  // The acquire loop checks twice before a scan starts and once per read slice: checks 1..3 are scan 1, check 4
  // sends scan 2, and check 6 pauses mid-scan-2 - the scan stays pending (§2b).
  session->progress().pause_after_checks(6);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1u);
  session->progress().stop_pausing();
  auto const not_busy_before = session->progress().not_busy_count();
  auto const report = session->device().write({{Id{"rbw"}, Value{1000.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(session->progress().not_busy_count(), not_busy_before + 1)
      << "the write clears busy when it has read the pending scan's output (§2b end, §4.5)";
  EXPECT_EQ(report->settings_sequence, 3u); // session batch moved 1 to 2, this write to 3; the frame drops (§6.1, §2b)
  auto const *rbw = result_for(*report, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_NE(rbw->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(rbw->value), 1e3);
  session->progress().pause_after_frames(2);
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[1]->settings_sequence, 3u); // the next frame is the new scan, not the dropped pending one (§2b)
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
  ASSERT_EQ(session->progress().frames().size(), 1u);
  session->progress().stop_pausing();
  auto const values = session->device().read({Id{"mode"}}, session->progress()); // read finishes the pending scan
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<std::string>(values->at(0).second), "analyzer");
  session->progress().pause_after_checks(2); // acquire delivers the kept frame, then stops before a new scan
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message; // no scan is sent: the kept frame comes first (§2b)
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[1]->settings_sequence, 2u); // the finished pending scan keeps the sequence it was sent under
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
  EXPECT_EQ(session->progress().frames().size(), 1u);
  // The recording ends after the one scan: a second `scanraw` line would fail on the replay.
  auto const again = session->device().acquire(session->progress());
  ASSERT_TRUE(again.has_value()) << "the arming was used up: " << again.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1u);
}

// The fake stream of ATinySaDrainsPendingInputAtOpen (§5): the last session's pending scan output ending in its
// `ch> ` prompt, then an endless binary stream that stops at the first `\r`; after that the stream answers the open's
// commands in order.
class DrainStream final : public transport::Stream {
public:
  DrainStream() {
    buffer_ = "stale scan output\r\n"; // what the last session left pending (§3)
    buffer_ += "ch> "; // the pending output ends with its prompt: read as an answer it would desync the stream
  }
  transport::Result<void> write(std::string_view data) override {
    if (data == "\r") {
      streaming_ = false;
      buffer_ += "?\r\nch> "; // the shell answers the empty line; the binary stream has stopped (§2b)
    } else {
      buffer_ += answers_[answer_++];
    }
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto const pos = buffer_.find(delimiter);
    if (pos != std::string::npos) {
      std::string out = buffer_.substr(0, pos + delimiter.size());
      buffer_.erase(0, pos + delimiter.size());
      return out;
    }
    if (streaming_) {
      buffer_.append(64, '\x7f'); // the running binary stream: input arrives, never a prompt
    }
    std::this_thread::sleep_for(timeout);
    return std::unexpected(transport::Error{transport::Status::timeout, "the fake stream holds no prompt"});
  }
  void discard_input() override {}

private:
  bool streaming_ = true;
  std::string buffer_;
  std::size_t answer_ = 0;
  std::vector<std::string> const answers_{"version\r\ntinySA4_v1.4-347\r\nch> ",
                                          "info\r\ntinySA ULTRA+ ZS407\r\nch> ",
                                          "output off\r\nch> ",
                                          "mode low input\r\nch> ",
                                          "rbw auto\r\nch> ",
                                          "attenuate auto\r\nch> ",
                                          "lna off\r\nch> ",
                                          "spur auto\r\nch> ",
                                          "resume\r\nch> ",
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
  ASSERT_TRUE(device.has_value()) << (device ? "" : device.error().message);
  EXPECT_EQ((*device)->schema().device_label, "tinySA ULTRA+ ZS407 (tinySA4_v1.4-347)");
}

} // namespace
