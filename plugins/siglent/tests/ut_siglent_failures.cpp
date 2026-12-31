#include "siglent_fixture.hpp"

namespace {

using namespace siglent_test;
using namespace rfbench::device;
using namespace std::chrono_literals;
using namespace std::string_literals;

class SiglentFailures : public Siglent {
protected:
  /** One acquire that ends at the first frame or error. */
  Result<void> acquire_one() {
    sink.frames.clear();
    sink.done = [](TestSink const &seen) { return !seen.frames.empty(); };
    return device->acquire(sink);
  }
};

TEST_F(SiglentFailures, AStepThatFailsLeavesTheInstrumentAndItsTracesAsFound) {
  instrument->mode = "VNA";
  instrument->network["CALC:PAR:COUN"] = "1";
  auto const before = instrument->shown;
  open();
  instrument->fails_once.insert("CALC:PAR1:DEF S11");
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  EXPECT_FALSE(acquire_one().has_value());
  device.reset();
  EXPECT_EQ(instrument->network.at("INIT:CONT"), "1");
  EXPECT_EQ(instrument->shown.at(1), before.at(1));
}

TEST_F(SiglentFailures, ASingleSweepWhoseStartFailsComesAtTheNextAcquire) {
  open();
  instrument->fails_once.insert("FORM ASC");
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  EXPECT_FALSE(acquire_one().has_value());
  ASSERT_TRUE(acquire_one().has_value());
  EXPECT_EQ(sink.frames.size(), 1U);
}

TEST_F(SiglentFailures, ASingleSweepThatEndsInAnErrorComesAtTheNextAcquire) {
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  instrument->fails_once.insert("INIT");
  EXPECT_FALSE(acquire_one().has_value());
  ASSERT_TRUE(acquire_one().has_value());
  EXPECT_EQ(sink.frames.size(), 1U);
}

TEST_F(SiglentFailures, ALostEndOfASweepTimesOut) {
  options.reply_limit = 100ms;
  open();
  instrument->silent_once.insert("*OPC?");
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  auto const ended = acquire_one();
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::timeout);
  ASSERT_TRUE(acquire_one().has_value()) << "the single sweep starts again";
}

TEST_F(SiglentFailures, ALostModeQuestionIsAskedAgain) {
  instrument->analyzer["INIT:CONT"] = "0"; // single sweeps in one mode, continuous in the other
  open();
  instrument->mode = "VNA"; // changed on the panel
  instrument->silent_once.insert("INIT:CONT?");
  EXPECT_FALSE(device->read({}, sink).has_value());
  auto const values = device->read({"mode"}, sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<std::string>(values->front().second), "network_analyzer");
  measure();
  device.reset();
  EXPECT_EQ(instrument->network.at("INIT:CONT"), "1");
}

TEST_F(SiglentFailures, ARefreshThatFailsAfterAModeChangeLeavesTheDeviceUsable) {
  instrument->mode = "VNA";
  open();
  instrument->mode = "SA";
  ASSERT_TRUE(device->read({}, sink).has_value());
  instrument->mode = "VNA";
  instrument->network["FREQ:CENT"] = "nonsense";
  EXPECT_FALSE(device->read({}, sink).has_value());
  EXPECT_NO_THROW(write("continuous", true));
}

TEST_F(SiglentFailures, ALateIdentityIsNotTakenForTheNextReply) {
  options.settle_limit = 100ms;
  open();
  leave_in_a_sweep();
  instrument->abort_takes = 300ms;
  instrument->identity_takes = 10ms;
  EXPECT_FALSE(device->write({{"sweep.center", 1e9}}, sink).has_value()); // ABOR takes longer than the settle limit
  std::this_thread::sleep_for(20ms);
  Result<Values> values = std::unexpected(Error{.code = Code::timeout, .message = "", .id = {}});
  auto const end = std::chrono::steady_clock::now() + 30s;
  while(!values.has_value() && values.error().code == Code::timeout && std::chrono::steady_clock::now() < end) {
    values = device->read({"sweep.center"}, sink);
  }
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<double>(values->front().second), 1.6e9);
}

