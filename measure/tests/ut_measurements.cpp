// One row per measurement: right values, units, level offset, gaps, the window outside the span, and stability on noise.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/measure.hpp"

namespace {

using rfbench::device::Frame;
using rfbench::measure::MeasurementResult;
using rfbench::measure::MeasurementSpec;
using rfbench::measure::Processor;
using rfbench::measure::Settings;
using rfbench::measure::TraceMode;
namespace device = rfbench::device;

enum class Domain : std::uint8_t { spectrum, zero_span, s21, s11, power_sweep };

constexpr std::size_t points = 1001; // one per Hz over 0-1000 Hz, one per ms over 0-1 s, at an RBW and ENBW of 1
constexpr double floor_dbm = -100;

device::Schema tags() {
  device::Schema out;
  for(auto const &[id, tag] : {std::pair{"rbw", "spectrum.rbw"}, std::pair{"enbw", "spectrum.enbw_ratio"}, std::pair{"det", "spectrum.detector"}}) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = tag;
    parameter.type = std::string{id} == "det" ? device::Type::choice : device::Type::real;
    if(parameter.type == device::Type::choice) {
      parameter.choices = {{.id = "rms", .label = "RMS", .tag_value = "rms"}};
    }
    out.parameters.push_back(std::move(parameter));
  }
  return out;
}

double dbm_at(double at_x) { return floor_dbm + (0 * at_x); }

using Levels = std::function<double(double)>;   // dBm at x
using Response = std::function<double(double)>; // S in dB at x

std::pair<double, double> axis_of(Domain domain) {
  switch(domain) {
  case Domain::zero_span:
    return {0, 1};
  case Domain::power_sweep:
    return {-30, 0};
  default:
    return {0, 1000};
  }
}

std::size_t count_of(Domain domain) { return domain == Domain::power_sweep ? 31 : points; }

double x_at(Domain domain, std::size_t point) {
  auto const [low, high] = axis_of(domain);
  return low + ((high - low) * static_cast<double>(point) / static_cast<double>(count_of(domain) - 1));
}

std::shared_ptr<Frame> empty_frame(Domain domain, std::uint64_t sequence) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const [low, high] = axis_of(domain);
  std::string const x_unit = domain == Domain::zero_span ? "s" : "Hz";
  out->x = device::Axis{.points = device::Grid{.start = low, .stop = high, .count = static_cast<std::uint32_t>(count_of(domain))},
                        .unit = domain == Domain::power_sweep ? "dBm" : x_unit};
  out->provenance = {{"rbw", 1.0}, {"enbw", 1.0}, {"det", std::string{"rms"}}};
  return out;
}

double in_unit(double dbm, std::string const &unit) {
  double const watt = std::pow(10.0, (dbm - 30) / 10);
  if(unit == "W") {
    return watt;
  }
  return unit == "V" ? std::sqrt(watt * 50) : dbm;
}

// The dB value of a level or density in `unit` as dBm.
double as_dbm(double value, std::string const &unit) {
  if(unit == "W") {
    return (10 * std::log10(value)) + 30;
  }
  return unit == "V" ? (20 * std::log10(value)) - (10 * std::log10(50.0)) + 30 : value;
}

double db_shift(std::string const &unit) {
  if(unit == "W") {
    return 30;
  }
  return unit == "V" ? 30 - (10 * std::log10(50.0)) : 0;
}

std::shared_ptr<Frame const> real_frame(Domain domain, std::vector<double> const &dbm, std::string const &unit = "dBm", std::uint64_t sequence = 1) {
  auto out = empty_frame(domain, sequence);
  std::vector<float> values;
  values.reserve(dbm.size());
  for(double const level : dbm) {
    values.push_back(static_cast<float>(in_unit(level, unit)));
  }
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = unit, .data = std::move(values)});
  return out;
}

std::shared_ptr<Frame const> complex_frame(Domain domain, std::vector<std::complex<float>> values, std::uint64_t sequence = 1) {
  auto out = empty_frame(domain, sequence);
  out->channels.push_back(device::Channel{.id = domain == Domain::s11 ? "s11" : "s21", .unit = "", .data = std::move(values)});
  return out;
}

bool is_vna(Domain domain) { return domain == Domain::s21 || domain == Domain::s11 || domain == Domain::power_sweep; }

std::vector<double> sampled(Domain domain, Levels const &levels) {
  std::vector<double> out(count_of(domain));
  for(std::size_t point = 0; point < out.size(); ++point) {
    out[point] = levels(x_at(domain, point));
  }
  return out;
}

std::shared_ptr<Frame const> clean_frame(Domain domain, Levels const &levels, std::string const &unit = "dBm") {
  if(!is_vna(domain)) {
    return real_frame(domain, sampled(domain, levels), unit);
  }
  std::vector<std::complex<float>> values;
  for(double const level : sampled(domain, levels)) {
    values.emplace_back(static_cast<float>(std::pow(10.0, level / 20)), 0.0F);
  }
  return complex_frame(domain, std::move(values));
}

