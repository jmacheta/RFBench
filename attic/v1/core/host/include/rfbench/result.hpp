#ifndef RFBENCH_RESULT_HPP
#define RFBENCH_RESULT_HPP

#include <bit>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "rfbench/plugin.h"

// An acquisition result as the consumers hold it: an immutable header, the metadata of the capability that produced it, and strided
// views of the data block the result owns. The block usually comes from the instrument's BufferPool and its release returns it there,
// and a plain allocation the producer owns works the same way; every consumer that receives a std::shared_ptr<Result const> sees the
// memory the driver wrote, without a copy.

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

// The sample format a type of sample carries; tells complex from real, so that two formats of the same size never mix up.
template <class T> struct SampleFormatOf;

template <> struct SampleFormatOf<float> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_F32;
};
template <> struct SampleFormatOf<std::int16_t> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_I16;
};
template <> struct SampleFormatOf<std::int8_t> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_I8;
};
template <> struct SampleFormatOf<std::complex<float>> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_CF32;
};
template <> struct SampleFormatOf<std::complex<std::int16_t>> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_CI16;
};
template <> struct SampleFormatOf<std::complex<std::int8_t>> {
  static constexpr RfbenchSampleFormat value = RFBENCH_SAMPLES_CI8;
};

/**
 * The sample format a type of sample carries.
 *
 * @return the format, RFBENCH_SAMPLES_UNKNOWN for a type the formats do not name
 */
template <class T> [[nodiscard]] constexpr RfbenchSampleFormat sample_format_of() noexcept {
  if constexpr(requires { SampleFormatOf<T>::value; }) {
    return SampleFormatOf<T>::value;
  } else {
    return RFBENCH_SAMPLES_UNKNOWN;
  }
}

// An owned block of sample memory: 64-byte aligned so that vectorized consumers never share a cache line, and freed by the function
// its owner named at construction — for a block of a BufferPool, that function returns it to the pool. The release runs on whatever
// thread lets go of the last owner: it never allocates and never throws. A raw pointer to the data lives only inside this type and at
// the C boundary of the ABI; everything else hands blocks around as this type, moved.
class ResultBlock {
public:
  using Release = void (*)(void *context, std::byte *memory) noexcept; // frees the block, which came from 64-byte aligned storage

  /** An empty block that owns nothing. */
  ResultBlock() noexcept = default;

  /** A block has one owner; copying is not offered. */
  ResultBlock(ResultBlock const &) = delete;
  ResultBlock &operator=(ResultBlock const &) = delete;

  /**
   * Moves the block to the new owner; the old one owns nothing.
   *
   * @param other the block to take
   */
  ResultBlock(ResultBlock &&other) noexcept;

  /**
   * Moves the block to the new owner, freeing the one it held; self-move does nothing.
   *
   * @param other the block to take
   *
   * @return this block
   */
  ResultBlock &operator=(ResultBlock &&other) noexcept;

  /**
   * Takes a block into the caller's ownership.
   *
   * @param memory the first byte of the block, nullptr for no block
   * @param capacity_bytes the size of the block
   * @param release frees the block; nullptr when memory is nullptr
   * @param context what release gets
   */
  ResultBlock(std::byte *memory, std::size_t capacity_bytes, Release release, void *context = nullptr) noexcept;

  /** Lets go of the block: the last owner's death frees it. */
  ~ResultBlock();

  /**
   * The first byte of the block, for the C boundary of the ABI.
   *
   * @return the memory, nullptr for no block
   */
  [[nodiscard]] std::byte *data() noexcept { return memory; }

  /**
   * The first byte of the block, for the C boundary of the ABI.
   *
   * @return the memory, nullptr for no block
   */
  [[nodiscard]] std::byte const *data() const noexcept { return memory; }

  /**
   * Tells the size of the block.
   *
   * @return the bytes
   */
  [[nodiscard]] std::size_t capacity() const noexcept { return size; }

  /**
   * Tells whether the block holds memory.
   *
   * @return true when there is a block
   */
  [[nodiscard]] explicit operator bool() const noexcept { return memory != nullptr; }

private:
  std::byte *memory = nullptr;
  std::size_t size = 0;
  Release release = nullptr;
  void *context = nullptr; // the pool's state or whatever else release needs to free the block
};

// One input channel of a waveform result: the driver's description of it as an owned copy. The value of a raw sample s is
// s * scale + offset, in unit.
struct WaveformChannelInfo {
  std::string name;
  std::string unit;
  double scale = 1.0;
  double offset = 0.0;
};

