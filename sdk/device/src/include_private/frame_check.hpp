#ifndef RFBENCH_DEVICE_FRAME_CHECK_HPP
#define RFBENCH_DEVICE_FRAME_CHECK_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"

// What a frame breaks of the device model, or "".

namespace rfbench::device {

inline bool finite_axis(Axis const &axis) {
  if(auto const *const grid = std::get_if<Grid>(&axis.points); grid != nullptr) {
    return std::isfinite(grid->start) && std::isfinite(grid->stop);
  }
  return std::ranges::all_of(std::get<std::vector<double>>(axis.points), [](double point) { return std::isfinite(point); });
}

// Needs no schema.
inline std::string shape_breach_of(Frame const &frame) {
  if(!finite_axis(frame.x) || (frame.y.has_value() && !finite_axis(*frame.y))) {
    return "the axis of " + frame.stream + " is not finite";
  }
  std::size_t const points = frame_points(frame);
  for(auto const &channel : frame.channels) {
    if(std::visit([](auto const &data) { return data.size(); }, channel.data) != points) {
      return "channel " + channel.id + " has another number of values than the axes of " + frame.stream;
    }
  }
  if(frame.swept.has_value() && (frame.complete || *frame.swept > points)) {
    return "a running sweep of " + frame.stream + " that is complete or has more points than its axis";
  }
  return {};
}

inline std::string breach_of(Frame const &frame, Schema const &schema) {
  auto const stream = std::ranges::find(schema.streams, frame.stream, &Stream::id);
  if(stream == schema.streams.end()) {
    return "a frame of the unknown stream " + frame.stream;
  }
  if(!std::ranges::equal(frame.channels, stream->channels, {}, &Channel::id)) {
    return "a frame of " + frame.stream + " without exactly the channels of its stream";
  }
  return {};
}

} // namespace rfbench::device

#endif