MeasurementResult run(MeasurementSpec const &spec, std::shared_ptr<Frame const> const &input, double level_offset = 0) {
  Settings settings;
  settings.measurement = spec;
  settings.level_offset = level_offset;
  Processor processor{settings};
  auto const result = processor.process(input, tags(), 1);
  return result.has_value() && result->measurement.has_value() ? *result->measurement : MeasurementResult{};
}

double value_of(std::optional<double> const &field) { return field.value_or(std::numeric_limits<double>::quiet_NaN()); }

// GCC wants an initializer on every member a designated initialization leaves out.
// NOLINTBEGIN(readability-redundant-member-init)
struct Row {
  std::string id;
  Domain domain = Domain::spectrum;
  MeasurementSpec spec = {};
  Levels levels = {};                                                               // the signal put in: dBm, or |S| in dB
  std::function<void(MeasurementResult const &)> truth = {};                        // against what follows from `levels`
  std::function<std::vector<double>(MeasurementResult const &)> levels_out = {};    // levels in the trace's unit
  std::function<std::vector<double>(MeasurementResult const &)> densities_out = {}; // dB of the unit
  std::function<std::vector<double>(MeasurementResult const &)> ratios_out = {};    // independent of unit and offset
  bool linear_units = true;                                                         // works on W and V traces
  double gap_at = 500;                                                              // a NaN point, x
  std::string gap_warning = "the trace has points without a value";                 // "" when the point is just skipped
  std::optional<MeasurementSpec> outside = std::nullopt;                            // a window the sweep does not hold
  std::string outside_warning = {};                                                 // in a warning or a reason
  double scatter = 1.5;                                                             // of the value over frames of averaged noise
  std::vector<double> gates = {};                                                   // strengths that put a signal of the row at a gate
};
// NOLINTEND(readability-redundant-member-init)

Levels flat() { return dbm_at; }

/** The floor with single points at the given levels. */
Levels tones(std::vector<std::pair<double, double>> const &spots, double floor = floor_dbm) {
  return [spots, floor](double at_x) {
    for(auto const &[where, level] : spots) {
      if(std::abs(at_x - where) < 0.5) {
        return level;
      }
    }
    return floor;
  };
}

Levels block(double from, double upto, double inside, double outside) {
  return [=](double at_x) { return at_x >= from && at_x <= upto ? inside : outside; };
}

/** On for 20 ms from 40 ms of each 100 ms, the last period cut off. */
double burst_levels(double at_x) {
  long const millisecond = std::lround(at_x * 1000);
  long const in_period = millisecond % 100;
  return millisecond < 1000 && in_period >= 40 && in_period < 60 ? -20 : -60;
}