// The metadata every result carries, whatever its class.
struct ResultHeader {
  std::string capability_id;                                       // the class ID of the capability that produced the result, "spectrum.v1", "iq.v1"
  std::uint32_t capability_index = 0;                              // the instance's number within its class
  std::uint64_t settings_generation = 0;                           // the settings generation the data was taken in
  RfbenchTimestamp time{};                                         // the time of the first point or sample, with its source
  std::uint32_t flags = 0;                                         // RfbenchResultFlags
  RfbenchLevelUnit unit = RFBENCH_UNIT_UNKNOWN;                    // the unit of a trace's levels; UNKNOWN for an IQ result
  RfbenchCalibration calibration = RFBENCH_CALIBRATION_INSTRUMENT; // the calibration state the data came from
};

// The metadata of a spectrum.v1 trace.
struct SpectrumMeta {
  double start_hz = 0.0;
  double stop_hz = 0.0;
  double level_accuracy_db = std::numeric_limits<double>::quiet_NaN();
  RfbenchTimestamp end{};            // the time just after the last point
  RfbenchSpectrumSettings applied{}; // the settings the trace was taken with
};

// The metadata of an iq.v1 block. Channel c's 0 dBFS is full_scales[c]; full_scale repeats full_scales.front().
// trigger_samples are the indices within the block of the samples the driver's triggers fired on (RFBENCH_MAX_IQ_TRIGGERS at
// most, ascending, each below the block's count): the import keeps the longest prefix of the driver's list that satisfies this.
struct IqMeta {
  std::uint64_t first_sample = 0;
  double full_scale = std::numeric_limits<double>::quiet_NaN();
  double level_accuracy_db = std::numeric_limits<double>::quiet_NaN();
  std::vector<double> full_scales;
  std::vector<std::uint64_t> trigger_samples;
};

// The metadata of a waveform.v1 record. Channel c of segment s of the data starts at the channel's first byte plus
// segment_stride_bytes × s; segment_times, segment_flags and waveform_channels carry one entry per channel or segment.
struct WaveformMeta {
  double x_origin_s = 0.0;    // seconds from a segment's first sample to its trigger, negative for a pre-trigger
  double x_increment_s = 0.0; // seconds between two samples of one channel
  std::uint32_t segments = 0;
  std::uint64_t segment_stride_bytes = 0;
  std::vector<WaveformChannelInfo> waveform_channels;
  std::vector<std::uint32_t> waveform_channel_of_position; // the instrument input behind each position of the block
  std::vector<std::uint32_t> segment_flags;                // RfbenchResultFlags per segment, RFBENCH_RESULT_NOT_TRIGGERED among them
  std::vector<RfbenchTimestamp> segment_times;
};

// The reading of a power_sensor.v1 result, in the header's unit; it has no data block.
struct PowerMeta {
  double value = std::numeric_limits<double>::quiet_NaN();
  double accuracy_db = std::numeric_limits<double>::quiet_NaN();
};

// The metadata of an s_parameters.v1 sweep. The data is CF32, one channel per set bit of parameters, in the order of the bits, one
// complex value per point.
struct SParametersMeta {
  double start_hz = 0.0;
  double stop_hz = 0.0;
  double reference_impedance_ohm = std::numeric_limits<double>::quiet_NaN();
  std::uint32_t parameters = 0;         // the RFBENCH_S_PARAMETER bits the data holds
  RfbenchTimestamp end{};               // the time just after the last point
  RfbenchSParametersSettings applied{}; // the settings the sweep was taken with
};

// The metadata group of the class that produced a result; a Result carries exactly one of these. The variant is as large as its
// largest group: a new class grows every result only when its group is the largest yet.
using ResultMeta = std::variant<SpectrumMeta, IqMeta, WaveformMeta, PowerMeta, SParametersMeta>;

/**
 * Copies a driver's trigger positions of an IQ block, an untrusted input: at most RFBENCH_MAX_IQ_TRIGGERS of them, each below the
 * block's sample count and above the previous one; the copy stops at the first entry that fails, so the result carries only a
 * list the ABI promises.
 *
 * @param filled the block the driver filled
 *
 * @return the indices within the block, empty when it carries none
 */
