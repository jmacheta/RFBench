#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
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

TEST(Measure, AFormatOfAGammaIsTheTextbookValue) {
  // Γ = 0, the 50 Ω match: log mag −inf, SWR 1, Z 50 Ω, Y 0.02 S.
  auto const matched = rfbench::measure::point_formats({0, 0}, 50);
  EXPECT_TRUE(std::isinf(matched.logmag) && matched.logmag < 0);
  EXPECT_DOUBLE_EQ(matched.mag, 0);
  EXPECT_DOUBLE_EQ(matched.phase, 0);
  EXPECT_DOUBLE_EQ(matched.swr, 1);
  EXPECT_TRUE(std::isinf(matched.rl) && matched.rl > 0);
  EXPECT_DOUBLE_EQ(matched.z_r, 50);
  EXPECT_DOUBLE_EQ(matched.z_x, 0);
  EXPECT_DOUBLE_EQ(matched.z_mag, 50);
  EXPECT_DOUBLE_EQ(matched.g, 0.02);
  EXPECT_DOUBLE_EQ(matched.b, 0);
  EXPECT_DOUBLE_EQ(matched.y_mag, 0.02);
  // Γ = 1, the open: log mag 0 dB, SWR inf, Z inf, Y 0.
  auto const open = rfbench::measure::point_formats({1, 0}, 50);
  EXPECT_DOUBLE_EQ(open.logmag, 0);
  EXPECT_DOUBLE_EQ(open.rl, 0);
  EXPECT_TRUE(std::isinf(open.swr));
  EXPECT_TRUE(std::isinf(open.z_r) && std::isinf(open.z_x) && std::isinf(open.z_mag));
  EXPECT_DOUBLE_EQ(open.g, 0);
  EXPECT_DOUBLE_EQ(open.b, 0);
  EXPECT_DOUBLE_EQ(open.y_mag, 0);
  // Γ = −1, the short: phase 180°, Z 0, Y inf.
  auto const shorted = rfbench::measure::point_formats({-1, 0}, 50);
  EXPECT_DOUBLE_EQ(shorted.phase, 180);
  EXPECT_DOUBLE_EQ(shorted.z_r, 0);
  EXPECT_DOUBLE_EQ(shorted.z_x, 0);
  EXPECT_DOUBLE_EQ(shorted.z_mag, 0);
  EXPECT_TRUE(std::isinf(shorted.g) && std::isinf(shorted.y_mag));
  // Γ = −1/3, the 25 Ω load: log mag −9.54 dB, SWR 2, Z 25 Ω, Y 0.04 S.
  auto const load = rfbench::measure::point_formats({-1.0 / 3.0, 0}, 50);
  EXPECT_NEAR(load.logmag, -9.5424250943968, 1e-9);
  EXPECT_NEAR(load.rl, 9.5424250943968, 1e-9);
  EXPECT_NEAR(load.swr, 2.0, 1e-12);
  EXPECT_NEAR(load.z_r, 25.0, 1e-12);
  EXPECT_NEAR(load.z_x, 0.0, 1e-12);
  EXPECT_NEAR(load.z_mag, 25.0, 1e-12);
  EXPECT_NEAR(load.g, 0.04, 1e-12);
  EXPECT_NEAR(load.b, 0.0, 1e-12);
  EXPECT_NEAR(load.y_mag, 0.04, 1e-12);
  // Γ = 0.5j, a pure reactance: Z 30 + j40 Ω, |Z| 50, SWR 3.
  auto const reactance = rfbench::measure::point_formats({0, 0.5}, 50);
  EXPECT_NEAR(reactance.logmag, -6.0205999132796, 1e-9);
  EXPECT_NEAR(reactance.phase, 90.0, 1e-12);
  EXPECT_NEAR(reactance.swr, 3.0, 1e-12);
  EXPECT_NEAR(reactance.z_r, 30.0, 1e-12);
  EXPECT_NEAR(reactance.z_x, 40.0, 1e-12);
  EXPECT_NEAR(reactance.z_mag, 50.0, 1e-12);
  EXPECT_NEAR(reactance.g, 0.012, 1e-12);
  EXPECT_NEAR(reactance.b, -0.016, 1e-12);
  EXPECT_NEAR(reactance.y_mag, 0.02, 1e-12);
  // The delay travels through untouched.
  EXPECT_DOUBLE_EQ(rfbench::measure::point_formats({0, 0}, 50, 1.2e-9).delay, 1.2e-9);
}

