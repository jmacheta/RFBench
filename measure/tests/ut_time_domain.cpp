#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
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

rfbench::measure::TimeMode mode_of(std::string_view name) {
  return named<rfbench::measure::TimeMode>(name, {"off", "lowpass_impulse", "lowpass_step", "bandpass"});
}

rfbench::measure::TimeWindow window_of(std::string_view name) {
  return named<rfbench::measure::TimeWindow>(name, {"rect", "hamming", "hann", "kaiser"});
}

rfbench::measure::GateShape shape_of(std::string_view name) { return named<rfbench::measure::GateShape>(name, {"rect", "normal", "wide"}); }

std::optional<rfbench::measure::Result> run_time_domain(rfbench::measure::TimeDomainSpec spec, std::shared_ptr<Frame const> const &input) {
  Settings settings;
  settings.time_domain = spec;
  Processor processor{std::move(settings)};
  return processor.process(input, schema(), 1);
}

// Against the direct Fourier sums: eight points 10 MHz apart, padded to 64 bins, so a time grid on whole bins reads the sums
// themselves.
constexpr std::size_t bins = 64;

constexpr double sweep_dc = 1.0; // the low-pass DC point: the first two samples extrapolated

double seconds_of(double bin) { return bin / (bins * bin_step); }

std::shared_ptr<Frame const> sweep_frame() {
  std::vector<std::complex<float>> values;
  values.reserve(sweep.size());
  for(double const value : sweep) {
    values.emplace_back(static_cast<float>(value), 0.0F);
  }
  return harmonic_frame(values, bin_step);
}

// Symmetric, x in 0…1.
double window_at(std::string const &name, double place) {
  double const turn = std::cos(2.0 * std::numbers::pi * place);
  if(name == "hann") {
    return 0.5 - (0.5 * turn);
  }
  if(name == "hamming") {
    return 0.54 - (0.46 * turn);
  }
  double const offset = (2.0 * place) - 1.0;
  return name == "kaiser" ? std::cyl_bessel_i(0.0, 6.0 * std::sqrt(std::max(0.0, 1.0 - (offset * offset)))) / std::cyl_bessel_i(0.0, 6.0) : 1.0;
}

// The band-pass's measured points, or the low-pass's DC point, harmonics and mirrors.
std::array<double, bins> spectrum_of(bool lowpass) {
  std::array<double, bins> out{};
  for(std::size_t k = 0; k < sweep.size(); ++k) {
    if(lowpass) {
      out.at(k + 1) = out.at(bins - k - 1) = sweep.at(k);
    } else {
      out.at(k) = sweep.at(k);
    }
  }
  out[0] = lowpass ? sweep_dc : out[0];
  return out;
}

std::complex<double> rotor(int turns) { return std::polar(1.0, 2.0 * std::numbers::pi * turns / static_cast<double>(bins)); }

class TimeWindow : public ::testing::TestWithParam<std::tuple<std::string, std::string>> {};

class TimeGate : public ::testing::TestWithParam<std::tuple<std::string, std::string, std::string, double, double>> {};

TEST(Measure, ABandpassTransformOfADelayLinePeaksAtItsDelayWithBothDistances) {
  // S21 = e^(−jωτ), τ = 25 ns: the impulse peaks at τ (output index 250 of the 0…100 ns grid) with height 1; the distance is τ·c
  // for the transmission and τ·c/2 for the reflection.
  auto const delta_f = 1e7;
  auto const tau = 25e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 250U);
  EXPECT_NEAR(time[argmax], tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 1e-3);
  EXPECT_NEAR(result->time_domain->transmission_distance[argmax], tau * speed_of_light, 1e-6);
  EXPECT_NEAR(result->time_domain->reflection_distance[argmax], tau * speed_of_light / 2.0, 1e-6);
}

TEST(Measure, ABandpassPeakOfADelayBetweenTwoBinsReadsItsDelayAndLevel) {
  // τ = 20.1 ns: the peak sits 0.6 of a bin past a sample of the 12.2 ps grid, which the quadratic interpolation reads within
  // half a percent.
  auto const delta_f = 1e7;
  auto const tau = 20.1e-9;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 201U);
  EXPECT_NEAR(time[argmax], tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 5e-3);
}

TEST(Measure, AMismatchOnAMatchedLinePeaksInBandpassAtTheRoundTrip) {
  // S11 = Γ·e^(−j2ωτ), Γ = 0.3 and 2τ = 2 ns, 163.84 points into the transform's grid: the peak stands at 2τ with height Γ.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 0.3, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 20U);
  EXPECT_NEAR(values[argmax], 0.3, 1.5e-3);
  EXPECT_NEAR(result->time_domain->reflection_distance[argmax], 2.0 * tau * speed_of_light / 2.0, 0.01);
}