TEST_F(SiglentFailures, TheModeItAlreadyHasKeepsAnArmedSweep) {
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  EXPECT_EQ(write("mode", "analyzer"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->count_of("INST SA"), 0U);
  ASSERT_TRUE(acquire_one().has_value());
  EXPECT_EQ(sink.frames.size(), 1U);
}

TEST_F(SiglentFailures, ATraceSwitchedOnForASweepIsInItsProvenance) {
  instrument->analyzer["TRAC1:MODE"] = "BLANk";
  open();
  auto const frame = measure();
  auto const *const mode = find_value(frame.provenance, "trace[1].mode");
  ASSERT_NE(mode, nullptr);
  EXPECT_EQ(std::get<std::string>(*mode), "clear_write");
}

TEST_F(SiglentFailures, TheInputHasItsLevelForTheWarning) {
  open();
  auto const schema = device->schema();
  auto const *const parameter = find_parameter(schema.parameters, "max_input_level");
  ASSERT_NE(parameter, nullptr);
  EXPECT_EQ(parameter->tag, "device.max_input_level");
  EXPECT_EQ(std::get<double>(read("max_input_level")), 30.0);
}

TEST_F(SiglentFailures, AReadIsNotFollowedByASecondOne) {
  options.status_interval = 1h;
  open();
  ASSERT_TRUE(device->read({}, sink).has_value());
  instrument->sent.clear();
  measure();
  EXPECT_EQ(instrument->count_of("INST?"), 0U);
}

TEST_F(SiglentFailures, AFrameCarriesTheWindowOfTheInstrument) {
  open();
  instrument->analyzer["FREQ:STAR"] = "1000000"; // changed on the panel
  instrument->analyzer["FREQ:STOP"] = "2000000";
  auto const frame = measure();
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(grid.start, 1e6);
  EXPECT_EQ(grid.stop, 2e6);
}

TEST_F(SiglentFailures, ALateEventStatusIsNotTakenForTheNextReply) {
  options.reply_limit = 100ms;
  open();
  instrument->late_once.insert("*ESR?");
  auto const written = write("sweep.center", 1e9);
  EXPECT_EQ(written.outcome, Outcome::rejected);
  EXPECT_EQ(std::get<double>(written.value), 1e9) << "the center read behind the write";
}

TEST_F(SiglentFailures, AUnitOrWindowChangedAtThePanelDuringASweepLabelsNoFrameWithTheOldOne) {
  options.status_interval = 1h;
  open();
  instrument->sweep = 200ms;
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return !seen.note.empty(); };
  ASSERT_TRUE(device->acquire(sink).has_value());
  for(auto const &[query, reply] : {std::pair{"UNIT:POW", "DBUV"}, std::pair{"FREQ:STOP", "2000000000"}}) {
    SCOPED_TRACE(query);
    instrument->analyzer[query] = reply;
    ASSERT_TRUE(acquire_one().has_value());
    ASSERT_EQ(sink.frames.size(), 1U);
    auto const &frame = sink.frames.front();
    EXPECT_EQ(std::get<std::string>(*find_value(frame.provenance, "unit.power")), "dBµV");
    EXPECT_EQ(frame.channels.front().unit, "dBµV");
    EXPECT_EQ(std::get<double>(*find_value(frame.provenance, "sweep.stop")), std::get<Grid>(frame.x.points).stop);
    ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  }
}

TEST_F(SiglentFailures, ASingleSweepIsAbortedWhenNobodyWatchesAndStartsAgainWithTheNextWatcher) {
  open();
  sink.reason = StopReason::idle;
  leave_in_a_sweep();
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  instrument->sweep = 5ms;
  sink.reason = StopReason::pause;
  ASSERT_TRUE(acquire_one().has_value());
  EXPECT_EQ(sink.frames.size(), 1U);
}

TEST_F(SiglentFailures, ALostEndOfANetworkSweepTimesOut) {
  options.network_limit = 100ms;
  instrument->mode = "VNA";
  open();
  instrument->silent_once.insert("*OPC?");
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  auto const ended = acquire_one();
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::timeout);
}

TEST_F(SiglentFailures, ASweepAfterARefreshThatFailedHasNoUnitToCompare) {
  options.status_interval = 1h;
  open();
  measure();
  instrument->mode = "VNA";
  ASSERT_TRUE(device->read({}, sink).has_value());
  instrument->mode = "SA";
  instrument->analyzer["FREQ:CENT"] = "nonsense";
  ASSERT_FALSE(device->read({}, sink).has_value());
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  EXPECT_NO_THROW(std::ignore = acquire_one());
}

TEST_F(SiglentFailures, AnEdgeThatIsNoNumberEndsTheSweepInAnError) {
  options.status_interval = 1h;
  open();
  instrument->sweep = 200ms;
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return !seen.note.empty(); };
  ASSERT_TRUE(device->acquire(sink).has_value());
  instrument->analyzer["FREQ:STOP"] = "nonsense";
  auto const ended = acquire_one();
  ASSERT_FALSE(ended.has_value());
  EXPECT_NE(ended.error().message.find("axis of the sweep"), std::string::npos) << ended.error().message;
}

} // namespace
