#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

// With `max_input_level`.
device::Schema max_schema(bool tagged = true) {
  device::Schema out;
  if(tagged) {
    device::Parameter parameter;
    parameter.id = "max_input_level";
    parameter.type = device::Type::real;
    parameter.tag = "device.max_input_level";
    out.parameters = {parameter};
  }
  return out;
}

device::Values max_values(std::optional<double> max = 20.0) {
  device::Values values;
  if(max.has_value()) {
    values.emplace_back("max_input_level", device::Value{max.value()});
  }
  return values;
}

TEST(Measure, AChannelPowerIntegratesTheCellsInItsWindow) {
  // Two points 1 Hz apart own 0.5 Hz each: 10·log10(0.05 + 0.005) = −12.60 dBm; a window of no width reads its point and has no density; a window
  // without a point has no value and says so.
  Settings settings = measured_settings(spec_of("channel_power", R"({"start":0,"stop":1})"));
  Processor processor{settings};
  auto const result = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_EQ(result->measurement->id, "channel_power");
  EXPECT_EQ(result->measurement->unit, "dBm");
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -12.5964, 1e-3);
  ASSERT_TRUE(row(*result->measurement, "density").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "density").value, -12.5964, 1e-3); // over 1 Hz
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
  settings.measurement->fields["start"] = 1;
  settings.measurement->fields["stop"] = 1;
  processor.configure(settings);
  auto const one = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(one.has_value());
  ASSERT_TRUE(one->measurement->value.has_value());
  EXPECT_NEAR(*one->measurement->value, -20.0, 1e-5);
  EXPECT_FALSE(row(*one->measurement, "density").value.has_value()); // a window of no width has no density per Hz
  settings.measurement->fields["start"] = 5;
  settings.measurement->fields["stop"] = 9;
  processor.configure(settings);
  auto const empty = processor.process(measured({-10.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(empty.has_value());
  ASSERT_TRUE(empty->measurement.has_value());
  EXPECT_FALSE(empty->measurement->value.has_value());
  EXPECT_EQ(empty->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "no points in the window"}));
}

TEST(Measure, AChannelPowerOnAComplexChannelCarriesNoValue) {
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = spec_of("channel_power", R"({"start":0,"stop":1})");
  Processor processor{settings};
  auto const result = processor.process(complex_frame({{1, 1}, {2, 0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a real channel"});
}

TEST(Measure, TheMathAndMeasurementFieldsAreChecked) {
  // The math names, the trace's own number and the measurement's fields are refused.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T13";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""),
            "trace 1: math is not none or an operation -, +, * or / with T<n> or T<n>M<k>");
  settings.traces[0].math = "-T1";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: the math names its own trace");
  settings.traces[0].math = "+M1";
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""),
            "trace 1: math is not none or an operation -, +, * or / with T<n> or T<n>M<k>");
  for(auto const *const outside : {"T1", "MEM", "-T0", "-T1x", "-T1M", "-T1M0", "-T1M5", "-T1M1M1", "-"}) {
    settings.traces[0].math = outside;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""),
              "trace 1: math is not none or an operation -, +, * or / with T<n> or T<n>M<k>")
        << outside;
  }
  settings.traces[0].math = "";
  settings.measurement = spec_of("noise_temperature", R"({"start":0,"stop":1})");
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""),
            "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, phase_noise, noise_figure, sem, spurious, filter, "
            "compression, cable_loss, burst, gate or am");
  settings.measurement = spec_of("channel_power", R"({"start":2,"stop":1})");
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the channel's start is above its stop");
  settings.measurement = spec_of("channel_power", R"({"start":0,"stop":1})");
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}), std::nullopt);
  settings.measurement = spec_of("obw", R"({"start":0,"stop":1})");
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: unknown field start");
}

TEST(Measure, TheMeasurementSettingsOfEveryKindAreChecked) {
  Settings settings = mode(TraceMode::clear_write);
  auto const refused = [&settings](std::string const &id, char const *fields = "{}") {
    settings.measurement = spec_of(id, fields);
    return rfbench::measure::check(settings, {"trace[1]"}).value_or("");
  };
  EXPECT_EQ(refused("aclr"), "measurement: adjacent needs 1 to 4 rows");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1,"bandwidth":1},{"offset":2,"bandwidth":1},{"offset":3,"bandwidth":1},
                                           {"offset":4,"bandwidth":1},{"offset":5,"bandwidth":1}]})"),
            "measurement: adjacent needs 1 to 4 rows");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1,"bandwidth":0}]})"), "measurement: adjacent 1: bandwidth is not above 0");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1}]})"), "measurement: adjacent 1: bandwidth is missing");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1,"bandwidth":1,"unit":"W"}]})"), "measurement: adjacent 1: unit is not dBc or abs");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1,"bandwidth":1,"width":1}]})"), "measurement: adjacent 1: unknown field width");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[1]})"), "measurement: adjacent 1: is not an object");
  EXPECT_EQ(refused("aclr", R"({"adjacent":1})"), "measurement: adjacent is not an array");
  EXPECT_EQ(refused("obw", R"({"mode":"x"})"), "measurement: mode is not percent or db_down");
  EXPECT_EQ(refused("obw", R"({"percent":101})"), "measurement: percent is not within 0-100");
  for(auto const *none : {R"({"percent":0})", R"({"percent":100})"}) {
    EXPECT_EQ(refused("obw", none), "measurement: percent is not between 0 and 100") << none;
  }
  EXPECT_EQ(refused("gate", R"({"gate_start":2,"gate_stop":1})"), "measurement: gate_start is above gate_stop");
  EXPECT_EQ(refused("gate", R"({"gate_start":1,"gate_stop":1})"), "");
  EXPECT_EQ(refused("obw", R"({"db_down":0})"), "measurement: db_down is not above 0");
  EXPECT_EQ(refused("obw", R"({"limit":0})"), "measurement: limit is not above 0");
  EXPECT_EQ(refused("obw", R"({"limit":"1"})"), "measurement: limit is not a number");
  EXPECT_EQ(refused("obw", R"({"offset":1})"), "measurement: unknown field offset");
  EXPECT_EQ(refused("cnr", R"({"noise_bandwidth":0})"), "measurement: noise_bandwidth is not above 0");
  EXPECT_EQ(refused("cnr", R"({"stop":10,"noise_offset":0,"noise_bandwidth":4})"), "measurement: the noise band overlaps the carrier");
  EXPECT_EQ(refused("harmonics", R"({"count":1})"), "measurement: count is not within 2-10");
  EXPECT_EQ(refused("harmonics", R"({"count":11})"), "measurement: count is not within 2-10");
  EXPECT_EQ(refused("harmonics", R"({"count":2.5})"), "measurement: count is not within 2-10");
  EXPECT_EQ(refused("harmonics", R"({"window":-1})"), "measurement: window is not a number of at least 0");
  EXPECT_EQ(refused("toi", R"({"tone1":100})"), "measurement: toi needs both tones or none");
  EXPECT_EQ(refused("peak_table", R"({"peaks":0})"), "measurement: peaks is not within 1-100");
  EXPECT_EQ(refused("peak_table", R"({"peaks":101})"), "measurement: peaks is not within 1-100");
  EXPECT_EQ(refused("aclr", R"({"adjacent":[{"offset":1,"bandwidth":2}]})"), "");
  EXPECT_EQ(refused("obw", R"({"mode":"db_down","db_down":3,"limit":null})"), "");
  EXPECT_EQ(refused("cnr", R"({"stop":10,"noise_offset":20,"noise_bandwidth":4})"), "");
  EXPECT_EQ(refused("harmonics", R"({"count":10})"), "");
  EXPECT_EQ(refused("toi", R"({"tone1":100,"tone2":100})"), "measurement: the tones are equal");
  EXPECT_EQ(refused("toi", R"({"tone1":100,"tone2":200})"), "");
  EXPECT_EQ(refused("peak_table", R"({"peaks":100})"), "");
  EXPECT_EQ(refused("phase_noise", R"({"sides":"upper"})"), "measurement: sides is not both or better");
  EXPECT_EQ(refused("phase_noise", R"({"offsets":[{"offset":0}]})"), "measurement: offsets 1: offset is not above 0");
  EXPECT_EQ(refused("phase_noise", R"({"offsets":[{"offset":1,"limit":"a"}]})"), "measurement: offsets 1: limit is not a number");
  EXPECT_EQ(refused("phase_noise", R"({"int_start":10,"int_stop":5})"), "measurement: int_stop is not above int_start");
  EXPECT_EQ(refused("sem"), "measurement: segments needs 1 to 16 rows");
  EXPECT_EQ(refused("sem", R"({"segments":[{"start":1,"stop":2}]})"), "measurement: segments 1: level is missing");
  EXPECT_EQ(refused("sem", R"({"segments":[{"start":2,"stop":2,"level":0}]})"), "measurement: segments 1: start is not below stop");
  EXPECT_EQ(refused("sem", R"({"segments":[{"start":-1,"stop":2,"level":0}]})"), "measurement: segments 1: a distance from the carrier is below 0");
  EXPECT_EQ(refused("sem", R"({"segments":[{"from":"zero","side":"lower","start":1,"stop":2,"level":0}]})"),
            "measurement: segments 1: a side needs a distance from the carrier");
  EXPECT_EQ(refused("sem", R"({"segments":[{"from":"width","start":1,"stop":2,"level":0}]})"),
            "measurement: segments 1: channel widths need the channel width");
  EXPECT_EQ(refused("sem", R"({"stop":1,"segments":[{"from":"width","start":1,"stop":2,"level":0}]})"), "");
  EXPECT_EQ(refused("spurious"), "measurement: ranges needs 1 to 16 rows");
  EXPECT_EQ(refused("spurious", R"({"ranges":[{"start":2,"stop":1,"level":0}]})"), "measurement: ranges 1: start is not below stop");
  EXPECT_EQ(refused("spurious", R"({"ranges":[{"from":"width","start":1,"stop":2,"level":0}]})"),
            "measurement: ranges 1: channel widths need the channel width");
  EXPECT_EQ(refused("spurious", R"({"width":5,"ranges":[{"from":"width","start":1,"stop":2,"level":0}]})"), "");
}

