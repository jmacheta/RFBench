#include "rfbench/result.hpp"

#include <bit>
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
                   .unit = trace.unit,
                   .calibration = trace.calibration};
  result.meta = SpectrumMeta{
      .start_hz = trace.start_hz, .stop_hz = trace.stop_hz, .level_accuracy_db = trace.level_accuracy_db, .end = trace.end, .applied = applied};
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
                   .unit = RFBENCH_UNIT_UNKNOWN,
                   .calibration = filled.calibration};
  IqMeta iq;
  iq.first_sample = filled.first_sample;
  iq.level_accuracy_db = filled.level_accuracy_db;
  for(std::uint32_t channel = 0; channel < filled.samples.channels; ++channel) { // the driver's per-channel scales, copied while they stay valid
    if(filled.channels_info != nullptr && filled.channels_info[channel] != nullptr) {
      iq.full_scales.push_back(rfbench::driver::import_struct(*filled.channels_info[channel]).full_scale);
    } else {
      iq.full_scales.push_back(filled.full_scale);
    }
  }
  iq.full_scale = iq.full_scales.empty() ? filled.full_scale : iq.full_scales.front(); // the block scalar is channel 0's
  iq.trigger_samples = import_trigger_samples(filled);                                 // the driver's list, checked as untrusted input
  result.meta = std::move(iq);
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
  result.meta = WaveformMeta{.x_origin_s = filled.x_origin_s,
                             .x_increment_s = filled.x_increment_s,
                             .segments = filled.segments,
                             .segment_stride_bytes = filled.segment_stride_bytes,
                             .waveform_channels = std::move(channels),
                             .waveform_channel_of_position = std::move(channel_of_position),
                             .segment_flags = std::move(segment_flags),
                             .segment_times = std::move(segment_times)};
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
                   .unit = reading.unit,
                   .calibration = reading.calibration};
  result.meta = PowerMeta{.value = reading.value, .accuracy_db = reading.accuracy_db};
  return result;
}

Result make_s_parameters_result(std::string capability_id, std::uint32_t capability_index, RfbenchSParametersSweep const &filled,
                                RfbenchSParametersSettings const &applied, ResultBlock block) {
  Result result;
  result.header = {.capability_id = std::move(capability_id),
                   .capability_index = capability_index,
                   .settings_generation = filled.settings_generation,
                   .time = filled.start,
                   .flags = filled.flags,
                   .unit = RFBENCH_UNIT_UNKNOWN,
                   .calibration = filled.calibration};
  result.meta = SParametersMeta{.start_hz = filled.start_hz,
                                .stop_hz = filled.stop_hz,
                                .reference_impedance_ohm = filled.reference_impedance_ohm,
                                .parameters = filled.parameters,
                                .end = filled.end,
                                .applied = applied};
  result.data = {.block = std::move(block),
                 .count = filled.points,
                 .channels = static_cast<std::uint32_t>(std::popcount(filled.parameters)),
                 .format = RFBENCH_SAMPLES_CF32,
                 .channel_stride_bytes = filled.data.channel_stride_bytes,
                 .scale = 1.0,
                 .offset = 0.0};
  return result;
}

} // namespace rfbench
