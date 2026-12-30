#ifndef RFBENCH_PLUGIN_RSA_WRITE_STATE_HPP
#define RFBENCH_PLUGIN_RSA_WRITE_STATE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "choices.hpp"
#include "dpx.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace rfbench::plugins::rsa {

namespace v = vendor;

// A boolean goes as 0 or 1, a choice as the vendor's value, a real clamped to the plugin's range.
struct Setter {
  std::string_view id;
  char const *function;
  int (*send)(Api const &api, double number);
  std::span<Named const> choices = {}; // NOLINT(readability-redundant-member-init): a designated initializer that omits it warns
  double low = -std::numeric_limits<double>::infinity();
  double high = std::numeric_limits<double>::infinity();
};

// A vendor call of a write, or a value the plugin keeps; sent in list order.
struct Step {
  // From `continuous` on nothing goes to the library.
  enum class Op : std::uint8_t {
    center,
    settings,
    setter,
    trace,
    stream_bandwidth,
    dpx,
    iq_config,
    level,
    output_on,
    output_off,
    continuous,
    display_range,
    sweep_time,
    keep_level,
    nothing
  };
  Op op;
  std::vector<std::size_t> entries; // indices into the request
  double number = 0;                // the value sent or kept; the slot of a trace
  Setter const *setter = nullptr;
};

struct WriteState {
  // The read-back moved by the entries before this one; a rejected sweep window goes back to the initial center and span.
  double start_hz = 0;
  double stop_hz = 0;
  double center_hz = 0;
  double span_hz = 0;
  double initial_center_hz = 0;
  double initial_span_hz = 0;
  double sweep_time_s = 0;
  v::Spectrum_Settings settings{}; // what SetSettings sends; its span is set on sending
  std::array<bool, 3> trace_enabled{};
  std::array<v::SpectrumDetectors, 3> trace_detector{};
  bool auto_attenuation = false;
  bool generator_on = false;
  std::optional<double> level_dbm;
  // Per requested entry, in request order; no value when it was accepted.
  std::vector<std::optional<std::string>> rejected;
  // In request order.
  std::vector<Step> steps;
  std::vector<std::size_t> sweep_entries;
  // Set when the derived window fails a range check: every sweep entry is rejected.
  std::string sweep_problem;
  bool window_coerced = false; // an edge entry collapsed the window onto the written edge
  bool zero_span = false;      // the working span is 0
  bool generator_failed = false;
  double stream_bandwidth_hz = 0;
  DpxSettings dpx;
};

} // namespace rfbench::plugins::rsa

#endif
