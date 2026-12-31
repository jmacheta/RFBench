#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/device/scan_ranges.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::plugins::sim;
using namespace std::chrono_literals;

/** Turns the clock at every question whether to stop; ends an acquire with the first whole frame of a stream. */
class ClockSink final : public Sink {
public:
  explicit ClockSink(ManualClock &clock) : clock(&clock) {}

  void report(double /*fraction*/, std::string_view /*note*/) override { ++reports; }
  void busy_until(std::chrono::steady_clock::time_point /*end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    if(cancel_at.has_value() && reports >= *cancel_at) {
      return StopReason::cancel;
    }
    clock->advance(20ms);
    return !until.empty() && std::ranges::any_of(frames, [this](Frame const &frame) { return frame.stream == until && frame.complete; })
               ? StopReason::pause
               : StopReason::none;
  }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values values, std::uint64_t /*sequence*/) override { told = std::move(values); }
  void schema_changed() override {}

  std::string until;
  std::optional<int> cancel_at;
  int reports = 0;
  std::vector<Frame> frames;
  Values told;

private:
  ManualClock *clock;
};

class SimReceiver : public ::testing::Test {
protected:
  void write(Values const &changes) {
    auto const report = device->write(changes, sink);
    ASSERT_TRUE(report.has_value());
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
    }
  }

  /** The first whole frame of the stream from now on. */
  Frame next(std::string stream) {
    sink.frames.clear();
    sink.until = std::move(stream);
    EXPECT_TRUE(device->acquire(sink).has_value());
    sink.until.clear();
    return sink.frames.empty() ? Frame{} : sink.frames.back();
  }

  void run(char const *action) {
    auto const result = device->run(action, {}, sink);
    EXPECT_TRUE(result.has_value()) << result.error().message;
  }

  Table table(char const *id) {
    auto const values = device->read({Id{id}}, sink);
    return values.has_value() ? std::get<Table>(values->front().second) : Table{};
  }

  ManualClock clock;
  ClockSink sink{clock};
  std::unique_ptr<Device> device = make_sim_receiver(clock, SimOptions{.speed = 10, .ecal = {}});
};

std::vector<float> const &levels(Frame const &frame, std::size_t channel) { return std::get<std::vector<float>>(frame.channels.at(channel).data); }

TEST_F(SimReceiver, AReadingHoldsOneLevelPerDetectorAndTheTime) {
  Frame const first = next("level");
  ASSERT_EQ(first.channels.size(), 3U);
  EXPECT_EQ(first.x.unit, "s");
  EXPECT_EQ(first.channels.front().unit, "dBµV");
  Frame const second = next("level");
  EXPECT_NEAR(std::get<Grid>(second.x.points).start - std::get<Grid>(first.x.points).start, 0.1, 0.05);
}

TEST_F(SimReceiver, TheDetectorsWeighPulsesAndAgreeOnACarrier) {
  write({{"receiver.time", 1.0}, {"receiver.frequency", 1.04e6}}); // the eighth harmonic of the supply
  Frame const pulses = next("level");
  EXPECT_NEAR(levels(pulses, 0)[0] - levels(pulses, 1)[0], 6, 0.5);
  EXPECT_NEAR(levels(pulses, 0)[0] - levels(pulses, 2)[0], 20, 0.5);
  write({{"receiver.frequency", 275e6}, {"receiver.rbw", 120e3}}); // of the clock
  Frame const carrier = next("level");
  EXPECT_NEAR(levels(carrier, 0)[0], levels(carrier, 2)[0], 0.5);
}

TEST_F(SimReceiver, ANewMeasuringTimeDoesNotWaitForTheOldOne) {
  write({{"receiver.time", 100.0}});
  (void)next("level");
  write({{"receiver.time", 0.1}});
  auto const written = clock.now();
  (void)next("level");
  EXPECT_LT(clock.now() - written, 1s);
}

TEST_F(SimReceiver, ASwitchedOffDetectorLeavesTheStream) {
  auto const report = device->write({{"level[2].detector", std::string{"off"}}}, sink);
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  auto const streams = device->schema().streams;
  auto const level = std::ranges::find(streams, Id{"level"}, &Stream::id);
  EXPECT_EQ(level->channels, (std::vector<Id>{"level[1]", "level[3]"}));
  EXPECT_EQ(level->channel_labels, (std::vector<std::string>{"Peak", "CISPR average"}));
  EXPECT_EQ(next("level").channels.size(), 2U);
}