TEST(Measure, AFlatNoiseFloorGivesTheChannelPowerAndItsDensity) {
  // −100 dBm in every 1 Hz over 9 Hz: −100 + 10·log10(9) dBm, a density of −100 dBm/Hz; the two end points count half.
  Processor processor{measured_settings(spec_of("channel_power", R"({"start":0,"stop":9})"))};
  auto const result = processor.process(measured(std::vector<float>(10, -100.0F), 0, 9), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -100.0 + (10.0 * std::log10(9.0)), 1e-9);
  ASSERT_TRUE(row(*result->measurement, "density").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "density").value, -100.0, 1e-9);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AWindowMoreThanHalfAPointPastTheSpanIsPartlyOutside) {
  Processor processor{measured_settings(spec_of("channel_power", R"({"start":0,"stop":9.7})"))};
  auto const result = processor.process(measured(std::vector<float>(10, -100.0F), 0, 9), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(std::ranges::contains(result->measurement->warnings, std::string{"the window is partly outside the span"}));
}

TEST(Measure, AnAclrReadsTheMainChannelAndBothAdjacentSides) {
  // 2 Hz bands on 1 Hz points (half, whole, half): every ratio is 10·log10(2·10⁻⁴ / 2·10⁻²) = −20 dBc.
  std::vector<float> levels(21, -100.0F);
  for(std::size_t const index : {5U, 6U, 7U, 13U, 14U, 15U}) {
    levels[index] = -40.0F;
  }
  for(std::size_t const index : {9U, 10U, 11U}) {
    levels[index] = -20.0F;
  }
  Processor processor{measured_settings(spec_of("aclr", R"({"adjacent":[{"offset":4,"bandwidth":2}],"start":9,"stop":11})"))};
  auto const result = processor.process(measured(levels), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -20.0, 1e-9); // the worst ratio
  auto const &measurement = *result->measurement;
  EXPECT_NEAR(row(measurement, "channel_power").value.value_or(0), 10.0 * std::log10(2 * 1e-2), 1e-3);
  for(auto const *const side : {"a1_lower", "a1_upper"}) {
    EXPECT_NEAR(row(measurement, side).value.value_or(0), 10.0 * std::log10(2e-4), 1e-3) << side;
    EXPECT_NEAR(row(measurement, std::string{side} + "_rel").value.value_or(0), -20.0, 1e-9) << side;
  }
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AnAclrBandWithoutPointsCarriesNoPowerAndAWarning) {
  // An adjacent channel outside the frame's x range carries no power or ratio, and the warning names its offset.
  Processor processor{measured_settings(spec_of("aclr", R"({"adjacent":[{"offset":20,"bandwidth":2}],"start":4,"stop":6})"))};
  auto const result = processor.process(measured(std::vector<float>(11, -20.0F), 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_TRUE(row(*result->measurement, "channel_power").value.has_value());
  EXPECT_EQ(row(*result->measurement, "a1_lower").reason, "outside the span");
  EXPECT_FALSE(row(*result->measurement, "a1_upper_rel").value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "adjacent channel A1 is outside the span"}));
}

TEST(Measure, AnAclrBandCutByTheSpanCarriesNoPower) {
  // The upper band 8…10 ends with the sweep and is measured, the lower one, −1…1, is only half in it.
  Processor processor{measured_settings(spec_of("aclr", R"({"adjacent":[{"offset":4.5,"bandwidth":2}],"start":3,"stop":6})"))};
  auto const result = processor.process(measured(std::vector<float>(11, -20.0F), 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(row(*result->measurement, "a1_lower").value.has_value());
  EXPECT_TRUE(row(*result->measurement, "a1_upper").value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "adjacent channel A1 is outside the span"}));
}

TEST(Measure, AnObwInPercentModeFindsTheRectanglesEdges) {
  // Cells 3.5…6.5 at −10 dBm over a −100 dBm floor: 0.5 % of the 3 Hz is left out at each end, 0.015 Hz.
  std::vector<float> levels(11, -100.0F);
  levels[4] = levels[5] = levels[6] = -10.0F;
  Processor processor{measured_settings(spec_of("obw"))};
  auto const result = processor.process(measured(levels, 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->unit, "Hz");
  EXPECT_NEAR(*result->measurement->value, 2.97, 1e-6);
  EXPECT_NEAR(*row(*result->measurement, "lower").value, 3.515, 1e-6);
  EXPECT_NEAR(*row(*result->measurement, "upper").value, 6.485, 1e-6);
  EXPECT_NEAR(*row(*result->measurement, "centre").value, 5.0, 1e-6);
  EXPECT_NEAR(*row(*result->measurement, "offset").value, 0.0, 1e-6);
}

TEST(Measure, AnObwInDbDownModeFindsTheRectanglesEdges) {
  // The points 3 and 7 stand exactly at the 3 dB down threshold: the bandwidth is 4 Hz.
  std::vector<float> levels(11, -100.0F);
  levels[3] = levels[7] = -13.0F;
  levels[4] = levels[5] = levels[6] = -10.0F;
  Processor processor{measured_settings(spec_of("obw", R"({"mode":"db_down","db_down":3})"))};
  auto const result = processor.process(measured(levels, 0, 10), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, 4.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "lower").value, 3.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "upper").value, 7.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "centre").value, 5.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "offset").value, 0.0, 1e-9);
}

