// The fixture shared by the test programs of rfbench_analysis: results that own their levels, so that a test can write the points it wants.
#ifndef RFBENCH_TEST_ANALYSIS_TEST_SUPPORT_HPP
#define RFBENCH_TEST_ANALYSIS_TEST_SUPPORT_HPP

#include <cstddef>
#include <cstdint>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

#include "rfbench/result.hpp"

namespace analysis_test {

/**
 * Frees a plain block made by block_of, with the alignment it was made with.
 *
 * @param context unused
 * @param memory the block
 */
inline void free_block(void *context, std::byte *memory) noexcept {
  std::ignore = context;
  ::operator delete(memory, std::align_val_t{64});
}

/**
 * Makes a block of the bytes of one channel, two when the test writes negative peaks.
 *
 * @param count the points per channel
 * @param channels 1 or 2
 *
 * @return the block, which frees itself
 */
[[nodiscard]] inline rfbench::ResultBlock block_of(std::size_t count, std::uint32_t channels) {
  std::size_t const bytes = count * channels * sizeof(float);
  return {static_cast<std::byte *>(::operator new(bytes, std::align_val_t{64})), bytes, &free_block};
}

/**
 * Makes a trace of dBm levels from 0 Hz in steps of 1 Hz.
 *
 * @param levels the levels, one per point
 *
 * @return the result
 */
[[nodiscard]] inline rfbench::Result trace_of(std::vector<float> levels) {
  rfbench::Result trace;
  trace.header.capability_id = RFBENCH_SPECTRUM_V1;
  trace.header.unit = RFBENCH_UNIT_DBM;
  trace.spectrum()->stop_hz = static_cast<double>(levels.size() == 0 ? 0 : levels.size() - 1);
  trace.data = {.block = block_of(levels.size(), 1),
                .count = static_cast<std::uint32_t>(levels.size()),
                .channels = 1,
                .format = RFBENCH_SAMPLES_F32,
                .scale = 1.0,
                .offset = 0.0};
  auto *const values = reinterpret_cast<float *>(trace.data.block.data());
  for(std::size_t index = 0; index < levels.size(); ++index) {
    values[index] = levels[index];
  }
  return trace;
}

/**
 * Makes an AUTO_PEAK trace: the levels as the first channel, the negative peaks as the second, from 0 Hz in steps of 1 Hz.
 *
 * @param levels the levels, one per point
 * @param negatives the negative peaks, one per point
 *
 * @return the result
 */
[[nodiscard]] inline rfbench::Result auto_peak_of(std::vector<float> levels, std::vector<float> negatives) {
  rfbench::Result trace;
  trace.header.capability_id = RFBENCH_SPECTRUM_V1;
  trace.header.unit = RFBENCH_UNIT_DBM;
  trace.spectrum()->stop_hz = static_cast<double>(levels.size() == 0 ? 0 : levels.size() - 1);
  trace.data = {.block = block_of(levels.size(), 2),
                .count = static_cast<std::uint32_t>(levels.size()),
                .channels = 2,
                .format = RFBENCH_SAMPLES_F32,
                .channel_stride_bytes = levels.size() * sizeof(float),
                .scale = 1.0,
                .offset = 0.0};
  auto *const memory = reinterpret_cast<float *>(trace.data.block.data());
  for(std::size_t index = 0; index < levels.size(); ++index) {
    memory[index] = levels[index];
    memory[levels.size() + index] = negatives[index];
  }
  return trace;
}

/**
 * Tells the level of one point, so that a test can change it.
 *
 * @param trace the result
 * @param point the point
 *
 * @return the level
 */
[[nodiscard]] inline float &level_at(rfbench::Result &trace, std::size_t point) { return reinterpret_cast<float *>(trace.data.block.data())[point]; }

/**
 * Tells the negative peak of one point, in the second channel.
 *
 * @param trace the result
 * @param point the point
 *
 * @return the negative peak
 */
[[nodiscard]] inline float &negative_at(rfbench::Result &trace, std::size_t point) {
  return reinterpret_cast<float *>(trace.data.block.data())[trace.data.channel_stride_bytes / sizeof(float) + point];
}

} // namespace analysis_test

#endif
