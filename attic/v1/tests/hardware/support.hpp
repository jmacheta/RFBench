#ifndef RFBENCH_TESTS_HARDWARE_SUPPORT_HPP
#define RFBENCH_TESTS_HARDWARE_SUPPORT_HPP

// What the tests of the receivers on hardware share: reading an IQ stream for a while, one sweep of a spectrum, and the FM stations on the 100 kHz
// raster in a trace.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/instrument.hpp"

namespace rfbench::hardware {

using Clock = std::chrono::steady_clock;

// What a stretch of reading delivered.
struct Reading {
  std::uint64_t samples = 0; // after the first block
  std::uint64_t gaps = 0;
  bool contiguous = true; // every first_sample follows the block before, apart from gaps
  double power_dbfs = 0.0;
  double seconds = 0.0; // from the first block to the last
};

/**
 * Reads for a while and counts.
 *
 * @param iq the started capability
 * @param generation the generation every block must have
 * @param duration how long to read
 *
 * @return the counts
 */
[[nodiscard]] inline Reading read_for(rfbench::Iq const &iq, std::uint64_t generation, Clock::duration duration) {
  using namespace std::chrono_literals;
  Reading reading;
  rfbench::BufferPool pool{1U << 20U}; // the reader holds one block at a time, so one 64 KiB block and room to spare
  constexpr std::size_t block_bytes = (1U << 16U) * sizeof(std::complex<float>);
  std::optional<Clock::time_point> first;
  std::uint64_t next = 0;
  double power = 0.0;
  Clock::time_point const end = Clock::now() + duration;
  while(Clock::now() < end) {
    auto memory = pool.try_acquire(block_bytes);
    if(!static_cast<bool>(memory)) {
      ADD_FAILURE() << "the pool must hold one block";
      break;
    }
    auto const block = iq.read(1s, std::move(memory));
    if(!block.has_value()) {
      ADD_FAILURE() << "read: " << block.error().message;
      break;
    }
    auto const samples = block->channel<std::complex<float>>(0);
    EXPECT_EQ(block->header.settings_generation, generation);
    reading.gaps += (block->header.flags & RFBENCH_RESULT_GAP) != 0 ? 1U : 0U;
    reading.contiguous =
        reading.contiguous && (!first.has_value() || block->iq()->first_sample == next || (block->header.flags & RFBENCH_RESULT_GAP) != 0);
    next = block->iq()->first_sample + block->data.count;
    for(std::size_t index = 0; index < samples.size(); ++index) {
      power += std::norm(samples[index]);
    }
    if(!first.has_value()) {
      first = Clock::now();
      continue;
    }
    reading.samples += block->data.count;
    reading.seconds = std::chrono::duration<double>(Clock::now() - *first).count();
    reading.power_dbfs = 10.0 * std::log10(power / static_cast<double>(reading.samples));
  }
  return reading;
}

/**
 * Sweeps a frequency range once.
 *
 * @param spectrum the spectrum
 * @param start_hz the first point
 * @param stop_hz the last point
 * @param points the points
 * @param rbw_hz the RBW, NaN for the automatic one
 * @param detector the detector
 *
 * @return the trace and the seconds the sweep took, the start of the stream included
 */
[[nodiscard]] inline std::pair<rfbench::Result, double> sweep(rfbench::Spectrum const &spectrum, double start_hz, double stop_hz,
                                                              std::uint32_t points, double rbw_hz, RfbenchDetector detector) {
  using namespace std::chrono_literals;
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR;
  request.center_hz = (start_hz + stop_hz) / 2;
  request.span_hz = stop_hz - start_hz;
  request.points = points;
  request.rbw_hz = rbw_hz;
  request.rbw_auto = std::isnan(rbw_hz);
  request.detector = detector;
  auto const applied = spectrum.configure(request);
  EXPECT_TRUE(applied.has_value()) << applied.error().message;
  auto const start = Clock::now();
  auto trace = spectrum.acquire(600s);
  double const seconds = std::chrono::duration<double>(Clock::now() - start).count();
  if(!trace.has_value()) {
    ADD_FAILURE() << trace.error().message;
    return {};
  }
  EXPECT_EQ(trace->levels().size(), points);
  EXPECT_TRUE(std::ranges::all_of(trace->levels(), [](float level) { return std::isfinite(level) && level < 10.0F; }));
  return {std::move(*trace), seconds};
}

/**
 * Tells how far an FM station stands out of its neighborhood: the highest of the three raster bins at its frequency over the median of the bins
 * 1.5 MHz either side. The levels of the points that fall in a bin of the raster count by the strongest.
 *
 * @param levels the levels of a trace of at least 3 MHz around the station, equally spaced from start_hz to stop_hz
 * @param start_hz the first point's frequency
 * @param stop_hz the last point's frequency
 * @param station_hz the station's frequency, on the raster
 * @param raster_hz the distance of the stations, 100 kHz
 *
 * @return the excess in dB
 */
[[nodiscard]] inline float station_excess_db(std::span<float const> levels, double start_hz, double stop_hz, double station_hz, double raster_hz) {
  auto const bins = static_cast<std::size_t>(std::lround((stop_hz - start_hz) / raster_hz)) + 1;
  std::vector<float> raster(bins, -std::numeric_limits<float>::infinity());
  double const step_hz = (stop_hz - start_hz) / static_cast<double>(levels.size() - 1);
  for(std::size_t index = 0; index < levels.size(); ++index) {
    auto const bin = static_cast<std::size_t>(std::lround(static_cast<double>(index) * step_hz / raster_hz));
    raster[bin] = std::max(raster[bin], levels[index]);
  }
  auto const station = static_cast<std::ptrdiff_t>(std::lround((station_hz - start_hz) / raster_hz));
  std::vector<float> around(raster.begin() + station - 15, raster.begin() + station + 16);
  float const highest = std::max({around[14], around[15], around[16]});
  std::ranges::nth_element(around, around.begin() + 15);
  return highest - around[15];
}

} // namespace rfbench::hardware

#endif