TEST_F(SimReceiver, AScanCoversEveryRangeOnceAndShowsItsPartsMeanwhile) {
  run("single_sweep");
  Frame const scan = next("scan");
  auto const &frequencies = std::get<std::vector<double>>(scan.x.points);
  EXPECT_EQ(frequencies.front(), 150e3);
  EXPECT_EQ(frequencies.back(), 1e9);
  EXPECT_EQ(std::ranges::adjacent_find(frequencies, std::greater_equal{}), frequencies.end());
  EXPECT_EQ(levels(scan, 0).size(), frequencies.size());
  ASSERT_GT(sink.frames.size(), 5U);
  Frame const &part = sink.frames.front();
  ASSERT_TRUE(part.swept.has_value());
  EXPECT_FALSE(std::isnan(levels(part, 0)[*part.swept - 1]));
  EXPECT_TRUE(std::isnan(levels(part, 0)[*part.swept]));
  EXPECT_EQ(next("level").stream, "level"); // back to the readings
}

TEST_F(SimReceiver, ThePeaksOfAScanAreMeasuredWithTheFinalDetectors) {
  write({{"peaks.count", std::int64_t{4}}});
  run("single_sweep");
  Frame const scan = next("scan");
  run("peak_search");
  Table const peaks = table("scan.peaks");
  ASSERT_EQ(peaks.rows.size(), 8U); // of two traces
  EXPECT_TRUE(std::ranges::is_sorted(peaks.rows, {}, [](auto const &row) { return std::get<double>(row[0]); }));
  auto const strongest = std::get<double>(std::ranges::max(peaks.rows, {}, [](auto const &row) { return std::get<double>(row[2]); })[2]);
  EXPECT_NEAR(strongest, std::ranges::max(levels(scan, 0)), 1e-3);

  run("final_measurement");
  (void)next("level");
  EXPECT_NE(find_value(sink.told, "scan.final"), nullptr);
  Table const finals = table("scan.final");
  ASSERT_EQ(finals.rows.size(), 8U);
  for(std::size_t row = 0; row < finals.rows.size(); ++row) {
    bool const first_trace = std::get<std::int64_t>(finals.rows[row][1]) == 1;
    EXPECT_EQ(std::get<std::string>(finals.rows[row][2]), first_trace ? "Quasi-peak" : "CISPR average");
    EXPECT_EQ(finals.rows[row][0], peaks.rows[row][0]);
  }
}

TEST_F(SimReceiver, AFinalMeasurementEndsOnCancelAndKeepsTheOldResults) {
  EXPECT_FALSE(device->run("final_measurement", {}, sink).has_value()); // no peaks
  write({{"scan.peaks", Table{.columns = {"frequency"}, .rows = {{1e6}, {2e6}, {3e6}}}}});
  ASSERT_TRUE(device->run("final_measurement", {}, sink).has_value());
  auto const kept = table("scan.final").rows;
  ASSERT_EQ(kept.size(), 3U);
  sink.cancel_at = 1;
  auto const result = device->run("final_measurement", {}, sink);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::cancelled);
  EXPECT_EQ(table("scan.final").rows, kept);
}

TEST_F(SimReceiver, TheListsFollowTheUnit) {
  write({{"scan.peaks", Table{.columns = {"frequency"}, .rows = {{1e6}}}}});
  double const in_dbuv = std::get<double>(table("scan.peaks").rows[0][2]);
  write({{"unit.power", std::string{"dBm"}}});
  EXPECT_NEAR(in_dbuv - std::get<double>(table("scan.peaks").rows[0][2]), 106.99, 0.01);
  EXPECT_EQ(next("level").channels.front().unit, "dBm");
}

TEST_F(SimReceiver, ARefusedTableLeavesTheRanges) {
  Table const before = table("scan.ranges");
  Table broken = before;
  broken.rows[0][1] = 1.0;
  auto const report = device->write({{"scan.ranges", broken}}, sink);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.front().outcome, Outcome::rejected);
  EXPECT_EQ(table("scan.ranges").rows, before.rows);
}

} // namespace
