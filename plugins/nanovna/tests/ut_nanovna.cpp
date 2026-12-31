#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "fake_nanovna.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/nanovna/nanovna_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::nanovna;
using fake_nanovna::RegisterState;
using fake_nanovna::RegisterStream;
using fake_nanovna::ShellState;
using fake_nanovna::ShellStream;
using fake_nanovna::truth;

class QuietHost final : public Host {
public:
  void log(Level /*level*/, std::string /*message*/) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

class TestSink final : public Sink {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return paused && paused() ? StopReason::pause : stop; }
  void frame(Frame frame) override {
    whole += frame.complete ? 1 : 0;
    frames.push_back(std::move(frame));
    if(whole >= wanted) {
      stop = StopReason::idle;
    }
  }
  void changed(Values /*values*/, std::uint64_t /*settings_sequence*/) override {}
  void schema_changed() override {}

  StopReason stop = StopReason::none;
  std::function<bool()> paused;
  int wanted = 1;
  int whole = 0;
  std::vector<Frame> frames;
};

template <class State, class Stream, Dialect Speaks> struct Session {
  QuietHost host;
  TestSink sink;
  std::shared_ptr<State> state = std::make_shared<State>();
  std::unique_ptr<Device> device;
  Error error;

  explicit Session(std::function<void(State &)> const &prepare = {}, NanoVnaOptions options = {}) {
    if(prepare) {
      prepare(*state);
    }
    options.dialect = Speaks;
    options.product = options.product.empty() ? "NanoVNA" : options.product;
    auto opened = open_nanovna(std::make_unique<Stream>(state), options, host, sink);
    if(opened.has_value()) {
      device = std::move(*opened);
    } else {
      error = opened.error();
    }
  }

  Value read(Id const &id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->front().second : Value{};
  }

  WriteResult write(Id const &id, Value const &value) {
    auto const report = device->write({{id, value}}, sink);
    EXPECT_TRUE(report.has_value()) << id;
    return report.has_value() ? report->results.front() : WriteResult{};
  }

  void window(double start, double stop, std::int64_t points) {
    EXPECT_TRUE(device->write({{"sweep.start", Value{start}}, {"sweep.stop", Value{stop}}, {"sweep.points", Value{points}}}, sink).has_value());
  }

  [[nodiscard]] long scans() const {
    return std::ranges::count_if(state->sent, [](std::string const &command) { return command.starts_with("scan"); });
  }

  /** Leaves a sweep pending after its first scan. */
  void begin_sweep() {
    sink.stop = StopReason::none;
    sink.paused = [this] { return scans() > 0; };
    state->sent.clear();
    EXPECT_TRUE(device->acquire(sink).has_value());
    sink.paused = {};
    state->sent.clear();
  }

  /** The frames up to the wanted number of whole sweeps. */
  std::vector<Frame> const &sweep(int wanted = 1) {
    sink.stop = StopReason::none;
    sink.wanted = sink.whole + wanted;
    auto const ended = device->acquire(sink);
    EXPECT_TRUE(ended.has_value()) << ended.error().message;
    return sink.frames;
  }
};

using Shell = Session<ShellState, ShellStream, Dialect::shell>;
using Registers = Session<RegisterState, RegisterStream, Dialect::registers>;

std::vector<std::complex<float>> const &data_of(Frame const &frame, std::size_t channel) {
  return std::get<std::vector<std::complex<float>>>(frame.channels.at(channel).data);
}

void expect_truth(Frame const &frame) {
  auto const grid = std::get<Grid>(frame.x.points);
  ASSERT_EQ(data_of(frame, 0).size(), grid.count);
  for(std::size_t index = 0; index < grid.count; ++index) {
    double const frequency = std::lerp(grid.start, grid.stop, static_cast<double>(index) / (grid.count - 1));
    for(std::size_t channel = 0; channel < 2; ++channel) {
      std::complex<double> const measured{data_of(frame, channel).at(index)};
      EXPECT_LT(std::abs(measured - truth(frequency).at(channel)), 1e-5) << "point " << index << " channel " << channel;
    }
  }
}

bool sent(std::vector<std::string> const &commands, std::string const &command) { return std::ranges::contains(commands, command); }