TEST(Measure, AnObwWhosePeakSitsAtTheTraceEdgeCarriesNoValue) {
  // The highest point of a falling ramp is its first, so the level never falls 3 dB below it on the left side.
  std::vector<float> levels;
  levels.reserve(10);
  for(std::size_t index = 0; index < 10; ++index) {
    levels.push_back(static_cast<float>(-10 - (static_cast<int>(index) * 10)));
  }
  Processor processor{measured_settings(spec_of("obw", R"({"mode":"db_down","db_down":3})"))};
  auto const result = processor.process(measured(levels, 100, 109), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the level does not fall 3 dB on the lower side"});
}

TEST(Measure, AFlatFloorGivesTheCnrAndItsNoiseDensity) {
  // 4 Hz of 10⁻⁵ per Hz = −43.98 dBm in the carrier and in the noise band: C/N0 = −43.98 + 50, C/N = 0 dB.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{measured_settings(spec_of("cnr", R"({"start":0,"stop":4,"noise_offset":10,"noise_bandwidth":4})"))};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->measurement->unit, "dB");
  ASSERT_TRUE(row(*result->measurement, "carrier").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "carrier").value, 10.0 * std::log10(4e-5), 1e-3);
  ASSERT_TRUE(row(*result->measurement, "noise").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "noise").value, 10.0 * std::log10(4e-5), 1e-3);
  ASSERT_TRUE(row(*result->measurement, "density").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "density").value, -50.0, 1e-9);
  ASSERT_TRUE(row(*result->measurement, "cn0").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "cn0").value, (10.0 * std::log10(4e-5)) + 50.0, 1e-3);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, (10.0 * std::log10(4e-5)) + 50.0 - (10.0 * std::log10(4.0)), 1e-3);
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, TheNoiseFigureIsTheNoiseAboveThatOf50Ohm) {
  auto const figure = [](float level, double gain, std::optional<double> receiver) {
    auto const [tags, input] = cnr_case(std::vector<float>(15, level), "rms");
    nlohmann::json fields{{"start", 0}, {"stop", 14}, {"gain", gain}};
    if(receiver.has_value()) {
      fields["receiver_nf"] = *receiver;
    }
    Processor processor{measured_settings({.id = "noise_figure", .fields = fields})};
    return processor.process(input, tags, 1)->measurement.value();
  };
  EXPECT_NEAR(figure(-153.975F, 0, std::nullopt).value.value_or(0), 20, 1e-3);
  EXPECT_NEAR(figure(-153.975F, 15, std::nullopt).value.value_or(0), 5, 1e-3);
  // a receiver of 10 dB behind 10 dB of gain and 3 dB: F = 1.9953 + 9 / 10 = 2.8953
  EXPECT_NEAR(figure(static_cast<float>(-163.975 + (10 * std::log10(2.8953))), 10, 10).value.value_or(0), 3, 1e-3);
  EXPECT_EQ(figure(-180, 0, std::nullopt).warnings.back(), "below the noise of 50 ohm: check the level calibration and the gain");
}

TEST(Measure, TheCompressionPointIsWhereTheGainStaysBelow) {
  std::vector<std::pair<double, double>> points;
  for(int level = -30; level <= 0; ++level) {
    points.emplace_back(level, level + 10 - std::max(0.0, 0.5 * (level + 10))); // 0.5 dB per dB above -10 dBm
  }
  auto const found = rfbench::measure::compression_point(points, 1);
  ASSERT_TRUE(found.has_value());
  EXPECT_NEAR(found->gain_db, 10, 1e-9);
  EXPECT_NEAR(found->in, -8, 1e-9);
  EXPECT_NEAR(found->out, 1, 1e-9);
  points[12].second -= 3; // a single low point is no compression
  EXPECT_NEAR(rfbench::measure::compression_point(points, 1)->in, -8, 1e-9);
  EXPECT_FALSE(rfbench::measure::compression_point(points, 20).has_value());

  auto sweep = std::make_shared<Frame>(*frame({0}));
  std::vector<std::complex<float>> gain;
  gain.reserve(points.size());
  for(auto const &[level_in, level_out] : points) {
    gain.emplace_back(static_cast<float>(std::pow(10, (level_out - level_in) / 20)));
  }
  sweep->x = {.points = device::Grid{.start = -30, .stop = 0, .count = 31}, .unit = "dBm"};
  sweep->channels.front() = {.id = "s21", .unit = "", .data = std::move(gain)};
  Processor processor{measured_settings(spec_of("compression"))};
  auto const result = processor.process(sweep, schema(), 1);
  EXPECT_NEAR(result->measurement->value.value_or(0), -8, 1e-3);
  EXPECT_NEAR(row(*result->measurement, "level_out").value.value_or(0), 1, 1e-3);
  sweep->x.unit = "Hz";
  EXPECT_EQ(processor.process(sweep, schema(), 1)->measurement->warnings.front(), "not a power sweep");
}

