// The recorded table session holds the first two and the last point of each file.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "spy.hpp"

#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/librecal/librecal_device.hpp"
#include "rfbench/test_support/lossy_stream.hpp"
#include "rfbench/transport/serial_port.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::librecal;

class TestSink final : public Sink {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return stop; }
  void frame(Frame /*frame*/) override {}
  void changed(Values values, std::uint64_t /*settings_sequence*/) override { changes.push_back(std::move(values)); }
  void schema_changed() override {}
  StopReason stop = StopReason::none;
  std::vector<Values> changes;
};

class QuietHost final : public Host {
public:
  void log(Level /*level*/, std::string /*message*/) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

struct Session {
  QuietHost host;
  TestSink sink;
  std::shared_ptr<std::vector<std::string>> sent = std::make_shared<std::vector<std::string>>();
  std::unique_ptr<Device> device;
  std::string error;

  explicit Session(std::filesystem::path const &file) {
    auto stream = transport::replay(file);
    if(!stream.has_value()) {
      error = stream.error().message;
      return;
    }
    auto opened = open_librecal(std::make_unique<librecal_spy::SpyStream>(std::move(*stream), sent), host, sink);
    if(!opened.has_value()) {
      error = opened.error().message;
      return;
    }
    device = std::move(*opened);
  }

  Value read(Id const &id) {
    auto const values = device->read(std::vector<Id>{id}, sink);
    EXPECT_TRUE(values.has_value()) << values.error().message;
    return values.has_value() ? values->front().second : Value{};
  }
};

std::filesystem::path recorded(char const *name) { return std::filesystem::path{RFBENCH_UT_LIBRECAL_DATA} / (std::string{name} + ".jsonl"); }

using Exchange = std::pair<std::string, std::string>; // without the line ends

// The open of a module with all ports at none, then `more`. An empty command is a reply that arrives without one.
std::filesystem::path scripted(std::vector<Exchange> const &more, std::string const &firmware = "0.3.0",
                               std::string const &sets = "FACTORY,MINE") {
  std::vector<Exchange> exchanges{{"*IDN?", "LibreCAL,LibreCAL,TEST," + firmware},
                                  {":PORTS?", "4"},
                                  {":COEFF:LIST?", sets},
                                  {":PORT? 1", "NONE"},
                                  {":PORT? 2", "NONE"},
                                  {":PORT? 3", "NONE"},
                                  {":PORT? 4", "NONE"},
                                  {":TEMP?", "35.0"},
                                  {":TEMPerature:STABLE?", "TRUE"},
                                  {":HEATer:POWer?", "0.05"}};
  exchanges.insert(exchanges.end(), more.begin(), more.end());
  // In the build directory: tests of two trees at once do not share it.
  auto const file = std::filesystem::current_path() / (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} + ".jsonl");
  std::ofstream out{file};
  out << R"({"rfbench_serial_recording":1})" << '\n';
  for(auto const &[command, reply] : exchanges) {
    if(!command.empty()) {
      out << nlohmann::json{{"dir", "tx"}, {"data", command + "\r\n"}}.dump() << '\n';
    }
    out << nlohmann::json{{"dir", "rx"}, {"data", reply + "\r\n"}}.dump() << '\n';
  }
  return file;
}

Parameter const *find(Schema const &schema, Id const &id) {
  auto const found = std::ranges::find(schema.parameters, id, &Parameter::id);
  return found == schema.parameters.end() ? nullptr : &*found;
}

