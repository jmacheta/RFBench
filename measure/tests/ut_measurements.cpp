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
#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"

namespace {

using rfbench::device::Frame;
using rfbench::measure::Bound;
using rfbench::measure::MeasurementResult;
using rfbench::measure::MeasurementSpec;
using rfbench::measure::Method;
using rfbench::measure::Processor;
using rfbench::measure::Settings;
using rfbench::measure::TraceMode;
namespace device = rfbench::device;
namespace measure = rfbench::measure;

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

MeasurementSpec of(std::string const &id, char const *fields = "{}") { return {.id = id, .fields = nlohmann::json::parse(fields)}; }

/** The row of that id; a test fails without one. */
measure::Row row_of(MeasurementResult const &result, std::string const &id) {
  auto const found = std::ranges::find(result.rows, id, &measure::Row::id);
  if(found == result.rows.end()) {
    ADD_FAILURE() << "no row " << id << " in " << result.id;
    return {};
  }
  return *found;
}

/** A row's value; "" is the result's own. */
double number(MeasurementResult const &result, std::string const &id = "") { return value_of(id.empty() ? result.value : row_of(result, id).value); }

std::vector<double> numbers(MeasurementResult const &result, std::vector<std::string> const &ids) {
  std::vector<double> out(ids.size());
  std::ranges::transform(ids, out.begin(), [&result](std::string const &id) { return number(result, id); });
  return out;
}

// GCC wants an initializer on every member a designated initialization leaves out.
// NOLINTBEGIN(readability-redundant-member-init)
struct Case {
  std::string id;
  Domain domain = Domain::spectrum;
  MeasurementSpec spec = {};
  Levels levels = {};                                        // the signal put in: dBm, or |S| in dB
  std::function<void(MeasurementResult const &)> truth = {}; // against what follows from `levels`
  // Row ids, "" the result's value.
  std::vector<std::string> levels_out = {};                         // levels in the trace's unit
  std::vector<std::string> densities_out = {};                      // dB of the unit
  std::vector<std::string> ratios_out = {};                         // independent of unit and offset
  bool linear_units = true;                                         // works on W and V traces
  double gap_at = 500;                                              // a NaN point, x
  std::string gap_warning = "the trace has points without a value"; // "" when the point is just skipped
  std::optional<MeasurementSpec> outside = std::nullopt;            // a window the sweep does not hold
  std::string outside_warning = {};                                 // in a warning or a reason
  double scatter = 1.5;                                             // of the value over frames of averaged noise
  std::vector<double> gates = {};                                   // strengths that put a signal of the case at a gate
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

std::vector<Case> cases() {
  std::vector<Case> out;
  // 100 points of -100 dBm in 100 Hz: -100 + 20 dB.
  out.push_back({.id = "channel_power",
                 .spec = of("channel_power", R"({"start":99.5,"stop":199.5})"),
                 .levels = flat(),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -80, 1e-4); // float levels
                       EXPECT_NEAR(number(result, "density"), -100, 1e-4);
                     },
                 .levels_out = {""},
                 .densities_out = {"density"},
                 .gap_at = 150,
                 .outside = of("channel_power", R"({"start":-200,"stop":100})"),
                 .outside_warning = "the window is partly outside the span"});