TEST(Measure, AReferenceImpedanceOfZeroInAFrameCountsAsNone) {
  auto input = *complex_frame({{0, 0.5F}, {0, 0.5F}});
  input.provenance.emplace_back("reference_ohm", rfbench::device::Value{0.0});
  auto spec = marker("m1", MarkerKind::x);
  spec.x = 1;
  std::vector<MarkerSpec> const specs{spec};
  auto const readouts = rfbench::measure::evaluate_markers(input, {}, specs, places_of(specs, input, TraceMode::clear_write), 0);
  ASSERT_EQ(readouts.size(), 1U);
  ASSERT_TRUE(readouts[0].formats.has_value());
  EXPECT_NEAR(readouts[0].formats->z_r, 30.0, 1e-3);
}

TEST(Measure, AComplexReadoutCarriesTheFormatsOfItsPoint) {
  // Γ = 0.5j: log mag −6.02 dB, SWR 3, Z 30 + j40 Ω; the constant phase has a delay of 0 s.
  auto const input = complex_frame({{0, 0.5F}, {0, 0.5F}});
  auto spec = marker("m1", MarkerKind::x);
  spec.x = 1;
  auto const readouts = markers(input, {spec});
  ASSERT_EQ(readouts.size(), 1U);
  ASSERT_TRUE(readouts[0].formats.has_value());
  auto const &formats = *readouts[0].formats;
  EXPECT_NEAR(formats.logmag, -6.0205999132796, 1e-6);
  EXPECT_NEAR(formats.mag, 0.5, 1e-6);
  EXPECT_NEAR(formats.phase, 90.0, 1e-6);
  EXPECT_NEAR(formats.swr, 3.0, 1e-6);
  EXPECT_NEAR(formats.rl, 6.0205999132796, 1e-6);
  EXPECT_NEAR(formats.z_r, 30.0, 1e-3);
  EXPECT_NEAR(formats.z_x, 40.0, 1e-3);
  EXPECT_NEAR(formats.z_mag, 50.0, 1e-3);
  EXPECT_NEAR(formats.g, 0.012, 1e-6);
  EXPECT_NEAR(formats.b, -0.016, 1e-6);
  EXPECT_NEAR(formats.y_mag, 0.02, 1e-6);
  EXPECT_DOUBLE_EQ(formats.delay, 0);
}

TEST(Measure, TheGroupDelayOfADelayLineIsItsDelayForAnyAperture) {
  // The phase runs −360·f·τ degrees with τ = 1 ns; the float32 re/im keep every point within a picosecond of it.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 501U)) {
    double const frequency = 1.5e9 + (static_cast<double>(index) * 4e6);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  for(rfbench::measure::DelayAperture const aperture : {rfbench::measure::DelayAperture{.value = 2}, rfbench::measure::DelayAperture{.value = 10},
                                                        rfbench::measure::DelayAperture{.value = 4e7, .hz = true}}) {
    auto const delays = rfbench::measure::group_delay(line, freqs, aperture);
    ASSERT_EQ(delays.size(), 501U);
    for(auto const delay : delays) {
      EXPECT_NEAR(delay, 1e-9, 1e-11);
    }
  }
  // A real channel has no phase to slope, and a single point holds no frequency step.
  device::Channel const real{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{-40, -40}};
  EXPECT_TRUE(rfbench::measure::group_delay(real, {0, 1}, {}).empty());
  device::Channel const one{.id = "s21", .unit = "", .data = std::vector<std::complex<float>>{{1, 0}}};
  auto const single = rfbench::measure::group_delay(one, {0}, {});
  ASSERT_EQ(single.size(), 1U);
  EXPECT_TRUE(std::isnan(single[0]));
}