TEST(Measure, AVelocityFactorScalesTheDistanceGrid) {
  // vf = 0.66: the transmission distance is τ·0.66·c, the reflection distance half of it.
  auto const delta_f = 1e7;
  auto const tau = 25e-9;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.velocity_factor = 0.66;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const argmax = 250U;
  EXPECT_NEAR(result->time_domain->transmission_distance[argmax], tau * 0.66 * speed_of_light, 1e-6);
  EXPECT_NEAR(result->time_domain->reflection_distance[argmax], tau * 0.66 * speed_of_light / 2.0, 1e-6);
}

TEST(Measure, ALowpassImpulseOfAnOpenLinePeaksAtTheRoundTripDelay) {
  // S11 = e^(−j2ωτ), τ = 1 ns: the low-pass impulse peaks at 2τ = 2 ns (output index 20) with height 1.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::lowpass_impulse;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  auto const &time = result->time_domain->time;
  auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
  EXPECT_EQ(argmax, 20U);
  EXPECT_NEAR(time[argmax], 2.0 * tau, 1e-10);
  EXPECT_NEAR(values[argmax], 1.0, 1e-2);
}

TEST(Measure, ALowpassStepOfAnOpenShortAndMismatchSettlesAtTheReflection) {
  // S11 = ρ·e^(−j2ωτ): the step settles at ρ, +1 for an open, −1 for a short, Γ for a mismatch, within the few percent of the
  // linear DC extrapolation.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  for(auto [rho, expected] : {std::pair{1.0, 1.0}, {-1.0, -1.0}, {0.3, 0.3}}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::lowpass_step;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, rho, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at(0);
    EXPECT_NEAR(values.back(), expected, 0.05);
  }
}

TEST(Measure, ALowpassStepSettlesAtTheReflectionForEveryWindow) {
  // window[0] = 1 makes the un-normalised response's sum the DC point, so the window does not move where the step settles.
  auto const delta_f = 1e7;
  auto const tau = 1e-9;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::lowpass_step;
    spec.window = window_of(window);
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, tau, 0.3, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at(0);
    EXPECT_NEAR(values.back(), 0.3, 0.05);
  }
}

TEST(Measure, AWindowKeepsThePeakAndRectLeaksMoreThanHannOrKaiser) {
  // The peak stays at its delay with height 1, and the rectangular window's skirt stands above Hann's and Kaiser's.
  auto const delta_f = 1e7;
  auto sidelobe = [&](std::string const &window, double tau, std::size_t index, double height_tol) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::bandpass;
    spec.window = window_of(window);
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, tau, 1.0, 2000), delta_f, "s21"));
    EXPECT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at(0);
    auto const argmax = static_cast<std::size_t>(std::ranges::max_element(values) - values.begin());
    EXPECT_EQ(argmax, index);
    EXPECT_NEAR(values[argmax], 1.0, height_tol);
    double max_side = 0; // the skirt beyond the main lobe, in the far half of the range
    for(std::size_t j = 500; j < values.size(); ++j) {
      max_side = std::max(max_side, values[j]);
    }
    return max_side;
  };
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    sidelobe(window, 25e-9, 250U, 1e-3);   // the delay on a point of the transform's grid
    sidelobe(window, 20.1e-9, 201U, 5e-3); // the delay between two of them
  }
  EXPECT_GT(sidelobe("rect", 25e-9, 250U, 1e-3), sidelobe("hann", 25e-9, 250U, 1e-3));
  EXPECT_GT(sidelobe("rect", 25e-9, 250U, 1e-3), sidelobe("kaiser", 25e-9, 250U, 1e-3));
}

TEST(Measure, ANonHarmonicGridIsRefusedForLowpassButAcceptedForBandpass) {
  // The low-pass refuses a grid whose start is not the step; the band-pass takes it.
  auto const delta_f = 1e7;
  auto const values = delay_line(delta_f, 1.0, 25e-9, 1.0, 2000);
  auto const non_harmonic = [&](std::string id) {
    auto out = std::make_shared<Frame>();
    out->stream = "spectrum";
    out->sequence = 1;
    out->settings_sequence = 1;
    auto const count = static_cast<std::uint32_t>(values.size());
    out->x = device::Axis{.points = device::Grid{.start = 5e7, .stop = 5e7 + (delta_f * (count - 1)), .count = count}, .unit = "Hz"};
    out->channels.push_back(device::Channel{.id = std::move(id), .unit = "", .data = values});
    return out;
  };
  rfbench::measure::TimeDomainSpec lowpass;
  lowpass.mode = rfbench::measure::TimeMode::lowpass_impulse;
  auto refused = run_time_domain(lowpass, non_harmonic("s11"));
  ASSERT_TRUE(refused.has_value() && refused->time_domain.has_value());
  EXPECT_EQ(refused->time_domain->reason, "low-pass needs start equal to the frequency step");
  EXPECT_TRUE(refused->time_domain->values.empty());
  rfbench::measure::TimeDomainSpec bandpass;
  bandpass.mode = rfbench::measure::TimeMode::bandpass;
  auto accepted = run_time_domain(bandpass, non_harmonic("s21"));
  ASSERT_TRUE(accepted.has_value() && accepted->time_domain.has_value());
  EXPECT_EQ(accepted->time_domain->reason, "");
  EXPECT_FALSE(accepted->time_domain->values.empty());
}