  // The main channel 40 dB above the adjacent ones, 100 Hz each.
  out.push_back({.id = "aclr",
                 .spec = of("aclr", R"({"start":399.5,"stop":499.5,"adjacent":[{"offset":200,"bandwidth":100}]})"),
                 .levels = block(399.6, 499.4, -60, floor_dbm),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -40, 1e-4);
                       EXPECT_NEAR(number(result, "channel_power"), -40, 1e-4);
                       for(std::string const side : {"a1_lower", "a1_upper"}) {
                         EXPECT_NEAR(number(result, side), -80, 1e-4);
                         EXPECT_NEAR(number(result, side + "_rel"), -40, 1e-4);
                       }
                     },
                 .levels_out = {"channel_power", "a1_lower", "a1_upper"},
                 .ratios_out = {"", "a1_lower_rel", "a1_upper_rel"},
                 .gap_at = 250,
                 .outside = of("aclr", R"({"start":399.5,"stop":499.5,"adjacent":[{"offset":600,"bandwidth":100}]})"),
                 .outside_warning = "adjacent channel A1 is outside the span"});

  // 200 cells alike, 399.5-599.5 Hz: 1.05 % of the power on each side is 2.1 Hz.
  out.push_back({.id = "obw",
                 .spec = of("obw", R"({"percent":97.9})"),
                 .levels = block(400, 599, -20, -200),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_DOUBLE_EQ(number(result, "lower"), 401.6);
                       EXPECT_DOUBLE_EQ(number(result, "upper"), 597.4);
                       EXPECT_DOUBLE_EQ(number(result), 195.8);
                       EXPECT_DOUBLE_EQ(number(result, "centre"), 499.5);
                       EXPECT_DOUBLE_EQ(number(result, "offset"), -0.5);
                     },
                 .ratios_out = {"", "lower", "upper"},
                 .scatter = 5}); // Hz, noise only: the edges of 98 % of the noise

  // A -30 dBm carrier in 1 Hz over -100 dBm/Hz: C/N0 = C/N = 70 dB.
  out.push_back({.id = "cnr",
                 .spec = of("cnr", R"({"start":499.5,"stop":500.5,"noise_offset":200,"noise_bandwidth":100})"),
                 .levels = tones({{500, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), 70, 1e-4);
                       EXPECT_NEAR(number(result, "cn0"), 70, 1e-4);
                       EXPECT_NEAR(number(result, "carrier"), -30, 1e-4);
                       EXPECT_NEAR(number(result, "density"), -100, 1e-4);
                       EXPECT_NEAR(number(result, "noise"), -80, 1e-4); // 100 Hz of -100 dBm/Hz
                     },
                 .levels_out = {"carrier", "noise"},
                 .densities_out = {"density"},
                 .ratios_out = {"", "cn0"},
                 .gap_at = 700,
                 .outside = of("cnr", R"({"start":499.5,"stop":500.5,"noise_offset":600,"noise_bandwidth":100})"),
                 .outside_warning = "the noise band is outside the span"});

  // -153.975 dBm/Hz is 20 dB above 290 K; with 15 dB of gain in front 5 dB are the receiver's.
  out.push_back({.id = "noise_figure",
                 .spec = of("noise_figure", R"({"start":100,"stop":200,"gain":15})"),
                 .levels = [](double) { return -153.975; },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), 5, 1e-4);
                       EXPECT_NEAR(number(result, "density"), -153.975, 1e-4);
                     },
                 .densities_out = {"density", ""},
                 .linear_units = false,
                 .gap_at = 150,
                 .outside = of("noise_figure", R"({"start":2000,"stop":3000})"),
                 .outside_warning = "no points in the window"});

  out.push_back({.id = "harmonics",
                 .spec = of("harmonics", R"({"count":3})"),
                 .levels = tones({{100, -10}, {200, -40}, {300, -50}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -10, 1e-4);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "f0").x), 100);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "h2").x), 200);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "h3").x), 300);
                       EXPECT_NEAR(number(result, "h2"), -30, 1e-4);
                       EXPECT_NEAR(number(result, "h3"), -40, 1e-4);
                       EXPECT_EQ(row_of(result, "h2").bound, Bound::none);
                       EXPECT_NEAR(number(result, "thd_percent"), 100 * std::sqrt(1.1e-3), 1e-4);
                       EXPECT_NEAR(number(result, "thd_db"), 10 * std::log10(1.1e-3), 1e-4);
                     },
                 .levels_out = {""},
                 .ratios_out = {"h2", "h3", "thd_db"},
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = of("harmonics", R"({"fundamental":2000,"count":3})"),
                 .outside_warning = "the fundamental is outside span",
                 .gates = {4, 40, 50}}); // the fundamental, then the harmonics 30 and 40 dB below it

  // Tones of -20 dBm, products of -80 dBm: TOI = -20 + 60 / 2.
  out.push_back({.id = "toi",
                 .spec = of("toi"),
                 .levels = tones({{400, -20}, {500, -20}, {300, -80}, {600, -80}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), 10, 1e-4);
                       EXPECT_EQ(result.bound, Bound::none);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "tone1").x), 400);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "tone2").x), 500);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "im3_lower").x), 300);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "im3_upper").x), 600);
                       EXPECT_NEAR(number(result, "tone1"), -20, 1e-4);
                       EXPECT_NEAR(number(result, "tone2"), -20, 1e-4);
                       EXPECT_NEAR(number(result, "im3_lower"), -80, 1e-4);
                       EXPECT_NEAR(number(result, "toi_lower"), 10, 1e-4);
                       EXPECT_NEAR(number(result, "toi_upper"), 10, 1e-4);
                     },
                 .levels_out = {"", "tone1", "tone2", "im3_lower", "toi_lower"},
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = of("toi", R"({"tone1":400,"tone2":2000})"),
                 .outside_warning = "the tone at 2000 is outside span",
                 .gates = {4, 70}}); // the tones, then the products 60 dB below them

  out.push_back({.id = "peak_table",
                 .spec = of("peak_table"),
                 .levels = tones({{100, -20}, {300, -40}, {500, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "p1").x), 100);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "p2").x), 500);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "p3").x), 300);
                       EXPECT_FALSE(row_of(result, "p4").value.has_value());
                       EXPECT_NEAR(number(result, "p2"), -30, 1e-4);
                       EXPECT_NEAR(number(result), -20, 1e-4);
                       EXPECT_NEAR(number(result, "threshold"), -100, 1e-4); // a floor without scatter
                     },
                 .levels_out = {"", "p1", "p3", "threshold"},
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .gates = {4, 14, 24}});

  // 20 ms on every 100 ms; the threshold 3 dB below the peak is half its power, halfway between two samples.
  out.push_back({.id = "burst",
                 .domain = Domain::zero_span,
                 .spec = of("burst"),
                 .levels = burst_levels,
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -20, 1e-4);
                       EXPECT_NEAR(number(result, "threshold"), -23, 1e-4);
                       EXPECT_NEAR(number(result, "off_level"), -60, 0.05); // the edges' samples
                       EXPECT_NEAR(number(result, "period"), 0.1, 1e-9);
                       EXPECT_NEAR(number(result, "frequency"), 10, 1e-6);
                       EXPECT_NEAR(number(result, "width"), 0.02, 1e-5);
                       EXPECT_NEAR(number(result, "duty_cycle"), 20, 0.01);
                       EXPECT_NEAR(number(result, "rise"), 0.0008, 1e-6); // 10-90 % of one sample's step
                       EXPECT_NEAR(number(result, "fall"), 0.0008, 1e-6);
                       EXPECT_EQ(result.art.bands.size(), 10U); // the on periods
                     },
                 .levels_out = {"", "off_level", "threshold"},
                 .ratios_out = {"width", "period", "duty_cycle", "rise", "fall", "frequency"},
                 .gap_at = 0.5});

  out.push_back({.id = "gate",
                 .domain = Domain::zero_span,
                 .spec = of("gate", R"({"gate_start":0.0395,"gate_stop":0.0595})"),
                 .levels = burst_levels,
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -20, 1e-4);
                       EXPECT_NEAR(number(result, "peak"), -20, 1e-4);
                       EXPECT_NEAR(number(result, "min"), -20, 1e-4);
                     },
                 .levels_out = {"", "peak", "min"},
                 .gap_at = 0.05,
                 .outside = of("gate", R"({"gate_start":2,"gate_stop":3})"),
                 .outside_warning = "no points in the gate"});

  // The voltage envelope 1 + 0.5 cos at 10 Hz: m = 50 %.
  out.push_back({.id = "am",
                 .domain = Domain::zero_span,
                 .spec = of("am"),
                 .levels = [](double at_x) { return -20 + (20 * std::log10(1 + (0.5 * std::cos(2 * std::numbers::pi * 10 * at_x)))); },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), 50, 1e-3);
                       EXPECT_NEAR(number(result, "frequency"), 10, 1e-3);
                       EXPECT_NEAR(number(result, "vmax"), -20 + (20 * std::log10(1.5)), 1e-4);
                       EXPECT_NEAR(number(result, "vmin"), -20 + (20 * std::log10(0.5)), 1e-4);
                     },
                 .levels_out = {"vmax", "vmin"},
                 .ratios_out = {"", "frequency"},
                 .gap_at = 0.5,
                 .scatter = 5}); // %, the extremes of the noise

  // A -10 dBm carrier over a -90 dBm/Hz pedestal 200 Hz each side: L = -80 dBc/Hz.
  out.push_back({.id = "phase_noise",
                 .spec = of("phase_noise", R"({"offsets":[{"offset":10},{"offset":100}]})"),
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
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "carrier").x), 500);
                       EXPECT_NEAR(number(result, "carrier"), -10, 1e-4);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "offset2").x), 100);
                       EXPECT_NEAR(number(result, "offset1"), -80, 1e-4);
                       EXPECT_NEAR(number(result, "offset2"), -80, 1e-4);
                       EXPECT_EQ(row_of(result, "offset1").bound, Bound::none);
                       EXPECT_NEAR(number(result), -80, 1e-4);
                       // Twice the integral of L(f), -80 dBc/Hz to 200 Hz and -100 above, from 3 Hz to the span's edge.
                       double const radians = std::sqrt(2 * ((197 * 1e-8) + (300 * 1e-10)));
                       EXPECT_DOUBLE_EQ(number(result, "int_start"), 3);
                       EXPECT_DOUBLE_EQ(number(result, "int_stop"), 500);
                       EXPECT_NEAR(number(result, "jitter_deg"), radians * 180 / std::numbers::pi, 2e-3);
                       EXPECT_NEAR(number(result, "jitter_s"), radians / (2 * std::numbers::pi * 500), 1e-8);
                       ASSERT_FALSE(result.curve.empty());
                       for(auto const &point : result.curve) {
                         if(point.x < 150) {
                           EXPECT_NEAR(point.y, -80, 1e-4) << point.x;
                         }
                       }
                     },
                 .levels_out = {"carrier"},
                 .ratios_out = {"", "jitter_deg"},
                 .gap_at = 700,
                 .outside = of("phase_noise", R"({"offsets":[{"offset":2000}]})"),
                 .outside_warning = "outside span",
                 .scatter = 2});

  // A carrier of 101 points at -30 dBm; the mask at -50 dBc over -100 dBm leaves 100 - 80 + 10 log10(101) dB.
  double const channel = -30 + (10 * std::log10(101.0));
  out.push_back(
      {.id = "sem",
       .spec = of("sem", R"({"start":449.5,"stop":550.5,"segments":[{"from":"carrier","start":100,"stop":200,"level":-50,"unit":"dBc"}]})"),
       .levels = block(450, 550, -30, floor_dbm),
       .truth =
           [channel](MeasurementResult const &result) {
             EXPECT_NEAR(number(result, "reference"), channel, 1e-4);
             EXPECT_NEAR(value_of(row_of(result, "segment1").limit), channel - 50, 1e-4);
             EXPECT_NEAR(number(result, "segment1"), floor_dbm, 1e-4);
             // Both sides alike: the first point from the lower side.
             EXPECT_DOUBLE_EQ(value_of(row_of(result, "segment1").x), 300);
             EXPECT_DOUBLE_EQ(value_of(row_of(result, "reference").x), 500);
             EXPECT_NEAR(number(result), channel - 50 - floor_dbm, 1e-4);
             EXPECT_TRUE(result.passed.value_or(false));
           },
       .levels_out = {"reference", "segment1"},
       .ratios_out = {""},
       .linear_units = false,
       .gap_at = 700,
       .outside = of("sem", R"({"start":449.5,"stop":550.5,"segments":[{"from":"carrier","start":600,"stop":700,"level":-50,"unit":"dBc"}]})"),
       .outside_warning = "outside span",
       .scatter = 2});

  // A -30 dBm spur at the third harmonic over a -40 dBm limit.
  out.push_back({.id = "spurious",
                 .spec = of("spurious", R"({"ranges":[{"start":200,"stop":400,"level":-40}]})"),
                 .levels = tones({{100, -10}, {300, -30}}),
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "spur1").x), 300);
                       EXPECT_DOUBLE_EQ(value_of(row_of(result, "carrier").x), 100);
                       EXPECT_NEAR(number(result, "carrier"), -10, 1e-4);
                       EXPECT_NEAR(number(result, "spur1"), -30, 1e-4);
                       EXPECT_NEAR(value_of(row_of(result, "spur1").margin), -10, 1e-4);
                       EXPECT_NE(row_of(result, "spur1").label.find("H3"), std::string::npos) << row_of(result, "spur1").label;
                       EXPECT_DOUBLE_EQ(number(result, "found"), 1);
                       EXPECT_FALSE(row_of(result, "spur2").value.has_value());
                       EXPECT_NEAR(number(result), -10, 1e-4);
                       EXPECT_FALSE(result.passed.value_or(true));
                     },
                 .levels_out = {"spur1"},
                 .linear_units = false,
                 .gap_at = 700,
                 .gap_warning = "points without a value are skipped",
                 .outside = of("spurious", R"({"ranges":[{"start":200,"stop":4000,"level":-40}]})"),
                 .outside_warning = "range 1 is partly outside span",
                 .gates = {74}}); // the spur at its limit less the margin

  // 10 dB of gain up to -10 dBm, then half a dB less per dB: 1 dB down at -8 dBm.
  out.push_back({.id = "compression",
                 .domain = Domain::power_sweep,
                 .spec = of("compression"),
                 .levels = [](double at_x) { return at_x <= -10 ? 10 : 10 - (0.5 * (at_x + 10)); },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), -8, 1e-4);
                       EXPECT_NEAR(number(result, "gain"), 10, 1e-4);
                       EXPECT_NEAR(number(result, "level_out"), 1, 1e-4);
                     },
                 .ratios_out = {"", "gain"},
                 .gap_at = -20,
                 .gap_warning = "",
                 .scatter = 0.5});

  // 2 dB of loss at 500 Hz, 0.1 dB/Hz down both sides: 3 dB down at 470 and 530 Hz.
  out.push_back({.id = "filter",
                 .domain = Domain::s21,
                 .spec = of("filter"),
                 .levels = [](double at_x) { return -2 - (0.1 * std::abs(at_x - 500)); },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_EQ(result.label, "Bandpass bandwidth");
                       EXPECT_NEAR(number(result, "lower"), 470, 1e-3);
                       EXPECT_NEAR(number(result, "upper"), 530, 1e-3);
                       EXPECT_NEAR(number(result), 60, 1e-3);
                       EXPECT_NEAR(number(result, "centre"), 500, 1e-3);
                       EXPECT_NEAR(number(result, "quality"), 500.0 / 60, 1e-3);
                       EXPECT_NEAR(number(result, "loss"), 2, 1e-4);
                     },
                 .ratios_out = {"", "loss", "quality"},
                 .gap_at = 100,
                 .gap_warning = "",
                 .scatter = 1}); // Hz

  // |S11| = -6 dB: 3 dB one way, over 2 m.
  out.push_back({.id = "cable_loss",
                 .domain = Domain::s11,
                 .spec = of("cable_loss", R"({"length":2})"),
                 .levels = [](double) { return -6.0; },
                 .truth =
                     [](MeasurementResult const &result) {
                       EXPECT_NEAR(number(result), 3, 1e-4);
                       EXPECT_NEAR(number(result, "start_loss"), 3, 1e-4);
                       EXPECT_NEAR(number(result, "stop_loss"), 3, 1e-4);
                       EXPECT_NEAR(number(result, "per_metre"), 1.5, 1e-4);
                     },
                 .ratios_out = {"", "per_metre"},
                 .gap_at = 100,
                 .gap_warning = "",
                 .outside = of("cable_loss", R"({"start":2000,"stop":3000})"),
                 .outside_warning = "the window is outside the span",
                 .scatter = 0.5});
  return out;
} // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): inside std::function