TEST(NanoVna, AShellTellsItsSettings) {
  Shell session;
  ASSERT_NE(session.device, nullptr) << session.error.message;
  EXPECT_EQ(session.device->schema().device_label, "NanoVNA (firmware 1.2.52)");
  EXPECT_PRED2(same_value, session.read("sweep.stop"), Value{900e6});
  EXPECT_PRED2(same_value, session.read("if_bandwidth"), Value{1000.0});
  EXPECT_PRED2(same_value, session.read("generator.drive"), Value{std::string{"auto"}});
  EXPECT_PRED2(same_value, session.read("calibration.active"), Value{std::string{"Device"}});
  EXPECT_DOUBLE_EQ(as_number(session.read("battery.voltage")).value_or(0), 4.157);
  auto const schema = session.device->schema();
  EXPECT_DOUBLE_EQ(find_parameter(schema.parameters, "if_bandwidth")->ranges.front().max, 8000) << "worked out of the 1 kHz it holds";
}

TEST(NanoVna, AShellSweepsInPartsThatMeetWithoutASeam) {
  Shell session;
  for(std::int64_t const points : {2, 3, 100, 101, 102, 103, 1001}) {
    session.window(10e6, 1.01e9, points);
    session.sink.frames.clear();
    expect_truth(session.sweep().back());
  }
  EXPECT_LE(session.state->longest_line, 63U) << "the shell takes no longer line";
}

TEST(NanoVna, ASlowScanIsCutSoThatAStopWaitsForAFewPoints) {
  Shell session;
  session.window(10e6, 20e6, 101);
  EXPECT_EQ(session.write("if_bandwidth", Value{100.0}).outcome, Outcome::applied);
  session.sweep();
  auto const scans = std::ranges::count_if(session.state->sent, [](std::string const &command) { return command.starts_with("scan"); });
  EXPECT_EQ(scans, 11);
}