std::vector<Row> rows() {
  std::vector<Row> out;
  auto const none = [](MeasurementResult const &) { return std::vector<double>{}; };
  auto const value = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value)}; };

  // 100 points of -100 dBm in 100 Hz: -100 + 20 dB.
  out.push_back({.id = "channel_power",
                 .spec = {.id = "channel_power", .start = 99.5, .stop = 199.5},
                 .levels = flat(),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), -80, 1e-4); // float levels
                       EXPECT_NEAR(value_of(result.density), -100, 1e-4);
                     },
                 .levels_out = value,
                 .densities_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.density)}; },
                 .ratios_out = none,
                 .gap_at = 150,
                 .outside = MeasurementSpec{.id = "channel_power", .start = -200, .stop = 100},
                 .outside_warning = "the window is partly outside the span"});

  // The main channel 40 dB above the adjacent ones, 100 Hz each.
  out.push_back({.id = "aclr",
                 .spec = {.id = "aclr", .start = 399.5, .stop = 499.5, .adjacent = {{.offset = 200, .bandwidth = 100}}},
                 .levels = block(399.6, 499.4, -60, floor_dbm),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), -40, 1e-4);
                       ASSERT_EQ(result.adjacent.size(), 1U);
                       EXPECT_NEAR(value_of(result.adjacent[0].lower_power), -80, 1e-4);
                       EXPECT_NEAR(value_of(result.adjacent[0].upper_power), -80, 1e-4);
                       EXPECT_NEAR(value_of(result.adjacent[0].lower_ratio), -40, 1e-4);
                       EXPECT_NEAR(value_of(result.adjacent[0].upper_ratio), -40, 1e-4);
                     },
                 .levels_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.value), value_of(result.adjacent.at(0).lower_power),
                                                  value_of(result.adjacent.at(0).upper_power)};
                     },
                 .densities_out = none,
                 .ratios_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.adjacent.at(0).lower_ratio), value_of(result.adjacent.at(0).upper_ratio)};
                     },
                 .gap_at = 250,
                 .outside = MeasurementSpec{.id = "aclr", .start = 399.5, .stop = 499.5, .adjacent = {{.offset = 600, .bandwidth = 100}}},
                 .outside_warning = "adjacent channel A1 is outside the span"});

  // 200 points alike, 400-599 Hz: 1.05 % of the power on each side is 2.1 points.
  out.push_back({.id = "obw",
                 .spec = {.id = "obw", .percent = 97.9},
                 .levels = block(400, 599, -20, -200),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_DOUBLE_EQ(value_of(result.lower), 402);
                       EXPECT_DOUBLE_EQ(value_of(result.upper), 597);
                       EXPECT_DOUBLE_EQ(value_of(result.value), 195);
                       EXPECT_DOUBLE_EQ(value_of(result.centre), 499.5);
                       EXPECT_DOUBLE_EQ(value_of(result.offset), -0.5);
                     },
                 .levels_out = none,
                 .densities_out = none,
                 .ratios_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.value), value_of(result.lower), value_of(result.upper)};
                     },
                 .scatter = 5}); // Hz, noise only: the edges of 98 % of the noise

  // A -30 dBm carrier in 1 Hz over -100 dBm/Hz: C/N0 = C/N = 70 dB.
  out.push_back({.id = "cnr",
                 .spec = {.id = "cnr", .start = 499.5, .stop = 500.5, .noise_offset = 200, .noise_bandwidth = 100},
                 .levels = tones({{500, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), 70, 1e-4);
                       EXPECT_NEAR(value_of(result.cn0), 70, 1e-4);
                       EXPECT_NEAR(value_of(result.carrier), -30, 1e-4);
                       EXPECT_NEAR(value_of(result.density), -100, 1e-4);
                     },
                 .levels_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.carrier), value_of(result.noise)}; },
                 .densities_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.density)}; },
                 .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.cn0)}; },
                 .gap_at = 700,
                 .outside = MeasurementSpec{.id = "cnr", .start = 499.5, .stop = 500.5, .noise_offset = 600, .noise_bandwidth = 100},
                 .outside_warning = "the noise band is outside the span"});

  // -153.975 dBm/Hz is 20 dB above 290 K; with 15 dB of gain in front 5 dB are the receiver's.
  out.push_back(
      {.id = "noise_figure",
       .spec = {.id = "noise_figure", .start = 100, .stop = 200, .gain = 15},
       .levels = [](double) { return -153.975; },
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.value), 5, 1e-4);
             EXPECT_NEAR(value_of(result.density), -153.975, 1e-4);
           },
       .levels_out = none,
       .densities_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.density), value_of(result.value)}; },
       .ratios_out = none,
       .linear_units = false,
       .gap_at = 150,
       .outside = MeasurementSpec{.id = "noise_figure", .start = 2000, .stop = 3000},
       .outside_warning = "no points in the window"});

  out.push_back({.id = "harmonics",
                 .spec = {.id = "harmonics", .count = 3},
                 .levels = tones({{100, -10}, {200, -40}, {300, -50}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), -10, 1e-4);
                       EXPECT_DOUBLE_EQ(value_of(result.fundamental_x), 100);
                       ASSERT_EQ(result.harmonics.size(), 2U);
                       EXPECT_NEAR(value_of(result.harmonics[0].level), -30, 1e-4);
                       EXPECT_NEAR(value_of(result.harmonics[1].level), -40, 1e-4);
                       EXPECT_FALSE(result.harmonics[0].at_most);
                       EXPECT_NEAR(value_of(result.thd_percent), 100 * std::sqrt(1.1e-3), 1e-4);
                       EXPECT_NEAR(value_of(result.thd_db), 10 * std::log10(1.1e-3), 1e-4);
                     },
                 .levels_out = value,
                 .densities_out = none,
                 .ratios_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.harmonics.at(0).level), value_of(result.harmonics.at(1).level),
                                                  value_of(result.thd_db)};
                     },
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = MeasurementSpec{.id = "harmonics", .fundamental = 2000, .count = 3},
                 .outside_warning = "the fundamental is outside span",
                 .gates = {4, 40, 50}}); // the fundamental, then the harmonics 30 and 40 dB below it

  // Tones of -20 dBm, products of -80 dBm: TOI = -20 + 60 / 2.
  out.push_back({.id = "toi",
                 .spec = {.id = "toi"},
                 .levels = tones({{400, -20}, {500, -20}, {300, -80}, {600, -80}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), 10, 1e-4);
                       EXPECT_FALSE(result.at_least);
                       EXPECT_DOUBLE_EQ(value_of(result.tone1_x), 400);
                       EXPECT_DOUBLE_EQ(value_of(result.tone2_x), 500);
                       EXPECT_NEAR(value_of(result.tone1_power), -20, 1e-4);
                       EXPECT_NEAR(value_of(result.im3_lower.power), -80, 1e-4);
                       EXPECT_NEAR(value_of(result.im3_lower.toi), 10, 1e-4);
                       EXPECT_NEAR(value_of(result.im3_upper.toi), 10, 1e-4);
                     },
                 .levels_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.value), value_of(result.tone1_power), value_of(result.tone2_power),
                                                  value_of(result.im3_lower.power), value_of(result.im3_lower.toi)};
                     },
                 .densities_out = none,
                 .ratios_out = none,
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = MeasurementSpec{.id = "toi", .tone1 = 400, .tone2 = 2000},
                 .outside_warning = "the tone at 2000 is outside span",
                 .gates = {4, 70}}); // the tones, then the products 60 dB below them

  out.push_back({.id = "peak_table",
                 .spec = {.id = "peak_table"},
                 .levels = tones({{100, -20}, {300, -40}, {500, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       ASSERT_EQ(result.peaks.size(), 3U);
                       EXPECT_DOUBLE_EQ(result.peaks[0].x, 100);
                       EXPECT_DOUBLE_EQ(result.peaks[1].x, 500);
                       EXPECT_DOUBLE_EQ(result.peaks[2].x, 300);
                       EXPECT_NEAR(result.peaks[1].y, -30, 1e-4);
                       EXPECT_NEAR(value_of(result.value), -20, 1e-4);
                       EXPECT_NEAR(value_of(result.threshold), -100, 1e-4); // a floor without scatter
                     },
                 .levels_out =
                     [](MeasurementResult const &result) {
                       return std::vector<double>{value_of(result.value), result.peaks.at(0).y, result.peaks.at(2).y, value_of(result.threshold)};
                     },
                 .densities_out = none,
                 .ratios_out = none,
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .gates = {4, 14, 24}});

  // 20 ms on every 100 ms; the threshold 3 dB below the peak is half its power, halfway between two samples.
  out.push_back(
      {.id = "burst",
       .domain = Domain::zero_span,
       .spec = {.id = "burst"},
       .levels = burst_levels,
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.value), -20, 1e-4);
             EXPECT_NEAR(value_of(result.off_level), -60, 0.05); // the edges' samples
             EXPECT_NEAR(value_of(result.period), 0.1, 1e-9);
             EXPECT_NEAR(value_of(result.width), 0.02, 1e-5);
             EXPECT_NEAR(value_of(result.duty_cycle), 20, 0.01);
             EXPECT_NEAR(value_of(result.rise_time), 0.0008, 1e-6); // 10-90 % of one sample's step
             EXPECT_NEAR(value_of(result.fall_time), 0.0008, 1e-6);
             EXPECT_EQ(result.on_periods.size(), 10U);
           },
       .levels_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.off_level)}; },
       .densities_out = none,
       .ratios_out =
           [](MeasurementResult const &result) {
             return std::vector<double>{value_of(result.width), value_of(result.period), value_of(result.duty_cycle)};
           },
       .gap_at = 0.5});

  out.push_back(
      {.id = "gate",
       .domain = Domain::zero_span,
       .spec = {.id = "gate", .gate_start = 0.0395, .gate_stop = 0.0595},
       .levels = burst_levels,
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.value), -20, 1e-4);
             EXPECT_NEAR(value_of(result.peak), -20, 1e-4);
             EXPECT_NEAR(value_of(result.min), -20, 1e-4);
           },
       .levels_out =
           [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.peak), value_of(result.min)}; },
       .densities_out = none,
       .ratios_out = none,
       .gap_at = 0.05,
       .outside = MeasurementSpec{.id = "gate", .gate_start = 2, .gate_stop = 3},
       .outside_warning = "no points in the gate"});

  // The voltage envelope 1 + 0.5 cos at 10 Hz: m = 50 %.
  out.push_back(
      {.id = "am",
       .domain = Domain::zero_span,
       .spec = {.id = "am"},
       .levels = [](double at_x) { return -20 + (20 * std::log10(1 + (0.5 * std::cos(2 * std::numbers::pi * 10 * at_x)))); },
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.value), 50, 1e-3);
             EXPECT_NEAR(value_of(result.frequency), 10, 1e-3);
             EXPECT_NEAR(value_of(result.vmax), -20 + (20 * std::log10(1.5)), 1e-4);
             EXPECT_NEAR(value_of(result.vmin), -20 + (20 * std::log10(0.5)), 1e-4);
           },
       .levels_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.vmax), value_of(result.vmin)}; },
       .densities_out = none,
       .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.frequency)}; },
       .gap_at = 0.5,
       .scatter = 5}); // %, the extremes of the noise

  // A -10 dBm carrier over a -90 dBm/Hz pedestal 200 Hz each side: L = -80 dBc/Hz.
  out.push_back(
      {.id = "phase_noise",
       .spec = {.id = "phase_noise", .offsets = {10, 100}},
       .levels =
           [](double at_x) {
             double const offset = std::abs(at_x - 500);
             if(offset < 0.5) {
               return -10;
             }
             return offset <= 200 ? -90 : -110;
           },
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_DOUBLE_EQ(value_of(result.fundamental_x), 500);
             EXPECT_NEAR(value_of(result.carrier), -10, 1e-4);
             ASSERT_EQ(result.noise_points.size(), 2U);
             EXPECT_NEAR(value_of(result.noise_points[0].level), -80, 1e-4);
             EXPECT_NEAR(value_of(result.noise_points[1].level), -80, 1e-4);
             EXPECT_FALSE(result.noise_points[0].at_most);
             EXPECT_NEAR(value_of(result.value), -80, 1e-4);
           },
       .levels_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.carrier)}; },
       .densities_out = none,
       .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.jitter_deg)}; },
       .gap_at = 700,
       .outside = MeasurementSpec{.id = "phase_noise", .offsets = {2000}},
       .outside_warning = "outside span",
       .scatter = 2});

  // A carrier of 101 points at -30 dBm; the mask at -50 dBc over -100 dBm leaves 100 - 80 + 10 log10(101) dB.
  double const channel = -30 + (10 * std::log10(101.0));
  out.push_back(
      {.id = "sem",
       .spec = {.id = "sem", .start = 449.5, .stop = 550.5, .segments = {{.start = 100, .stop = 200, .dbc = -50}}},
       .levels = block(450, 550, -30, floor_dbm),
       .truth =
           [channel](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.carrier), channel, 1e-4);
             ASSERT_EQ(result.segments.size(), 1U);
             EXPECT_NEAR(value_of(result.segments[0].limit), channel - 50, 1e-4);
             EXPECT_NEAR(value_of(result.segments[0].level), floor_dbm, 1e-4);
             EXPECT_NEAR(value_of(result.value), channel - 50 - floor_dbm, 1e-4);
             EXPECT_TRUE(result.passed.value_or(false));
           },
       .levels_out =
           [](MeasurementResult const &result) { return std::vector<double>{value_of(result.carrier), value_of(result.segments.at(0).level)}; },
       .densities_out = none,
       .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value)}; },
       .linear_units = false,
       .gap_at = 700,
       .outside = MeasurementSpec{.id = "sem", .start = 449.5, .stop = 550.5, .segments = {{.start = 600, .stop = 700, .dbc = -50}}},
       .outside_warning = "outside span",
       .scatter = 2});

  // A -30 dBm spur at the third harmonic over a -40 dBm limit.
  out.push_back({.id = "spurious",
                 .spec = {.id = "spurious", .ranges = {{.start = 200, .stop = 400, .limit = -40}}},
                 .levels = tones({{100, -10}, {300, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       ASSERT_EQ(result.spurs.size(), 1U);
                       EXPECT_DOUBLE_EQ(result.spurs[0].x, 300);
                       EXPECT_NEAR(result.spurs[0].level, -30, 1e-4);
                       EXPECT_NEAR(result.spurs[0].margin, -10, 1e-4);
                       EXPECT_EQ(result.spurs[0].harmonic, 3U);
                       EXPECT_FALSE(result.passed.value_or(true));
                     },
                 .levels_out = [](MeasurementResult const &result) { return std::vector<double>{result.spurs.at(0).level}; },
                 .densities_out = none,
                 .ratios_out = none,
                 .linear_units = false,
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = MeasurementSpec{.id = "spurious", .ranges = {{.start = 200, .stop = 4000, .limit = -40}}},
                 .outside_warning = "range 1 is partly outside span",
                 .gates = {74}}); // the spur at its limit less the margin

  // 10 dB of gain up to -10 dBm, then half a dB less per dB: 1 dB down at -8 dBm.
  out.push_back({.id = "compression",
                 .domain = Domain::power_sweep,
                 .spec = {.id = "compression"},
                 .levels = [](double at_x) { return at_x <= -10 ? 10 : 10 - (0.5 * (at_x + 10)); },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(value_of(result.value), -8, 1e-4);
                       EXPECT_NEAR(value_of(result.gain), 10, 1e-4);
                       EXPECT_NEAR(value_of(result.level_out), 1, 1e-4);
                     },
                 .levels_out = none,
                 .densities_out = none,
                 .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.gain)}; },
                 .gap_at = -20,
                 .gap_warning = "",
                 .scatter = 0.5});

  // 2 dB of loss at 500 Hz, 0.1 dB/Hz down both sides: 3 dB down at 470 and 530 Hz.
  out.push_back({.id = "filter",
                 .domain = Domain::s21,
                 .spec = {.id = "filter"},
                 .levels = [](double at_x) { return -2 - (0.1 * std::abs(at_x - 500)); },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_EQ(result.shape, "bandpass");
                       EXPECT_NEAR(value_of(result.lower), 470, 1e-3);
                       EXPECT_NEAR(value_of(result.upper), 530, 1e-3);
                       EXPECT_NEAR(value_of(result.value), 60, 1e-3);
                       EXPECT_NEAR(value_of(result.centre), 500, 1e-3);
                       EXPECT_NEAR(value_of(result.loss), 2, 1e-4);
                     },
                 .levels_out = none,
                 .densities_out = none,
                 .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.loss)}; },
                 .gap_at = 100,
                 .gap_warning = "",
                 .scatter = 1}); // Hz

  // |S11| = -6 dB: 3 dB one way, over 2 m.
  out.push_back(
      {.id = "cable_loss",
       .domain = Domain::s11,
       .spec = {.id = "cable_loss", .length = 2.0},
       .levels = [](double) { return -6.0; },
       .truth =
           [](MeasurementResult const &result) {
             EXPECT_NEAR(value_of(result.value), 3, 1e-4);
             EXPECT_NEAR(value_of(result.start_loss), 3, 1e-4);
             EXPECT_NEAR(value_of(result.stop_loss), 3, 1e-4);
             EXPECT_NEAR(value_of(result.per_metre), 1.5, 1e-4);
           },
       .levels_out = none,
       .densities_out = none,
       .ratios_out = [](MeasurementResult const &result) { return std::vector<double>{value_of(result.value), value_of(result.per_metre)}; },
       .gap_at = 100,
       .gap_warning = "",
       .outside = MeasurementSpec{.id = "cable_loss", .start = 2000, .stop = 3000},
       .outside_warning = "the window is outside the span",
       .scatter = 0.5});
  return out;
} // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): inside std::function