TEST(Measure, AnImpulseResponseIsReadAcrossTheWrap) {
  // Real samples give an even response: half a bin before 0 reads as half a bin after it.
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::lowpass_impulse;
  spec.points = 2;
  spec.start = -seconds_of(0.5);
  spec.stop = seconds_of(0.5);
  auto const result = run_time_domain(spec, sweep_frame());
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  EXPECT_NEAR(values.at(0), values.at(1), 1e-9);
}

TEST(Measure, AHannWindowOverTwoPointsIsRefused) {
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.window = rfbench::measure::TimeWindow::hann;
  auto const result = run_time_domain(spec, harmonic_frame({{1, 0}, {1, 0}}, 1e7, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "too few points");
}

TEST(Measure, ATimeBeyondTheAliasFreeRangeIsRefused) {
  // The alias-free range is 1/Δf = 100 ns.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.stop = 2e-7;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.0, 2000), delta_f, "s21"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "time outside the alias-free range");
  EXPECT_TRUE(result->time_domain->values.empty());
}

TEST(Measure, ATimeGridPastTheRangeOrDescendingIsRefused) {
  // The alias-free range is 1/Δf = 100 ns.
  auto const delta_f = 1e7;
  auto const frame = harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.0, 2000), delta_f, "s21");
  rfbench::measure::TimeDomainSpec past;
  past.mode = rfbench::measure::TimeMode::bandpass;
  past.start = 2e-7; // past the 100 ns range, the stop defaults to it
  auto first = run_time_domain(past, frame);
  ASSERT_TRUE(first.has_value() && first->time_domain.has_value());
  EXPECT_EQ(first->time_domain->reason, "time outside the alias-free range");
  rfbench::measure::TimeDomainSpec descending;
  descending.mode = rfbench::measure::TimeMode::bandpass;
  descending.start = 8e-8;
  descending.stop = 2e-8; // both inside the range, but the start is above the stop
  auto second = run_time_domain(descending, frame);
  ASSERT_TRUE(second.has_value() && second->time_domain.has_value());
  EXPECT_EQ(second->time_domain->reason, "the time stop is below its start");
}

TEST(Measure, TheTimeDomainFieldsAreChecked) {
  // A band-pass with the default fields is valid.
  Settings settings;
  auto const refuse = [&](rfbench::measure::TimeDomainSpec const &time_domain) {
    settings.time_domain = time_domain;
    return rfbench::measure::check(settings, {"s11"}).value_or("");
  };
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass}), "");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .kaiser_beta = -1}),
            "time_domain kaiser_beta is not 0 to 100");
  // std::cyl_bessel_i throws here
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .kaiser_beta = 1e9}),
            "time_domain kaiser_beta is not 0 to 100");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .points = 1}),
            "time_domain points is not within 2-10001");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .points = 10002}),
            "time_domain points is not within 2-10001");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .velocity_factor = 0}),
            "time_domain velocity_factor is not above 0 and at most 1");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .velocity_factor = 2}),
            "time_domain velocity_factor is not above 0 and at most 1");
  EXPECT_EQ(refuse(rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass,
                                                    .dtf_threshold = std::numeric_limits<double>::quiet_NaN()}),
            "time_domain dtf_threshold is not a number");
}