bool mentions(MeasurementResult const &result, std::string const &text) {
  auto const holds = [&text](std::string const &one) { return one.find(text) != std::string::npos; };
  return std::ranges::any_of(result.warnings, holds) || std::ranges::any_of(result.rows, [&](auto const &row) { return holds(row.reason); });
}

/** Every row the method has for these settings, each with a value, a reason, or a place that may stay empty. */
void expect_whole(MeasurementResult const &result, MeasurementSpec const &spec) {
  auto const methods = measure::measurement_methods();
  auto const method = std::ranges::find(methods, std::string_view{spec.id}, &Method::id);
  ASSERT_NE(method, methods.end()) << spec.id;
  std::vector<std::string> wanted;
  for(auto const &row : method->rows(spec)) {
    wanted.push_back(row.id);
  }
  std::vector<std::string> got;
  for(auto const &row : result.rows) {
    got.push_back(row.id);
    EXPECT_TRUE(row.value.has_value() || !row.reason.empty() || row.quiet) << row.id;
    EXPECT_TRUE(!row.value.has_value() || std::isfinite(*row.value)) << row.id;
  }
  EXPECT_EQ(got, wanted);
  EXPECT_EQ(result.value.has_value(), result.reason.empty()) << result.reason;
}

void expect_near(std::vector<double> const &got, std::vector<double> const &wanted, std::function<double(double)> const &convert, char const *what) {
  ASSERT_EQ(got.size(), wanted.size()) << what;
  for(std::size_t index = 0; index < got.size(); ++index) {
    EXPECT_NEAR(convert(got[index]), wanted[index], 1e-3) << what << ' ' << index; // float traces
  }
}

