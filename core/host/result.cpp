#include "rfbench/result.hpp"

#include <memory>
#include <string>
#include <utility>

namespace rfbench {

std::shared_ptr<Result const> Result::with_gap() const {
  Result flagged = *this;
  flagged.header.flags |= RFBENCH_RESULT_GAP;
  return std::make_shared<Result const>(std::move(flagged));
}

std::shared_ptr<Result const> make_spectrum_result(std::string capability_id, std::uint32_t capability_index, RfbenchTrace const &trace,
                                                   RfbenchSpectrumSettings const &applied, std::shared_ptr<void> block) {
  auto result = std::make_shared<Result>();
  result->header = {.capability_id = std::move(capability_id),
                    .capability_index = capability_index,
                    .settings_generation = trace.settings_generation,
                    .time = trace.start,
                    .flags = trace.flags,
                    .unit = trace.unit};
  result->start_hz = trace.start_hz;
  result->stop_hz = trace.stop_hz;
  result->level_accuracy_db = trace.level_accuracy_db;
  result->end = trace.end;
  result->calibration = trace.calibration;
  result->applied = applied;
  result->data = {.block = std::move(block),
                  .count = trace.points,
                  .channels = trace.levels.channels,
                  .format = static_cast<RfbenchSampleFormat>(trace.levels.format),
                  .channel_stride_bytes = trace.levels.channel_stride_bytes,
                  .scale = trace.levels.scale,
                  .offset = trace.levels.offset};
  return result;
}

std::shared_ptr<Result const> make_iq_result(std::string capability_id, std::uint32_t capability_index, RfbenchIqBlock const &filled,
                                             std::shared_ptr<void> memory) {
  auto result = std::make_shared<Result>();
  result->header = {.capability_id = std::move(capability_id),
                    .capability_index = capability_index,
                    .settings_generation = filled.settings_generation,
                    .time = filled.time,
                    .flags = filled.flags,
                    .unit = RFBENCH_UNIT_UNKNOWN};
  result->calibration = filled.calibration;
  result->level_accuracy_db = filled.level_accuracy_db;
  result->first_sample = filled.first_sample;
  result->full_scale = filled.full_scale;
  result->data = {.block = std::move(memory),
                  .count = filled.count,
                  .channels = filled.samples.channels,
                  .format = static_cast<RfbenchSampleFormat>(filled.samples.format),
                  .channel_stride_bytes = filled.samples.channel_stride_bytes,
                  .scale = filled.samples.scale,
                  .offset = filled.samples.offset};
  return result;
}

} // namespace rfbench
