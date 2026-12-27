#ifndef RFBENCH_MEASURE_TRACES_HPP
#define RFBENCH_MEASURE_TRACES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// The traces of the trace processing: their modes and rules.

namespace rfbench::measure {

// The layer-2 trace mode; the names but `blank` are the device model's spectrum.trace_mode tag_values.
enum class TraceMode : std::uint8_t { clear_write, average, max_hold, min_hold, view, blank };

inline constexpr std::size_t trace_limit = 12;
inline constexpr std::uint8_t memory_limit = 4; // of one trace

// One layer-2 trace; its number is its position in Settings::traces plus one.
struct TraceSpec {
  device::Id source; // "" = the stream's first channel
  TraceMode mode = TraceMode::clear_write;
  std::uint32_t count = 10; // the average count, 2–10000
  std::string math;         // "" none, "-T2": less trace 2, "-T2M1": less its memory 1; "+", and "*" and "/" of complex values, likewise
  double offset = 0;        // added after the math, dB
  double smoothing = 0;     // complex channels: the moving average's aperture in % of the span, 0 = off

  /**
   * Whether two traces are the same rule.
   *
   * @param other the other trace
   *
   * @return true when every field is equal
   */
  bool operator==(TraceSpec const &other) const = default;
};

using Traces = std::array<TraceSpec, trace_limit>;

/**
 * The default traces: trace n clear_write on the stream's n-th channel, the others blank.
 *
 * @param channels the stream's channels; none: trace 1 alone, on the first channel
 *
 * @return the traces
 */
[[nodiscard]] inline Traces default_traces(std::vector<device::Id> const &channels = {}) {
  Traces traces{};
  for(std::size_t index = 1; index < traces.size(); ++index) {
    if(index < channels.size()) {
      traces[index].source = channels[index];
    } else {
      traces[index].mode = TraceMode::blank;
    }
  }
  return traces;
}

} // namespace rfbench::measure

#endif