TEST(Measurements, EveryMeasurementHasItsRow) {
  std::set<std::string> held;
  for(Case const &one : cases()) {
    held.insert(one.id);
  }
  std::set<std::string> all;
  for(Method const &method : measure::measurement_methods()) {
    all.insert(std::string{method.id});
  }
  EXPECT_EQ(held, all);
}

TEST(Measurements, ReadTheSignalThatWasPutIn) {
  for(Case const &row : cases()) {
    SCOPED_TRACE(row.id);
    auto const result = run(row.spec, clean_frame(row.domain, row.levels));
    expect_whole(result, row.spec);
    row.truth(result);
  }
}

TEST(Measurements, ReadTheSameInWattsAndVolts) {
  for(Case const &row : cases()) {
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
      expect_near(numbers(other, row.levels_out), numbers(dbm, row.levels_out), [&unit](double number) { return as_dbm(number, unit); }, "level");
      expect_near(
          numbers(other, row.densities_out), numbers(dbm, row.densities_out), [&unit](double number) { return number + db_shift(unit); }, "density");
      expect_near(numbers(other, row.ratios_out), numbers(dbm, row.ratios_out), [](double number) { return number; }, "ratio");
    }
  }
}

TEST(Measurements, ALevelOffsetMovesTheLevelsAndNoRatio) {
  for(Case const &row : cases()) {
    if(is_vna(row.domain)) {
      continue; // refused on S-parameter streams
    }
    SCOPED_TRACE(row.id);
    auto const input = clean_frame(row.domain, row.levels);
    auto const plain = run(row.spec, input);
    // A mask relative to the carrier moves with it; a spur's limit does not.
    auto const moved = run(row.spec, input, 20);
    auto const less = [](double number) { return number - 20; };
    expect_near(numbers(moved, row.levels_out), numbers(plain, row.levels_out), less, "level");
    expect_near(numbers(moved, row.densities_out), numbers(plain, row.densities_out), less, "density");
    expect_near(numbers(moved, row.ratios_out), numbers(plain, row.ratios_out), [](double number) { return number; }, "ratio");
  }
}

