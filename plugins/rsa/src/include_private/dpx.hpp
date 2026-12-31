#ifndef RFBENCH_PLUGIN_RSA_DPX_HPP
#define RFBENCH_PLUGIN_RSA_DPX_HPP

#include <array>
#include <chrono>
#include <cstdint>

#include "choices.hpp"
#include "rfbench/device/device.hpp"

namespace rfbench::plugins::rsa {

namespace v = vendor;

// The library reports the RBW range only. The traces come in W whatever the bitmap's unit is.
constexpr double window_change_hz = 1e-3; // below it a center or span is the held one
constexpr double dpx_max_span_hz = 40e6;
constexpr std::array<std::int32_t, 6> dpx_widths = {201, 401, 801, 1001, 3001, 5001};
constexpr std::array<std::int32_t, 3> dpx_points_per_pixel = {1, 3, 5};
constexpr double dpx_min_level_dbm = -200.0;
constexpr double dpx_max_level_dbm = 50.0;
constexpr double dpx_min_level_range_db = 1.0;
constexpr double dpx_min_persistence_s = 0.05;
constexpr double dpx_max_persistence_s = 60.0;
constexpr double dpx_min_line_time_s = 0.001; // also the time resolution of the spectrogram
constexpr double dpx_max_line_time_s = 10.0;
constexpr auto dpx_image_every = std::chrono::milliseconds(100);
constexpr int dpx_trace_count = 3;
constexpr double sogram_steps = 254.0; // a spectrogram byte: 0 is the bottom level, 254 the top
constexpr std::array<Named, 5> dpx_trace_types = {{{.id = "average", .label = "Average", .value = v::TraceTypeAverage, .tag_value = "average"},
                                                   {.id = "max", .label = "Max", .value = v::TraceTypeMax, .tag_value = "vendor:max"},
                                                   {.id = "max_hold", .label = "Max hold", .value = v::TraceTypeMaxHold, .tag_value = "max_hold"},
                                                   {.id = "min", .label = "Min", .value = v::TraceTypeMin, .tag_value = "vendor:min"},
                                                   {.id = "min_hold", .label = "Min hold", .value = v::TraceTypeMinHold, .tag_value = "min_hold"}}};
// The spectrogram keeps no holds (header: DPX_SetSogramTraceType refuses them).
constexpr std::array<Named, 3> sogram_trace_types = {{{.id = "average", .label = "Average", .value = v::TraceTypeAverage},
                                                      {.id = "max", .label = "Max", .value = v::TraceTypeMax},
                                                      {.id = "min", .label = "Min", .value = v::TraceTypeMin}}};

// Held here and sent before every run of the DPX: the library reports back the actual RBW only.
struct DpxSettings {
  double span_hz = 10e6;
  double rbw_hz = 100e3;    // the RBW asked, in the range of the span
  double actual_rbw_hz = 100e3;
  std::int32_t width = 801; // the bitmap's columns
  std::int32_t points_per_pixel = 1;
  double top_dbm = 0;
  double bottom_dbm = -100;
  double persistence_s = 1;
  bool infinite_persistence = false;
  std::array<v::TraceType, dpx_trace_count> traces = {v::TraceTypeMaxHold, v::TraceTypeMin, v::TraceTypeAverage};
  bool spectrogram = false;
  double line_time_s = 0.1;
  v::TraceType spectrogram_trace = v::TraceTypeMax;
};

// What a preset sets, as after the open.
[[nodiscard]] device::Values dpx_defaults();

} // namespace rfbench::plugins::rsa

#endif