TEST(Measure, TwoFaultsAreListedByDistanceAndLevel) {
  // S11 = 0.5·e^(−j2ωτ1) + 0.25·e^(−j2ωτ2), round trips 20 ns and 60 ns between two points of the grid: highest level first, at
  // 2τ·c/2 and 20·log10|Γ|.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto first = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000);
  auto second = delay_line(delta_f, 2.0, 30e-9, 0.25, 2000);
  for(std::size_t k = 0; k < first.size(); ++k) {
    first[k] += second[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.dtf_threshold = -13;
  auto result = run_time_domain(spec, harmonic_frame(first, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &found = result->time_domain->faults.at(0);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_GT(found[0].level_db, found[1].level_db);
  EXPECT_NEAR(found[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[1].distance, 60e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[0].level_db, 20.0 * std::log10(0.5), 0.05);
  EXPECT_NEAR(found[1].level_db, 20.0 * std::log10(0.25), 0.05);
}

TEST(Measure, ANanPointIsTreatedAsZeroAndWarned) {
  // A NaN point is 0 after the window: the result warns, and no NaN reaches the response.
  auto const delta_f = 1e7;
  auto values = delay_line(delta_f, 1.0, 25e-9, 1.0, 2000);
  values[1000] = {std::numeric_limits<float>::quiet_NaN(), 0.0F};
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(values, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  bool warned = false;
  for(auto const &warning : result->time_domain->warnings) {
    warned = warned || warning.find("NaN") != std::string::npos;
  }
  EXPECT_TRUE(warned);
  auto const &values_out = result->time_domain->values.at(0);
  for(auto const value : values_out) {
    EXPECT_TRUE(std::isfinite(value));
  }
}

TEST(Measure, AnOverOneReflectionIsCarriedAsItIs) {
  // The LibreVNA's noise can put |S11| slightly above 1: the transform does not clamp it.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 25e-9, 1.2, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &values = result->time_domain->values.at(0);
  auto const peak = *std::ranges::max_element(values);
  EXPECT_NEAR(peak, 1.2, 1e-2);
}

TEST(Measure, ABandpassGateKeepsOneReflectionAndANotchRemovesIt) {
  // S11 = e^(−j2ωτ1) + e^(−j2ωτ2), round trips 20 ns and 60 ns: a gate on the first leaves its S alone, a notch leaves the second.
  auto const delta_f = 1e7;
  auto const first_reflection = delay_line(delta_f, 2.0, 10e-9, 1.0, 2000);
  auto const second_reflection = delay_line(delta_f, 2.0, 30e-9, 1.0, 2000);
  auto input = first_reflection;
  for(std::size_t k = 0; k < input.size(); ++k) {
    input[k] += second_reflection[k];
  }
  auto const kept = [&input, delta_f](bool notch) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::bandpass;
    spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = rfbench::measure::GateShape::wide, .notch = notch};
    Settings settings;
    settings.time_domain = spec;
    Processor processor{std::move(settings)};
    return processor.process(harmonic_frame(input, delta_f, "s11"), schema(), 1);
  };
  auto const bandpass_gated = kept(false);
  ASSERT_TRUE(bandpass_gated.has_value());
  auto const &bandpass_s = std::get<std::vector<std::complex<float>>>(bandpass_gated->frame->channels.front().data);
  // The middle of the span: away from the band edges.
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(bandpass_s[k].real(), first_reflection[k].real(), 0.01);
    EXPECT_NEAR(bandpass_s[k].imag(), first_reflection[k].imag(), 0.01);
  }
  auto const notch_gated = kept(true);
  ASSERT_TRUE(notch_gated.has_value());
  auto const &notch_s = std::get<std::vector<std::complex<float>>>(notch_gated->frame->channels.front().data);
  // |notch_s| ≈ |second_reflection| = 1.
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(std::abs(notch_s[k]), 1.0, 0.05);
  }
}

TEST(Measure, ALowpassStepOfAnOpenAndAShortHoldsAtTheReflectionForEveryWindow) {
  // The round trip 20.3 ns lies between two points of the transform's grid: the step holds the reflection within 5 % from one
  // point after the edge on, and is near 0 before it.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    for(auto [rho, expected] : {std::pair{1.0, 1.0}, {-1.0, -1.0}}) {
      rfbench::measure::TimeDomainSpec spec;
      spec.mode = rfbench::measure::TimeMode::lowpass_step;
      spec.window = window_of(window);
      auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 10.15e-9, rho, 2000), delta_f, "s11"));
      ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
      auto const &values = result->time_domain->values.at(0);
      // The round trip 20.3 ns is output index 203 of the 0.1 ns grid; index 204 is one point past the edge.
      for(std::size_t index = 0; index <= 202; ++index) {
        EXPECT_NEAR(values[index], 0.0, 0.05) << window << " rho=" << rho << " index=" << index;
      }
      for(std::size_t index = 204; index < values.size(); ++index) {
        EXPECT_NEAR(values[index], expected, 0.05) << window << " rho=" << rho << " index=" << index;
      }
    }
  }
}

TEST(Measure, ALowpassImpulseBetweenTwoBinsReadsItsLevel) {
  // 2.0125 ns falls between two points of the grid. The mirrored spectrum must be zero-padded to four times its bins: with two
  // the low-pass read a half-bin reflection up to 26 % low.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::lowpass_impulse;
    spec.window = window_of(window);
    spec.points = 10001;
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 1.00625e-9, 1.0, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &values = result->time_domain->values.at(0);
    auto const peak = *std::ranges::max_element(values);
    EXPECT_NEAR(peak, 1.0, 0.02) << window;
  }
}