[[nodiscard]] inline std::vector<std::uint64_t> import_trigger_samples(RfbenchIqBlock const &filled) {
  std::vector<std::uint64_t> positions;
  if(filled.trigger_samples == nullptr) {
    return positions;
  }
  for(std::uint32_t index = 0; index < std::min<std::uint32_t>(filled.trigger_count, RFBENCH_MAX_IQ_TRIGGERS); ++index) {
    std::uint64_t const position = filled.trigger_samples[index];
    if(position >= filled.count || (!positions.empty() && position <= positions.back())) {
      break;
    }
    positions.push_back(position);
  }
  return positions;
}

// An immutable result. It owns its data block outright, so it moves and is never copied; consumers hold the result as a
// std::shared_ptr<Result const> and never change it.
class Result {
public:
  /** A result with no data and default metadata. */
  Result() = default;

  /** A result has one owner of its block; moving hands it over. */
  Result(Result &&) = default;
  Result &operator=(Result &&) = default;

  /** A result is never copied: its block has one owner. */
  Result(Result const &) = delete;
  Result &operator=(Result const &) = delete;

  // The data of a result: the block of memory it owns (a BufferPool block returns itself to its pool when the last Result sharing
  // this one dies), and the shape of its channels. A block that is a plain allocation (the consumer has no pool) works the same way.
  struct Data {
    ResultBlock block;          // owns the memory; empty for a result without data
    std::uint64_t count = 0;    // the points of a trace, the samples of an IQ block, per channel
    std::uint32_t channels = 0; // at least 1 when the block is not empty
    RfbenchSampleFormat format = RFBENCH_SAMPLES_F32;
    std::uint64_t channel_stride_bytes = 0; // the distance between the starts of two channels; 0 for a single channel
    double scale = 1.0;                     // of an integer format: a raw sample s carries the value s * scale + offset
    double offset = 0.0;
  };

  ResultHeader header;
  // The metadata of the class the result came from, and only that group; a consumer reads it by class through spectrum(), iq(),
  // waveform() or power(), which answer nullptr for a result of another class. The producers (the make_*_result functions below
  // and the math) set it to their class's group.
  ResultMeta meta;

  Data data;

  /**
   * The spectrum metadata of a spectrum result.
   *
   * @return the metadata, nullptr when this result is not a spectrum.v1 one
   */
  [[nodiscard]] SpectrumMeta const *spectrum() const noexcept { return std::get_if<SpectrumMeta>(&meta); }

  /**
   * The spectrum metadata of a spectrum result, writable for a producer still filling it.
   *
   * @return the metadata, nullptr when this result is not a spectrum.v1 one
   */
  [[nodiscard]] SpectrumMeta *spectrum() noexcept { return std::get_if<SpectrumMeta>(&meta); }

  /**
   * The IQ metadata of an IQ result.
   *
   * @return the metadata, nullptr when this result is not an iq.v1 one
   */
  [[nodiscard]] IqMeta const *iq() const noexcept { return std::get_if<IqMeta>(&meta); }

  /**
   * The IQ metadata of an IQ result, writable for a producer still filling it.
   *
   * @return the metadata, nullptr when this result is not an iq.v1 one
   */
  [[nodiscard]] IqMeta *iq() noexcept { return std::get_if<IqMeta>(&meta); }

  /**
   * The waveform metadata of a waveform result.
   *
   * @return the metadata, nullptr when this result is not a waveform.v1 one
   */
  [[nodiscard]] WaveformMeta const *waveform() const noexcept { return std::get_if<WaveformMeta>(&meta); }

  /**
   * The waveform metadata of a waveform result, writable for a producer still filling it.
   *
   * @return the metadata, nullptr when this result is not a waveform.v1 one
   */
  [[nodiscard]] WaveformMeta *waveform() noexcept { return std::get_if<WaveformMeta>(&meta); }

  /**
   * The reading metadata of a power-sensor result.
   *
   * @return the metadata, nullptr when this result is not a power_sensor.v1 one
   */
  [[nodiscard]] PowerMeta const *power() const noexcept { return std::get_if<PowerMeta>(&meta); }

  /**
   * The reading metadata of a power-sensor result, writable for a producer still filling it.
   *
   * @return the metadata, nullptr when this result is not a power_sensor.v1 one
   */
  [[nodiscard]] PowerMeta *power() noexcept { return std::get_if<PowerMeta>(&meta); }

  /**
   * The sweep metadata of an s-parameters result.
   *
   * @return the metadata, nullptr when this result is not an s_parameters.v1 one
   */
  [[nodiscard]] SParametersMeta const *s_parameters() const noexcept { return std::get_if<SParametersMeta>(&meta); }