TEST(NanoVna, AShellReportsWhatTheDeviceTook) {
  Shell session;
  auto const bandwidth = session.write("if_bandwidth", Value{3000.0});
  EXPECT_EQ(bandwidth.outcome, Outcome::coerced);
  EXPECT_PRED2(same_value, bandwidth.value, Value{4000.0});
  EXPECT_EQ(session.write("generator.drive", Value{std::string{"6ma"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.state->settings["power"], "2");
  EXPECT_EQ(session.write("s11.delay", Value{15e-12}).outcome, Outcome::applied);
  EXPECT_EQ(session.state->settings["edelay"], "15.000");
  EXPECT_EQ(session.write("s21.offset", Value{-1.5}).outcome, Outcome::applied);
  EXPECT_EQ(session.write("calibration.apply", Value{false}).outcome, Outcome::applied);
  EXPECT_PRED2(same_value, session.read("calibration.active"), Value{std::string{"None"}});
  EXPECT_TRUE(session.sweep().back().uncalibrated);
}

TEST(NanoVna, AnOldShellOffersWhatItHas) {
  Shell session{[](ShellState &state) { state.old_firmware = true; }};
  ASSERT_NE(session.device, nullptr) << session.error.message;
  auto const schema = session.device->schema();
  for(char const *id : {"if_bandwidth", "generator.drive", "s11.delay", "s21.offset", "battery.voltage"}) {
    EXPECT_EQ(find_parameter(schema.parameters, id), nullptr) << id;
  }
  expect_truth(session.sweep().back());
}

TEST(NanoVna, AShellGetsItsOwnSweepBackAtTheClose) {
  Shell session;
  session.window(1e6, 2e6, 11);
  session.sweep();
  EXPECT_TRUE(session.state->paused);
  session.device.reset();
  EXPECT_FALSE(session.state->paused);
  EXPECT_EQ(session.state->sweep, "50000 900000000 101");
}

TEST(NanoVna, AShellThatWasOnlyLookedAtIsLeftAlone) {
  Shell session;
  auto const before = session.state->sent.size();
  session.device.reset();
  EXPECT_EQ(session.state->sent.size(), before);
}

TEST(NanoVna, AStoredSetupBringsItsWindowAndCorrection) {
  Shell session;
  session.window(5e6, 6e6, 11);
  auto const report = session.device->write({{"calibration.slot", Value{std::string{"2"}}}}, session.sink);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.front().outcome, Outcome::applied);
  EXPECT_PRED2(same_value, *find_value(report->changed, "sweep.stop"), Value{2e6});
  EXPECT_PRED2(same_value, *find_value(report->changed, "calibration.active"), Value{std::string{"None"}});
  EXPECT_TRUE(sent(session.state->sent, "recall 2"));
  auto const &frame = session.sweep().back();
  EXPECT_EQ(std::get<Grid>(frame.x.points).count, 51U);
  EXPECT_EQ(frame.settings_sequence, report->settings_sequence);
  session.state->empty_slot = true;
  EXPECT_EQ(session.write("calibration.slot", Value{std::string{"3"}}).outcome, Outcome::coerced);
}

TEST(NanoVna, TheEntriesOfAWriteComeOnTopOfItsStoredSetup) {
  Shell session;
  ASSERT_TRUE(
      session.device->write({{"sweep.points", Value{std::int64_t{201}}}, {"calibration.slot", Value{std::string{"2"}}}}, session.sink).has_value());
  EXPECT_PRED2(same_value, session.read("sweep.points"), Value{std::int64_t{201}});
}

TEST(NanoVna, ASingleSweepThatAPauseDroppedIsStillArmed) {
  Shell session;
  session.window(10e6, 20e6, 202);
  session.write("continuous", Value{false});
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  session.begin_sweep();
  std::this_thread::sleep_for(std::chrono::milliseconds(550));
  EXPECT_EQ(session.sweep().size(), 1U);
}

TEST(NanoVna, ARefusedScanIsAnError) {
  Shell session;
  session.state->scan_fails = true;
  auto const ended = session.device->acquire(session.sink);
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::device_error);
  EXPECT_TRUE(ended.error().message.contains("frequency range is invalid")) << ended.error().message;
}

TEST(NanoVna, ASettingThatAReadOrAFailedWriteChangedEndsTheSweep) {
  Shell session;
  session.window(10e6, 20e6, 202);
  auto const again = [&](char const *what) {
    session.sink.frames.clear();
    expect_truth(session.sweep().back());
    EXPECT_TRUE(session.state->sent.front().starts_with("scan 10000000 ")) << what << ": " << session.state->sent.front();
    return session.sink.frames.back().settings_sequence;
  };
  auto const first = session.sweep().back().settings_sequence;
  session.begin_sweep();
  session.state->settings["bandwidth"] = "3"; // at the device's keys
  session.read("if_bandwidth");
  session.state->sent.clear();
  auto const second = again("a read");
  EXPECT_GT(second, first);
  session.begin_sweep();
  session.state->unanswered = "edelay";
  EXPECT_FALSE(session.device->write({{"if_bandwidth", Value{1000.0}}, {"s11.delay", Value{15e-12}}}, session.sink).has_value());
  session.state->unanswered.clear();
  session.state->sent.clear();
  EXPECT_GT(again("a failed write"), second);
}

TEST(NanoVna, ASweepThatFailedStartsFromItsFirstPoint) {
  Shell session;
  session.window(10e6, 20e6, 202);
  session.state->scans_to_failure = 2;
  EXPECT_FALSE(session.device->acquire(session.sink).has_value());
  session.state->sent.clear();
  expect_truth(session.sweep().back());
  EXPECT_TRUE(session.state->sent.front().starts_with("scan 10000000 ")) << session.state->sent.front();
}

TEST(NanoVna, RegistersAreWrittenAgainAfterAFailureOrAPause) {
  Registers session;
  auto const starts = [&] { return std::ranges::count(session.state->sent, std::string{"write 30=0"}); };
  session.window(1e6, 3e9, 20);
  session.sweep();
  auto const first = starts();
  session.sink.stop = StopReason::none;
  session.state->deaf = true;
  EXPECT_FALSE(session.device->acquire(session.sink).has_value());
  session.state->deaf = false;
  expect_truth(session.sweep().back());
  EXPECT_EQ(starts(), first + 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(550));
  session.sweep();
  EXPECT_EQ(starts(), first + 2);
}

TEST(NanoVna, AShellThatKnowsNoVersionIsRefused) {
  Shell const session{[](ShellState &state) { state.version = "version?"; }};
  EXPECT_EQ(session.device, nullptr);
  EXPECT_EQ(session.error.code, Code::unsupported);
}

TEST(NanoVna, ALostDeviceIsDisconnected) {
  Shell shell;
  shell.state->gone = true;
  EXPECT_EQ(shell.device->acquire(shell.sink).error().code, Code::disconnected);
  Registers registers;
  registers.state->gone = true;
  EXPECT_EQ(registers.device->acquire(registers.sink).error().code, Code::disconnected);
}

TEST(NanoVna, ACloseDoesNotWaitForADeafDevice) {
  Shell session;
  session.state->deaf = true;
  session.sink.stop = StopReason::close;
  auto const begin = std::chrono::steady_clock::now();
  EXPECT_FALSE(session.device->read({"if_bandwidth"}, session.sink).has_value());
  EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::milliseconds(500));
}