TEST(Measure, ABandpassGateKeepsOneReflectionForEveryWindowAndShape) {
  // The gate acts on the unwindowed response: with the window left in the gated S, Hann or Kaiser distorted it down to −32 dB
  // at the band edges.
  auto const delta_f = 1e7;
  auto const first_reflection = delay_line(delta_f, 2.0, 10e-9, 1.0, 2000); // the round trip 20 ns, |S| = 1
  auto input = first_reflection;
  auto const second_reflection = delay_line(delta_f, 2.0, 30e-9, 1.0, 2000); // the round trip 60 ns
  for(std::size_t k = 0; k < input.size(); ++k) {
    input[k] += second_reflection[k];
  }
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    for(auto const *const shape : {"rect", "normal", "wide"}) {
      rfbench::measure::TimeDomainSpec spec;
      spec.mode = rfbench::measure::TimeMode::bandpass;
      spec.window = window_of(window);
      spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = shape_of(shape), .notch = false};
      auto result = run_time_domain(spec, harmonic_frame(input, delta_f, "s11"));
      ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
      ASSERT_TRUE(result->time_domain->gate.has_value()) << window << " " << shape;
      auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
      for(std::size_t k = 200; k < 1800; ++k) {
        double const gated_db = 20.0 * std::log10(static_cast<double>(std::abs(gated_s[k])));
        double const alone_db = 20.0 * std::log10(static_cast<double>(std::abs(first_reflection[k])));
        EXPECT_NEAR(gated_db, alone_db, 0.2) << window << " " << shape << " k=" << k;
      }
    }
  }
}

TEST(Measure, ANormalGateKeepsAReflectionOneNsOffCentre) {
  // `normal` is flat over its interval with Kaiser half-window edges beyond it: 1 ns off-centre in a 4 ns gate loses under
  // 0.1 dB; a full Kaiser bell took 6.3 dB.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = 18e-9, .stop = 22e-9, .shape = rfbench::measure::GateShape::normal, .notch = false};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 9.5e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 200; k < 1800; ++k) {
    EXPECT_GE(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), -0.1) << "k=" << k;
  }
}

TEST(Measure, ATimeDomainListsOneFaultPerReflectionForEveryWindow) {
  // No window sidelobe of a stronger peak and nothing from the wrapped t < 0 response.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::bandpass;
    spec.window = window_of(window);
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 10.15e-9, 0.5, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &found = result->time_domain->faults.at(0);
    ASSERT_EQ(found.size(), 1U) << window;
    EXPECT_NEAR(found[0].distance, 20.3e-9 * speed_of_light / 2.0, 0.01) << window;
    EXPECT_NEAR(found[0].level_db, 20.0 * std::log10(0.5), 0.05) << window;
  }
}

TEST(Measure, AKaiserWindowListsOneFaultPerReflectionForEveryBeta) {
  for(double const beta : {1.0, 2.0, 3.0, 4.0, 5.0, 7.0, 9.0, 10.0, 12.0}) {
    auto const result = run_time_domain(
        {.mode = rfbench::measure::TimeMode::bandpass, .window = rfbench::measure::TimeWindow::kaiser, .kaiser_beta = beta, .dtf_threshold = -30},
        harmonic_frame(delay_line(1e7, 2.0, 10.15e-9, 0.5, 2000), 1e7, "s11"));
    EXPECT_EQ(result.value().time_domain.value().faults.at(0).size(), 1U) << beta;
  }
}

TEST(Measure, ALowpassStepReadsAReflectionAtThePortWhole) {
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    for(double const delay : {0.0, 25e-12, 1e-9}) {
      auto const result = run_time_domain({.mode = rfbench::measure::TimeMode::lowpass_step, .window = window_of(window)},
                                          harmonic_frame(delay_line(3e7, 2.0, delay, 0.5, 200), 3e7, "s11"));
      auto const &values = result.value().time_domain.value().values.at(0);
      EXPECT_NEAR(values.at(values.size() / 2), 0.5, 0.01) << window << " " << delay;
      EXPECT_NEAR(values.back(), 0.5, 0.02) << window << " " << delay;
    }
  }
}

TEST(Measure, AGateFromZeroKeepsAReflectionAtThePort) {
  rfbench::measure::TimeDomainSpec const spec{
      .mode = rfbench::measure::TimeMode::bandpass,
      .gate = rfbench::measure::TimeGateSpec{.on = true, .start = 0, .stop = 5e-9, .shape = rfbench::measure::GateShape::normal}};
  auto const result = run_time_domain(spec, harmonic_frame(delay_line(3e7, 2.0, 0, 0.5, 200), 3e7, "s11"));
  auto const &gated = std::get<std::vector<std::complex<float>>>(result.value().frame->channels.front().data);
  EXPECT_NEAR(std::abs(gated.at(100)), 0.5, 0.01);
}

TEST(Measure, ATimeDomainNeedsAnEvenFrequencySweep) {
  auto const reason = [](device::Axis const &axis) {
    auto changed = std::make_shared<Frame>(*harmonic_frame(delay_line(1e7, 2.0, 1e-9, 0.5, 4), 1e7, "s11"));
    changed->x = axis;
    return run_time_domain({.mode = rfbench::measure::TimeMode::bandpass}, changed).value().time_domain.value().reason;
  };
  EXPECT_EQ(reason({.points = std::vector<double>{1e7, 2e7, 3.005e7, 4e7}, .unit = "Hz"}), "");
  EXPECT_EQ(reason({.points = std::vector<double>{1e7, 2e7, 8e7, 9e7}, .unit = "Hz"}), "needs evenly spaced points");
  EXPECT_EQ(reason({.points = device::Grid{.start = -30, .stop = 0, .count = 4}, .unit = "dBm"}), "needs a frequency sweep");
  EXPECT_EQ(reason({.points = device::Grid{.start = 1e9, .stop = 1e9, .count = 4}, .unit = "Hz"}), "needs a frequency sweep");
}

