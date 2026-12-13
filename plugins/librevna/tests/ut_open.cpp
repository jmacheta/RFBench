// The open sequence, its classification and close of the librevna plugin (doc/plugins/librevna.md §2b, §2e, §5). The replies of the fake GUI
// are scripted from the document, not recorded.

#include <algorithm>
#include <ranges>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;

Commands joined(std::initializer_list<Commands> parts) {
  Commands all;
  for (Commands const &part : parts) {
    all.insert(all.end(), part.begin(), part.end());
  }
  return all;
}

long queries_in(Commands const &commands) { return std::ranges::count_if(commands, [](std::string const &command) { return command.contains('?'); }); }

Commands const limit_queries{ // NOLINT(cert-err58-cpp): a test constant; a throw at static initialization only aborts the test binary
   "DEV:INF:FWREV?",      "DEV:INF:HWREV?",       "DEV:INF:LIM:MINF?",   "DEV:INF:LIM:MAXF?",   "DEV:INF:LIM:MINPOW?", "DEV:INF:LIM:MAXPOW?",
                             "DEV:INF:LIM:MINRBW?", "DEV:INF:LIM:MAXRBW?", "DEV:INF:LIM:MINIFBW?", "DEV:INF:LIM:MAXIFBW?", "DEV:INF:LIM:MAXP?"};
Commands const vna_settings{ // NOLINT(cert-err58-cpp): a test constant; a throw at static initialization only aborts the test binary
   "VNA:FREQ:START?", "VNA:FREQ:STOP?", "VNA:ACQ:POINTS?", "VNA:ACQ:IFBW?", "VNA:ACQ:AVG?", "VNA:STIM:LVL?", "VNA:CAL:ACTIVE?"};
Commands const sa_settings{ // NOLINT(cert-err58-cpp): a test constant; a throw at static initialization only aborts the test binary
   "SA:FREQ:START?", "SA:FREQ:STOP?", "SA:ACQ:RBW?",     "SA:ACQ:WIND?",   "SA:ACQ:DET?",      "SA:ACQ:AVG?",
                           "SA:TRAC:TYPE? PORT1", "SA:TRACK:EN?",   "SA:TRACK:LVL?", "SA:TRACK:OFF?", "SA:TRACK:PORT?"};
Commands const vna_traces{ // NOLINT(cert-err58-cpp): a test constant; a throw at static initialization only aborts the test binary
   "VNA:TRAC:LIST?", "VNA:TRAC:PARAM? S11", "VNA:TRAC:PARAM? S12", "VNA:TRAC:PARAM? S21", "VNA:TRAC:PARAM? S22"};

// Open reads; the only writes are the clearing of the status register and the connect of the LibreVNA to the GUI.
void expect_only_reads(Commands const &commands) {
  for (std::string const &command : commands) {
    EXPECT_TRUE(command.contains('?') || command == "*CLS" || command.starts_with("DEV:CONN ")) << command;
  }
}

TEST(LibreVna, ALibreVnaOpensIntoTheNetworkAnalyzerWithTheCommandsOfTheOpenClassification) {
  Session session;
  ASSERT_TRUE(session.open_private());
  Commands const expected = joined({{"*IDN?", "*CLS", "VNA:ACQ:SINGLE?", "SA:ACQ:SINGLE?", "DEV:CONN?", "DEV:LIST?", "DEV:CONN 209D30805532", "DEV:CONN?"},
                                    limit_queries, {"DEV:MODE?"}, vna_traces, vna_settings, {"VNA:ACQ:RUN?"}});
  EXPECT_EQ(session.gui->commands(), expected);
  expect_only_reads(session.gui->commands());
  EXPECT_EQ(queries_in(session.gui->commands()), 31); // plus the *ESR? after the connect: the 32 queries of §2e
  EXPECT_EQ(session.gui->checks(), 1U);
  EXPECT_TRUE(session.gui->unlisted().empty());
  auto const schema = session.device->schema();
  EXPECT_EQ(schema.device_label, "LibreVNA 1 Rev.B (firmware 1.6.5, GUI 1.6.5)");
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams.front().id, "s_parameters");
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"s11", "s21", "s12", "s22"}));
  EXPECT_EQ(session.gui->vna_traces.size(), 4U); // open deletes no trace
  EXPECT_EQ(session.gui->connected, "209D30805532");
  auto const values = session.read_all();
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "mode")), "network_analyzer");
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "s_parameters.select")), "full");
  EXPECT_TRUE(std::get<bool>(*find_value(values.value(), "continuous")));
}

