#include "soapy_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

enum class WindowEdge : std::uint8_t { start, stop, center, span };

WindowEdge window_edge_of(Id const &id) {
  if(id == "sweep.start") {
    return WindowEdge::start;
  }
  if(id == "sweep.stop") {
    return WindowEdge::stop;
  }
  if(id == "sweep.center") {
    return WindowEdge::center;
  }
  return WindowEdge::span;
}

} // namespace

// A written edge wins and the other moves to it; a negative span rejects every window entry.
WriteResult SoapyDevice::write_window_entry(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = id;
  double const number = as_number(value).value_or(0);
  WindowEdge const kind = window_edge_of(id);
  auto const freq_bounds = bounds_of(frequency_range);
  if(kind == WindowEdge::span && number < 0) {
    state.window_rejected = true;
    result.outcome = Outcome::rejected;
    result.message = "the window must end above its start";
    return result;
  }
  // The entry keeps the request, so the comparison below reports the coercion.
  double const edge = kind != WindowEdge::span && freq_bounds.has_value() ? std::clamp(number, freq_bounds->min, freq_bounds->max) : number;
  state.derived_entries.push_back(index);
  state.window_touched = true;
  if(kind == WindowEdge::start) {
    double const stop_now =
        std::min(state.center + (state.span / 2), freq_bounds.has_value() ? freq_bounds->max : std::numeric_limits<double>::max());
    if(edge > stop_now) {
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = stop_now - edge;
      state.center = (edge + stop_now) / 2;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  } else if(kind == WindowEdge::stop) {
    double const start_now =
        std::max(state.center - (state.span / 2), freq_bounds.has_value() ? freq_bounds->min : std::numeric_limits<double>::lowest());
    if(edge < start_now) {
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = edge - start_now;
      state.center = (start_now + edge) / 2;
      state.window_coerced = false;
    }
  } else if(kind == WindowEdge::center) {
    state.center = edge;
  } else {
    state.span = edge;
  }
  return result;
}

WriteResult SoapyDevice::write_rbw(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rbw";
  double const number = as_number(value).value_or(0);
  if(number <= 0) {
    result.outcome = Outcome::rejected;
    result.message = "not a positive number";
    return result;
  }
  state.derived_entries.push_back(index);
  state.rbw_touched = true;
  state.rbw_target = number;
  return result;
}

// Capped by the window's bin count, which is known only after the derivation.
WriteResult SoapyDevice::write_points(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "sweep.points";
  auto const wanted = std::get<std::int64_t>(value);
  points = std::clamp<std::int64_t>(wanted, min_sweep_points, max_trace_points);
  state.derived_entries.push_back(index);
  return result;
}

WriteResult SoapyDevice::write_sample_rate(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rf.sample_rate";
  double const number = as_number(value).value_or(0);
  sample_rate_auto = false;
  fixed_sample_rate = nearest_permitted(sample_rate_range, number);
  state.rate_touched = true;
  state.derived_entries.push_back(index);
  return result;
}

WriteResult SoapyDevice::write_bandwidth(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rf.bandwidth";
  double const number = as_number(value).value_or(0);
  bandwidth_auto = false;
  fixed_bandwidth = nearest_permitted(bandwidth_range, number);
  state.rate_touched = true;
  state.derived_entries.push_back(index);
  return result;
}

// Off freezes the value the flag controls at the one it reads.
WriteResult SoapyDevice::write_auto(std::size_t index, Id const &flag_id, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = flag_id;
  bool const enabled = std::get<bool>(value);
  if(flag_id == "rf.sample_rate.auto") {
    sample_rate_auto = enabled;
    if(!enabled) {
      fixed_sample_rate = sample_rate;
    }
  } else {
    bandwidth_auto = enabled;
    if(!enabled) {
      fixed_bandwidth = bandwidth;
    }
  }
  state.rate_touched = true;
  state.derived_entries.push_back(index);
  result.outcome = Outcome::applied;
  result.value = value_of(flag_id);
  return result;
}

Result<void> SoapyDevice::run_derivation(WriteState &state) {
  if(!state.rbw_touched && !state.rate_touched && (state.window_rejected || !state.window_touched)) {
    return {};
  }
  auto const derived =
      state.window_rejected ? derive_window(center_hz, span_hz, state.rbw_target) : derive_window(state.center, state.span, state.rbw_target);
  if(!derived.has_value()) {
    return std::unexpected{Error{.code = Code::device_error, .message = derived.error(), .id = ""}};
  }
  if(auto const applied = apply_derivation(*derived); !applied.has_value()) {
    // The settings are read again, so a read shows what the device holds.
    std::size_t const channel_index = stream_channels().front();
    frequency = sdr->get_frequency(soapysdr_rx, channel_index);
    sample_rate = sdr->get_sample_rate(soapysdr_rx, channel_index);
    bandwidth = sdr->get_bandwidth(soapysdr_rx, channel_index);
    return applied;
  }
  if(derived->span_coerced) {
    state.window_coerced = true; // the fixed rate shrank the span: every window entry reads back coerced
  }
  center_hz = derived->center;
  span_hz = derived->span;
  rbw_target_hz = derived->rbw;
  stepped = derived->stepped;
  if(derived->fft_size != fft_size) {
    fft_size = derived->fft_size;
    prepare_trace();
  }
  state.settings_moved = true; // the LO moved with the window: the buffered samples are stale
  return {};
}

// Reads back what each entry asked for. The points and the autos hold whether or not the derivation did.
void SoapyDevice::fill_derived(WriteState const &state, Values const &changes, Result<void> const &derivation,
                               std::vector<WriteResult> &results) const {
  for(std::size_t const index : state.derived_entries) {
    WriteResult &result = results[index];
    bool const window_entry = result.id.starts_with("sweep.") && result.id != "sweep.points";
    bool const derived = result.id != "sweep.points" && !result.id.ends_with(".auto");
    if(window_entry && state.window_rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
      continue;
    }
    if(derived && !derivation.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = derivation.error().message;
      continue;
    }
    Value const &wanted = changes[index].second;
    result.value = value_of(result.id);
    auto const number = as_number(wanted);
    bool const same = number.has_value() ? values_equal(*number, as_number(result.value).value_or(0)) : result.value == wanted;
    result.outcome = same && !(window_entry && state.window_coerced) ? Outcome::applied : Outcome::coerced;
  }
}

} // namespace rfbench::plugins::soapy