TEST(Measure, SmoothingKeepsAGapAGapAndTheRestItsValue) {
  float const none = std::numeric_limits<float>::quiet_NaN();
  Settings settings = with_limits({limit_line("L1", {{0, -3}, {4, -3}}, "dB")});
  settings.traces[0].smoothing = 40;
  Processor processor{std::move(settings)};
  auto const result = processor.process(complex_frame({{1, 0}, {none, none}, {1, 0}, {1, 0}, {1, 0}}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t const point : {0U, 2U, 3U, 4U}) {
    EXPECT_NEAR(values[point].real(), 1.0, 1e-6) << point;
  }
  EXPECT_TRUE(std::isnan(values[1].real()));
  EXPECT_EQ(result->limits.value().passed, false); // 0 dB after the gap is over the line
}

TEST(Measure, SmoothingAveragesTheComplexPointsOverItsWindow) {
  // h = round(percent/100·(count−1)/2) points either side, clipped to the trace: [0,0,4,0,0] gives [0, 4/3, 4/3, 4/3, 0] at 40 %
  // and [4/3, 1, 0.8, 1, 4/3] at 100 %.
  auto const input = complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}});
  Settings settings;
  settings.traces[0].smoothing = 40;
  Processor processor{std::move(settings)};
  auto const result = processor.process(input, schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0].real(), 0.0, 1e-6);
  EXPECT_NEAR(values[1].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[2].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[3].real(), 4.0 / 3.0, 1e-6);
  EXPECT_NEAR(values[4].real(), 0.0, 1e-6);
  Settings whole;
  whole.traces[0].smoothing = 100;
  Processor full{std::move(whole)};
  auto const averaged = full.process(complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}}, 2), schema(), 1);
  ASSERT_TRUE(averaged.has_value());
  auto const &flat = std::get<std::vector<std::complex<float>>>(averaged->frame->channels.front().data);
  auto const expected = std::to_array<double>({4.0 / 3.0, 1.0, 0.8, 1.0, 4.0 / 3.0});
  for(auto [index, value] : std::views::enumerate(flat)) {
    EXPECT_NEAR(value.real(), expected[static_cast<std::size_t>(index)], 1e-6);
  }
  Processor off{Settings{}};
  auto const kept = off.process(complex_frame({{0, 0}, {0, 0}, {4, 0}, {0, 0}, {0, 0}}, 3), schema(), 1);
  ASSERT_TRUE(kept.has_value());
  auto const &untouched = std::get<std::vector<std::complex<float>>>(kept->frame->channels.front().data);
  EXPECT_DOUBLE_EQ(untouched[2].real(), 4.0);
}