TEST(NanoVna, TheWindowHoldsWholeHertzAndItsEdgesPushEachOther) {
  Shell session;
  session.window(1e6, 2e6, 11);
  EXPECT_EQ(session.write("sweep.start", Value{3e6}).outcome, Outcome::coerced) << "it pushed the stop along";
  EXPECT_PRED2(same_value, session.read("sweep.stop"), Value{3e6 + 10});
  auto const fraction = session.write("sweep.start", Value{2000.4});
  EXPECT_EQ(fraction.outcome, Outcome::coerced);
  EXPECT_PRED2(same_value, fraction.value, Value{2000.0});
  EXPECT_EQ(session.write("sweep.span", Value{-1.0}).outcome, Outcome::rejected);
  session.window(100e6, 200e6, 11);
  session.write("sweep.span", Value{20e6});
  EXPECT_PRED2(same_value, session.read("sweep.start"), Value{140e6});
  EXPECT_PRED2(same_value, session.read("sweep.stop"), Value{160e6});
  session.write("sweep.center", Value{300e6});
  EXPECT_PRED2(same_value, session.read("sweep.span"), Value{20e6});
  EXPECT_PRED2(same_value, session.read("sweep.stop"), Value{310e6});
  EXPECT_PRED2(same_value, session.write("sweep.stop", Value{9e9}).value, Value{2e9});
}

TEST(NanoVna, TheResultsOfAWindowWriteTellTheWindowAfterAllEntries) {
  Shell session;
  session.window(1e6, 10e6, 11);
  auto const report = session.device->write({{"sweep.start", Value{3e6}}, {"sweep.stop", Value{2e6}}}, session.sink);
  ASSERT_TRUE(report.has_value());
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  EXPECT_PRED2(same_value, report->results.front().value, Value{2e6 - 10});
  EXPECT_PRED2(same_value, report->results.back().value, Value{2e6});
}

TEST(NanoVna, ARecallThatFailsLaterStillBringsItsWindow) {
  Shell session;
  session.window(5e6, 6e6, 11);
  session.state->unanswered = "edelay";
  EXPECT_FALSE(session.device->write({{"calibration.slot", Value{std::string{"2"}}}}, session.sink).has_value());
  session.state->unanswered.clear();
  EXPECT_PRED2(same_value, session.read("sweep.stop"), Value{2e6});
}

TEST(NanoVna, DelayAndOffsetStayWithinWhatALineHolds) {
  Shell session;
  EXPECT_EQ(session.write("s11.delay", Value{1e50}).outcome, Outcome::coerced);
  EXPECT_EQ(session.write("s21.offset", Value{-1e50}).outcome, Outcome::coerced);
  EXPECT_EQ(session.state->settings["edelay"], "1000000.000");
  EXPECT_LE(session.state->longest_line, 63U);
}

TEST(NanoVna, TheSmallestSpanIsOneHertzAStep) {
  Shell session;
  session.window(1e6, 1e6, 11);
  EXPECT_PRED2(same_value, session.read("sweep.start"), Value{1e6 - 10});
  auto const span = session.write("sweep.span", Value{0.0});
  EXPECT_EQ(span.outcome, Outcome::coerced);
  EXPECT_PRED2(same_value, span.value, Value{10.0});
  EXPECT_EQ(session.write("sweep.points", Value{std::int64_t{101}}).outcome, Outcome::applied);
  EXPECT_PRED2(same_value, session.read("sweep.span"), Value{100.0});
}

TEST(NanoVna, ASingleSweepIsOneFrame) {
  Shell session;
  session.write("continuous", Value{false});
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.frames.empty());
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  session.sink.wanted = 2; // the device itself stops after one
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.whole, 1);
}

TEST(NanoVna, RegistersNameTheModelAndItsRange) {
  auto const top = [](std::uint8_t hardware, NanoVnaOptions const &options) {
    Registers session{[&](RegisterState &state) { state.registers[0xf2] = hardware; }, options};
    return find_parameter(session.device->schema().parameters, "sweep.stop")->ranges.front().max;
  };
  EXPECT_DOUBLE_EQ(top(2, {}), 3e9);
  EXPECT_DOUBLE_EQ(top(4, {}), 4.4e9);
  EXPECT_DOUBLE_EQ(top(2, {.dialect = {}, .product = "LiteVNA64", .max_frequency_hz = {}}), 6.3e9);
  EXPECT_DOUBLE_EQ(top(2, {.dialect = {}, .product = {}, .max_frequency_hz = 6e9}), 6e9);
  Registers const updating{[](RegisterState &state) { state.registers[0xf3] = 0xff; }};
  EXPECT_EQ(updating.error.code, Code::unsupported);
}

