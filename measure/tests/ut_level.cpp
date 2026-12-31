// Hand-computed values.

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <variant>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/level.hpp"
#include "rfbench/measure/measurements.hpp"

#include "measure_internal.hpp"

namespace {

namespace device = rfbench::device;
using namespace rfbench::measure;

// K is 10 dB at 100 MHz and 30 dB at 400 MHz; the LNA's real steps differ from its nominal 10 dB.
LevelCurve curve(std::string const &receiver, std::string const &antenna) {
  return LevelCurve{.receiver = receiver,
                    .antenna = antenna,
                    .reference = {{"gain.lna", 10}},
                    .points = {{.hz = 100e6, .k_db = 10, .flags = {}}, {.hz = 400e6, .k_db = 30, .flags = {}}},
                    .gains = {{.element = "gain.lna", .hz = 100e6, .steps = {{0, -12}, {10, 0}, {20, 11}}},
                              {.element = "gain.lna", .hz = 400e6, .steps = {{0, -10}, {10, 0}, {20, 9}}}}};
}

double k_of(LevelCurve const &one, double at_hz, double lna) {
  auto const k_db = level_k(one, at_hz, {{"gain.lna", lna}});
  EXPECT_TRUE(k_db.has_value()) << (k_db.has_value() ? "" : k_db.error());
  return k_db.value_or(-999);
}

TEST(Level, KIsInterpolatedOverLogFrequencyAndTheMeasuredGainSteps) {
  auto const one = curve("", "");
  EXPECT_NEAR(k_of(one, 100e6, 10), 10, 1e-9);
  EXPECT_NEAR(k_of(one, 200e6, 10), 20, 1e-9) << "the middle over log f";
  EXPECT_NEAR(k_of(one, 100e6, 20), -1, 1e-9) << "10 - 11";
  EXPECT_NEAR(k_of(one, 100e6, 15), 4.5, 1e-9) << "between two measured steps";
  EXPECT_NEAR(k_of(one, 200e6, 20), 10, 1e-9) << "20 - (11 + 9) / 2";
  EXPECT_NEAR(k_of(one, 400e6, 0), 40, 1e-9);
}

TEST(Level, NothingIsExtrapolated) {
  auto one = curve("", "");
  auto doubtful = one;
  doubtful.points.insert(doubtful.points.begin(), {.hz = 50e6, .k_db = 99, .flags = {"nonlinear"}});
  EXPECT_FALSE(level_k(doubtful, 60e6, {{"gain.lna", 10}}).has_value()) << "a flagged point covers nothing";
  EXPECT_FALSE(level_k(one, 99e6, {{"gain.lna", 10}}).has_value());
  EXPECT_FALSE(level_k(one, 401e6, {{"gain.lna", 10}}).has_value());
  EXPECT_FALSE(level_k(one, 200e6, {{"gain.lna", 21}}).has_value());
  EXPECT_FALSE(level_k(one, 200e6, {}).has_value());
  auto lacking = one;
  lacking.gains.insert(lacking.gains.begin(), {.element = "gain.lna", .hz = 50e6, .steps = {{10, 0}}});
  EXPECT_NEAR(k_of(lacking, 200e6, 20), 10, 1e-9) << "a table without the value does not take it from other frequencies";
  one.gains.pop_back();
  EXPECT_FALSE(level_k(one, 200e6, {{"gain.lna", 20}}).has_value()) << "gain steps only measured at 100 MHz";
  EXPECT_NEAR(k_of(one, 200e6, 10), 20, 1e-9) << "the reference gain needs no steps";
}

device::Frame frame(std::string const &x_unit, device::Values provenance, std::vector<std::string> const &ids) {
  device::Frame out;
  out.stream = "trace";
  out.x = device::Axis{.points = device::Grid{.start = 100e6, .stop = 400e6, .count = 2}, .unit = x_unit};
  out.provenance = std::move(provenance);
  for(auto const &id : ids) {
    out.channels.push_back(device::Channel{.id = id, .unit = "dBFS", .data = std::vector<float>{-50, -50}});
  }
  return out;
}

device::Schema tagged() {
  device::Schema schema;
  device::Parameter center;
  center.id = "rf.frequency";
  center.tag = "iq.center";
  schema.parameters.push_back(center);
  device::Parameter select;
  select.id = "receiver";
  select.tag = "iq.receiver";
  select.choices = {
      {.id = "rx1", .label = "", .tag_value = ""}, {.id = "rx2", .label = "", .tag_value = ""}, {.id = "both", .label = "", .tag_value = "both"}};
  schema.parameters.push_back(select);
  for(auto const *id : {"antenna", "rx[2].antenna"}) {
    device::Parameter antenna;
    antenna.id = id;
    antenna.tag = "iq.antenna";
    schema.parameters.push_back(antenna);
  }
  return schema;
}

std::vector<float> levels(device::Frame const &from, std::size_t channel) { return std::get<std::vector<float>>(from.channels[channel].data); }

TEST(Level, EachReceiverGetsItsOwnCurveAndAnUncoveredChannelStaysInDbfs) {
  LevelCalibration const calibration{.name = "a", .time = "", .source = "", .curves = {curve("rx1", "lnaw"), curve("rx2", "lnaw")}};
  auto both = frame("Hz",
                    {{"receiver", std::string{"both"}},
                     {"antenna", std::string{"lnaw"}},
                     {"gain.lna", 10.0},
                     {"rx[2].antenna", std::string{"lnaw"}},
                     {"rx[2].gain.lna", 20.0}},
                    {"trace[1]", "trace[2]"});
  auto status = apply_level(both, tagged(), calibration);
  ASSERT_EQ(status.size(), 2U);
  EXPECT_TRUE(status[0].covered && status[1].covered) << status[0].why << status[1].why;
  EXPECT_EQ(both.channels[0].unit, "dBm");
  EXPECT_EQ(levels(both, 0), (std::vector<float>{-40, -20}));
  EXPECT_EQ(levels(both, 1), (std::vector<float>{-51, -29})) << "rx2 at its own gain";
  EXPECT_NE(device::find_value(both.provenance, "level_calibration.trace[2]"), nullptr);

  auto other = frame("Hz", {{"receiver", std::string{"rx1"}}, {"antenna", std::string{"lnah"}}, {"gain.lna", 10.0}}, {"trace[1]"});
  status = apply_level(other, tagged(), calibration);
  ASSERT_EQ(status.size(), 1U);
  EXPECT_FALSE(status[0].covered);
  EXPECT_FALSE(status[0].why.empty());
  EXPECT_EQ(other.channels[0].unit, "dBFS");
  EXPECT_EQ(levels(other, 0), (std::vector<float>{-50, -50}));

  auto wide = frame("Hz", {{"receiver", std::string{"rx1"}}, {"antenna", std::string{"lnaw"}}, {"gain.lna", 10.0}}, {"trace[1]"});
  wide.x.points = device::Grid{.start = 100e6, .stop = 500e6, .count = 2};
  EXPECT_FALSE(apply_level(wide, tagged(), calibration).front().covered) << "one point outside is enough";
  EXPECT_EQ(wide.channels[0].unit, "dBFS");

  auto const range = level_range(wide, tagged(), calibration);
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->from, 100e6);
  EXPECT_EQ(range->to, 400e6);
  EXPECT_FALSE(level_range(other, tagged(), calibration).has_value()) << "no curve for this antenna";
  EXPECT_FALSE(level_range(both, tagged(), calibration).has_value()) << "reads dBm already";
}

