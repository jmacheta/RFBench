#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

#include "generator.hpp"

namespace rfbench::plugins::soapy {

TEST(Waveform, AnFmOfAHighIndexFollowsTheSine) {
  constexpr double rate = 1e6;
  constexpr double deviation = 50e3;
  constexpr double modulation = 50; // index 1000
  WaveformSource source;
  source.set({.waveform = Waveform::fm, .offset_hz = 0, .rate_hz = modulation, .deviation_hz = deviation}, rate);
  std::vector<std::complex<float>> samples(20000); // one period
  source.fill(samples);
  double worst = 0;
  constexpr std::size_t apart = 5; // under half a turn, and smooths the steps of the sine table
  for(std::size_t index = 0; index + apart < samples.size(); index += apart) {
    double const turned = std::arg(std::complex<double>{samples[index + apart]} * std::conj(std::complex<double>{samples[index]}));
    double const swing = turned / (2 * std::numbers::pi) * rate / apart;
    double const middle = static_cast<double>(index) + (static_cast<double>(apart - 1) / 2);
    worst = std::max(worst, std::abs(swing - (deviation * std::cos(2 * std::numbers::pi * modulation * middle / rate))));
  }
  EXPECT_LT(worst, deviation / 500);
}

} // namespace rfbench::plugins::soapy