TEST(LibreCal, ALibreCalOpensWithQueriesOnlyAndDescribesItsPortsAndTables) {
  Session session{recorded("ALibreCalReadsAllValues")};
  ASSERT_NE(session.device, nullptr) << session.error;
  for(auto const &command : *session.sent) {
    EXPECT_TRUE(command.contains('?')) << command;
  }
  auto const schema = session.device->schema();
  EXPECT_EQ(schema.device_label, "LibreCAL 5mOUNssjiikA (firmware 0.3.0)");
  auto const *const port = find(schema, "port[2].standard");
  ASSERT_NE(port, nullptr);
  EXPECT_EQ(port->tag, "ecal.port_standard");
  EXPECT_EQ(port->choices.size(), 7U); // none, open, short, load and three throughs
  EXPECT_EQ(std::ranges::count(port->choices, std::string{"through2"}, &Choice::id), 0);
  EXPECT_EQ(std::ranges::count(schema.parameters, std::string{"ecal.coefficients"}, &Parameter::tag), 18);
  ASSERT_NE(find(schema, "coefficients.p34_through"), nullptr);
  EXPECT_EQ(find(schema, "coefficients.p34_through")->columns.size(), 9U);

  auto const values = session.device->read({}, session.sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(values->size(), schema.parameters.size());
  for(auto const &[id, value] : *values) {
    if(id == "temperature") {
      EXPECT_NEAR(std::get<double>(value), 35.0, 0.01);
    } else if(id == "temperature.stable") {
      EXPECT_TRUE(std::get<bool>(value));
    } else if(id == "coefficients.p1_open") {
      EXPECT_TRUE(std::holds_alternative<std::monostate>(value)); // not read yet
    }
  }
}

TEST(LibreCal, ALibreCalThroughReportsBothPorts) {
  Session session{recorded("ALibreCalThroughReportsBothPorts")};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const report = session.device->write({{"port[1].standard", Value{std::string{"through2"}}}}, session.sink);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.front().outcome, Outcome::applied);
  ASSERT_EQ(report->changed.size(), 3U);
  EXPECT_EQ(report->changed[0].first, "port[1].standard");
  EXPECT_EQ(std::get<std::string>(report->changed[1].second), "through1");
  EXPECT_EQ(report->changed[2].first, "ports.standard");
}

