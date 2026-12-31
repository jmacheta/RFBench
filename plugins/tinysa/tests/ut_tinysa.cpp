#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake.hpp"
#include "tinysa_fixture.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/lossy_stream.hpp"
#include "rfbench/test_support/quiet_host.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace tinysa_test;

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
  auto const word = [&](std::size_t offset) { return (std::to_integer<int>(png[offset]) * 256) + std::to_integer<int>(png[offset + 1]); };
  EXPECT_EQ(word(18), 320); // the PNG's IHDR
  EXPECT_EQ(word(22), 240);
}

} // namespace
