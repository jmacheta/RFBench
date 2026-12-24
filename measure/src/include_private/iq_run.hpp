#ifndef RFBENCH_MEASURE_IQ_RUN_HPP
#define RFBENCH_MEASURE_IQ_RUN_HPP

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <variant>
#include <vector>

#include "measure_internal.hpp"

// What the computations on an IQ stream share: whether a block continues the samples before it, and which of its tags
// their frames keep.

namespace rfbench::measure {

// Whether a provenance entry describes the device's own trace or RBW filter, which a computed frame does not have.
inline bool of_the_device_trace(device::Schema const &schema, device::Id const &id) {
  auto const *const parameter = device::find_parameter(schema.parameters, id);
  if(parameter == nullptr) {
    return false;
  }
  std::string_view const tag = parameter->tag;
  return tag == "spectrum.rbw" || tag == "spectrum.vbw" || tag == "spectrum.enbw_ratio" || tag == "spectrum.detector" ||
         tag == "spectrum.trace_mode" || tag == "spectrum.average_count";
}

// The continuity of the blocks of one IQ stream.
struct IqRun {
  enum class Step : std::uint8_t {
    unusable, // no rate, no center or not complex channels of one length: the block is left out
    next,     // the block continues the one before
    restart,  // samples are missing or the settings changed: nothing is carried over
    rebuild   // the sample rate or the channel set changed
  };

  double rate = 0;
  double center = 0;
  std::uint64_t settings_sequence = 0;
  std::uint64_t last_sequence = 0;
  double next_x = 0; // where the next block starts in stream time
  std::size_t channel_count = 0;
  std::size_t count = 0; // samples per channel of the last block taken

  Step take(device::Frame const &block, device::Schema const &schema) {
    auto const new_rate = number_of(block, schema, "iq.sample_rate");
    auto const new_center = number_of(block, schema, "iq.center");
    auto const samples = [](device::Channel const &channel) { return std::get_if<std::vector<std::complex<float>>>(&channel.data); };
    if(!new_rate.has_value() || !new_center.has_value() || !(*new_rate > 0) || block.channels.empty() || samples(block.channels[0]) == nullptr) {
      return Step::unusable;
    }
    std::size_t const length = samples(block.channels[0])->size();
    for(auto const &channel : block.channels) {
      if(samples(channel) == nullptr || samples(channel)->size() != length) {
        return Step::unusable;
      }
    }
    auto const *const grid = std::get_if<device::Grid>(&block.x.points);
    Step step = Step::next;
    if(*new_rate != rate || block.channels.size() != channel_count) {
      step = Step::rebuild;
    } else if(block.gap || block.sequence != last_sequence + 1 || block.settings_sequence != settings_sequence || *new_center != center ||
              (grid != nullptr && std::abs(grid->start - next_x) > 0.5 / rate)) {
      step = Step::restart;
    }
    rate = *new_rate;
    center = *new_center;
    channel_count = block.channels.size();
    count = length;
    settings_sequence = block.settings_sequence;
    last_sequence = block.sequence;
    next_x = grid != nullptr ? grid->stop : 0;
    return step;
  }
};

} // namespace rfbench::measure

#endif