  /**
   * The sweep metadata of an s-parameters result, writable for a producer still filling it.
   *
   * @return the metadata, nullptr when this result is not an s_parameters.v1 one
   */
  [[nodiscard]] SParametersMeta *s_parameters() noexcept { return std::get_if<SParametersMeta>(&meta); }

  /**
   * The complex values of one parameter of an s-parameters result.
   *
   * @param parameter the parameter's RFBENCH_S_PARAMETER bit, S21 being RFBENCH_S_PARAMETER(2, 1)
   *
   * @return one value per point, empty when the result holds no such parameter
   */
  [[nodiscard]] std::span<std::complex<float> const> s_parameter(std::uint32_t parameter) const noexcept;

  /**
   * Tells whether the result carries data.
   *
   * @return true when a block of memory belongs to the result
   */
  [[nodiscard]] bool has_data() const noexcept;

  /**
   * The raw bytes of one channel of the first segment.
   *
   * @param channel the channel's number
   *
   * @return the bytes, empty for an absent channel or a result without data
   */
  [[nodiscard]] std::span<std::byte const> bytes(std::size_t channel = 0) const noexcept;

  /**
   * The raw bytes of one channel of one segment of a waveform result.
   *
   * @param channel the channel's number
   * @param segment the segment's number, below segments
   *
   * @return the bytes, empty for an absent channel or segment or a result without data
   */
  [[nodiscard]] std::span<std::byte const> bytes(std::size_t channel, std::size_t segment) const noexcept;

  /**
   * One channel as samples of a type the format names.
   *
   * @param index the channel's number
   *
   * @return the samples, empty for an absent channel or a type whose format is not the data's (a complex type never views a real
   * format and the other way round, even when both take the same bytes)
   */
  template <class T> [[nodiscard]] std::span<T const> channel(std::size_t index = 0) const noexcept;

  /**
   * One channel of one segment of a waveform result, as samples of a type the format names.
   *
   * @param index the channel's number
   * @param segment the segment's number, below segments
   *
   * @return the samples, empty for an absent channel or segment or a type whose format is not the data's
   */
  template <class T> [[nodiscard]] std::span<T const> channel(std::size_t index, std::size_t segment) const noexcept;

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
};

/**
 * Closes a trace the driver wrote into the block into an immutable result; the result owns the block and returns it to its pool. Wrap it
 * in a std::shared_ptr<Result const> to hand it to consumers.
 *
 * @param capability_id the class ID of the capability that produced the trace
 * @param capability_index the instance's number within the class
 * @param trace what the driver filled, with its levels pointing into block
 * @param applied the settings the trace was taken with
 * @param block the memory the trace was written into
 *
 * @return the result
 */
[[nodiscard]] Result make_spectrum_result(std::string capability_id, std::uint32_t capability_index, RfbenchTrace const &trace,
                                          RfbenchSpectrumSettings const &applied, ResultBlock block);

/**
 * Closes an IQ block the driver wrote into the block into an immutable result; the result owns the memory and returns it to its pool.
 * Wrap it in a std::shared_ptr<Result const> to hand it to consumers.
 *
 * @param capability_id the class ID of the capability that produced the block
 * @param capability_index the instance's number within the class
 * @param filled what the driver filled, with its samples pointing into memory
 * @param block the memory the block was written into
 *
 * @return the result
 */
[[nodiscard]] Result make_iq_result(std::string capability_id, std::uint32_t capability_index, RfbenchIqBlock const &filled, ResultBlock block);

/**
 * Closes a waveform record the driver wrote into the block into an immutable result; the result owns the block and returns it to its
 * pool. The channels, map, flags and times are the engine's owned copies of the driver's per-channel and per-segment descriptions,
 * taken before the driver's next call.
 *
 * @param capability_id the class ID of the capability that produced the record
 * @param capability_index the instance's number within the class
 * @param filled what the driver filled, with its data pointing into block
 * @param channels the per-channel descriptions, in position order
 * @param channel_of_position the instrument input behind each position, empty when the position is the input's number
 * @param segment_flags the per-segment RfbenchResultFlags, empty when no segment carries any
 * @param segment_times the trigger time of every segment
 * @param block the memory the record was written into
 *
 * @return the result
 */
[[nodiscard]] Result make_waveform_result(std::string capability_id, std::uint32_t capability_index, RfbenchWaveformBlock const &filled,
                                          std::vector<WaveformChannelInfo> channels, std::vector<std::uint32_t> channel_of_position,
                                          std::vector<std::uint32_t> segment_flags, std::vector<RfbenchTimestamp> segment_times, ResultBlock block);