TEST(LibreVna, ALibreVnaOpensTheAttachFormWithoutAnyWriteToAConnectedGui) {
  Session session;
  session.gui->connected = "209D30805532";
  ASSERT_TRUE(session.open_attached());
  Commands const expected = joined({{"*IDN?", "*CLS", "VNA:ACQ:SINGLE?", "SA:ACQ:SINGLE?", "DEV:CONN?", "VNA:SWEEP?", "VNA:SWEEPTYPE?"}, limit_queries,
                                    {"DEV:MODE?"}, vna_traces, vna_settings, {"VNA:ACQ:RUN?"}});
  EXPECT_EQ(session.gui->commands(), expected);
  EXPECT_EQ(queries_in(session.gui->commands()), 31);
  EXPECT_EQ(session.gui->checks(), 0U);
  EXPECT_EQ(session.gui->vna_traces.size(), 4U);
  auto const schema = session.device->schema();
  auto const *const select = find_parameter(schema, "s_parameters.select");
  ASSERT_NE(select, nullptr);
  EXPECT_EQ(select->access, Access::read_write);
}

TEST(LibreVna, ALibreVnaReportsASweepThatTheGuiRunsAtOpen) {
  Session session;
  session.gui->running = true;
  ASSERT_TRUE(session.open_attached());
  auto const values = session.read_all();
  ASSERT_TRUE(values.has_value());
  EXPECT_TRUE(std::get<bool>(*find_value(values.value(), "sweeping")));
}

TEST(LibreVna, ALibreVnaConnectsTheFirstListedDeviceInTheAttachForm) {
  Session session;
  session.gui->list = "AAA111,BBB222";
  ASSERT_TRUE(session.open_attached());
  EXPECT_EQ(session.gui->connected, "AAA111");
}

TEST(LibreVna, ALibreVnaOpensIntoTheAnalyzerAndReadsItsSettings) {
  Session session;
  session.gui->mode = "SA";
  session.gui->connected = "209D30805532";
  ASSERT_TRUE(session.open_attached());
  auto const commands = session.gui->commands();
  Commands const expected_tail = joined({{"DEV:MODE?", "SA:TRAC:LIST?", "SA:TRAC:PARAM? PORT1", "SA:TRAC:PARAM? PORT2"}, sa_settings, {"SA:ACQ:RUN?"}});
  EXPECT_EQ(Commands(commands.end() - static_cast<long>(expected_tail.size()), commands.end()), expected_tail);
  auto const schema = session.device->schema();
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams.front().id, "spectrum");
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"trace[1]"}));
  auto const values = session.read_all();
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "detector")), "peak");
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "dft_window")), "hann");
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "trace[1].mode")), "clear_write");
  EXPECT_EQ(std::get<double>(*find_value(values.value(), "rbw")), 10000);
  EXPECT_EQ(std::get<std::int64_t>(*find_value(values.value(), "sweep.points")), 1001);
  EXPECT_FALSE(std::get<bool>(*find_value(values.value(), "generator.output")));
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "generator.port")), "port1");
}

TEST(LibreVna, ALibreVnaOpensIntoTheGeneratorModeWithItsOutputOff) {
  Session session;
  session.gui->mode = "GEN";
  ASSERT_TRUE(session.open_attached());
  auto const values = session.read_all();
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(values.value(), "mode")), "generator");
  EXPECT_EQ(std::get<double>(*find_value(values.value(), "generator.frequency")), 1e9);
  EXPECT_FALSE(std::get<bool>(*find_value(values.value(), "generator.output")));
  EXPECT_EQ(find_parameter(session.device->schema(), "sweep.start"), nullptr);
  EXPECT_TRUE(session.device->schema().streams.empty());
  expect_only_reads(session.gui->commands());
}

TEST(LibreVna, ALibreVnaRefusesADeviceAnotherProgramHolds) {
  Session session;
  session.gui->refuse_connect = true;
  EXPECT_FALSE(session.open_attached());
  EXPECT_EQ(session.error.code, Code::busy);
  EXPECT_NE(session.error.message.find("209D30805532"), std::string::npos);
  EXPECT_NE(session.error.message.find("another program"), std::string::npos);
  EXPECT_EQ(session.gui->commands().back(), "DEV:DISC"); // the open that fails disconnects what it connected
}