TEST(Measurements, SayWhatAGapDoes) {
  for(Case const &row : cases()) {
    SCOPED_TRACE(row.id);
    auto const gapped = [&row](double at_x) {
      auto const [low, high] = axis_of(row.domain);
      double const step = (high - low) / static_cast<double>(count_of(row.domain) - 1);
      return std::abs(at_x - row.gap_at) < step / 2 ? std::numeric_limits<double>::quiet_NaN() : row.levels(at_x);
    };
    auto const result = run(row.spec, clean_frame(row.domain, gapped));
    expect_whole(result, row.spec);
    if(row.gap_warning.empty()) { // the point is passed over
      EXPECT_TRUE(result.value.has_value());
    } else {
      EXPECT_TRUE(mentions(result, row.gap_warning));
      if(row.gap_warning == "the trace has points without a value") {
        EXPECT_FALSE(result.value.has_value());
        EXPECT_NE(result.passed, true);
      }
    }
  }
}

TEST(Measurements, ALimitOverAGapDoesNotPass) {
  for(Case const &row : cases()) {
    if(row.id != "channel_power" && row.id != "aclr" && row.id != "obw") {
      continue;
    }
    SCOPED_TRACE(row.id);
    auto spec = row.spec;
    if(row.id == "aclr") {
      for(auto &adjacent : spec.fields["adjacent"]) {
        adjacent["limit"] = 1e9;
      }
    } else {
      spec.fields["limit"] = 1e9; // generous: only the gap keeps it from passing
    }
    EXPECT_EQ(run(spec, clean_frame(row.domain, row.levels)).passed, true);
    auto const gapped = [&row](double at_x) {
      return std::abs(at_x - row.gap_at) < 0.5 ? std::numeric_limits<double>::quiet_NaN() : row.levels(at_x);
    };
    EXPECT_NE(run(spec, clean_frame(row.domain, gapped)).passed, true);
  }
}

// No limit hangs on these: the points beside the hole are joined, and the value is read from that line.
TEST(Measurements, AnEdgeInAHoleIsReadFromThePointsBesideIt) {
  for(Case const &row : cases()) {
    if(row.id != "filter" && row.id != "compression") {
      continue;
    }
    SCOPED_TRACE(row.id);
    double const edge = row.id == "filter" ? 470 : -8;
    auto const holed = [&row, edge](double at_x) {
      return std::abs(at_x - edge) < 0.01 ? std::numeric_limits<double>::quiet_NaN() : row.levels(at_x);
    };
    row.truth(run(row.spec, clean_frame(row.domain, holed)));
  }
}

TEST(Measurements, SayWhatLiesOutsideTheSpan) {
  for(Case const &row : cases()) {
    if(!row.outside.has_value()) {
      continue;
    }
    SCOPED_TRACE(row.id);
    auto const result = run(*row.outside, clean_frame(row.domain, row.levels));
    expect_whole(result, *row.outside);
    EXPECT_TRUE(mentions(result, row.outside_warning));
  }
}

// What a user sees appear, vanish or move; no numbers.
std::string shape_of(MeasurementResult const &result) {
  std::string out = result.value.has_value() ? "value" : "none";
  auto const flag = [&out](std::optional<bool> const &held) { out += held.has_value() ? std::to_string(static_cast<int>(*held)) : "-"; };
  out += " " + result.label + std::to_string(static_cast<int>(result.bound));
  flag(result.passed);
  for(auto const &warning : result.warnings) {
    out += "|" + warning;
  }
  for(auto const &row : result.rows) {
    // In noise alone the highest point, the carrier, may sit at 0 Hz of this axis, where there is no jitter in seconds.
    if(row.id == "jitter_s") {
      continue;
    }
    out += " " + row.id + (row.value.has_value() ? "+" : "-") + std::to_string(static_cast<int>(row.bound)) + row.reason;
    flag(row.passed);
    // Which peak or spur holds the place.
    if((row.id.starts_with("p") || row.id.starts_with("spur")) && row.x.has_value()) {
      out += std::to_string(std::lround(*row.x / 4));
    }
  }
  return out;
}

/**
 * The row's signal in noise: its strongest point `above` dB over the floor, nullopt: no signal. A VNA row: noise of `above`
 * dB below the response.
 */
