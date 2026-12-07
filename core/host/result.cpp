#include "rfbench/result.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/driver.hpp"

namespace rfbench {

Result make_spectrum_result(std::string capability_id, std::uint32_t capability_index, RfbenchTrace const &trace,
                            RfbenchSpectrumSettings const &applied, ResultBlock block) {
  Result result;
  result.header = {.capability_id = std::move(capability_id),
                   .capability_index = capability_index,
                   .settings_generation = trace.settings_generation,
                   .time = trace.start,
                   .flags = trace.flags,
                   .unit = trace.unit};
  result.start_hz = trace.start_hz;
  result.stop_hz = trace.stop_hz;
  result.level_accuracy_db = trace.level_accuracy_db;
  result.end = trace.end;
  result.calibration = trace.calibration;
  result.applied = applied;
  result.data = {.block = std::move(block),
                 .count = trace.points,
                 .channels = trace.levels.channels,
                 .format = static_cast<RfbenchSampleFormat>(trace.levels.format),
                 .channel_stride_bytes = trace.levels.channel_stride_bytes,
                 .scale = trace.levels.scale,
                 .offset = trace.levels.offset};
  return result;
}

Result make_iq_result(std::string capability_id, std::uint32_t capability_index, RfbenchIqBlock const &filled, ResultBlock block) {
  Result result;
  result.header = {.capability_id = std::move(capability_id),
                   .capability_index = capability_index,
                   .settings_generation = filled.settings_generation,
                   .time = filled.time,
                   .flags = filled.flags,
                   .unit = RFBENCH_UNIT_UNKNOWN};
  result.calibration = filled.calibration;
  result.level_accuracy_db = filled.level_accuracy_db;
  result.first_sample = filled.first_sample;
  for(std::uint32_t channel = 0; channel < filled.samples.channels; ++channel) { // the driver's per-channel scales, copied while they stay valid
    if(filled.channels_info != nullptr && filled.channels_info[channel] != nullptr) {
      result.full_scales.push_back(rfbench::driver::import_struct(*filled.channels_info[channel]).full_scale);
    } else {
      result.full_scales.push_back(filled.full_scale);
    }
  }
  result.full_scale = result.full_scales.empty() ? filled.full_scale : result.full_scales.front(); // the block scalar is channel 0's scale
  result.data = {.block = std::move(block),
                 .count = filled.count,
                 .channels = filled.samples.channels,
                 .format = static_cast<RfbenchSampleFormat>(filled.samples.format),
                 .channel_stride_bytes = filled.samples.channel_stride_bytes,
                 .scale = filled.samples.scale,
                 .offset = filled.samples.offset};
  return result;
}

Result make_waveform_result(std::string capability_id, std::uint32_t capability_index, RfbenchWaveformBlock const &filled,
                            std::vector<WaveformChannelInfo> channels, std::vector<std::uint32_t> channel_of_position,
                            std::vector<std::uint32_t> segment_flags, std::vector<RfbenchTimestamp> segment_times, ResultBlock block) {
  Result result;
  result.header = {.capability_id = std::move(capability_id),
                   .capability_index = capability_index,
                   .settings_generation = filled.settings_generation,
                   .time = segment_times.empty() ? RfbenchTimestamp{} : segment_times.front(),
                   .flags = filled.flags,
                   .unit = RFBENCH_UNIT_UNKNOWN};
  result.x_origin_s = filled.x_origin_s;
  result.x_increment_s = filled.x_increment_s;
  result.segments = filled.segments;
  result.segment_stride_bytes = filled.segment_stride_bytes;
  result.waveform_channels = std::move(channels);
  result.waveform_channel_of_position = std::move(channel_of_position);
  result.segment_flags = std::move(segment_flags);
  result.segment_times = std::move(segment_times);
  result.data = {.block = std::move(block),
                 .count = filled.samples,
                 .channels = filled.channels,
                 .format = static_cast<RfbenchSampleFormat>(filled.data.format),
                 .channel_stride_bytes = filled.data.channel_stride_bytes,
                 .scale = filled.data.scale,
                 .offset = filled.data.offset};
  return result;
}

Result make_power_result(std::string capability_id, std::uint32_t capability_index, RfbenchPowerReading const &reading) {
  Result result;
  result.header = {.capability_id = std::move(capability_id),
                   .capability_index = capability_index,
                   .settings_generation = reading.settings_generation,
                   .time = reading.time,
                   .flags = reading.flags,
                   .unit = reading.unit};
  result.calibration = reading.calibration;
  result.level_accuracy_db = reading.accuracy_db;
  result.power_value = reading.value;
  return result;
}

} // namespace rfbench