TEST(LibreCal, ALibreCalReadsACoefficientTableInHertzAndKeepsIt) {
  Session session{recorded("ALibreCalReadsAReflectionAndAThroughTable")};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const values = session.device->read(std::vector<Id>{"coefficients.p1_open", "coefficients.p12_through"}, session.sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  auto const open = std::get<Table>(values->at(0).second);
  ASSERT_EQ(open.rows.size(), 3U);
  EXPECT_EQ(std::get<double>(open.rows[0][0]), 9000.0);
  EXPECT_EQ(std::get<double>(open.rows[0][1]), 1.001068);
  EXPECT_EQ(std::get<double>(open.rows[2][0]), 8.5e9);
  EXPECT_EQ(std::get<Table>(values->at(1).second).rows[0].size(), 9U);
}

TEST(LibreCal, ALibreCalMissingCoefficientFileReadsNoValue) {
  Session session{scripted({{":COEFF:NUM? FACTORY P2_LOAD", "0"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  EXPECT_TRUE(std::holds_alternative<std::monostate>(session.read("coefficients.p2_load")));
}

TEST(LibreCal, ALibreCalWritingTheSetForgetsTheTablesOfTheOther) {
  Session session{scripted({{":COEFF:NUM? FACTORY P1_OPEN", "1"},
                            {":COEFF:GET? FACTORY P1_OPEN", "START"},
                            {"", "# GHz S RI R 50.0"},
                            {"", "1 0.5 0"},
                            {"", "END"},
                            {":PORT? 1", "NONE"},
                            {":PORT? 2", "NONE"},
                            {":PORT? 3", "NONE"},
                            {":PORT? 4", "NONE"},
                            {":TEMP?", "35.0"},
                            {":TEMPerature:STABLE?", "TRUE"},
                            {":HEATer:POWer?", "0.05"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  ASSERT_TRUE(std::holds_alternative<Table>(session.read("coefficients.p1_open")));
  auto const report = session.device->write({{"coefficients.set", Value{std::string{"MINE"}}}}, session.sink);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.front().outcome, Outcome::applied);
  ASSERT_EQ(report->changed.size(), 2U);
  EXPECT_EQ(report->changed[0].first, "coefficients.p1_open");
  auto const all = session.device->read({}, session.sink);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  auto const table = std::ranges::find(*all, Id{"coefficients.p1_open"}, &std::pair<Id, Value>::first);
  ASSERT_NE(table, all->end());
  EXPECT_TRUE(std::holds_alternative<std::monostate>(table->second));
}

TEST(LibreCal, ALibreCalRefusedSwitchIsRejectedAndTheStateReadBack) {
  Session session{scripted({{":PORT 1 SHORT", "ERROR"}, {":PORT? 1", "NONE"}, {":PORT? 2", "NONE"}, {":PORT? 3", "NONE"}, {":PORT? 4", "NONE"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const report = session.device->write({{"port[1].standard", Value{std::string{"short"}}}}, session.sink);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.front().outcome, Outcome::rejected);
  EXPECT_EQ(std::get<std::string>(report->results.front().value), "none");
}

TEST(LibreCal, ALibreCalSwitchUndoneByALaterEntryIsCoerced) {
  Session session{scripted(
      {{":PORT 1 THROUGH 2", ""}, {":PORT 2 OPEN", ""}, {":PORT? 1", "NONE"}, {":PORT? 2", "OPEN"}, {":PORT? 3", "NONE"}, {":PORT? 4", "NONE"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const report =
      session.device->write({{"port[1].standard", Value{std::string{"through2"}}}, {"port[2].standard", Value{std::string{"open"}}}}, session.sink);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(report->results[1].outcome, Outcome::applied);
}

TEST(LibreCal, ALibreCalPortWrittenTwiceAnswersEachEntry) {
  Session session{scripted(
      {{":PORT 1 OPEN", ""}, {":PORT 1 SHORT", ""}, {":PORT? 1", "SHORT"}, {":PORT? 2", "NONE"}, {":PORT? 3", "NONE"}, {":PORT? 4", "NONE"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const report =
      session.device->write({{"port[1].standard", Value{std::string{"open"}}}, {"port[1].standard", Value{std::string{"short"}}}}, session.sink);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(report->results[1].outcome, Outcome::applied);
}

TEST(LibreCal, AllPortsSwitchTogether) {
  Session session{scripted({{":PORT 1 LOAD", ""},
                            {":PORT 2 LOAD", ""},
                            {":PORT 3 LOAD", ""},
                            {":PORT 4 LOAD", ""},
                            {":PORT? 1", "LOAD"},
                            {":PORT? 2", "LOAD"},
                            {":PORT? 3", "LOAD"},
                            {":PORT? 4", "LOAD"},
                            {":PORT 2 OPEN", ""},
                            {":PORT? 1", "LOAD"},
                            {":PORT? 2", "OPEN"},
                            {":PORT? 3", "LOAD"},
                            {":PORT? 4", "LOAD"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  EXPECT_EQ(session.device->schema().parameters.front().id, "ports.standard");
  auto const all = session.device->write({{"ports.standard", Value{std::string{"load"}}}}, session.sink);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(all->results.front().outcome, Outcome::applied);
  EXPECT_EQ(std::get<std::string>(all->results.front().value), "load");
  EXPECT_EQ(all->changed.size(), 5U);
  auto const one = session.device->write({{"port[2].standard", Value{std::string{"open"}}}}, session.sink);
  ASSERT_TRUE(one.has_value()) << one.error().message;
  ASSERT_EQ(one->changed.size(), 2U);
  EXPECT_EQ(one->changed[1].first, "ports.standard");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(one->changed[1].second));
}

TEST(LibreCal, ALibreCalWriteItCannotDoSendsNothing) {
  Session session{scripted({})};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const before = session.sent->size();
  auto const report = session.device->write({{"port[1].standard", Value{std::string{"through1"}}},
                                             {"temperature", Value{40.0}},
                                             {"coefficients.set", Value{std::string{"NOSUCH"}}},
                                             {"no.such", Value{true}}},
                                            session.sink);
  ASSERT_TRUE(report.has_value());
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
  }
  EXPECT_EQ(session.sent->size(), before);
}

TEST(LibreCal, ALibreCalAcquireReportsAStandardSwitchedAtTheFrontPanel) {
  Session session{scripted({{":PORT? 1", "NONE"},
                            {":PORT? 2", "THROUGH 4"},
                            {":PORT? 3", "NONE"},
                            {":PORT? 4", "THROUGH 2"},
                            {":TEMP?", "35.0"},
                            {":TEMPerature:STABLE?", "FALSE"},
                            {":HEATer:POWer?", "0.05"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_EQ(session.sink.changes.size(), 1U);
  ASSERT_EQ(session.sink.changes[0].size(), 4U);
  EXPECT_EQ(session.sink.changes[0][0].first, "port[2].standard");
  EXPECT_EQ(std::get<std::string>(session.sink.changes[0][0].second), "through4");
  EXPECT_EQ(session.sink.changes[0][2].first, "temperature.stable");
  EXPECT_EQ(session.sink.changes[0][3].first, "ports.standard");
}

TEST(LibreCal, ALibreCalPollThatFailsMidwayStillTellsWhatItTook) {
  Session session{scripted({{":PORT? 1", "OPEN"}, {":PORT? 2", "NONE"}, {":PORT? 3", "NONE"}, {":PORT? 4", "NONE"}, {":TEMP?", "cold"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  EXPECT_FALSE(session.device->acquire(session.sink).has_value());
  ASSERT_EQ(session.sink.changes.size(), 1U);
  EXPECT_EQ(session.sink.changes[0].front().first, "port[1].standard");
}

TEST(LibreCal, ALibreCalAcquireAskedToStopSendsNothing) {
  Session session{scripted({})};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const before = session.sent->size();
  session.sink.stop = StopReason::pause;
  EXPECT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sent->size(), before);
}

TEST(LibreCal, ALibreCalDropsTheReplyOfACallThatWasEnded) {
  Session session{scripted({{":TEMP?", "11.0"}, {":TEMP?", "22.0"}})};
  ASSERT_NE(session.device, nullptr) << session.error;
  session.sink.stop = StopReason::close;
  auto const ended = session.device->read(std::vector<Id>{"temperature"}, session.sink);
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::cancelled);
  session.sink.stop = StopReason::none;
  EXPECT_EQ(std::get<double>(session.read("temperature")), 22.0);
}

TEST(LibreCal, ALibreCalWithFirmwareBeforeTheWholeFileReadIsRefused) {
  Session const session{scripted({}, "0.2.0")};
  EXPECT_EQ(session.device, nullptr);
  EXPECT_TRUE(session.error.contains("0.2.0")) << session.error;
}

TEST(LibreCal, ALibreCalReleaseCandidateCountsAsItsVersion) {
  Session const session{scripted({}, "0.2.1-rc1")};
  EXPECT_NE(session.device, nullptr) << session.error;
}

TEST(LibreCal, ALibreCalMalformedOrMissingCoefficientReplyIsAnErrorAndNoValue) {
  std::string const num = ":COEFF:NUM? FACTORY P1_OPEN";
  std::string const get = ":COEFF:GET? FACTORY P1_OPEN";
  std::vector<std::pair<std::vector<Exchange>, std::string>> const cases{
      {{{num, "many"}}, "point count"},
      {{{num, "2"}, {get, "ERROR"}}, "does not begin with START"},
      {{{num, "2"}, {get, "START"}, {"", "ERROR"}}, "cannot be read"},
      {{{num, "2"}, {get, "START"}}, "no reply within 2000 ms"}, // the END never comes
      {{{num, "2"}, {get, "START"}, {"", "END"}}, ""},           // a file without its points
  };
  for(auto const &[exchanges, message] : cases) {
    Session session{scripted(exchanges)};
    ASSERT_NE(session.device, nullptr) << session.error;
    auto const values = session.device->read(std::vector<Id>{"coefficients.p1_open"}, session.sink);
    ASSERT_FALSE(values.has_value()) << message;
    EXPECT_TRUE(values.error().message.contains(message)) << values.error().message;
  }
}

// A user's file on the module's drive: END follows its last byte, whatever its line ends are.
TEST(LibreCal, ACoefficientFileWithOtherLineEndsIsRead) {
  for(char const *file : {"! END\r\n# GHz S RI R 50.0\r\n1 0 1\r\n2 0.1 0.2END", "! made\n# GHz S RI R 50.0\n1 0 1\n2 0.1 0.2\nEND",
                          "! made\n# GHz S RI R 50.0\n1 0 1\n2 0.1 0.2END"}) {
    Session session{scripted({{":COEFF:NUM? FACTORY P1_OPEN", "2"}, {":COEFF:GET? FACTORY P1_OPEN", "START"}, {"", file}})};
    ASSERT_NE(session.device, nullptr) << session.error;
    auto const value = session.read("coefficients.p1_open");
    ASSERT_TRUE(std::holds_alternative<Table>(value)) << file;
    EXPECT_EQ(std::get<Table>(value).rows.size(), 2U) << file;
  }
}

// The firmware builds "0:/<name>" in 50 bytes.
TEST(LibreCal, ASetNameNoCommandCanCarryIsNotOffered) {
  std::string const longest(46, 'a');
  auto const list = "FACTORY," + longest + "," + std::string(47, 'b') + ",na\xc3\xafve";
  Session session{scripted({}, "0.3.0", list)};
  ASSERT_NE(session.device, nullptr) << session.error;
  auto const schema = session.device->schema();
  auto const *const sets = find(schema, "coefficients.set");
  ASSERT_NE(sets, nullptr);
  ASSERT_EQ(sets->choices.size(), 2U);
  EXPECT_EQ(sets->choices.back().id, longest);
}

TEST(LibreCal, TheCoefficientParserTakesTheFileTheModuleWrites) {
  auto const table = parse_coefficients("! made\r\n# GHz S RI R 50.0\r\n0.000009 1.0 -0.5\r\n1.5 0 1\r\n", 1, 2);
  ASSERT_TRUE(table.has_value()) << table.error().message;
  EXPECT_EQ(std::get<double>(table->rows[1][0]), 1.5e9);
  EXPECT_EQ(std::get<double>(table->rows[0][2]), -0.5);
}

TEST(LibreCal, TheCoefficientParserRefusesWhatIsNotThatFile) {
  std::string const head = "# GHz S RI R 50.0\n";
  for(auto const &[file, points] : std::initializer_list<std::pair<std::string, std::size_t>>{
          {"1 0 0\n", 1},                    // no option line
          {"# MHz S RI R 50.0\n1 0 0\n", 1}, // another unit
          {head + "1 0\n", 1},               // a short line
          {head + "1 0 0 0\n", 1},           // a long line
          {head + "1 0 x\n", 1},             // no number
          {head + "1 0 nan\n", 1},           // not finite
          {head + "2 0 0\n1 0 0\n", 2},      // falling frequency
          {head + "1 0 0\n1 0 0\n", 2},      // repeated frequency
          {head + "-1 0 0\n", 1},            // negative frequency
          {head + "1 0 0\n", 2},             // fewer points than announced
          {head, 0},                         // nothing
      }) {
    EXPECT_FALSE(parse_coefficients(file, 1, points).has_value()) << file;
  }
}

TEST(LibreCal, ALibreCalIsFoundByItsUsbIdentity) {
  DiscoveryContext context;
  context.serial_ports = {
      {.path = "/nowhere/ttyACM0", .usb = {.vendor_id = 0x1209, .product_id = 0x4122, .serial = "AAA", .product = "LibreCAL", .manufacturer = ""}},
      {.path = "/nowhere/ttyACM1", .usb = {.vendor_id = 0x0483, .product_id = 0x4122, .serial = "BBB", .product = "LibreCAL", .manufacturer = ""}},
      {.path = "/nowhere/ttyACM2", .usb = {.vendor_id = 0x1209, .product_id = 0x4121, .serial = "VNA", .product = "LibreCAL", .manufacturer = ""}},
      {.path = "/nowhere/ttyACM3", .usb = {.vendor_id = 0x1209, .product_id = 0x4122, .serial = "CCC", .product = "Other", .manufacturer = ""}}};
  context.open = {"librecal:BBB"};
  LibreCalDriver driver;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].address, "librecal:AAA");
  EXPECT_FALSE(found[0].in_use);
  EXPECT_TRUE(found[1].in_use);
}

#ifndef _WIN32 // needs a pseudo-terminal
TEST(LibreCal, ALibreCalAnotherProgramHoldsIsListedAsInUse) {
  int const master = ::posix_openpt(O_RDWR | O_NOCTTY);
  ASSERT_GE(master, 0);
  ASSERT_EQ(::grantpt(master), 0);
  ASSERT_EQ(::unlockpt(master), 0);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): this test owns the terminal and no other thread calls ptsname
  std::string const slave = ::ptsname(master);
  DiscoveryContext context;
  context.serial_ports = {
      {.path = slave, .usb = {.vendor_id = 0x1209, .product_id = 0x4122, .serial = "AAA", .product = "LibreCAL", .manufacturer = ""}}};
  LibreCalDriver driver;
  {
    auto const holder = transport::SerialPort::open(slave);
    ASSERT_TRUE(holder.has_value());
    EXPECT_TRUE(driver.discover(context).at(0).in_use);
    EXPECT_EQ(::fcntl(master, F_SETFL, O_NONBLOCK), 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): fcntl is variadic
    char byte = 0;
    EXPECT_LT(::read(master, &byte, 1), 0) << "nothing is sent to a held module";
  }
  EXPECT_FALSE(driver.discover(context).at(0).in_use);
  EXPECT_TRUE(transport::SerialPort::open(slave).has_value()) << "discovery lets the port go";
  ::close(master);
}
#endif

TEST(LibreCal, TheLibreCalModuleLoads) {
  auto module = PluginLibrary::load(RFBENCH_UT_MODULE_LIBRECAL);
  ASSERT_TRUE(module.has_value()) << module.error().message;
  EXPECT_EQ((*module)->driver().name(), "librecal");
  EXPECT_TRUE((*module)->driver().discover(DiscoveryContext{}).empty());
}

TEST(LibreCal, ALostConnectionIsReportedWhereverItHappens) {
  rfbench::test_support::lose_the_connection_everywhere(
      recorded("ALibreCalReadsAllValues"),
      [](auto stream, auto &host, auto &progress) { return rfbench::plugins::librecal::open_librecal(std::move(stream), host, progress); },
      [](auto &device, auto &sink) -> rfbench::device::Result<void> {
        auto const values = device.read({}, sink);
        return values.has_value() ? rfbench::device::Result<void>{} : std::unexpected(values.error());
      });
}

} // namespace