std::shared_ptr<Frame const> noisy(Case const &row, std::vector<double> const &clean, std::optional<double> above, std::mt19937 &rng,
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
  for(Case const &row : cases()) {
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
  Case const silent{.id = "noise", .levels = flat()};
  std::vector<double> const clean = sampled(Domain::spectrum, flat());
  for(std::uint32_t seed = 0; seed < 100; ++seed) {
    std::mt19937 rng(seed);
    auto const input = noisy(silent, clean, std::nullopt, rng, 1);
    SCOPED_TRACE(seed);
    EXPECT_FALSE(run(of("toi"), input).value.has_value());
    EXPECT_FALSE(run(of("harmonics"), input).value.has_value());
    EXPECT_FALSE(run(of("peak_table"), input).value.has_value());
  }
}

TEST(NoiseGate, ProductsInTheNoiseGiveALowerBound) {
  Case const two{.id = "toi", .levels = tones({{400, -20}, {500, -20}})};
  std::mt19937 rng(3); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
  auto const result = run(of("toi"), noisy(two, sampled(Domain::spectrum, two.levels), 80, rng, 1));
  ASSERT_TRUE(result.value.has_value());
  EXPECT_EQ(result.bound, Bound::min);
  EXPECT_EQ(row_of(result, "im3_lower").bound, Bound::max);
  EXPECT_EQ(row_of(result, "im3_upper").bound, Bound::max);
  EXPECT_EQ(row_of(result, "toi_lower").bound, Bound::min);
  // The product reads no lower than the noise floor, -100 - 1.6 dB (the median of the sample detector).
  EXPECT_GE(number(result, "im3_lower"), -102.5);
}

// The median lies on the signal then; the noise is what lies below.
TEST(NoiseGate, ASignalOverMostOfTheSpanKeepsItsPeaks) {
  auto const wide = [](double at_x) {
    if(std::abs(at_x - 300) < 0.5) {
      return -20.0;
    }
    return at_x < 600 ? -40.0 : floor_dbm;
  };
  auto const result = run(of("peak_table"), clean_frame(Domain::spectrum, wide));
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "p1").x), 300);
  EXPECT_FALSE(row_of(result, "p2").value.has_value());
  EXPECT_NEAR(number(result, "threshold"), -85, 1e-4);
}

TEST(NoiseGate, ARowKeepsItsPlaceUntilAnotherIsClearlyHigher) {
  Settings settings;
  settings.measurement = of("peak_table");
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const order = [&](double first, double second) {
    std::vector<double> const dbm = sampled(Domain::spectrum, tones({{100, first}, {300, second}}));
    auto const result = processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1);
    return std::vector<double>{value_of(row_of(*result->measurement, "p1").x), value_of(row_of(*result->measurement, "p2").x)};
  };
  EXPECT_EQ(order(-20, -21), (std::vector<double>{100, 300}));
  EXPECT_EQ(order(-22, -20), (std::vector<double>{100, 300}));
  EXPECT_EQ(order(-26, -20), (std::vector<double>{300, 100}));
}

TEST(NoiseGate, AFewPointsAreNotGated) {
  std::vector<double> const few{-100, -10, -100, -20, -100};
  auto frame = std::make_shared<Frame>(*real_frame(Domain::spectrum, few));
  frame->x.points = device::Grid{.start = 0, .stop = 4, .count = 5};
  auto const result = run(of("peak_table"), frame);
  EXPECT_TRUE(row_of(result, "p2").value.has_value());
  EXPECT_FALSE(row_of(result, "p3").value.has_value());
  EXPECT_EQ(row_of(result, "threshold").reason, "too few points");
}

TEST(Measurements, ASilentTraceKeepsEveryRowAndSaysWhy) {
  for(Case const &row : cases()) {
    SCOPED_TRACE(row.id);
    expect_whole(run(row.spec, clean_frame(row.domain, flat())), row.spec);
  }
}

TEST(Verdict, FailsOverTheLimitAndPassesAgainOneDbUnderIt) {
  Settings settings;
  settings.measurement = of("channel_power", R"({"start":99.5,"stop":199.5,"limit":-80})");
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const passed = [&](double above_limit) {
    auto const dbm = sampled(Domain::spectrum, [above_limit](double) { return floor_dbm + above_limit; });
    return processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1)->measurement->passed;
  };
  EXPECT_EQ(passed(-2), true);
  EXPECT_EQ(passed(-0.1), true);
  EXPECT_EQ(passed(0.1), false);
  EXPECT_EQ(passed(-0.5), false);
  EXPECT_EQ(passed(-1.5), true);
}

TEST(Verdict, AnObwPassesAgainOnePointUnderItsLimit) {
  Settings settings;
  settings.measurement = of("obw", R"({"mode":"db_down","limit":200})");
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const passed = [&](double upto) {
    auto const dbm = sampled(Domain::spectrum, block(400, upto, -20, -100));
    return processor.process(real_frame(Domain::spectrum, dbm, "dBm", ++sequence), tags(), 1)->measurement->passed;
  };
  // The 3 dB width of a block from 400 to `upto` is upto - 399.9.
  EXPECT_EQ(passed(598), true);
  EXPECT_EQ(passed(600), false); // 0.1 Hz over
  EXPECT_EQ(passed(599), false); // 0.9 Hz under
  EXPECT_EQ(passed(598), true);
}