TEST(Measure, ATimeDomainListsBothFaultsTwentyDbApart) {
  // 20 dB and 1 m apart: the second sits above the first's sidelobe floor plus the 0.5 dB tolerance.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto first = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000);       // the round trip 20 ns
  auto second = delay_line(delta_f, 2.0, 13.335e-9, 0.05, 2000); // the round trip 26.67 ns, 1 m further
  for(std::size_t k = 0; k < first.size(); ++k) {
    first[k] += second[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(first, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &found = result->time_domain->faults.at(0);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_GT(found[0].level_db, found[1].level_db);
  EXPECT_NEAR(found[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[1].distance, 26.67e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[0].level_db, 20.0 * std::log10(0.5), 0.05);
  EXPECT_NEAR(found[1].level_db, 20.0 * std::log10(0.05), 0.15);
}

TEST(Measure, ATimeDomainMasksTheWrappedSideOfTheTZeroResponse) {
  // A reflection at t ≈ 0 rings across the band edges, and its negative-time side wraps to the cells before 1/Δf: the skirt rule
  // measures across the wrap.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 0.025e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  auto const &found = result->time_domain->faults.at(0);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_NEAR(found[0].distance, 0.05e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[0].level_db, 0.0, 0.05);
}

TEST(Measure, ATimeDomainListsTheTZeroReflectionItselfAndNoneOfItsWrap) {
  // An open at the port plane peaks at the first grid point, whose left neighbour is the grid's wrap.
  auto const delta_f = 1e7;
  for(auto const *const window : {"rect", "hamming", "hann", "kaiser"}) {
    rfbench::measure::TimeDomainSpec spec;
    spec.mode = rfbench::measure::TimeMode::bandpass;
    spec.window = window_of(window);
    auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 1.0, 0.0, 1.0, 2000), delta_f, "s11"));
    ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
    auto const &found = result->time_domain->faults.at(0);
    ASSERT_EQ(found.size(), 1U) << window;
    EXPECT_NEAR(found[0].distance, 0.0, 0.01);
    EXPECT_NEAR(found[0].level_db, 0.0, 0.05);
  }
}

TEST(Measure, AGateAcrossZeroKeepsAReflectionAtZeroWhole) {
  // The gate may start down to -1/(2 Δf): the bins past the middle of the transform map to negative time.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = -1e-9, .stop = 1e-9, .shape = rfbench::measure::GateShape::rect, .notch = false};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 0.0, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  ASSERT_TRUE(result->time_domain->gate.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 200; k < 1800; ++k) {
    EXPECT_NEAR(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), 0.0, 0.3) << "k=" << k;
  }
}