/**
 * Closes a power reading into an immutable result; the result carries no data block.
 *
 * @param capability_id the class ID of the capability that produced the reading
 * @param capability_index the instance's number within the class
 * @param reading what the driver filled
 *
 * @return the result
 */
[[nodiscard]] Result make_power_result(std::string capability_id, std::uint32_t capability_index, RfbenchPowerReading const &reading);

/**
 * Closes an S-parameter sweep the driver wrote into the block into an immutable result; the result owns the block and returns it to its
 * pool.
 *
 * @param capability_id the class ID of the capability that produced the sweep
 * @param capability_index the instance's number within the class
 * @param filled what the driver filled, with its data pointing into block
 * @param applied the settings the sweep was taken with
 * @param block the memory the sweep was written into
 *
 * @return the result
 */
[[nodiscard]] Result make_s_parameters_result(std::string capability_id, std::uint32_t capability_index, RfbenchSParametersSweep const &filled,
                                              RfbenchSParametersSettings const &applied, ResultBlock block);

inline ResultBlock::ResultBlock(std::byte *block_memory, std::size_t capacity_bytes, Release block_release, void *block_context) noexcept
    : memory{block_memory}, size{capacity_bytes}, release{block_release}, context{block_context} {}

inline ResultBlock::ResultBlock(ResultBlock &&other) noexcept
    : memory{other.memory}, size{other.size}, release{other.release}, context{other.context} {
  other.memory = nullptr;
  other.size = 0;
  other.release = nullptr;
  other.context = nullptr;
}

inline ResultBlock &ResultBlock::operator=(ResultBlock &&other) noexcept {
  if(this != &other) {
    if(memory != nullptr && release != nullptr) {
      release(context, memory);
    }
    memory = other.memory;
    size = other.size;
    release = other.release;
    context = other.context;
    other.memory = nullptr;
    other.size = 0;
    other.release = nullptr;
    other.context = nullptr;
  }
  return *this;
}

inline ResultBlock::~ResultBlock() {
  if(memory != nullptr && release != nullptr) {
    release(context, memory);
  }
}

inline bool Result::has_data() const noexcept { return static_cast<bool>(data.block); }

template <class T> inline std::span<T const> Result::channel(std::size_t index) const noexcept { return channel<T>(index, 0); }

template <class T> inline std::span<T const> Result::channel(std::size_t index, std::size_t segment) const noexcept {
  if(sample_format_of<T>() != data.format) {
    return {};
  }
  auto const raw = bytes(index, segment);
  return {reinterpret_cast<T const *>(raw.data()), raw.size() / sizeof(T)};
}

inline std::span<std::byte const> Result::bytes(std::size_t channel) const noexcept { return bytes(channel, 0); }

inline std::span<std::byte const> Result::bytes(std::size_t channel, std::size_t segment) const noexcept {
  auto const *const shape = waveform(); // the segment stride belongs to the class that has segments
  if(!static_cast<bool>(data.block) || channel >= data.channels || (segment > 0 && (shape == nullptr || segment >= shape->segments))) {
    return {};
  }
  std::size_t const length = static_cast<std::size_t>(data.count) * sample_bytes(data.format);
  std::size_t const start_offset = (channel == 0 ? 0 : static_cast<std::size_t>(data.channel_stride_bytes) * channel) +
                                   (shape == nullptr ? 0 : shape->segment_stride_bytes) * segment;
  std::size_t const capacity = data.block.capacity();
  if(start_offset > capacity || length > capacity - start_offset) { // the views never reach past the block the result owns
    return {};
  }
  return {data.block.data() + start_offset, length};
}

inline std::span<std::complex<float> const> Result::s_parameter(std::uint32_t parameter) const noexcept {
  auto const *const sweep = s_parameters();
  if(sweep == nullptr || std::popcount(parameter) != 1 || (sweep->parameters & parameter) == 0) {
    return {};
  }
  return channel<std::complex<float>>(static_cast<std::size_t>(std::popcount(sweep->parameters & (parameter - 1U))));
}

inline std::span<float const> Result::levels() const noexcept { return channel<float>(0); }

inline std::span<float const> Result::negative_levels() const noexcept { return data.channels > 1 ? channel<float>(1) : std::span<float const>{}; }

} // namespace rfbench

#endif