// A level that sits at its limit on an averaged trace: each frame's margin is on either side of 0.
TEST(Verdict, HoldsStillForALevelAtTheLimitOfAnAveragedTrace) {
  struct AtLimit {
    std::string id;
    std::string row;   // whose verdict
    std::string limit; // the settings' pointer to its limit
    MeasurementSpec spec;
    Levels levels;
    Domain domain = Domain::spectrum;
  };
  auto const carrier_and_tone = [](double at_x) {
    if(at_x >= 450 && at_x <= 550) {
      return -30.0;
    }
    return std::abs(at_x - 700) < 0.5 ? -60.0 : floor_dbm;
  };
  std::vector<AtLimit> const tried{
      {"channel_power", "limit", "/limit", of("channel_power", R"({"start":449.5,"stop":550.5,"limit":0})"), block(450, 550, -60, floor_dbm)},
      {"aclr", "a1_upper_rel", "/adjacent/0/limit",
       of("aclr", R"({"start":399.5,"stop":499.5,"adjacent":[{"offset":200,"bandwidth":100,"limit":0}]})"), block(399.6, 699.4, -60, floor_dbm)},
      {"obw", "limit", "/limit", of("obw", R"({"limit":100})"), block(400, 599, -40, -200)},
      {"sem", "segment1", "/segments/0/level",
       of("sem", R"({"start":449.5,"stop":550.5,"segments":[{"from":"carrier","start":150,"stop":250,"level":0,"unit":"abs"}]})"), carrier_and_tone},
      {"spurious", "range1", "/ranges/0/level", of("spurious", R"({"ranges":[{"start":650,"stop":750,"level":-60}]})"),
       tones({{500, -30}, {700, -60}})},
      {"phase_noise", "offset1", "/offsets/0/limit", of("phase_noise", R"({"offsets":[{"offset":100,"limit":0}]})"),
       [](double at_x) { return std::abs(at_x - 500) < 0.5 ? -10.0 : -80.0; }},
  };
  for(AtLimit const &one : tried) {
    SCOPED_TRACE(one.id);
    Case const signal{.id = one.id, .domain = one.domain, .levels = one.levels};
    std::vector<double> const clean = sampled(one.domain, one.levels);
    // The margins and verdicts of 200 averaged frames after 40 to settle.
    auto const judged = [&](MeasurementSpec const &spec) {
      std::mt19937 rng(5); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
      Settings settings;
      settings.measurement = spec;
      settings.traces[0].mode = TraceMode::average;
      settings.traces[0].count = 10;
      Processor processor{settings};
      std::vector<measure::Row> out;
      for(std::uint64_t sequence = 1; sequence <= 240; ++sequence) {
        auto const result = processor.process(noisy(signal, clean, 60, rng, sequence), tags(), 1);
        if(sequence > 40) {
          out.push_back(row_of(*result->measurement, one.row));
        }
      }
      return out;
    };
    // The limit moved to where the mean margin is 0.
    MeasurementSpec spec = one.spec;
    auto const pointer = nlohmann::json::json_pointer{one.limit};
    double mean = 0;
    auto const first = judged(spec);
    for(auto const &row : first) {
      mean += value_of(row.margin) / static_cast<double>(first.size());
    }
    spec.fields[pointer] = spec.fields[pointer].get<double>() - mean;
    std::size_t above = 0;
    std::size_t changes = 0;
    auto const rows = judged(spec);
    std::optional<bool> last = rows.front().passed;
    for(auto const &row : rows) {
      above += value_of(row.margin) > 0 ? 1U : 0U;
      EXPECT_FALSE(value_of(row.margin) < 0 && row.passed == true);
      changes += last != row.passed ? 1U : 0U;
      last = row.passed;
    }
    EXPECT_LE(changes, 1U) << "margins above 0: " << above;
  }
}

TEST(Limits, AChannelPowerPassesOrFailsByItsLimitInTheTracesUnit) {
  for(std::string const unit : {"dBm", "W"}) {
    SCOPED_TRACE(unit);
    auto const judged = [&unit](double limit_dbm) {
      auto spec = of("channel_power", R"({"start":99.5,"stop":199.5})");
      spec.fields["limit"] = in_unit(limit_dbm, unit);
      return run(spec, clean_frame(Domain::spectrum, flat(), unit));
    };
    auto const under = judged(-78);
    EXPECT_NEAR(value_of(row_of(under, "limit").margin), 2, 1e-4);
    EXPECT_EQ(under.passed, true);
    auto const over = judged(-83);
    EXPECT_NEAR(value_of(row_of(over, "limit").margin), -3, 1e-4);
    EXPECT_EQ(over.passed, false);
  }
  EXPECT_FALSE(run(of("channel_power", R"({"start":99.5,"stop":199.5})"), clean_frame(Domain::spectrum, flat())).passed.has_value());
  // A window the sweep holds in part can fail, not pass.
  EXPECT_FALSE(run(of("channel_power", R"({"start":-200,"stop":100,"limit":0})"), clean_frame(Domain::spectrum, flat())).passed.has_value());
  EXPECT_EQ(run(of("channel_power", R"({"start":-200,"stop":100,"limit":-99})"), clean_frame(Domain::spectrum, flat())).passed, false);
}