TEST(Measure, ATimeDomainMasksTheWrappedSkirtWhenTheSearchStartsPastTheTZeroLobe) {
  // With the search starting at 1 ns the t≈0 peak is out of range, yet its wrapped skirt stays masked by it.
  auto const delta_f = 1e7;
  auto const speed_of_light = 299792458.0;
  auto values = delay_line(delta_f, 1.0, 0.0, 1.0, 2000);  // a full reflection at t = 0, the port plane
  auto fault = delay_line(delta_f, 2.0, 10e-9, 0.5, 2000); // a 0.5 reflection at the 20 ns round trip
  for(std::size_t k = 0; k < values.size(); ++k) {
    values[k] += fault[k];
  }
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.start = 1e-9;
  auto result = run_time_domain(spec, harmonic_frame(values, delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  auto const &found = result->time_domain->faults.at(0);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_NEAR(found[0].distance, 20e-9 * speed_of_light / 2.0, 0.01);
  EXPECT_NEAR(found[0].level_db, 20.0 * std::log10(0.5), 0.05);
}

TEST(Measure, ATaperedGateWithANegativeStartKeepsTheNegativeTimeRepresentative) {
  // The 52 ns round trip also stands at −48 ns, inside the wide gate [−49, +2] ns: the weight is the max of both, as the gate's
  // taper alone gives it a small positive-time weight.
  auto const delta_f = 1e7;
  rfbench::measure::TimeDomainSpec spec;
  spec.mode = rfbench::measure::TimeMode::bandpass;
  spec.gate = rfbench::measure::TimeGateSpec{.on = true, .start = -49e-9, .stop = 2e-9, .shape = rfbench::measure::GateShape::wide, .notch = false};
  auto result = run_time_domain(spec, harmonic_frame(delay_line(delta_f, 2.0, 26e-9, 1.0, 2000), delta_f, "s11"));
  ASSERT_TRUE(result.has_value() && result->time_domain.has_value());
  EXPECT_EQ(result->time_domain->reason, "");
  ASSERT_TRUE(result->time_domain->gate.has_value());
  auto const &gated_s = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  for(std::size_t k = 700; k < 1300; ++k) {
    EXPECT_NEAR(20.0 * std::log10(static_cast<double>(std::abs(gated_s[k]))), 0.0, 0.3) << "k=" << k;
  }
}

TEST_P(TimeWindow, TheImpulseResponseIsTheWindowedSpectrumsSumOverTheWindowsSum) {
  auto const &[mode, window] = GetParam();
  bool const lowpass = mode == "lowpass_impulse";
  auto const result = run_time_domain(
      {.mode = mode_of(mode), .window = window_of(window), .start = seconds_of(-8), .stop = seconds_of(55), .points = bins}, sweep_frame());
  auto const &out = result.value().time_domain.value();
  auto const spectrum = spectrum_of(lowpass);
  std::array<double, bins> weights{};
  for(std::size_t k = 0; k < sweep.size(); ++k) {
    if(lowpass) { // the right half of the window over 0…f_max, mirrored
      for(std::size_t const harmonic : {k + 1, bins - k - 1}) {
        weights.at(harmonic) = window_at(window, 0.5 + (0.5 * static_cast<double>(k + 1) / static_cast<double>(sweep.size())));
      }
    } else {
      weights.at(k) = window_at(window, static_cast<double>(k) / static_cast<double>(sweep.size() - 1));
    }
  }
  weights[0] = lowpass ? window_at(window, 0.5) : weights[0];
  double sum = 0;
  for(double const weight : weights) {
    sum += weight;
  }
  for(std::size_t point = 0; point < bins; ++point) {
    int const bin = static_cast<int>(point) - 8;
    std::complex<double> response;
    for(std::size_t k = 0; k < bins; ++k) {
      response += weights.at(k) * spectrum.at(k) * rotor(static_cast<int>(k) * bin);
    }
    EXPECT_NEAR(out.time.at(point), seconds_of(bin), 1e-15);
    EXPECT_NEAR(out.values.at(0).at(point), (lowpass ? response.real() : std::abs(response)) / sum, 1e-6) << point;
  }
}

INSTANTIATE_TEST_SUITE_P(Transforms, TimeWindow,
                         ::testing::Combine(::testing::Values("bandpass", "lowpass_impulse"),
                                            ::testing::Values("rect", "hamming", "hann", "kaiser")));

TEST_P(TimeGate, TheGatedSweepIsTheGatedImpulseResponseTransformedBack) {
  auto const &[mode, shape, type, first, last] = GetParam();
  bool const lowpass = mode == "lowpass_impulse";
  auto const result =
      run_time_domain({.mode = mode_of(mode),
                       .points = bins,
                       .gate =
                           rfbench::measure::TimeGateSpec{
                               .on = true, .start = seconds_of(first), .stop = seconds_of(last), .shape = shape_of(shape), .notch = type == "notch"}},
                      sweep_frame());
  ASSERT_EQ(result.value().time_domain.value().reason, "");
  auto const &gated = std::get<std::vector<std::complex<float>>>(result.value().frame->channels.front().data);
  // 1 inside the gate; `normal` and `wide` taper beyond each edge over half and the whole of its width.
  auto const gate = [&](double bin) {
    if(bin >= first && bin <= last) {
      return 1.0;
    }
    double const width = shape == "rect" ? 0.0 : (shape == "wide" ? 1.0 : 0.5) * (last - first);
    double const part = (bin < first ? first - bin : bin - last) / width;
    return part < 1.0 ? (std::cyl_bessel_i(0.0, 6.0 * std::sqrt(1.0 - (part * part))) - 1.0) / (std::cyl_bessel_i(0.0, 6.0) - 1.0) : 0.0;
  };
  auto const spectrum = spectrum_of(lowpass);
  std::array<std::complex<double>, bins> impulse{};
  for(std::size_t n = 0; n < bins; ++n) {
    for(std::size_t k = 0; k < bins; ++k) {
      impulse.at(n) += spectrum.at(k) * rotor(static_cast<int>(k * n)) / static_cast<double>(bins);
    }
    auto const at_bin = static_cast<double>(n);
    // The bins past the middle also stand at their negative times.
    double const weight = n >= bins / 2 ? std::max(gate(at_bin), gate(at_bin - static_cast<double>(bins))) : gate(at_bin);
    impulse.at(n) *= type == "notch" ? 1.0 - weight : weight;
  }
  for(std::size_t point = 0; point < sweep.size(); ++point) {
    std::complex<double> expected;
    for(std::size_t n = 0; n < bins; ++n) {
      expected += impulse.at(n) * rotor(-static_cast<int>((point + (lowpass ? 1 : 0)) * n));
    }
    EXPECT_NEAR(gated.at(point).real(), expected.real(), 1e-6) << point;
    EXPECT_NEAR(gated.at(point).imag(), expected.imag(), 1e-6) << point;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Transforms, TimeGate,
    ::testing::Values(std::tuple{"bandpass", "rect", "bandpass", 4.0, 12.0}, std::tuple{"bandpass", "normal", "bandpass", 4.0, 12.0},
                      std::tuple{"bandpass", "wide", "notch", 9.5, 15.5}, std::tuple{"bandpass", "normal", "bandpass", -6.5, 5.5},
                      std::tuple{"bandpass", "normal", "bandpass", 0.0, 6.0}, std::tuple{"lowpass_impulse", "wide", "bandpass", 4.5, 12.5},
                      std::tuple{"lowpass_impulse", "rect", "notch", -6.5, 5.5}));

TEST(Measure, ALowpassStepOfTwoPointsSettlesAtTheExtrapolatedDcPoint) {
  auto const result = run_time_domain({.mode = rfbench::measure::TimeMode::lowpass_step}, harmonic_frame({{0.5F, 0.0F}, {0.3F, 0.0F}}, bin_step));
  EXPECT_NEAR(result.value().time_domain.value().values.at(0).back(), 0.7, 1e-3);
}

TEST(Measure, TheTimeGridAndTheGateReachBothEndsOfTheAliasFreeRange) {
  // Points 10 MHz apart: the alias-free range is 100 ns; both may start at −50 ns and stop at 100 ns.
  double const range = 1.0 / bin_step;
  auto const reason = [](rfbench::measure::TimeDomainSpec spec, std::shared_ptr<Frame const> const &frame) {
    return run_time_domain(spec, frame).value().time_domain.value().reason;
  };
  auto const gate = [](double start, double stop) {
    return rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass,
                                            .gate = rfbench::measure::TimeGateSpec{.on = true, .start = start, .stop = stop}};
  };
  auto const frame = sweep_frame();
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .start = -0.5 * range, .stop = range}, frame), "");
  EXPECT_EQ(reason(gate(-0.5 * range, range), frame), "");
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .start = -0.5 * range, .stop = -0.5 * range}, frame), "");
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .start = range, .stop = range}, frame), "");
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .start = -0.6 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .stop = -0.6 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason({.mode = rfbench::measure::TimeMode::bandpass, .stop = 1.1 * range}, frame), "time outside the alias-free range");
  EXPECT_EQ(reason(gate(1e-9, 1e-9), frame), "the gate's stop is not above its start");
  EXPECT_EQ(reason(gate(-0.6 * range, 0), frame), "the gate is outside the time range");
  EXPECT_EQ(reason(gate(0, 1.1 * range), frame), "the gate is outside the time range");

  // The low-pass takes a start within 1 % of the step.
  auto const off_by = [&reason](double share) {
    auto frame_off = std::make_shared<Frame>(*sweep_frame());
    frame_off->x.points = device::Grid{.start = bin_step * (1 + share), .stop = bin_step * (8 + share), .count = 8};
    return reason({.mode = rfbench::measure::TimeMode::lowpass_impulse}, frame_off);
  };
  EXPECT_EQ(off_by(0.005), "");
  EXPECT_EQ(off_by(-0.005), "");
  EXPECT_EQ(off_by(0.02), "low-pass needs start equal to the frequency step");
}