bool mentions(MeasurementResult const &result, std::string const &text) {
  auto const holds = [&text](std::string const &one) { return one.find(text) != std::string::npos; };
  return std::ranges::any_of(result.warnings, holds) ||
         std::ranges::any_of(result.noise_points, [&](auto const &one) { return holds(one.reason); }) ||
         std::ranges::any_of(result.segments, [&](auto const &one) { return holds(one.reason); });
}

void expect_near(std::vector<double> const &got, std::vector<double> const &wanted, std::function<double(double)> const &convert, char const *what) {
  ASSERT_EQ(got.size(), wanted.size()) << what;
  for(std::size_t index = 0; index < got.size(); ++index) {
    EXPECT_NEAR(convert(got[index]), wanted[index], 1e-3) << what << ' ' << index; // float traces
  }
}

TEST(Measurements, EveryMeasurementHasItsRow) {
  std::set<std::string> held;
  for(Row const &row : rows()) {
    held.insert(row.id);
  }
  std::set<std::string> const all{rfbench::measure::measurement_ids.begin(), rfbench::measure::measurement_ids.end()};
  EXPECT_EQ(held, all);
}

TEST(Measurements, ReadTheSignalThatWasPutIn) {
  for(Row const &row : rows()) {
    SCOPED_TRACE(row.id);
    row.truth(run(row.spec, clean_frame(row.domain, row.levels)));
  }
}