TEST(Measure, AFilterReadsItsShapeItsEdgesAndItsLoss) {
  // 2 dB lost between `lower` and `upper`, 2 dB per MHz more outside.
  auto const swept = [](double lower, double upper) {
    auto sweep = std::make_shared<Frame>(*frame({0}));
    std::vector<std::complex<float>> gain;
    for(int megahertz = 0; megahertz <= 100; ++megahertz) {
      double const outside = std::max({lower - megahertz, megahertz - upper, 0.0});
      gain.emplace_back(0.0F, static_cast<float>(std::pow(10, -(2 + (2 * outside)) / 20)));
    }
    sweep->x = {.points = device::Grid{.start = 0, .stop = 100e6, .count = 101}, .unit = "Hz"};
    sweep->channels.front() = {.id = "s21", .unit = "", .data = std::move(gain)};
    return sweep;
  };
  Processor processor{measured_settings(spec_of("filter", R"({"db_down":2.5})"))};
  auto const measured = [&](std::shared_ptr<Frame> const &sweep) {
    auto const result = processor.process(sweep, schema(), 1);
    return result->measurement.value();
  };
  auto const band = measured(swept(40, 60));
  EXPECT_EQ(band.label, "Bandpass bandwidth");
  EXPECT_NEAR(row(band, "lower").value.value_or(0), 38.75e6, 10);
  EXPECT_NEAR(row(band, "upper").value.value_or(0), 61.25e6, 10);
  EXPECT_NEAR(band.value.value_or(0), 22.5e6, 10);
  EXPECT_NEAR(row(band, "centre").value.value_or(0), 50e6, 10);
  EXPECT_NEAR(row(band, "quality").value.value_or(0), 50 / 22.5, 1e-6);
  EXPECT_NEAR(row(band, "loss").value.value_or(0), 2, 1e-5);
  auto const low = measured(swept(0, 60));
  EXPECT_EQ(low.label, "Lowpass cutoff");
  EXPECT_NEAR(low.value.value_or(0), 61.25e6, 10);
  EXPECT_FALSE(row(low, "lower").value.has_value() || row(low, "quality").value.has_value());
  auto const high = measured(swept(40, 100));
  EXPECT_EQ(high.label, "Highpass cutoff");
  EXPECT_NEAR(high.value.value_or(0), 38.75e6, 10);
  auto const flat = measured(swept(0, 100));
  EXPECT_EQ(flat.reason, "the level does not fall 2.5 dB in the span");
  EXPECT_EQ(flat.warnings, std::vector<std::string>{"the level does not fall 2.5 dB in the span"});

  auto reflection = swept(40, 60);
  reflection->channels.front().id = "s11";
  EXPECT_EQ(measured(reflection).warnings.front(), "no trace of S21 or S12");
  auto power = swept(40, 60);
  power->x.unit = "dBm";
  EXPECT_EQ(measured(power).warnings.front(), "not a frequency sweep");
  auto dead = swept(40, 60);
  std::ranges::fill(std::get<std::vector<std::complex<float>>>(dead->channels.front().data), std::complex<float>{});
  EXPECT_EQ(measured(dead).warnings.front(), "nothing passes");
}

TEST(Measure, ACnrOnAHeldDetectorCarriesThePowersAndNoDensity) {
  // The peak detector has no noise correction: the density, C/N and C/N0 are left out and the warning names the detector.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "peak");
  Processor processor{measured_settings(spec_of("cnr", R"({"start":0,"stop":4,"noise_offset":10,"noise_bandwidth":4})"))};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(row(*result->measurement, "carrier").value.has_value());
  ASSERT_TRUE(row(*result->measurement, "noise").value.has_value());
  EXPECT_FALSE(row(*result->measurement, "density").value.has_value());
  EXPECT_FALSE(row(*result->measurement, "cn0").value.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings,
            (std::vector<std::string>{"no ENBW ratio, using 1", "a noise density needs the RMS or sample detector, not peak"}));
  EXPECT_TRUE(result->measurement->unsuited_detector);
}

