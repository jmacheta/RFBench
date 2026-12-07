#ifndef RFBENCH_RESULT_HPP
#define RFBENCH_RESULT_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>

#include "rfbench/plugin.h"

// An acquisition result as the consumers hold it: an immutable header, the metadata of the capability that produced it, and strided
// views of the data block the result owns. The block comes from the instrument's BufferPool and its deleter returns it there; every
// consumer that receives a std::shared_ptr<Result const> sees the memory the driver wrote, without a copy.

namespace rfbench {

/**
 * The number of bytes one sample of a format takes.
 *
 * @param format the sample format
 *
 * @return the bytes, 0 for the UNKNOWN format
 */
[[nodiscard]] constexpr std::size_t sample_bytes(RfbenchSampleFormat format) noexcept {
  switch(format) {
  case RFBENCH_SAMPLES_CF32:
    return 8;
  case RFBENCH_SAMPLES_CI16:
    return 4;
  case RFBENCH_SAMPLES_CI8:
  case RFBENCH_SAMPLES_I16:
    return 2;
  case RFBENCH_SAMPLES_F32:
    return 4;
  case RFBENCH_SAMPLES_I8:
    return 1;
  case RFBENCH_SAMPLES_UNKNOWN:
    return 0;
  }
  return 0;
}

// The metadata every result carries.
struct ResultHeader {
  std::string capability_id;                    // the class ID of the capability that produced the result, "spectrum.v1", "iq.v1"
  std::uint32_t capability_index = 0;           // the instance's number within its class
  std::uint64_t settings_generation = 0;        // the settings generation the data was taken in
  RfbenchTimestamp time{};                      // the time of the first point or sample, with its source
  std::uint32_t flags = 0;                      // RfbenchResultFlags
  RfbenchLevelUnit unit = RFBENCH_UNIT_UNKNOWN; // the unit of a trace's levels; UNKNOWN for an IQ result
};

// An immutable result. Copying a Result copies the header and the view and shares the data block; consumers hold the result as a
// std::shared_ptr<Result const> and never change it.
class Result {
public:
  // The data of a result: a block of memory owned by a shared_ptr whose deleter returns it to the BufferPool, and the shape of
  // its channels. A block that is a plain allocation (the consumer has no pool) works the same way.
  struct Data {
    std::shared_ptr<void> block; // owns the memory; empty for a result without data
    std::uint32_t count = 0;     // the points of a trace, the samples of an IQ block, per channel
    std::uint32_t channels = 0;  // at least 1 when the block is not empty
    RfbenchSampleFormat format = RFBENCH_SAMPLES_F32;
    std::uint64_t channel_stride_bytes = 0; // the distance between the starts of two channels; 0 for a single channel
    double scale = 1.0;                     // of an integer format: a raw sample s carries the value s * scale + offset
    double offset = 0.0;
  };

  ResultHeader header;
  // The metadata of spectrum.v1; zero for another kind.
  double start_hz = 0.0;
  double stop_hz = 0.0;
  double level_accuracy_db = std::numeric_limits<double>::quiet_NaN();
  RfbenchTimestamp end{}; // the time just after the last point
  RfbenchCalibration calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  RfbenchSpectrumSettings applied{}; // the settings the trace was taken with; struct_size is 0 for another kind
  // The metadata of iq.v1; zero for another kind.
  std::uint64_t first_sample = 0;
  double full_scale = std::numeric_limits<double>::quiet_NaN(); // the raw sample magnitude of 0 dBFS

  Data data;

  /**
   * Tells whether the result carries data.
   *
   * @return true when a block of memory belongs to the result
   */
  [[nodiscard]] bool has_data() const noexcept;

  /**
   * The raw bytes of one channel.
   *
   * @param channel the channel's number
   *
   * @return the bytes, empty for an absent channel or a result without data
   */
  [[nodiscard]] std::span<std::byte const> bytes(std::size_t channel = 0) const noexcept;

  /**
   * One channel as samples of a type the format names.
   *
   * @param index the channel's number
   *
   * @return the samples, empty for an absent channel; the element type must match format(), else the view is empty
   */
  template <class T> [[nodiscard]] std::span<T const> channel(std::size_t index = 0) const noexcept;

  /**
   * The levels of a trace: the first channel as floats.
   *
   * @return the levels
   */
  [[nodiscard]] std::span<float const> levels() const noexcept;

  /**
   * The negative peaks of an AUTO_PEAK trace: the second channel as floats.
   *
   * @return the negative peaks, empty when the trace has none
   */
  [[nodiscard]] std::span<float const> negative_levels() const noexcept;

  /**
   * The same result with RFBENCH_RESULT_GAP in its flags, sharing the data block; a Subscriber marks an overflow this way.
   *
   * @return the flagged result
   */
  [[nodiscard]] std::shared_ptr<Result const> with_gap() const;
};

/**
 * Closes a trace the driver wrote into the block into an immutable result; the result owns the block and returns it to its pool.
 *
 * @param capability_id the class ID of the capability that produced the trace
 * @param capability_index the instance's number within the class
 * @param trace what the driver filled, with its levels pointing into block
 * @param applied the settings the trace was taken with
 * @param block the memory the trace was written into
 *
 * @return the result
 */
[[nodiscard]] std::shared_ptr<Result const> make_spectrum_result(std::string capability_id, std::uint32_t capability_index, RfbenchTrace const &trace,
                                                                 RfbenchSpectrumSettings const &applied, std::shared_ptr<void> block);

/**
 * Closes an IQ block the driver wrote into the block into an immutable result; the result owns the memory and returns it to its pool.
 *
 * @param capability_id the class ID of the capability that produced the block
 * @param capability_index the instance's number within the class
 * @param filled what the driver filled, with its samples pointing into memory
 * @param memory the memory the block was written into
 *
 * @return the result
 */
[[nodiscard]] std::shared_ptr<Result const> make_iq_result(std::string capability_id, std::uint32_t capability_index, RfbenchIqBlock const &filled,
                                                           std::shared_ptr<void> memory);

inline bool Result::has_data() const noexcept { return data.block != nullptr; }

template <class T> inline std::span<T const> Result::channel(std::size_t index) const noexcept {
  if(sizeof(T) != sample_bytes(data.format)) {
    return {};
  }
  auto const raw = bytes(index);
  return {reinterpret_cast<T const *>(raw.data()), raw.size() / sizeof(T)};
}

inline std::span<std::byte const> Result::bytes(std::size_t channel) const noexcept {
  if(data.block == nullptr || channel >= data.channels) {
    return {};
  }
  auto const start = static_cast<std::byte const *>(data.block.get()) + (channel == 0 ? 0 : data.channel_stride_bytes * channel);
  return {start, static_cast<std::size_t>(data.count) * sample_bytes(data.format)};
}

inline std::span<float const> Result::levels() const noexcept { return channel<float>(0); }

inline std::span<float const> Result::negative_levels() const noexcept { return data.channels > 1 ? channel<float>(1) : std::span<float const>{}; }

} // namespace rfbench

#endif