TEST(LibreVna, ALibreVnaRefusesAServerThatIsNoLibreVnaGuiAndSendsNothingMore) {
  Session session;
  session.gui->idn = "Rohde&Schwarz,FSH20,120655/030,V3.50";
  EXPECT_FALSE(session.open_attached());
  EXPECT_EQ(session.error.code, Code::unsupported);
  EXPECT_NE(session.error.message.find("this is no LibreVNA-GUI: it answers 'Rohde&Schwarz,FSH20,120655/030,V3.50' to *IDN?"), std::string::npos);
  EXPECT_EQ(session.gui->commands(), Commands{"*IDN?"});
}

TEST(LibreVna, ALibreVnaRefusesAGuiWithoutTheTraceItNeeds) {
  Session network;
  network.gui->vna_traces = {{"S21", "S21"}};
  EXPECT_FALSE(network.open_attached());
  EXPECT_EQ(network.error.code, Code::unsupported);
  EXPECT_NE(network.error.message.find("the GUI has no S11 trace"), std::string::npos);
  Session analyzer;
  analyzer.gui->mode = "SA";
  analyzer.gui->sa_traces = {{"PORT2", "PORT2"}};
  EXPECT_FALSE(analyzer.open_attached());
  EXPECT_NE(analyzer.error.message.find("the GUI has no PORT1 trace"), std::string::npos);
}

TEST(LibreVna, ALibreVnaRefusesAnEmptyDeviceListAndAnAbsentSerial) {
  Session empty;
  empty.gui->list = "";
  EXPECT_FALSE(empty.open_attached());
  EXPECT_EQ(empty.error.code, Code::disconnected);
  Session absent;
  absent.gui->list = "OTHER1";
  EXPECT_FALSE(absent.open_private());
  EXPECT_EQ(absent.error.code, Code::disconnected);
  EXPECT_NE(absent.error.message.find("no LibreVNA 209D30805532 on USB: LibreVNA-GUI lists 'OTHER1'"), std::string::npos);
}

TEST(LibreVna, AnOpenThatFailsStopsTheGuiItStartedAndRemovesItsFolder) {
  Session session;
  session.gui->idn = "nonsense";
  EXPECT_FALSE(session.open_private());
  EXPECT_EQ(count_processes_with("31337"), 0);
  EXPECT_FALSE(std::filesystem::exists(session.folder));
}

TEST(LibreVna, AnOpenReturnsCancelledWhenItIsStopped) {
  Session session;
  session.sink.request(StopReason::close);
  EXPECT_FALSE(session.open_attached());
  EXPECT_EQ(session.error.code, Code::cancelled);
}

TEST(LibreVna, ALibreVnaClosesWithOneUncheckedWriteThatDisconnectsItsOwnSession) {
  Session session;
  ASSERT_TRUE(session.open_attached());
  auto const checks = session.gui->checks();
  auto const before = session.gui->command_count();
  session.device.reset();
  EXPECT_EQ(session.gui->commands_from(before), Commands{"DEV:DISC"});
  EXPECT_EQ(session.gui->checks(), checks); // close reads and checks nothing
  EXPECT_EQ(session.gui->connected, "Not connected");
}

TEST(LibreVna, ALibreVnaLeavesAnAttachedGuiThatWasConnectedAsItWas) {
  Session session;
  session.gui->connected = "209D30805532";
  ASSERT_TRUE(session.open_attached());
  auto const before = session.gui->command_count();
  session.device.reset();
  EXPECT_TRUE(session.gui->commands_from(before).empty());
  EXPECT_EQ(session.gui->connected, "209D30805532");
}

TEST(LibreVna, TheSerialFormDisconnectsStopsItsGuiAndRemovesItsFolderAtClose) {
  Session session;
  ASSERT_TRUE(session.open_private());
  EXPECT_EQ(count_processes_with("31337"), 1);
  EXPECT_TRUE(std::filesystem::exists(session.folder));
  auto const before = session.gui->command_count();
  auto const began = std::chrono::steady_clock::now();
  session.device.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - began, 200ms);
  EXPECT_EQ(session.gui->commands_from(before), (Commands{"DEV:DISC"}));
  EXPECT_EQ(count_processes_with("31337"), 0);
  EXPECT_FALSE(std::filesystem::exists(session.folder));
}

} // namespace