TEST(Measurements, ReadTheSameInWattsAndVolts) {
  for(Row const &row : rows()) {
    if(is_vna(row.domain)) {
      continue;
    }
    SCOPED_TRACE(row.id);
    auto const dbm = run(row.spec, clean_frame(row.domain, row.levels));
    for(std::string const unit : {"W", "V"}) {
      SCOPED_TRACE(unit);
      auto const other = run(row.spec, clean_frame(row.domain, row.levels, unit));
      if(!row.linear_units) {
        EXPECT_FALSE(other.value.has_value());
        EXPECT_FALSE(other.warnings.empty());
        continue;
      }
      expect_near(row.levels_out(other), row.levels_out(dbm), [&unit](double number) { return as_dbm(number, unit); }, "level");
      expect_near(row.densities_out(other), row.densities_out(dbm), [&unit](double number) { return number + db_shift(unit); }, "density");
      expect_near(row.ratios_out(other), row.ratios_out(dbm), [](double number) { return number; }, "ratio");
    }
  }
}

TEST(Measurements, ALevelOffsetMovesTheLevelsAndNoRatio) {
  for(Row const &row : rows()) {
    if(is_vna(row.domain)) {
      continue; // refused on S-parameter streams
    }
    SCOPED_TRACE(row.id);
    auto const input = clean_frame(row.domain, row.levels);
    auto const plain = run(row.spec, input);
    // A mask relative to the carrier moves with it; a spur's limit does not.
    auto const moved = run(row.spec, input, 20);
    auto const less = [](double number) { return number - 20; };
    expect_near(row.levels_out(moved), row.levels_out(plain), less, "level");
    expect_near(row.densities_out(moved), row.densities_out(plain), less, "density");
    expect_near(row.ratios_out(moved), row.ratios_out(plain), [](double number) { return number; }, "ratio");
  }
}

