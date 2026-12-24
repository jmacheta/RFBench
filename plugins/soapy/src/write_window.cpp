// The window half of a write of the soapy plugin: the sweep window, the RBW, the points, the rate, the bandwidth and their
// autos, the derivation that runs once over them and the results it fills in.

#include "soapy_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// The edge of the sweep window a write entry names.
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

// The write of one sweep.start/stop/center/span entry: the request is clamped into the device's frequency range and
// recorded, and the window moves with it — a written edge wins and the other edge moves to it, a negative span rejects
// every window entry.
WriteResult SoapyDevice::write_window_entry(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = id;
  double const number = as_number(value).value_or(0);
  WindowEdge const kind = window_edge_of(id);
  auto const freq_bounds = bounds_of(frequency_range);
  if(kind == WindowEdge::span && number < 0) {
    state.window_rejected = true; // a negative span rejects every window entry; the others follow below
    result.outcome = Outcome::rejected;
    result.message = "the window must end above its start";
    return result;
  }
  // A written edge outside the device's frequency range is coerced to the nearest limit; the request stays as written
  // in the entry, so the result comparison below reports the coercion.
  double const edge = kind != WindowEdge::span && freq_bounds.has_value() ? std::clamp(number, freq_bounds->min, freq_bounds->max) : number;
  state.window_entries.push_back(WindowEntry{.index = index, .wanted = number, .kind = kind});
  state.window_touched = true;
  if(kind == WindowEdge::start) { // start keeps the stop
    double const stop_now = state.center + (state.span / 2);
    if(edge > stop_now) { // the written edge wins, the other edge moves to it (smallest span 0)
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = stop_now - edge;
      state.center = (edge + stop_now) / 2;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  } else if(kind == WindowEdge::stop) { // stop keeps the start
    double const start_now = state.center - (state.span / 2);
    if(edge < start_now) {
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = edge - start_now;
      state.center = (start_now + edge) / 2;
      state.window_coerced = false;
    }
  } else if(kind == WindowEdge::center) { // center keeps the span
    state.center = edge;
  } else { // span keeps the center
    state.span = edge;
  }
  return result;
}

// The write of the rbw entry: the requested RBW, which the derivation resolves to the FFT size.
WriteResult SoapyDevice::write_rbw(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rbw";
  double const number = as_number(value).value_or(0);
  if(number <= 0) {
    result.outcome = Outcome::rejected;
    result.message = "not a positive number";
    return result;
  }
  state.rbw_entries.push_back(index);
  state.rbw_touched = true;
  state.rbw_target = number;
  return result;
}

// The write of sweep.points: clamped into its range; the request is then capped by the window's bin count — one bin per
// point above it — and the cap is filled in after the derivation, with the window and RBW entries, so a combined write
// reports the window it ends on.
WriteResult SoapyDevice::write_points(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "sweep.points";
  auto const wanted = std::get<std::int64_t>(value);
  points = std::clamp<std::int64_t>(wanted, min_sweep_points, max_trace_points);
  state.points_entries.emplace_back(index, wanted);
  return result;
}

// The write of rf.sample_rate: clamped into the device's rate bounds, the auto turns off and the value becomes the
// fixed rate; the derivation writes it and the read-back fills the result.
WriteResult SoapyDevice::write_sample_rate(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rf.sample_rate";
  double const number = as_number(value).value_or(0);
  auto const rate_bounds = bounds_of(sample_rate_range);
  double const clamped = rate_bounds.has_value() ? std::clamp(number, rate_bounds->min, rate_bounds->max) : number;
  sample_rate_auto = false;
  fixed_sample_rate = clamped;
  state.rate_entries.emplace_back(index, number);
  return result;
}

// The write of rf.bandwidth: clamped into the device's bandwidth bounds, the auto turns off and the value becomes the
// fixed bandwidth; the derivation writes it and the read-back fills the result.
WriteResult SoapyDevice::write_bandwidth(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "rf.bandwidth";
  double const number = as_number(value).value_or(0);
  auto const bw_bounds = bounds_of(bandwidth_range);
  double const clamped = bw_bounds.has_value() ? std::clamp(number, bw_bounds->min, bw_bounds->max) : number;
  bandwidth_auto = false;
  fixed_bandwidth = clamped;
  state.bandwidth_entries.emplace_back(index, number);
  return result;
}

// The write of one auto flag: off freezes the value it controls at the value it reads; the derivation runs on the
// write, and the flag itself reads back as written.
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
  state.auto_entries.emplace_back(index, enabled);
  result.outcome = Outcome::applied;
  result.value = value_of(flag_id);
  return result;
}