TEST(Measure, ACnrWhoseNoiseBandHoldsNoPointsCarriesTheWarning) {
  // The noise band centred at x = 102 over the 0…14 span holds no point.
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{measured_settings(spec_of("cnr", R"({"start":0,"stop":4,"noise_offset":100,"noise_bandwidth":4})"))};
  auto const result = processor.process(input, tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(row(*result->measurement, "carrier").value.has_value());
  EXPECT_FALSE(row(*result->measurement, "noise").value.has_value());
  EXPECT_FALSE(row(*result->measurement, "density").value.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no ENBW ratio, using 1", "the noise band is outside the span"}));
}

TEST(Measure, TheHarmonicsReadThePeaksAndGiveTheThd) {
  // The fundamental at x = 10 (−20 dBm), the harmonics at −30, −40, −100 and −100 dBm: the THD of 10⁻¹ + 10⁻² + 2·10⁻⁸ is
  // 33.166 % or −9.586 dB.
  std::vector<float> levels(51, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  levels[30] = -40.0F;
  Processor processor{measured_settings(spec_of("harmonics"))};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_NEAR(row(measurement, "f0").x.value_or(0), 10.0, 1e-9);
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(*measurement.value, -20.0, 1e-5);
  EXPECT_NEAR(row(measurement, "h2").x.value_or(0), 20.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h2").value.value_or(0), -10.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h3").value.value_or(0), -20.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h4").value.value_or(0), -80.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h5").value.value_or(0), -80.0, 1e-9);
  EXPECT_TRUE(row(measurement, "h2").reason.empty());
  ASSERT_TRUE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_percent").value, 100.0 * std::sqrt(0.1 + 0.01 + 2e-8), 1e-2);
  ASSERT_TRUE(row(*result->measurement, "thd_db").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_db").value, 10.0 * std::log10(0.1 + 0.01 + 2e-8), 1e-3);
}

TEST(Measure, TheLineAtZeroHertzIsNoSignal) {
  std::vector<float> levels(51, -100.0F);
  levels[0] = 12.7F;
  levels[1] = 12.8F; // noise on its top
  levels[2] = -40.0F;
  levels[10] = -50.0F;
  levels[20] = -60.0F;
  auto settings = measured_settings(spec_of("harmonics"));
  settings.markers = {marker("m1", MarkerKind::peak)};
  Processor harmonics{settings};
  auto const found = harmonics.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(found.has_value() && found->measurement.has_value() && found->markers.size() == 1);
  EXPECT_EQ(row(*found->measurement, "f0").x, 10.0);
  EXPECT_EQ(found->markers.front().x, 10.0);
  Processor table{measured_settings(spec_of("peak_table"))};
  auto const peaks = table.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(peaks.has_value() && peaks->measurement.has_value());
  EXPECT_EQ(row(*peaks->measurement, "p1").x, 10.0);
  EXPECT_EQ(row(*peaks->measurement, "p2").x, 20.0);

  auto const above = harmonics.process(measured(levels, 5, 55), schema(), 1); // the sweep does not start at 0 Hz
  ASSERT_TRUE(above.has_value() && above->markers.size() == 1);
  EXPECT_LT(above->markers.front().x, 7.0);
}

// A sweep from 0 Hz whose line covers x = 0 and 1.
std::vector<float> with_line(std::size_t points) {
  std::vector<float> levels(points, -100.0F);
  levels[0] = 12.7F;
  levels[1] = 12.8F;
  return levels;
}

TEST(Measure, ARangeThatWasNotLookedAtHasNoVerdict) {
  auto levels = with_line(51);
  levels[20] = -30.0F;
  Processor processor{measured_settings(spec_of("spurious", R"({"exclude":5,"ranges":[
    {"start":0,"stop":1,"level":-40,"bandwidth":3},
    {"start":17,"stop":23,"level":-40},
    {"start":30.2,"stop":30.8,"level":-40},
    {"start":1,"stop":5,"level":-40},
    {"start":30,"stop":35,"level":-40},
    {"start":30,"stop":35,"level":-20}]})"))};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  auto const &out = *result->measurement;
  for(auto const &[id, why] : {std::pair{"range1", "hidden by the line at 0 Hz"}, std::pair{"range2", "excluded around the carrier"},
                               std::pair{"range3", "no points"}, std::pair{"range4", "partly hidden by the line at 0 Hz"}}) {
    EXPECT_FALSE(row(out, id).passed.has_value()) << id;
    EXPECT_EQ(row(out, id).reason, why);
  }
  EXPECT_TRUE(row(out, "range4").partial);
  // Held to the stricter limit of range 5.
  EXPECT_EQ(row(out, "range5").passed, true);
  EXPECT_EQ(row(out, "range6").passed, true);
  EXPECT_EQ(row(out, "range6").reason, "no spur");
  EXPECT_FALSE(out.passed.has_value());
}

TEST(Measure, AMaskSegmentInTheLineAtZeroHertzHasNoVerdict) {
  Processor processor{measured_settings(spec_of("sem", R"({"start":10,"stop":30,"segments":[
    {"from":"zero","start":0,"stop":1,"level":-40,"unit":"abs"},
    {"from":"zero","start":1,"stop":10,"level":-40,"unit":"abs"}]})"))};
  auto const result = processor.process(measured(with_line(51), 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  auto const &hidden = row(*result->measurement, "segment1");
  EXPECT_FALSE(hidden.passed.has_value());
  EXPECT_FALSE(hidden.margin.has_value());
  EXPECT_EQ(hidden.reason, "hidden by the line at 0 Hz");
  auto const &partly = row(*result->measurement, "segment2");
  EXPECT_FALSE(partly.passed.has_value());
  EXPECT_TRUE(partly.partial);
  EXPECT_EQ(partly.reason, "partly hidden by the line at 0 Hz");
  EXPECT_NEAR(partly.margin.value_or(0), 60.0, 1e-4);
}

// x = 100...200, the RBW 1: a bandwidth of 11 holds eleven points.
std::optional<rfbench::measure::MeasurementResult> measured_of(rfbench::measure::MeasurementSpec spec, std::vector<float> levels) {
  Processor processor{measured_settings(std::move(spec))};
  auto const result = processor.process(measured(std::move(levels), 100, 200), schema(), 1);
  return result.has_value() ? result->measurement : std::nullopt;
}

TEST(Measure, ABandwidthBesideTheExcludedCarrierDoesNotReadIt) {
  std::vector<float> levels(101, -100.0F);
  levels[50] = 0.0F; // the carrier at 150
  auto const out = measured_of(spec_of("spurious", R"({"exclude":5,"ranges":[{"start":100,"stop":200,"level":-40,"bandwidth":21}]})"), levels);
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(row(*out, "range1").reason, "no spur");
  EXPECT_EQ(row(*out, "range1").passed, true);
}

TEST(Measure, ABandwidthAtTheEndOfTheSpanIsReadInsideIt) {
  auto const out =
      measured_of(spec_of("spurious", R"({"exclude":0,"ranges":[{"start":190,"stop":200,"level":-45,"bandwidth":11}]})"), std::vector(101, -50.0F));
  ASSERT_TRUE(out.has_value());
  // The range is narrower than the bandwidth: all of it, 10 Hz of -50 dBm per Hz, at every point.
  EXPECT_NEAR(row(*out, "range1").value.value_or(0), -40.0, 1e-4);
}

TEST(Measure, AMaskSegmentIsJudgedAtEveryPoint) {
  auto const out = measured_of(spec_of("sem", R"({"start":140,"stop":160,"segments":[
    {"from":"zero","start":130.75,"stop":141.75,"level":-30,"bandwidth":11,"unit":"abs"},
    {"from":"zero","start":195,"stop":250,"level":-30,"bandwidth":11,"unit":"abs"}]})"),
                               std::vector(101, -50.0F));
  ASSERT_TRUE(out.has_value());
  EXPECT_NEAR(row(*out, "segment1").value.value_or(0), -50 + (10 * std::log10(11.0)), 1e-4);
  EXPECT_EQ(row(*out, "segment1").passed, true);
  // 5 Hz of it are in the span.
  EXPECT_NEAR(row(*out, "segment2").value.value_or(0), -50 + (10 * std::log10(5.0)), 1e-4);
  EXPECT_EQ(row(*out, "segment2").reason, "partly outside span");
}

TEST(Measure, AnUnevenNoiseFloorHoldsNoTones) {
  constexpr int points = 400;
  std::vector<float> levels;
  levels.reserve(points);
  for(int index = 0; index < points; ++index) { // an averaged floor that rises towards its end, as on a tinySA
    levels.push_back(-90.0F + (index % 3 == 0 ? 0.4F : 0.0F) + (index > 380 ? 4.0F : 0.0F) + (index == 390 || index == 395 ? 1.0F : 0.0F));
  }
  for(auto const &[id, why] : {std::pair{"harmonics", "no signal above the noise"}, std::pair{"toi", "no two tones above the noise"}}) {
    Processor processor{measured_settings(spec_of(id))};
    auto const result = processor.process(measured(levels, 100, 499), schema(), 1);
    ASSERT_TRUE(result.has_value() && result->measurement.has_value());
    EXPECT_FALSE(result->measurement->value.has_value()) << id;
    EXPECT_EQ(result->measurement->reason, why);
  }
}

TEST(Measure, AHarmonicOutsideTheSpanIsReportedAndNotGuessed) {
  // With the span to x = 25 the harmonics at 30, 40 and 50 lie outside it: the THD sums the one harmonic in the span.
  std::vector<float> levels(26, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  Processor processor{measured_settings(spec_of("harmonics"))};
  auto const result = processor.process(measured(levels, 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(row(*result->measurement, "h3").reason, "outside span");
  EXPECT_FALSE(row(*result->measurement, "h3").x.has_value());
  EXPECT_FALSE(row(*result->measurement, "h3").value.has_value());
  ASSERT_TRUE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_percent").value, 100.0 * std::sqrt(0.1), 1e-3);
}

TEST(Measure, NoHarmonicInTheSpanCarriesTheWarning) {
  // The fundamental at x = 40 over the span to 50: the harmonics 2…5 sit at 80…200, all outside it.
  std::vector<float> levels(51, -100.0F);
  levels[40] = -20.0F;
  Processor processor{measured_settings(spec_of("harmonics", R"({"fundamental":40,"count":5})"))};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -20.0, 1e-5);
  for(auto const *const id : {"h2", "h3", "h4", "h5"}) {
    EXPECT_EQ(row(*result->measurement, id).reason, "outside span") << id;
  }
  EXPECT_FALSE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no harmonics in the span"});
}

TEST(Measure, AGivenFundamentalOutsideTheSpanCarriesNoValue) {
  // The fundamental at x = 40 lies outside the span to 25.
  Processor processor{measured_settings(spec_of("harmonics", R"({"fundamental":40})"))};
  auto const result = processor.process(measured(std::vector<float>(26, -100.0F), 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_NEAR(row(*result->measurement, "f0").x.value_or(0), 40.0, 1e-9);
  EXPECT_EQ(row(*result->measurement, "h2").reason, "the fundamental is outside span");
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the fundamental is outside span"});
}

TEST(Measure, AtOiFindsTheTwoHighestTonesAndTheProducts) {
  // Tones at x = 110 (−20 dBm) and 120 (−25 dBm), products at 100 (−50) and 130 (−45): the lower TOI is −20 + (−25 + 50)/2 = −7.5 dBm,
  // the upper −25 + (−20 + 45)/2 = −12.5 dBm, the value their mean.
  std::vector<float> levels(31, -100.0F);
  levels[0] = -50.0F;
  levels[10] = -20.0F;
  levels[20] = -25.0F;
  levels[30] = -45.0F;
  Processor processor{measured_settings(spec_of("toi"))};
  auto const result = processor.process(measured(levels, 100, 130), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(row(*result->measurement, "tone1").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "tone1").x, 110.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone1").value, -20.0, 1e-5);
  EXPECT_NEAR(*row(*result->measurement, "tone2").x, 120.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone2").value, -25.0, 1e-5);
  ASSERT_TRUE(row(*result->measurement, "im3_lower").x.has_value());
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").x, 100.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").value, -50.0, 1e-5);
  ASSERT_TRUE(row(*result->measurement, "toi_lower").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "toi_lower").value, -7.5, 1e-3);
  ASSERT_TRUE(row(*result->measurement, "toi_upper").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "toi_upper").value, -12.5, 1e-3);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AGivenTonesReadTheProductsAtTwiceMinusThemselves) {
  // Tones at 120 and 140: the products are searched at 100 and 160, and the sides follow the tone on their own frequency.
  std::vector<float> levels(101, -100.0F);
  levels[0] = -50.0F;
  levels[20] = -20.0F;
  levels[40] = -25.0F;
  levels[60] = -45.0F;
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":120,"tone2":140})"))};
  auto const result = processor.process(measured(levels, 100, 200), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(row(*result->measurement, "tone1").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "tone1").x, 120.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone2").x, 140.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").x, 100.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "toi_lower").value, -7.5, 1e-3);
  EXPECT_NEAR(*row(*result->measurement, "im3_upper").x, 160.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "toi_upper").value, -12.5, 1e-3);
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AtOiWithBothProductsOutsideTheSpanCarriesNoValue) {
  // Tones at 10 and 90 over the span to 100 put both products, −70 and 170, outside it.
  std::vector<float> levels(101, -100.0F);
  levels[10] = -20.0F;
  levels[90] = -25.0F;
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":10,"tone2":90})"))};
  auto const result = processor.process(measured(levels, 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(row(*result->measurement, "im3_lower").reason, "outside span");
  EXPECT_EQ(row(*result->measurement, "im3_upper").reason, "outside span");
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"both IM3 products are outside span"});
}