TEST(Measurements, SayWhatAGapDoes) {
  for(Row const &row : rows()) {
    SCOPED_TRACE(row.id);
    auto const gapped = [&row](double at_x) {
      auto const [low, high] = axis_of(row.domain);
      double const step = (high - low) / static_cast<double>(count_of(row.domain) - 1);
      return std::abs(at_x - row.gap_at) < step / 2 ? std::numeric_limits<double>::quiet_NaN() : row.levels(at_x);
    };
    auto const result = run(row.spec, clean_frame(row.domain, gapped));
    if(row.gap_warning.empty()) { // the point is passed over
      EXPECT_TRUE(result.value.has_value());
    } else {
      EXPECT_TRUE(mentions(result, row.gap_warning));
    }
  }
}

TEST(Measurements, SayWhatLiesOutsideTheSpan) {
  for(Row const &row : rows()) {
    if(!row.outside.has_value()) {
      continue;
    }
    SCOPED_TRACE(row.id);
    EXPECT_TRUE(mentions(run(*row.outside, clean_frame(row.domain, row.levels)), row.outside_warning));
  }
}

// What a user sees appear, vanish or move; no numbers.
std::string shape_of(MeasurementResult const &result) {
  std::string out = result.value.has_value() ? "value" : "none";
  for(auto const &warning : result.warnings) {
    out += "|" + warning;
  }
  auto const flag = [&out](char const *name, std::optional<bool> const &held) {
    out += std::string{" "} + name + "=" + (held.has_value() ? std::to_string(static_cast<int>(*held)) : "-");
  };
  flag("at_least", result.at_least);
  flag("passed", result.passed);
  flag("jitter_at_most", result.jitter_at_most);
  flag("thd", result.thd_db.has_value());
  for(auto const &harmonic : result.harmonics) {
    flag(("h" + std::to_string(harmonic.n)).c_str(), harmonic.at_most);
    out += harmonic.reason;
  }
  for(auto const *side : {&result.im3_lower, &result.im3_upper}) {
    flag("side", side->at_least);
    out += side->reason + (side->toi.has_value() ? "+" : "-");
  }
  for(auto const &peak : result.peaks) {
    out += " p" + std::to_string(std::lround(peak.x / 4));
  }
  for(auto const &spur : result.spurs) {
    out += " s" + std::to_string(std::lround(spur.x / 4));
  }
  for(auto const &point : result.noise_points) {
    flag("noise", point.at_most);
    out += point.reason;
  }
  for(auto const &segment : result.segments) {
    flag("segment", segment.passed);
    out += segment.reason;
  }
  out += result.shape + " bursts=" + std::to_string(result.on_periods.size());
  return out;
}