// The derivation runs once per write that touched the window, the RBW or a rate, bandwidth or auto entry; a rejected
// window with an RBW entry still derives, on the window the plugin holds. True when the device took the derivation's
// settings.
bool SoapyDevice::run_derivation(WriteState &state, std::string &derive_error) {
  bool const derives = state.rbw_touched || !state.rate_entries.empty() || !state.bandwidth_entries.empty() || !state.auto_entries.empty() ||
                       (!state.window_rejected && state.window_touched);
  if(!derives) {
    return false; // a write that moved none of them sends nothing
  }
  Derivation const derived =
      state.window_rejected ? derive_window(center_hz, span_hz, state.rbw_target) : derive_window(state.center, state.span, state.rbw_target);
  if(!derived.ok) {
    derive_error = derived.rejection;
    return false;
  }
  if(!apply_derivation(derived, derive_error)) {
    // A failed Set rejects the entries; the settings are re-read, so a read shows what the device holds
    std::size_t const channel_index = stream_channels().front();
    frequency = sdr->get_frequency(soapysdr_rx, channel_index);
    sample_rate = sdr->get_sample_rate(soapysdr_rx, channel_index);
    bandwidth = sdr->get_bandwidth(soapysdr_rx, channel_index);
    return false;
  }
  if(derived.span_coerced) {
    state.window_coerced = true; // the fixed rate shrank the span: every window entry reads back coerced
  }
  center_hz = derived.center;
  span_hz = derived.span;
  rbw_target_hz = state.rbw_target;
  stepped = derived.stepped;
  if(derived.fft_size != fft_size) {
    fft_size = derived.fft_size;
    read_block = static_cast<std::size_t>(fft_size);
    prepare_trace();
  }
  state.settings_moved = true; // the LO moved with the window: the buffered samples are stale
  return true;
}

// The window results: each entry is compared with what the plugin holds after the derivation.
void SoapyDevice::fill_window_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                      std::string const &derive_error) const {
  double const final_start = center_hz - (span_hz / 2);
  double const final_stop = center_hz + (span_hz / 2);
  for(WindowEntry const &entry : state.window_entries) {
    WriteResult &result = results[entry.index];
    if(state.window_rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
      continue;
    }
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    double held = 0;
    switch(entry.kind) {
    case WindowEdge::start:
      held = final_start;
      break;
    case WindowEdge::stop:
      held = final_stop;
      break;
    case WindowEdge::center:
      held = center_hz;
      break;
    case WindowEdge::span:
      held = span_hz;
      break;
    }
    result.outcome = state.window_coerced || !values_equal(entry.wanted, held) ? Outcome::coerced : Outcome::applied;
    result.value = Value{held};
  }
}

// The RBW results: the entry applies when the resolved RBW is the request, and is coerced to the resolved one
// otherwise.
void SoapyDevice::fill_rbw_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok, std::string const &derive_error) {
  double const resolved_rbw = sample_rate > 0 && fft_size > 0 ? enbw_of(effective_window()) * sample_rate / static_cast<double>(fft_size) : 0.0;
  for(std::size_t const index : state.rbw_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(resolved_rbw, state.rbw_target) ? Outcome::applied : Outcome::coerced;
    result.value = Value{resolved_rbw};
  }
}

// The sweep.points results: the cap is the window's bin count as the plugin holds it after the derivation, so a
// combined window write reports the count the delivered frame carries (the value is as read back).
void SoapyDevice::fill_points_results(WriteState const &state, std::vector<WriteResult> &results) {
  for(auto const &[index, wanted] : state.points_entries) {
    WriteResult &result = results[index];
    std::int64_t const applied = std::min(points, static_cast<std::int64_t>(frame_bin_count()));
    result.outcome = applied == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{applied};
  }
}

// The rf.sample_rate results: the derivation wrote the fixed rate; the read-back decides applied or coerced.
void SoapyDevice::fill_rate_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                    std::string const &derive_error) const {
  for(auto const &[index, wanted] : state.rate_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(sample_rate, wanted) ? Outcome::applied : Outcome::coerced;
    result.value = Value{sample_rate};
  }
}

// The rf.bandwidth results: the derivation wrote the fixed bandwidth; the read-back decides applied or coerced.
void SoapyDevice::fill_bandwidth_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                         std::string const &derive_error) const {
  for(auto const &[index, wanted] : state.bandwidth_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(bandwidth, wanted) ? Outcome::applied : Outcome::coerced;
    result.value = Value{bandwidth};
  }
}

// The auto results: the flag reads back as written; the derivation ran on the write.
void SoapyDevice::fill_auto_results(WriteState const &state, std::vector<WriteResult> &results) const {
  for(auto const &[index, wanted] : state.auto_entries) {
    WriteResult &result = results[index];
    bool const now = result.id == "rf.sample_rate.auto" ? sample_rate_auto : bandwidth_auto;
    result.outcome = now == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{now};
  }
}

} // namespace rfbench::plugins::soapy