TEST(Level, ALevelOverTimeIsCorrectedAtTheReceivedFrequency) {
  LevelCalibration const calibration{.name = "a", .time = "", .source = "", .curves = {curve("", "")}};
  auto view = frame("s", {{"rf.frequency", 200e6}, {"gain.lna", 10.0}}, {"level"});
  auto const status = apply_level(view, tagged(), calibration);
  ASSERT_TRUE(status.front().covered) << status.front().why;
  EXPECT_NEAR(status.front().offset_db, 20, 1e-5);
  EXPECT_NEAR(levels(view, 0)[1], -30, 1e-4);
}

TEST(Level, TheToneIsTheHighestBinNearTheExpectedFrequencyAboveTheMedian) {
  device::Frame spectrum;
  spectrum.x = device::Axis{.points = device::Grid{.start = 0, .stop = 4, .count = 5}, .unit = "Hz"};
  spectrum.channels.push_back(device::Channel{.id = "rx[1]", .unit = "dBFS", .data = std::vector<float>{-10, -90, -30, -80, -85}});
  auto const tone = find_tone(spectrum, 2.2, 1);
  ASSERT_TRUE(tone.has_value());
  EXPECT_EQ(tone->peak_db, -30) << "the higher bin outside the window is not the tone";
  EXPECT_EQ(tone->floor_db, -80);
  EXPECT_FALSE(find_tone(spectrum, 10, 1).has_value());
  // A point without a value is no tone and takes no part in the floor.
  float const gap = std::numeric_limits<float>::quiet_NaN();
  spectrum.channels[0].data = std::vector<float>{-90, gap, -30, -80, -85};
  auto const holed = find_tone(spectrum, 1.5, 1);
  ASSERT_TRUE(holed.has_value());
  EXPECT_EQ(holed->peak_db, -30);
  EXPECT_EQ(holed->floor_db, -80); // of -90, -85, -80, -30
}