TEST(Measure, AFaultAtTheSearchsEdgeIsListedWithItsDistanceInTheCable) {
  // On bin 256 of the transform's 8192, searched from and to that very time, on a cable of 0.66.
  double const echo = 256.0 / (8192.0 * bin_step);
  auto const result = run_time_domain({.mode = rfbench::measure::TimeMode::bandpass, .start = echo, .stop = echo, .velocity_factor = 0.66},
                                      harmonic_frame(delay_line(bin_step, 2.0, echo / 2, 0.5, 2000), bin_step, "s11"));
  auto const &faults = result.value().time_domain.value().faults.at(0);
  ASSERT_EQ(faults.size(), 1U);
  EXPECT_NEAR(faults[0].distance, echo * 0.66 * 299792458.0 / 2.0, 1e-3);
}

TEST(Measure, ASweepFarFromZeroListsOneFaultForOneReflection) {
  // 1 GHz to 1.2 GHz: the resolution is that of the 200 MHz span, not of the highest frequency.
  auto frame = std::make_shared<Frame>(*harmonic_frame(delay_line(1e6, 2.0, 100e-9, 0.5, 201), 1e6, "s11"));
  frame->x.points = device::Grid{.start = 1e9, .stop = 1.2e9, .count = 201};
  auto const result = run_time_domain({.mode = rfbench::measure::TimeMode::bandpass}, frame);
  EXPECT_EQ(result.value().time_domain.value().faults.at(0).size(), 1U);
}

} // namespace
