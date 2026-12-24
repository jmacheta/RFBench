#ifndef RFBENCH_MEASURE_TRACES_HPP
#define RFBENCH_MEASURE_TRACES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "rfbench/device/device.hpp"

// The traces of the trace processing: their modes and rules.

namespace rfbench::measure {

// The layer-2 trace mode; the names but `blank` are the device model's spectrum.trace_mode tag_values.
enum class TraceMode : std::uint8_t { clear_write, average, max_hold, min_hold, view, blank };

// One layer-2 trace; its number is its position in Settings::traces plus one.
struct TraceSpec {
  device::Id source; // "" = the stream's first channel
  TraceMode mode = TraceMode::clear_write;
  std::uint32_t count = 10; // the average count, 2–10000
  std::string math;         // "" none, "T<n>" Ta − Tb, "+T<n>" Ta + Tb in power, "MEM1"–"MEM4" Ta − MEMn

  /**
   * Whether two traces are the same rule.
   *
   * @param other the other trace
   *
   * @return true when every field is equal
   */
  bool operator==(TraceSpec const &other) const = default;
};

/**
 * The default traces: trace 1 clear_write on the stream's first channel, traces 2–6 blank.
 *
 * @return the six traces
 */
[[nodiscard]] constexpr std::array<TraceSpec, 6> default_traces() {
  std::array<TraceSpec, 6> traces{};
  for(std::size_t index = 1; index < traces.size(); ++index) {
    traces[index].mode = TraceMode::blank;
  }
  return traces;
}

} // namespace rfbench::measure

#endif