TEST(Level, TheGridIsEvenOverLogFrequency) {
  auto const grid = log_grid(10e6, 1000e6, 3);
  ASSERT_EQ(grid.size(), 3U);
  EXPECT_NEAR(grid[1], 100e6, 1);
  EXPECT_EQ(grid[2], 1000e6);
  EXPECT_NEAR(log_grid(10e6, 1000e6, 1).front(), 100e6, 1);
}

TEST(Level, AMidpointMissesByItsLargestDistanceFromTheLineBetweenItsNeighbours) {
  std::vector<GainTable> const low{{.element = "gain.lna", .hz = 1e7, .steps = {{0, -10}, {10, 0}}},
                                   {.element = "gain.pga", .hz = 1e7, .steps = {{5, 0}}}};
  std::vector<GainTable> const high{{.element = "gain.lna", .hz = 4e7, .steps = {{0, -14}, {10, 0}}}};
  // 0 dB of gain lies at -12 on the line and reads -13.5; the PGA and the value 20 have no line to miss
  std::vector<GainTable> const middle{{.element = "gain.lna", .hz = 2e7, .steps = {{0, -13.5}, {10, 0}, {20, 9}}},
                                      {.element = "gain.pga", .hz = 2e7, .steps = {{5, 7}}}};
  EXPECT_DOUBLE_EQ(gain_miss(low, middle, high), 1.5);
  EXPECT_DOUBLE_EQ(gain_miss({}, middle, high), 0);
}

TEST(Response, TheGainAgainstAReferenceIsInterpolatedAndUnknownOutsideIt) {
  std::vector<ResponseReading> const reference{{.x = 1e8, .in = -30, .out = -40}, {.x = 2e8, .in = -30, .out = -44}};
  auto const against = [&reference](double x_hz) { return gain_against(reference, {.x = x_hz, .in = -20, .out = -35}).value_or(-999); };
  EXPECT_NEAR(against(1.5e8), -3, 1e-9) << "-15 dB against -12 dB";
  EXPECT_NEAR(against(1e8), -5, 1e-9);
  EXPECT_NEAR(against(2e8), -1, 1e-9);
  EXPECT_EQ(against(3e8), -999);
  EXPECT_EQ(against(5e7), -999);
  EXPECT_FALSE(gain_against({}, {.x = 1e8}).has_value());
}

} // namespace
