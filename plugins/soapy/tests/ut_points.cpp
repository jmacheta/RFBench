#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <functional>
#include <numbers>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "fft.hpp"
#include "points.hpp"

namespace {

using namespace rfbench::plugins::soapy;

constexpr std::size_t fft_size = 1024;
constexpr std::array windows = {Window::rectangle, Window::hann, Window::blackman_harris, Window::flat_top};

double db(double power) { return 10 * std::log10(power); }

std::vector<std::complex<float>> tone(double cycles_per_sample) {
  std::vector<std::complex<float>> samples(fft_size);
  for(std::size_t index = 0; index < samples.size(); ++index) {
    samples[index] = std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * std::fmod(cycles_per_sample * static_cast<double>(index), 1.0)));
  }
  return samples;
}

// The bins of a tone of 0 dB at `position`, in bins from the first one.
std::vector<float> spectrum_of(double position, std::span<float const> window) {
  auto samples = tone((position - (fft_size / 2.0)) / fft_size);
  apply_window(samples, window);
  radix2_fft(samples);
  fft_shift(samples);
  return power_spectrum(samples, std::ranges::fold_left(window, 0.0, std::plus{}));
}

// In bins.
double noise_bandwidth(std::span<float const> window) {
  double sum = 0;
  double squares = 0;
  for(float const weight : window) {
    sum += weight;
    squares += static_cast<double>(weight) * weight;
  }
  return squares * static_cast<double>(window.size()) / (sum * sum);
}

// The power under the trace, each point as wide as its cell.
double power_under(std::span<float const> points, PointGrid const &grid) {
  double const step = (grid.stop - grid.start) / static_cast<double>(grid.count - 1);
  return step * (std::ranges::fold_left(points, 0.0, std::plus{}) - ((points.front() + points.back()) / 2));
}

TEST(SoapyPoints, TheRmsPointsHoldThePowerOfAToneWhereverItLies) {
  constexpr double tolerance_db = 0.03; // what a window puts outside the span
  for(Window const kind : {Window::hann, Window::blackman_harris, Window::flat_top}) {
    auto const window = window_table(kind, fft_size);
    for(double const bins_per_point : {1.0, 1.18, 1.42, 1.77, 2.84}) {
      PointGrid const grid{.start = 100.3, .stop = 900.1, .count = static_cast<std::size_t>(800 / bins_per_point)};
      for(int const step : std::views::iota(0, 40)) {
        double const position = 500 + (0.1 * step);
        auto const power = spectrum_of(position, window);
        PointAccumulator trace{grid, Detector::rms};
        trace.add({.power = power}, grid.start, 502); // the seam of two parts lies under the tone
        trace.add({.power = power}, 502, grid.stop);
        ASSERT_NEAR(db(power_under(trace.points(), grid) / noise_bandwidth(window)), 0, tolerance_db)
            << "window " << std::to_underlying(kind) << ", " << bins_per_point << " bins a point, at " << position;
      }
    }
  }
}

TEST(SoapyPoints, EachDetectorTakesTheBinsOfItsCell) {
  std::vector<float> const power = {9, 1, 2, 6, 4, 5, 3, 9};
  PointGrid const grid{.start = 1, .stop = 6, .count = 2}; // the cells end at 3.5
  auto const points = [&](Detector detector) {
    PointAccumulator trace{grid, detector};
    trace.add({.power = power}, grid.start, grid.stop);
    return trace.points();
  };
  EXPECT_EQ(points(Detector::peak), (std::vector<float>{6, 5}));
  EXPECT_EQ(points(Detector::neg_peak), (std::vector<float>{1, 3}));
  EXPECT_EQ(points(Detector::sample), (std::vector<float>{1, 3}));
  auto const rms = points(Detector::rms);
  EXPECT_FLOAT_EQ(rms[0], (0.5F + 2 + 6) / 2.5F);
  EXPECT_FLOAT_EQ(rms[1], (4 + 5 + 1.5F) / 2.5F);
}

TEST(SoapyPoints, APointWithoutABinCenterTakesTheBinAroundIt) {
  std::vector<float> const power = {1, 2, 3};
  PointAccumulator trace{{.start = 0.6, .stop = 1.4, .count = 3}, Detector::peak};
  trace.add({.power = power}, 0.6, 1.4);
  EXPECT_EQ(trace.points(), (std::vector<float>{2, 2, 2}));
}

TEST(SoapyPoints, ASweepUnderWayCountsItsWholePoints) {
  PointAccumulator const trace{{.start = 0, .stop = 10, .count = 11}, Detector::rms};
  EXPECT_EQ(trace.whole_until(0), 0U);
  EXPECT_EQ(trace.whole_until(4.4), 4U);
  EXPECT_EQ(trace.whole_until(4.6), 5U);
  EXPECT_EQ(trace.whole_until(10), 11U);
  EXPECT_TRUE(std::isnan(trace.points().front()));
}

TEST(SoapyPoints, AnAverageIsTheMeanUntilItsCountAndThenForgets) {
  TraceHold hold;
  EXPECT_FLOAT_EQ(hold.add(std::vector{1.0F}, TraceMode::average, 2).front(), 1);
  EXPECT_FLOAT_EQ(hold.preview(std::vector{3.0F}, TraceMode::average, 2).front(), 2);
  EXPECT_FLOAT_EQ(hold.add(std::vector{3.0F}, TraceMode::average, 2).front(), 2);
  EXPECT_FLOAT_EQ(hold.add(std::vector{6.0F}, TraceMode::average, 2).front(), 4);
  EXPECT_FLOAT_EQ(hold.add(std::vector{5.0F, 7.0F}, TraceMode::average, 2).back(), 7) << "another point count starts anew";
  hold.restart();
  EXPECT_FLOAT_EQ(hold.add(std::vector{1.0F}, TraceMode::max_hold, 2).front(), 1);
  EXPECT_FLOAT_EQ(hold.add(std::vector{0.5F}, TraceMode::max_hold, 2).front(), 1);
}

TEST(SoapyPoints, TheLevelOfAToneNeedsNoBin) {
  for(Window const kind : windows) {
    auto const window = window_table(kind, fft_size);
    EXPECT_NEAR(db(tone_power(tone(0.12345), window, 0.12345)), 0, 0.001) << std::to_underlying(kind);
  }
}

} // namespace