/**
 * The row's signal in noise: its strongest point `above` dB over the floor, nullopt: no signal. A VNA row: noise of `above`
 * dB below the response.
 */
std::shared_ptr<Frame const> noisy(Row const &row, std::vector<double> const &clean, std::optional<double> above, std::mt19937 &rng,
                                   std::uint64_t sequence) {
  if(is_vna(row.domain)) {
    std::normal_distribution<double> noise(0.0, std::pow(10.0, -above.value_or(60) / 20));
    std::vector<std::complex<float>> values;
    for(double const level : clean) {
      double const magnitude = std::pow(10.0, level / 20);
      values.emplace_back(static_cast<float>(magnitude * (1 + noise(rng))), static_cast<float>(magnitude * noise(rng)));
    }
    return complex_frame(row.domain, std::move(values), sequence);
  }
  double const floor = std::pow(10.0, floor_dbm / 10);
  double const strongest = std::pow(10.0, std::ranges::max(clean) / 10);
  double const scale = above.has_value() ? floor * std::pow(10.0, *above / 10) / strongest : 0;
  std::exponential_distribution<double> sample(1.0);
  std::vector<double> dbm;
  dbm.reserve(clean.size());
  for(double const level : clean) {
    dbm.push_back(10 * std::log10((floor * sample(rng)) + (scale * std::pow(10.0, level / 10))));
  }
  return real_frame(row.domain, dbm, "dBm", sequence);
}