TEST(Limits, AnAdjacentPairHasItsOwnInDbcOrInTheChannelsUnit) {
  // Both sides 40 dB below the channel, at -80 dBm.
  auto const judged = [](char const *adjacent) {
    auto spec = of("aclr", R"({"start":399.5,"stop":499.5})");
    spec.fields["adjacent"] = nlohmann::json::parse(adjacent);
    return run(spec, clean_frame(Domain::spectrum, block(399.6, 499.4, -60, floor_dbm)));
  };
  auto const relative = judged(R"([{"offset":200,"bandwidth":100,"limit":-30}])");
  EXPECT_NEAR(value_of(row_of(relative, "a1_lower_rel").margin), 10, 1e-4);
  EXPECT_FALSE(row_of(relative, "a1_lower").limit.has_value());
  EXPECT_EQ(relative.passed, true);
  auto const absolute = judged(R"([{"offset":200,"bandwidth":100,"limit":-90,"unit":"abs"}])");
  EXPECT_NEAR(value_of(row_of(absolute, "a1_upper").margin), -10, 1e-4);
  EXPECT_FALSE(row_of(absolute, "a1_upper_rel").limit.has_value());
  EXPECT_EQ(absolute.passed, false);
  EXPECT_FALSE(judged(R"([{"offset":200,"bandwidth":100}])").passed.has_value());
  // The upper channel lies outside the span: the passing lower one decides nothing, a failing one does.
  EXPECT_FALSE(judged(R"([{"offset":400,"bandwidth":100},{"offset":600,"bandwidth":100,"limit":-30}])").passed.has_value());
  auto spec = of("aclr", R"({"start":599.5,"stop":699.5,"adjacent":[{"offset":400,"bandwidth":100,"limit":-30}]})");
  auto const input = clean_frame(Domain::spectrum, block(599.6, 699.4, -60, floor_dbm));
  EXPECT_FALSE(run(spec, input).passed.has_value());
  spec.fields["adjacent"][0]["limit"] = -50;
  EXPECT_EQ(run(spec, input).passed, false);
}

TEST(Limits, AnObwHasItsOwnInHz) {
  auto const input = clean_frame(Domain::spectrum, block(400, 599, -20, -200));
  auto const under = run(of("obw", R"({"percent":97.9,"limit":200})"), input);
  EXPECT_NEAR(value_of(row_of(under, "limit").margin), 4.2, 1e-9);
  EXPECT_EQ(under.passed, true);
  EXPECT_EQ(run(of("obw", R"({"percent":97.9,"limit":190})"), input).passed, false);
  EXPECT_FALSE(run(of("obw", R"({"percent":97.9})"), input).passed.has_value());
}

TEST(Limits, ASegmentInChannelWidthsWithASlope) {
  // The channel is 200 Hz wide around 500: one to two widths below it are 100...300 Hz, the limit -30 near and -40 far.
  auto const result = run(of("sem", R"({"start":400,"stop":600,"segments":[
                               {"from":"width","side":"lower","start":1,"stop":2,"level":-30,"level_stop":-40,"unit":"abs"},
                               {"from":"zero","start":700,"stop":900,"level":-50,"unit":"abs"}]})"),
                          clean_frame(Domain::spectrum, tones({{200, -38}, {800, -45}})));
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "segment1").x), 200);
  EXPECT_NEAR(value_of(row_of(result, "segment1").limit), -35, 1e-4);
  EXPECT_NEAR(value_of(row_of(result, "segment1").margin), 3, 1e-4);
  EXPECT_NEAR(value_of(row_of(result, "segment2").margin), -5, 1e-4);
  EXPECT_EQ(result.passed, false);
  ASSERT_EQ(result.art.limits.size(), 2U);
  EXPECT_DOUBLE_EQ(result.art.limits[0].from, 100);
  EXPECT_DOUBLE_EQ(result.art.limits[0].to, 300);
  EXPECT_NEAR(result.art.limits[0].y, -40, 1e-9);
  EXPECT_NEAR(result.art.limits[0].y2, -30, 1e-9);
  EXPECT_DOUBLE_EQ(result.art.limits[1].from, 700);
  EXPECT_DOUBLE_EQ(result.art.limits[1].to, 900);
  // 3 dB under the first piece is close, the second is crossed.
  EXPECT_NEAR(value_of(result.art.limits[0].margin), 3, 1e-4);
  EXPECT_EQ(result.art.limits[0].state, rfbench::measure::LineState::close);
  EXPECT_EQ(result.art.limits[1].state, rfbench::measure::LineState::fail);
}

TEST(Limits, ASpurRangeFromTheCarrierInWidthsInDbcAndPerBandwidth) {
  // The carrier 0 dBm at 500 Hz. 550...750 Hz at -30 dBc, one to three widths of 100 Hz below it at -20 dBm.
  auto const result = run(of("spurious", R"({"width":100,"exclude":0,"ranges":[
                               {"from":"carrier","side":"upper","start":50,"stop":250,"level":-30,"unit":"dBc"},
                               {"from":"width","side":"lower","start":1,"stop":3,"level":-20},
                               {"start":850,"stop":950,"level":-50,"bandwidth":3}]})"),
                          clean_frame(Domain::spectrum, tones({{300, -25}, {500, 0}, {700, -25}, {899, -55}, {900, -55}, {901, -55}})));
  EXPECT_NEAR(value_of(row_of(result, "range1").margin), -5, 1e-4);
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "range1").x), 700);
  EXPECT_NEAR(value_of(row_of(result, "range2").margin), 5, 1e-4);
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "range2").x), 300);
  EXPECT_NEAR(value_of(row_of(result, "range3").value), -55 + (10 * std::log10(3.0)), 1e-3);
  EXPECT_EQ(result.passed, false);
}

TEST(Measurements, AToiProductIsNeverTheToneItself) {
  auto const input = clean_frame(Domain::spectrum, tones({{380, -60}, {400, -20}, {420, -20}, {440, -60}}));
  // The window is wider than the tones are apart: -20 + (-20 - (-60)) / 2.
  auto const result = run(of("toi", R"({"window":100})"), input);
  EXPECT_NEAR(number(result, "toi_lower"), 0, 1e-4);
  EXPECT_NEAR(number(result, "toi_upper"), 0, 1e-4);
  EXPECT_DOUBLE_EQ(value_of(row_of(result, "im3_lower").x), 380);
  // Both given tones find the one signal.
  auto const one = run(of("toi", R"({"tone1":395,"tone2":405,"window":100})"), clean_frame(Domain::spectrum, tones({{400, -20}})));
  EXPECT_FALSE(one.value.has_value());
  EXPECT_EQ(one.reason, "the tones are equal");
}

} // namespace