TEST(Measure, AToneOutsideTheSpanCarriesNoValue) {
  // The tone at 150 lies outside the span to 100.
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":150,"tone2":20})"))};
  auto const result = processor.process(measured(std::vector<float>(101, -20.0F), 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the tone at 150 is outside span"});
}

TEST(Measure, AtOiOnAChannelWithFewerThanTwoPeaksCarriesNoValue) {
  std::vector<float> levels(5, -100.0F);
  levels[1] = -10.0F;
  Processor processor{measured_settings(spec_of("toi"))};
  auto const result = processor.process(measured(levels, 0, 4), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"fewer than two peaks"});
}

TEST(Measure, APeakTableListsTheHighestPeaksByTheExcursion) {
  // Three peaks at −10, −20 and −30 dBm; the table keeps the two highest, at the runs' middles.
  Processor processor{measured_settings(spec_of("peak_table", R"({"peaks":2})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(row(*result->measurement, "p1").x.value_or(0), 1.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p1").value.value_or(0), -10.0, 1e-5);
  EXPECT_NEAR(row(*result->measurement, "p2").x.value_or(0), 4.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p2").value.value_or(0), -20.0, 1e-5);
  EXPECT_EQ(result->measurement->art.marks.size(), 2U);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-5);
}

TEST(Measure, APeakTableThresholdLeavesThePeaksAtOrAboveIt) {
  // The −15 dBm threshold leaves the −10 dBm peak alone.
  Processor processor{measured_settings(spec_of("peak_table", R"({"threshold":-15})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->measurement->art.marks.size(), 1U);
  EXPECT_NEAR(row(*result->measurement, "p1").x.value_or(0), 1.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p1").value.value_or(0), -10.0, 1e-5);
}

TEST(Measure, AThresholdAboveEveryPeakCarriesTheWarning) {
  // Nothing reaches the 0 dBm threshold.
  Processor processor{measured_settings(spec_of("peak_table", R"({"peaks":2,"threshold":0.0})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_TRUE(result->measurement->art.marks.empty());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no peaks above the threshold"});
}

TEST(Measure, APlainUnitCarriesNotAPowerUnit) {
  Processor processor{measured_settings(spec_of("channel_power", R"({"start":0,"stop":1})"))};
  auto const result = processor.process(frame({-1.0F, -2.0F}, "A", 1, 0, 1, {{"rbw", 1000.0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a power unit"});
}

TEST(Measure, WithoutRbwTheMeasurementsCarryNoResult) {
  for(char const *const id : {"channel_power", "aclr", "obw", "harmonics", "toi", "peak_table"}) {
    auto spec = spec_of(id);
    if(std::string_view{id} == "aclr") {
      spec = spec_of(id, R"({"adjacent":[{"offset":1,"bandwidth":2}]})");
    }
    Processor processor{measured_settings(std::move(spec))};
    auto const result = processor.process(frame({-10.0F, -5.0F, -10.0F}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value()) << id;
    EXPECT_FALSE(result->measurement->value.has_value()) << id;
    EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the device reports no RBW"}) << id;
  }
}

TEST(Measure, TheInputWarningIsNearWithinTenDbAndOverAtOrAboveTheMaximum) {
  // `over` at or above the maximum, `near` within 10 dB below it.
  struct Case {
    double level;
    std::optional<rfbench::measure::InputState> state;
  };
  for(Case const test_case : {Case{.level = 25.0, .state = rfbench::measure::InputState::over},
                              Case{.level = 20.0, .state = rfbench::measure::InputState::over}, // at the maximum is over
                              Case{.level = 15.0, .state = rfbench::measure::InputState::near},
                              Case{.level = 10.0, .state = rfbench::measure::InputState::near}, // 10 dB below is still near
                              Case{.level = 9.9, .state = std::nullopt}, Case{.level = -40.0, .state = std::nullopt}}) {
    auto const warning = rfbench::measure::input_warning(*frame({static_cast<float>(test_case.level)}), max_schema(), max_values());
    if(test_case.state.has_value()) {
      ASSERT_TRUE(warning.has_value()) << test_case.level;
      EXPECT_EQ(warning->state, test_case.state.value()) << test_case.level;
      EXPECT_DOUBLE_EQ(warning->level, test_case.level) << test_case.level;
      EXPECT_DOUBLE_EQ(warning->max, 20.0) << test_case.level;
    } else {
      EXPECT_FALSE(warning.has_value()) << test_case.level;
    }
  }
}

TEST(Measure, TheInputWarningReadsTheHighestOfEveryDbmChannel) {
  // The highest `dBm` level counts, whatever channel it stands on.
  auto wide = std::make_shared<Frame>(*frame({-40.0F, 25.0F}));
  wide->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>{-30.0F, -35.0F}});
  auto const warning = rfbench::measure::input_warning(*wide, max_schema(), max_values());
  ASSERT_TRUE(warning.has_value());
  EXPECT_EQ(warning->state, rfbench::measure::InputState::over);
  EXPECT_DOUBLE_EQ(warning->level, 25.0);
}

TEST(Measure, TheInputWarningSkipsAPointWithoutAValueAndReadsEveryUnitOfPower) {
  float const gap = std::numeric_limits<float>::quiet_NaN();
  auto const holed = rfbench::measure::input_warning(*frame({gap, 25.0F}), max_schema(), max_values());
  ASSERT_TRUE(holed.has_value());
  EXPECT_DOUBLE_EQ(holed->level, 25.0);
  // 131.99 dBµV in 50 ohm are 25 dBm.
  auto const volts = rfbench::measure::input_warning(*frame({131.99F}, "dBµV"), max_schema(), max_values());
  ASSERT_TRUE(volts.has_value());
  EXPECT_EQ(volts->state, rfbench::measure::InputState::over);
  EXPECT_NEAR(volts->level, 25.0, 1e-4);
  EXPECT_FALSE(rfbench::measure::input_warning(*frame({200.0F}, "dBFS"), max_schema(), max_values()).has_value());
}

TEST(Measure, TheInputWarningIgnoresTheAnalyzersOwnLeakageAtZeroHertz) {
  auto limits = max_schema();
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.type = device::Type::real;
  rbw.tag = "spectrum.rbw";
  limits.parameters.push_back(rbw);
  device::Values const swept{{"rbw", device::Value{1.0}}};
  // points at 0, 1, 2 and 3 Hz with an RBW of 1 Hz
  EXPECT_FALSE(rfbench::measure::input_warning(*frame({25.0F, 22.0F, -40.0F, -40.0F}, "dBm", 1, 0, 0, swept), limits, max_values()).has_value());
  EXPECT_TRUE(rfbench::measure::input_warning(*frame({25.0F, 22.0F, 21.0F, -40.0F}, "dBm", 1, 0, 0, swept), limits, max_values()).has_value());
}

TEST(Measure, TheInputWarningIsNoneWithoutAMaximumOrADbmChannel) {
  // No tag, no value yet, or no number; and a level in another unit than `dBm` is skipped, not converted.
  auto const high = frame({25.0F});
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(false), max_values()).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(), device::Values{}).has_value());
  device::Values const text{{"max_input_level", device::Value{std::string{"20"}}}};
  EXPECT_FALSE(rfbench::measure::input_warning(*high, max_schema(), text).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*frame({25.0F}, "dBFS"), max_schema(), max_values()).has_value());
  EXPECT_FALSE(rfbench::measure::input_warning(*complex_frame({{1, 1}, {2, 0}}), max_schema(), max_values()).has_value());
  auto mixed = std::make_shared<Frame>(*frame({25.0F}, "dBFS"));
  mixed->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>{15.0F}});
  auto const warning = rfbench::measure::input_warning(*mixed, max_schema(), max_values());
  ASSERT_TRUE(warning.has_value()); // the `dBm` channel takes part although a `dBFS` one stands beside it
  EXPECT_DOUBLE_EQ(warning->level, 15.0);
}

TEST(Measure, AChannelPowersDensityIsOverItsWidthWhereverItSits) {
  Processor processor{measured_settings({.id = "channel_power", .fields = {{"start", 100}, {"stop", 102}}})};
  auto const out = processor.process(measured({-10, -20, -10}, 100, 102), schema(), 1).value().measurement.value();
  EXPECT_NEAR(row(out, "density").value.value_or(0), out.value.value() - (10.0 * std::log10(2.0)), 1e-6);
}

TEST(Measure, ACnrCorrectsTheNoiseByTheDetectorAndTheNoiseBandwidth) {
  // Carrier points at −30 dBm from 1000 Hz, five noise points at −60 dBm around 1012 Hz; the sample detector's mean over
  // points needs no correction.
  std::vector<float> levels(18, -90.0F);
  std::ranges::fill(levels.begin(), levels.begin() + 5, -30.0F);
  std::ranges::fill(levels.begin() + 10, levels.begin() + 15, -60.0F);
  auto const [tags, input] =
      with_prov(frame(levels, "dBm", 1, 1000, 1017), {.rbw = 1000.0, .enbw_ratio = 1.5, .detector = "sample", .device_trace_mode = ""});
  Processor processor{measured_settings({.id = "cnr", .fields = {{"start", 1000}, {"stop", 1004}, {"noise_offset", 10}, {"noise_bandwidth", 4}}})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  double const density = -60.0 - (10.0 * std::log10(1500.0));
  double const cn0 = (-30.0 + (10.0 * std::log10(4.0 / 1500.0))) - density; // the window starts the trace: 4 Hz
  EXPECT_NEAR(row(out, "density").value.value_or(0), density, 1e-2);
  EXPECT_NEAR(row(out, "cn0").value.value_or(0), cn0, 1e-2);
  EXPECT_NEAR(out.value.value(), cn0 - (10.0 * std::log10(4.0)), 1e-2);
}

TEST(Measure, ABandsPowerDoesNotDependOnHowCloseThePointsAre) {
  // −100 dBm in 1 kHz · 1.5: over 100 kHz that is −100 + 10·log10(100 / 1.5) = −81.76 dBm, whatever the spacing is.
  for(double const spacing : {1000.0, 500.0, 125.0}) {
    auto const count = static_cast<std::size_t>(300e3 / spacing) + 1;
    auto const [tags, input] = with_prov(frame(std::vector<float>(count, -100.0F), "dBm", 1, 0, 300e3),
                                         {.rbw = 1000.0, .enbw_ratio = 1.5, .detector = "rms", .device_trace_mode = ""});
    Processor processor{measured_settings({.id = "channel_power", .fields = {{"start", 100e3 + (spacing / 2)}, {"stop", 200e3 + (spacing / 2)}}})};
    auto const out = processor.process(input, tags, 1).value().measurement.value();
    EXPECT_NEAR(out.value.value(), -100.0 + (10.0 * std::log10(100.0 / 1.5)), 1e-4) << spacing;
    EXPECT_TRUE(out.warnings.empty()) << spacing;
  }
}

TEST(Measure, ABandPowerSaysThatPointsWiderThanTheRbwMissSignals) {
  auto const [tags, input] = with_prov(frame(std::vector<float>(11, -100.0F), "dBm", 1, 0, 100e3),
                                       {.rbw = 1000.0, .enbw_ratio = 1.0, .detector = "rms", .device_trace_mode = ""});
  Processor processor{measured_settings({.id = "channel_power", .fields = {{"start", 0}, {"stop", 50e3}}})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  EXPECT_EQ(out.warnings, std::vector<std::string>{"point spacing above RBW: a narrow signal between the points is missed"});
}

TEST(Measure, ACnrNoiseBandIsPlacedFromTheCarriersCentre) {
  Settings settings;
  settings.measurement =
      rfbench::measure::MeasurementSpec{.id = "cnr", .fields = {{"start", 100}, {"stop", 200}, {"noise_offset", 100}, {"noise_bandwidth", 50}}};
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "");
  for(double const offset : {60.0, -60.0}) {
    settings.measurement->fields["noise_offset"] = offset;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the noise band overlaps the carrier") << offset;
  }
}

TEST(Measure, AHarmonicIsSearchedUpToTheWindowsEdge) {
  Processor processor{measured_settings({.id = "harmonics", .fields = {{"fundamental", 100}, {"count", 2}, {"window", 10}}})};
  auto const input = std::make_shared<Frame>(*points_frame({100, 190, 200, 210, 300}, {0, -60, -50, -20, -60}));
  input->provenance = {{"rbw", 1000.0}};
  auto const out = processor.process(input, schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(row(out, "h2").x.value_or(0), 210.0);
  EXPECT_NEAR(row(out, "h2").value.value_or(0), -20.0, 1e-6);
}

TEST(Measure, ATraceWithExactlyTwoPeaksGivesBothTones) {
  Processor processor{measured_settings(spec_of("toi"))};
  auto const out = processor.process(measured({-60, -10, -60, -10, -60}), schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(row(out, "tone1").x.value_or(0), 1.0);
  EXPECT_DOUBLE_EQ(row(out, "tone2").x.value_or(0), 3.0);
}

TEST(Measure, AnObwEdgeIsTheFirstPointAtTheDbDownLevel) {
  auto const obw = [](std::vector<float> const &levels, rfbench::measure::MeasurementSpec const &spec) {
    Processor processor{measured_settings(spec)};
    return processor.process(measured(levels), schema(), 1).value().measurement.value();
  };
  auto const edges = obw({-30, -1, -3, 0, -3, -1, -30}, {.id = "obw", .fields = {{"mode", "db_down"}}});
  EXPECT_DOUBLE_EQ(row(edges, "lower").value.value_or(0), 2.0);
  EXPECT_DOUBLE_EQ(row(edges, "upper").value.value_or(0), 4.0);
  auto const open = obw({-30, 0, -1}, {.id = "obw", .fields = {{"mode", "db_down"}}});
  EXPECT_FALSE(open.value.has_value());
  EXPECT_EQ(open.warnings.size(), 1U);
  // A share of the total, whatever the total is.
  auto const faint = obw({-100, -50, -50, -50, -100}, spec_of("obw"));
  // Cells 0.5…3.5: 0.5 % of 3 Hz is 0.015 Hz.
  EXPECT_NEAR(row(faint, "lower").value.value_or(0), 0.515, 1e-4);
  EXPECT_NEAR(row(faint, "upper").value.value_or(0), 3.485, 1e-4);
}

TEST(Measure, ACnrOverACarrierWindowOfNoWidthHasADensityAndNoRatio) {
  auto const [tags, input] = cnr_case(std::vector<float>(15, -50.0F), "rms");
  Processor processor{measured_settings({.id = "cnr", .fields = {{"start", 2}, {"stop", 2}, {"noise_offset", 8}, {"noise_bandwidth", 4}}})};
  auto const out = processor.process(input, tags, 1).value().measurement.value();
  EXPECT_TRUE(row(out, "density").value.has_value());
  EXPECT_FALSE(out.value.has_value());
}

TEST(Measure, AnRbwOfZeroIsNoRbwAndAnEnbwRatioOfZeroIsNone) {
  auto const none = measurement_of(frame({-10, -20}, "dBm", 1, 0, 1, {{"rbw", 0.0}}), spec_of("channel_power", R"({"start":0,"stop":1})"));
  EXPECT_EQ(none.warnings, std::vector<std::string>{"the device reports no RBW"});
  auto const ratio =
      measurement_of(frame({-10, -20}, "dBm", 1, 0, 1, {{"rbw", 1.0}, {"enbw_ratio", 0.0}}), spec_of("channel_power", R"({"start":0,"stop":1})"));
  EXPECT_EQ(ratio.warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, AToiOfUnequalTonesIsTheSameOnBothSides) {
  // An intercept of +10 dBm: 2·(−10) − 16 − 2·10 = −56 dBm below the tones, 2·(−16) − 10 − 2·10 = −62 dBm above them.
  auto const toi = measurement_of(mask_trace({{40, -10.0F}, {60, -16.0F}, {20, -56.0F}, {80, -62.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(toi, "toi_lower").value.value_or(0), 10.0, 1e-3);
  EXPECT_NEAR(row(toi, "toi_upper").value.value_or(0), 10.0, 1e-3);
  EXPECT_NEAR(toi.value.value_or(0), 10.0, 1e-3);
}

TEST(Measure, AToiDoesNotTakeARippleOnAToneForTheOtherTone) {
  // The tone at 40 Hz reads -10, -10.2, -10.1 dBm; the second tone is the -14 dBm at 60 Hz.
  auto const result = measurement_of(mask_trace({{40, -10.0F}, {41, -10.2F}, {42, -10.1F}, {60, -14.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(result, "tone1").x.value_or(0), 40.0, 1e-9);
  EXPECT_NEAR(row(result, "tone2").x.value_or(0), 60.0, 1e-9);
}

TEST(Measure, AHarmonicAndAnIm3ProductAreSearchedAsFarAsTheirToneIsKnown) {
  // 3 MHz points: a 101.4 MHz carrier reads at 102, its 5th harmonic (507) is 3 MHz below 5 · 102.
  std::vector<float> levels(201, -90.0F);
  levels[34] = -10.0F;
  levels[169] = -40.0F;
  auto const harmonics = measurement_of(frame(levels, "dBm", 1, 0, 600e6, {{"rbw", 3e6}, {"detector", "rms"}}), spec_of("harmonics"));
  EXPECT_NEAR(row(harmonics, "h5").x.value_or(0), 507e6, 1);
  EXPECT_NEAR(row(harmonics, "h5").value.value_or(0), -30.0, 1e-5);
  // Tones at 40 and 60 Hz: the lower product is expected at 20 Hz and stands one point beside it.
  auto const toi = measurement_of(mask_trace({{40, -10.0F}, {60, -10.0F}, {21, -40.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(toi, "im3_lower").x.value_or(0), 21.0, 1e-9);
}

TEST(Measure, ADensityOfATraceInWattsOrVoltsIsADecibelUnit) {
  for(auto const &[unit, density] : {std::pair{"W", "dBW/Hz"}, std::pair{"V", "dBV/Hz"}, std::pair{"dBm", "dBm/Hz"}}) {
    Processor processor{measured_settings(spec_of("channel_power", R"({"start":0,"stop":1})"))};
    auto const result = processor.process(frame({1e-3F, 1e-3F}, unit, 1, 0, 1, {{"rbw", 1.0}}), schema(), 1);
    ASSERT_TRUE(result.has_value() && result->measurement.has_value());
    EXPECT_EQ(row(*result->measurement, "density").unit, density);
  }
}

TEST(Measure, AHarmonicInNoiseOfOneLevelIsReadAtItsOwnFrequency) {
  // 10 Hz points, the fundamental at 200 Hz: H3 is searched 15 Hz around 600 Hz, where every point reads -100 dBm.
  std::vector<float> levels(101, -100.0F);
  levels[20] = -50.0F;
  auto const result = measurement_of(frame(levels, "dBm", 1, 0, 1000, {{"rbw", 10.0}}), spec_of("harmonics", R"({"count":3})"));
  EXPECT_NEAR(row(result, "h3").x.value_or(0), 600.0, 1e-9);
}

TEST(Measure, CompressionReadsAPowerSweepFromHighToLow) {
  // 10 dB of gain up to -10 dBm, then 0.5 dB less per dB: 1 dB of compression at -8 dBm.
  auto sweep = std::make_shared<Frame>(*frame({0}));
  std::vector<std::complex<float>> gain;
  for(int level = 0; level >= -30; --level) {
    gain.emplace_back(static_cast<float>(std::pow(10, (10 - (0.5 * std::max(level + 10, 0))) / 20)));
  }
  sweep->x = {.points = device::Grid{.start = 0, .stop = -30, .count = 31}, .unit = "dBm"};
  sweep->channels.front() = {.id = "s21", .unit = "", .data = std::move(gain)};
  Processor processor{measured_settings(spec_of("compression"))};
  EXPECT_NEAR(processor.process(sweep, schema(), 1).value().measurement.value().value.value_or(0), -8, 1e-3);
}

} // namespace