TEST(NanoVna, RegistersDeliverTheRatioToTheReference) {
  Registers session;
  for(std::int64_t const points : {2, 16, 17, 300, 1024}) { // 300: an index of two bytes
    session.window(1e6, 3e9, points);
    session.sink.frames.clear();
    expect_truth(session.sweep(2).back());
  }
  EXPECT_TRUE(session.sink.frames.back().uncalibrated);
  EXPECT_LE(std::ranges::count(session.state->sent, std::string{"write 30=0"}), 5) << "one sweep follows the other without a restart";
}

TEST(NanoVna, RegistersAverageAtEachFrequency) {
  Registers session;
  session.window(1e6, 3e9, 21);
  EXPECT_EQ(session.write("average.count", Value{std::int64_t{5}}).outcome, Outcome::applied);
  expect_truth(session.sweep(2).back());
  EXPECT_EQ(session.state->registers[0x22], 5U);
}

TEST(NanoVna, ASweepWithAHoleStartsAgain) {
  Registers late{[](RegisterState &state) { state.begin_at = 7; }};
  late.window(1e6, 3e9, 40);
  expect_truth(late.sweep().back());
  Registers lossy{[](RegisterState &state) { state.lose_after = 20; }};
  lossy.window(1e6, 3e9, 40);
  expect_truth(lossy.sweep().back());
  Registers stuck{[](RegisterState &state) { state.stuck = true; }};
  EXPECT_EQ(stuck.device->acquire(stuck.sink).error().code, Code::device_error);
}

TEST(NanoVna, ASweepAndABandwidthOutsideAnyRangeAreLimited) {
  Shell session{[](ShellState &state) { state.sweep = "50000 900000000 1e29"; }};
  EXPECT_EQ(std::get<std::int64_t>(session.read("sweep.points")), 10001);
  Shell filter{[](ShellState &state) { state.bandwidth_reply = "bandwidth 0 (99999999999999999999999Hz)\r\n"; }};
  EXPECT_EQ(find_parameter(filter.device->schema().parameters, "if_bandwidth"), nullptr);
}

TEST(NanoVna, TheLevelIsKnownOnceItWasSet) {
  Registers session;
  EXPECT_TRUE(std::holds_alternative<std::monostate>(session.read("generator.drive")));
  EXPECT_EQ(session.write("generator.drive", Value{std::string{"1"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.state->registers[0x42], 1U);
}

TEST(NanoVna, RegistersLeaveTheUsbModeTheyEntered) {
  Registers session;
  auto const state = session.state;
  session.device.reset();
  EXPECT_FALSE(sent(state->sent, "write 26=2"));
  Registers swept;
  swept.sweep();
  swept.device.reset();
  EXPECT_EQ(swept.state->sent.back(), "write 26=2");
}

TEST(NanoVna, ThePortsOfBothDialectsAreFoundAndNotTheTinySaS) {
  auto const port = [](char const *path, std::uint16_t vendor, std::uint16_t product, char const *name) {
    return transport::UsbSerialPort{.path = path,
                                    .usb = {.vendor_id = vendor, .product_id = product, .serial = "400", .product = name, .manufacturer = ""}};
  };
  DiscoveryContext context;
  context.serial_ports = {port("/dev/rfbench_a", 0x0483, 0x5740, "NanoVNA-H4"), port("/dev/rfbench_b", 0x0483, 0x5740, "tinySA4"),
                          port("/dev/rfbench_c", 0x04b4, 0x0008, "")};
  context.open = {"nanovna:/dev/rfbench_c"};
  context.configured = {"nanovna:/dev/rfbench_a?record=/tmp/a.jsonl"};
  auto const found = NanoVnaDriver{}.discover(context);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].address, context.configured.front());
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(found[1].address, "nanovna:/dev/rfbench_c");
  EXPECT_EQ(found[1].label, "NanoVNA V2");
  EXPECT_TRUE(found[1].in_use);
}

TEST(NanoVna, AnAddressIsCheckedBeforeAnythingIsOpened) {
  QuietHost host;
  TestSink sink;
  NanoVnaDriver driver;
  auto const refusal = [&](std::string const &options) { return driver.open("nanovna:/dev/rfbench_none" + options, host, sink).error().code; };
  EXPECT_EQ(refusal(""), Code::disconnected);
  EXPECT_EQ(refusal("?max_frequency=6e9"), Code::disconnected);
  for(char const *options : {"?speed=1", "?max_frequency=fast", "?max_frequency=6e9x", "?max_frequency=1", "?max_frequency=inf"}) {
    EXPECT_EQ(refusal(options), Code::invalid_argument) << options;
  }
}

TEST(NanoVna, TheNanoVnaModuleLoads) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_NANOVNA);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "nanovna");
}

} // namespace