TEST(Measure, ACableLossOfAHalfReflectionIsThreeDbAndPerMetreWithALength) {
  // |S11| = 0.5 at every point: the one-way loss is −10·log10(0.5) = 3.01 dB, and with a length the mean loss per metre.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 10e-9, 0.5, 2000);
  Settings settings;
  settings.measurement = spec_of("cable_loss", R"({"start":0,"stop":0})");
  Processor processor{std::move(settings)};
  auto result = processor.process(harmonic_frame(values, delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, 3.0103, 1e-3);
  EXPECT_NEAR(*row(*result->measurement, "start_loss").value, 3.0103, 1e-3);
  EXPECT_NEAR(*row(*result->measurement, "stop_loss").value, 3.0103, 1e-3);
  EXPECT_EQ(std::ranges::count(result->measurement->rows, std::string{"per_metre"}, &rfbench::measure::Row::id), 0);
  Settings with_length;
  with_length.measurement = spec_of("cable_loss", R"({"start":0,"stop":0,"length":2.0})");
  Processor lengthened{std::move(with_length)};
  auto per = lengthened.process(harmonic_frame(delay_line(delta_f, 1.0, 10e-9, 0.5, 2000), delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(per.has_value() && per->measurement.has_value());
  ASSERT_TRUE(row(*per->measurement, "per_metre").value.has_value());
  EXPECT_NEAR(*row(*per->measurement, "per_metre").value, 1.50515, 1e-3);
}

TEST(Measure, ACableLossOnATransmissionOrOutsideWindowCarriesAReason) {
  // A transmission channel is not a reflection, and a window past the span holds no point.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 10e-9, 0.5, 2000);
  Settings settings;
  settings.measurement = spec_of("cable_loss", R"({"start":0,"stop":0})");
  Processor processor{std::move(settings)};
  auto result = processor.process(harmonic_frame(values, delta_f, "s21"), schema(), 1);
  ASSERT_TRUE(result.has_value() && result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  ASSERT_FALSE(result->measurement->warnings.empty());
  EXPECT_EQ(result->measurement->warnings.front(), "not a reflection");
  Settings outside;
  outside.measurement = spec_of("cable_loss", R"({"start":1000000000000.0,"stop":2000000000000.0})");
  Processor outside_proc{std::move(outside)};
  auto out = outside_proc.process(harmonic_frame(values, delta_f, "s11"), schema(), 1);
  ASSERT_TRUE(out.has_value() && out->measurement.has_value());
  EXPECT_FALSE(out->measurement->value.has_value());
  ASSERT_FALSE(out->measurement->warnings.empty());
  EXPECT_EQ(out->measurement->warnings.front(), "the window is outside the span");
}

TEST(Measure, ACableLossLengthIsRefusedWhenNotAboveZero) {
  Settings settings;
  settings.measurement = spec_of("cable_loss", R"({"start":0,"stop":0,"length":0})");
  auto const why = rfbench::measure::check(settings, {"s11"});
  ASSERT_TRUE(why.has_value());
  EXPECT_EQ(*why, "measurement: length is not above 0");
}

TEST(Measure, TheGroupDelayOfAQuadraticPhaseIsItsDelayForEveryAperture) {
  // The phase runs −360·c·f², so the delay is 2·c·f; a window of N points instead of ±N would not reach it.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  constexpr double curvature = 1e-17;
  for(auto index : std::views::iota(0U, 201U)) {
    double const frequency = 1.5e9 + (static_cast<double>(index) * 4e6);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * curvature * frequency * frequency;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const curved{.id = "s21", .unit = "", .data = values};
  for(rfbench::measure::DelayAperture const aperture : {rfbench::measure::DelayAperture{.value = 2}, rfbench::measure::DelayAperture{.value = 10},
                                                        rfbench::measure::DelayAperture{.value = 4e7, .hz = true}}) {
    auto const delays = rfbench::measure::group_delay(curved, freqs, aperture);
    ASSERT_EQ(delays.size(), 201U);
    std::size_t const margin = aperture.hz ? 5U : static_cast<std::size_t>(aperture.value);
    for(auto index : std::views::iota(margin, 201U - margin)) {
      EXPECT_NEAR(delays[static_cast<std::size_t>(index)], 2.0 * curvature * freqs[static_cast<std::size_t>(index)], 1e-11) << "point " << index;
    }
  }
}

TEST(Measure, ANonFinitePointIsNaNAtItselfAndTheDelayStaysFiniteAfterIt) {
  // The unwrapped phase is NaN at point 3 only and continues from the last finite one. The delay reads the window's two ends, so
  // only the windows that end at point 3 give NaN.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 7U)) {
    double const frequency = static_cast<double>(index) * 1e6;
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  values[3] = std::complex<float>{std::numeric_limits<float>::quiet_NaN(), 0};
  device::Channel const channel{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(channel, freqs, rfbench::measure::DelayAperture{.value = 2});
  ASSERT_EQ(delays.size(), 7U);
  for(auto const index : {0U, 2U, 3U, 4U, 6U}) {
    EXPECT_NEAR(delays[index], 1e-9, 1e-13) << index;
  }
  for(auto const index : {1U, 5U}) {
    EXPECT_TRUE(std::isnan(delays[index])) << index; // the window ends at the NaN point
  }
}

TEST(Measure, AHertzApertureNarrowerThanOnePointStepIsClampedToOnePoint) {
  // The aperture would hold a single point, so group_delay clamps it to ±1 point.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 5U)) {
    double const frequency = static_cast<double>(index) * 1e6;
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 1e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(line, freqs, rfbench::measure::DelayAperture{.value = 1e5, .hz = true});
  ASSERT_EQ(delays.size(), 5U);
  for(auto const delay : delays) {
    EXPECT_NEAR(delay, 1e-9, 1e-13);
  }
}

TEST(Measure, TheDelayOfADelayLineHoldsAcrossThePhaseWrap) {
  // 90° per point crosses ±180° ten times: the wrapped phase would give a wrong slope.
  std::vector<std::complex<float>> values;
  std::vector<double> freqs;
  for(auto index : std::views::iota(0U, 101U)) {
    double const frequency = 1e9 + (static_cast<double>(index) * 1e7);
    freqs.push_back(frequency);
    double const phase = -2.0 * std::numbers::pi * frequency * 25e-9;
    values.emplace_back(std::cos(phase), std::sin(phase));
  }
  device::Channel const line{.id = "s21", .unit = "", .data = values};
  auto const delays = rfbench::measure::group_delay(line, freqs, rfbench::measure::DelayAperture{.value = 2});
  ASSERT_EQ(delays.size(), 101U);
  for(auto const delay : delays) {
    EXPECT_NEAR(delay, 25e-9, 1e-11);
  }
}

TEST(Measure, TheVnaSettingsAreChecked) {
  std::vector<device::Id> const channels{"s21"};
  Settings const base; // smoothing 0, the ±2-point aperture, no ripple
  EXPECT_FALSE(rfbench::measure::check(base, channels).has_value());
  Settings smoothing = base;
  smoothing.traces[0].smoothing = 101;
  EXPECT_EQ(rfbench::measure::check(smoothing, channels).value_or(""), "trace 1: smoothing is not within 0-100");
  smoothing.traces[0].smoothing = -1;
  EXPECT_EQ(rfbench::measure::check(smoothing, channels).value_or(""), "trace 1: smoothing is not within 0-100");
  smoothing.traces[0].smoothing = 5;
  EXPECT_FALSE(rfbench::measure::check(smoothing, channels).has_value());
  std::optional<std::pair<double, double>> const window = std::pair{1.5e9, 3.5e9};
  std::optional<std::pair<double, double>> const wide = std::pair{1.0e9, 5.0e9};
  Settings aperture = base;
  aperture.delay_aperture.value = 0;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not above 0");
  // The Hz aperture may not be wider than the last frame's span, when that frame is known.
  aperture.delay_aperture.value = 4e9;
  aperture.delay_aperture.hz = true;
  EXPECT_FALSE(rfbench::measure::check(aperture, channels).has_value()); // no frame: no span to check against
  EXPECT_EQ(rfbench::measure::check(aperture, channels, window).value_or(""), "delay aperture is wider than the span");
  EXPECT_FALSE(rfbench::measure::check(aperture, channels, wide).has_value()); // 4 GHz fits the 4 GHz span
  // Whole points either side.
  aperture.delay_aperture.hz = false;
  aperture.delay_aperture.value = 2.5;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not an integer of at least 1");
  aperture.delay_aperture.value = 0.5;
  EXPECT_EQ(rfbench::measure::check(aperture, channels).value_or(""), "delay_aperture is not an integer of at least 1");
  auto table = [](std::string id) {
    return rfbench::measure::RippleTableSpec{
        .id = std::move(id), .name = "", .trace_no = 1, .format = rfbench::measure::SFormat::logmag, .bands = {{1.6e9, 1.7e9, 0.5}}};
  };
  Settings ripple = base;
  ripple.ripple = {table("")};
  EXPECT_EQ(rfbench::measure::check(ripple, channels).value_or(""), "a ripple id is empty or used twice");
  ripple.ripple = {table("R1"), table("R1")};
  EXPECT_EQ(rfbench::measure::check(ripple, channels).value_or(""), "a ripple id is empty or used twice");
  Settings many = base;
  for(auto index : std::views::iota(0, 9)) {
    many.ripple.push_back(table("R" + std::to_string(index)));
  }
  EXPECT_EQ(rfbench::measure::check(many, channels).value_or(""), "more than 8 ripple tables");
  Settings no_bands = base;
  no_bands.ripple = {rfbench::measure::RippleTableSpec{.id = "R1", .name = "", .bands = {}}};
  EXPECT_EQ(rfbench::measure::check(no_bands, channels).value_or(""), "ripple R1: a table needs at least one band");
  Settings band = base;
  band.ripple = {table("R1")};
  band.ripple[0].bands[0].f2 = 1.5e9;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: a band needs f1 below f2");
  band.ripple[0].bands[0].f2 = 1.7e9;
  band.ripple[0].bands[0].max = -1;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: the max ripple is not a number of at least 0");
  band.ripple[0].bands[0].max = 0.5;
  band.ripple[0].trace_no = 13;
  EXPECT_EQ(rfbench::measure::check(band, channels).value_or(""), "ripple R1: trace_no is not within 1-12");
  band.ripple[0].trace_no = 1;
  band.ripple[0].bands[0] = {.f1 = 9e9, .f2 = 1e10, .max = 0.5};
  EXPECT_FALSE(rfbench::measure::check(band, channels).has_value()); // no frame: no span to check against
  EXPECT_EQ(rfbench::measure::check(band, channels, window).value_or(""), "ripple R1: band 1 is outside the span");
  band.ripple[0].bands[0] = {.f1 = 3.4e9, .f2 = 3.6e9, .max = 0.5};
  EXPECT_FALSE(rfbench::measure::check(band, channels, window).has_value()); // a band touching the edge is in it
  // Each of these alone asks layer 2 for work.
  Settings only_smoothing = base;
  only_smoothing.traces[0].smoothing = 5;
  EXPECT_TRUE(rfbench::measure::active(only_smoothing));
  Settings only_ripple = base;
  only_ripple.ripple = {table("R1")};
  EXPECT_TRUE(rfbench::measure::active(only_ripple));
  Settings only_aperture = base;
  only_aperture.delay_aperture.value = 10;
  EXPECT_TRUE(rfbench::measure::active(only_aperture));
  EXPECT_FALSE(rfbench::measure::active(base));
}

TEST(Measure, ACableLossReadsItsWindowToTheSpansEndsAndSkipsAPointWithoutReflection) {
  auto const input = harmonic_frame({{0.5F, 0}, {0, 0}, {0.25F, 0}}, 1e6, "s11");
  auto const loss = [&input](double start, double stop) {
    Processor processor{measured_settings({.id = "cable_loss", .fields = {{"start", start}, {"stop", stop}}})};
    return processor.process(input, schema(), 1).value().measurement.value();
  };
  double const half = -10.0 * std::log10(0.5);
  EXPECT_NEAR(loss(0, 0).value.value(), 1.5 * half, 1e-6); // the mean of 3.01 and 6.02 dB
  EXPECT_NEAR(loss(1e6, 1e6).value.value(), half, 1e-6);
  EXPECT_NEAR(loss(3e6, 3e6).value.value(), 2 * half, 1e-6);
}

TEST(Measure, SmoothingOverTheWholeSpanOfTwoPointsIsTheirMean) {
  Settings settings;
  settings.traces[0].smoothing = 100;
  Processor processor{std::move(settings)};
  auto const out = processor.process(complex_frame({{1, 2}, {3, 6}}), schema(), 1).value();
  for(auto const value : std::get<std::vector<std::complex<float>>>(out.frame->channels.front().data)) {
    EXPECT_FLOAT_EQ(value.real(), 2.0F);
    EXPECT_FLOAT_EQ(value.imag(), 4.0F);
  }
}

} // namespace
