// One row per measurement: right values, units, level offset, gaps, the window outside the span, and stability on noise.

#include <algorithm>
#include <cmath>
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
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "measurement_rows.hpp"

#include "rfbench/measure/measure.hpp"

namespace {

using namespace measurement_test;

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

/** A row's value; "" is the result's own. */
double number(MeasurementResult const &result, std::string const &id = "") { return value_of(id.empty() ? result.value : row_of(result, id).value); }

std::vector<double> numbers(MeasurementResult const &result, std::vector<std::string> const &ids) {
  std::vector<double> out(ids.size());
  std::ranges::transform(ids, out.begin(), [&result](std::string const &id) { return number(result, id); });
  return out;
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