TEST(Measurements, HoldStillOnAveragedNoise) {
  constexpr std::uint64_t warmup = 40;
  constexpr std::uint64_t frames = 200;
  for(Row const &row : rows()) {
    std::vector<double> const clean = sampled(row.domain, row.levels);
    // No signal, one near the noise gate, one well above it.
    std::vector<std::optional<double>> scenarios =
        is_vna(row.domain) ? std::vector<std::optional<double>>{50.0, 70.0} : std::vector<std::optional<double>>{std::nullopt, 12.0, 40.0};
    for(double const gate : row.gates) {
      for(double const beside : {-2.0, -1.0, -0.5, 0.0, 1.0, 2.0}) {
        scenarios.emplace_back(gate + beside);
      }
    }
    for(auto const &above : scenarios) {
      SCOPED_TRACE(row.id + " " + (above.has_value() ? std::to_string(*above) : "noise"));
      std::mt19937 rng(7); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
      Settings settings;
      settings.measurement = row.spec;
      settings.traces[0].mode = TraceMode::average;
      settings.traces[0].count = 10; // the default
      Processor processor{settings};
      std::vector<std::string> shapes; // each as it first appeared
      bool returned = false;           // to one it had left: it goes on and off
      std::vector<double> values;
      for(std::uint64_t sequence = 1; sequence <= warmup + frames; ++sequence) {
        auto const result = processor.process(noisy(row, clean, above, rng, sequence), tags(), 1);
        ASSERT_TRUE(result.has_value() && result->measurement.has_value());
        if(sequence <= warmup) {
          continue;
        }
        std::string const shape = shape_of(*result->measurement);
        if(shapes.empty() || shapes.back() != shape) {
          returned = returned || std::ranges::contains(shapes, shape);
          shapes.push_back(shape);
        }
        if(result->measurement->value.has_value()) {
          values.push_back(*result->measurement->value);
        }
      }
      std::string seen;
      for(auto const &shape : shapes) {
        seen += "\n  " + shape;
      }
      EXPECT_FALSE(returned) << seen;
      // Near a gate a row may come once; elsewhere nothing changes at all.
      EXPECT_LE(shapes.size(), 3U) << seen;
      if(!values.empty()) {
        double mean = 0;
        for(double const value : values) {
          mean += value / static_cast<double>(values.size());
        }
        double spread = 0;
        for(double const value : values) {
          spread += (value - mean) * (value - mean) / static_cast<double>(values.size());
        }
        EXPECT_LT(std::sqrt(spread), row.scatter) << "mean " << mean;
      }
    }
  }
}

// Single sweeps of the sample detector, the roughest noise there is, and averaged ones.
TEST(NoiseGate, NoiseAloneHoldsNoToneHarmonicOrPeak) {
  Row const silent{.id = "noise", .levels = flat()};
  std::vector<double> const clean = sampled(Domain::spectrum, flat());
  for(std::uint32_t seed = 0; seed < 100; ++seed) {
    std::mt19937 rng(seed);
    auto const input = noisy(silent, clean, std::nullopt, rng, 1);
    SCOPED_TRACE(seed);
    EXPECT_FALSE(run({.id = "toi"}, input).value.has_value());
    EXPECT_FALSE(run({.id = "harmonics"}, input).value.has_value());
    EXPECT_TRUE(run({.id = "peak_table"}, input).peaks.empty());
  }
}

TEST(NoiseGate, ProductsInTheNoiseGiveALowerBound) {
  Row const two{.id = "toi", .levels = tones({{400, -20}, {500, -20}})};
  std::mt19937 rng(3); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
  auto const result = run({.id = "toi"}, noisy(two, sampled(Domain::spectrum, two.levels), 80, rng, 1));
  ASSERT_TRUE(result.value.has_value());
  EXPECT_TRUE(result.at_least);
  EXPECT_TRUE(result.im3_lower.at_least);
  EXPECT_TRUE(result.im3_upper.at_least);
  // The product reads no lower than the noise floor, -100 - 1.6 dB (the median of the sample detector).
  EXPECT_GE(value_of(result.im3_lower.power), -102.5);
}

// The median lies on the signal then; the noise is what lies below.
TEST(NoiseGate, ASignalOverMostOfTheSpanKeepsItsPeaks) {
  auto const wide = [](double at_x) {
    if(std::abs(at_x - 300) < 0.5) {
      return -20.0;
    }
    return at_x < 600 ? -40.0 : floor_dbm;
  };
  auto const result = run({.id = "peak_table"}, clean_frame(Domain::spectrum, wide));
  ASSERT_EQ(result.peaks.size(), 1U);
  EXPECT_DOUBLE_EQ(result.peaks[0].x, 300);
  EXPECT_NEAR(value_of(result.threshold), -85, 1e-4);
}

TEST(NoiseGate, ARowKeepsItsPlaceUntilAnotherIsClearlyHigher) {
  Settings settings;
  settings.measurement = MeasurementSpec{.id = "peak_table"};
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const order = [&](double first, double second) {
    std::vector<double> const dbm = sampled(Domain::spectrum, tones({{100, first}, {300, second}}));
    auto const result = processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1);
    return std::vector<double>{result->measurement->peaks.at(0).x, result->measurement->peaks.at(1).x};
  };
  EXPECT_EQ(order(-20, -21), (std::vector<double>{100, 300}));
  EXPECT_EQ(order(-22, -20), (std::vector<double>{100, 300}));
  EXPECT_EQ(order(-26, -20), (std::vector<double>{300, 100}));
}

TEST(NoiseGate, AFewPointsAreNotGated) {
  std::vector<double> const few{-100, -10, -100, -20, -100};
  auto frame = std::make_shared<Frame>(*real_frame(Domain::spectrum, few));
  frame->x.points = device::Grid{.start = 0, .stop = 4, .count = 5};
  auto const result = run({.id = "peak_table"}, frame);
  EXPECT_EQ(result.peaks.size(), 2U);
  EXPECT_FALSE(result.threshold.has_value());
}

} // namespace
