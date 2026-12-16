// The acquire loop and the frames of the soapy plugin (doc/plugins/soapy.md §3): the RX stream's setup and teardown, the
// iq and trace frames, the detector and the trace modes, and the stepped sweep that stitches a wide window from captures.

#include "soapy_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "fft.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// The SoapySDR readStream result codes the plugin interprets (SoapySDR/Errors.h); the interface returns the raw code.
constexpr long soapysdr_timeout = -1;
constexpr long soapysdr_stream_error = -2;
constexpr long soapysdr_corruption = -3;
constexpr long soapysdr_overflow = -4;
constexpr long soapysdr_not_supported = -5;

// The read timeout of one read_stream call, in microseconds: short enough that a close is seen within ~50 ms (§3).
constexpr long read_timeout_us = 50000;

// The native RX full scale of the plutosdr module's CS16 stream (SoapyPlutoSDR getNativeStreamFormat,
// PlutoSDR_Streaming.cpp:26-35); the plugin's CS16 path converts the module's int16 I/Q pairs by this (doc/plugins/soapy.md
// §6d). LimeSDR keeps CF32 (§5), so no other full scale is needed.
constexpr float cs16_full_scale = 2048.0F;

// The clipping threshold of doc/plugins/soapy.md §3: a sample at 0.99 of full scale in the converted float buffer
// clips the ADC. CF32 is normalised to 1.0 and the CS16 path divides by the module's full scale 2048 (§6d), so the one
// threshold covers both wire formats.
constexpr float clip_threshold = 0.99F;

/**
 * Returns whether a block's samples reach the ADC's full scale (soapy.md §3).
 *
 * @param samples the block's complex samples in the converted float buffer, at full scale 1.0
 *
 * @return true when any sample's real or imaginary part stands at or above the clip threshold
 */
bool block_clips(std::span<std::complex<float> const> samples) {
  return std::ranges::any_of(samples, [](auto const &sample) {
    return std::abs(sample.real()) >= clip_threshold || std::abs(sample.imag()) >= clip_threshold;
  });
}

// The device error a readStream result code maps to (§3): stream and corruption are I/O, not-supported is unsupported,
// the rest device errors.
Code error_code_of(long result) {
  if (result == soapysdr_stream_error || result == soapysdr_corruption) {
    return Code::io_error;
  }
  if (result == soapysdr_not_supported) {
    return Code::unsupported;
  }
  return Code::device_error;
}

/**
 * Combines the frame's bins into `points` points by the detector (doc/plugins/soapy.md §3). The bins are split into
 * `points` groups as evenly as possible by index; peak takes the group's maximum, neg_peak its minimum, rms the power
 * mean of its bins, and sample the group's middle bin — the bin nearest the point's centre.
 *
 * @param bins the cropped (or stitched) frame's bins, in frequency order
 * @param detector the detector's choice id: peak, neg_peak, sample or rms
 * @param points the output point count, at most bins.size() — a larger request is one bin per point (§3)
 *
 * @return points values in the frame's unit (dBFS)
 */
std::vector<float> detect_points(std::span<float const> bins, std::string const &detector, std::size_t points) {
  std::size_t const bin_count = bins.size();
  if (points == 0 || points >= bin_count) {
    return {bins.begin(), bins.end()}; // one bin per point (§3)
  }
  std::vector<float> out;
  out.reserve(points);
  for (std::size_t const index : iota(std::size_t{0}, points)) {
    std::size_t const first = index * bin_count / points;
    std::size_t const last = (index + 1) * bin_count / points; // exclusive; the groups tile [0, bin_count) and none is empty
    auto const group = bins.subspan(first, last - first);
    if (detector == "neg_peak") {
      out.push_back(*std::ranges::min_element(group));
    } else if (detector == "sample") {
      out.push_back(group[(last - first) / 2]);
    } else if (detector == "rms") {
      double power = 0;
      for (float const bin : group) {
        power += std::pow(10.0, static_cast<double>(bin) / 10.0);
      }
      out.push_back(static_cast<float>(10.0 * std::log10(power / static_cast<double>(group.size()))));
    } else { // peak — the default
      out.push_back(*std::ranges::max_element(group));
    }
  }
  return out;
}

} // namespace

// The rate and the bandwidth the current window derives, written before the stream runs (§2c): the acquisition is
// their moment — SoapyLMS7 needs the sample rate configured before activateStream — and the open writes neither.
// The LO is not written: the window was placed around the LO the device holds (§2c).
Result<void> SoapyDevice::apply_stream_settings() {
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if (!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  if (auto const set = sdr->set_sample_rate(soapysdr_rx, channel, derived.rate); !set.has_value()) {
    return std::unexpected(set.error());
  }
  if (!bandwidth_range.empty()) {
    if (auto const set = sdr->set_bandwidth(soapysdr_rx, channel, derived.bandwidth); !set.has_value()) {
      return std::unexpected(set.error());
    }
  }
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channel);
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channel);
  return {};
}

// Sets up the RX stream on the current channel and activates it when asked (§2c step 5); a rebuild while idle does not
// activate, so an idle device stays idle (§3).
Result<void> SoapyDevice::setup_and_activate(bool activate) {
  auto const handle = sdr->setup_stream(soapysdr_rx, stream_format, std::vector<std::size_t>{channel}, {{"skipCal", "true"}});
  if (!handle.has_value()) {
    return std::unexpected(handle.error());
  }
  stream = *handle;
  if (!activate) {
    return {};
  }
  auto const activated = sdr->activate_stream(stream);
  if (!activated.has_value()) {
    sdr->close_stream(stream);
    stream = nullptr;
    return std::unexpected(activated.error());
  }
  stream_active = true;
  return {};
}

Result<void> SoapyDevice::teardown_stream() {
  if (stream == nullptr) {
    return {};
  }
  if (stream_active) {
    if (auto const deactivated = sdr->deactivate_stream(stream); !deactivated.has_value()) {
      return std::unexpected(deactivated.error());
    }
    stream_active = false;
  }
  sdr->close_stream(stream);
  stream = nullptr;
  return {};
}

// Re-sizes the read and FFT buffers and recomputes the window table and its coherent gain: only when the FFT size or the
// window changes, never per block (§3).
void SoapyDevice::prepare_trace() {
  read_buffer.assign(read_block, std::complex<float>{});
  if (cs16) {
    cs16_buffer.assign(2 * read_block, 0); // the module's CS16 read fills interleaved I/Q int16 pairs (§6d)
  }
  fft_buffer.assign(static_cast<std::size_t>(fft_size), std::complex<float>{});
  window_coefficients = window_table(window, static_cast<std::size_t>(fft_size));
  double coefficient_sum = 0;
  for (double const coefficient : window_coefficients) {
    coefficient_sum += coefficient;
  }
  window_gain = coefficient_sum;
}

// Clears the held and averaged state (§3).
void SoapyDevice::clear_trace_hold() {
  max_hold.clear();
  min_hold.clear();
  power_ring.clear();
}

// Runs the trace mode over one frame's detected points (§3): max/min hold keep the running per-point extreme, the
// average mode delivers the mean of the power of the last average_count frames. Hold and average restart with the
// settings sequence.
void SoapyDevice::apply_trace_mode(std::vector<float> &values) {
  if (held_sequence != settings_sequence) {
    held_sequence = settings_sequence;
    clear_trace_hold();
  }
  if (values.empty()) {
    return;
  }
  if (trace_mode == "max_hold" || trace_mode == "min_hold") {
    std::vector<double> &held = trace_mode == "max_hold" ? max_hold : min_hold;
    if (held.size() != values.size()) {
      held.assign(values.begin(), values.end()); // a point-count change restarts the hold
    } else {
      for (std::size_t const index : iota(std::size_t{0}, values.size())) {
        held[index] = trace_mode == "max_hold" ? std::max(held[index], static_cast<double>(values[index]))
                                               : std::min(held[index], static_cast<double>(values[index]));
      }
    }
    for (std::size_t const index : iota(std::size_t{0}, values.size())) {
      values[index] = static_cast<float>(held[index]);
    }
  } else if (trace_mode == "average") {
    average_frame(values);
  }
  // clear_write: the frame passes through.
}

// The average mode's frame (§3): the power of every point, the mean over the last average_count frames' power, back to
// dBFS; a point-count change restarts the ring.
void SoapyDevice::average_frame(std::vector<float> &values) {
  if (!power_ring.empty() && power_ring.front().size() != values.size()) {
    power_ring.clear();
  }
  std::vector<double> power(values.size());
  for (std::size_t const index : iota(std::size_t{0}, values.size())) {
    power[index] = std::pow(10.0, static_cast<double>(values[index]) / 10.0);
  }
  power_ring.push_back(std::move(power));
  if (power_ring.size() > static_cast<std::size_t>(average_count)) {
    power_ring.pop_front();
  }
  std::vector<double> mean(values.size(), 0.0);
  for (std::vector<double> const &frame_power : power_ring) {
    for (std::size_t const index : iota(std::size_t{0}, values.size())) {
      mean[index] += frame_power[index];
    }
  }
  auto const frame_count = static_cast<double>(power_ring.size());
  for (std::size_t const index : iota(std::size_t{0}, values.size())) {
    values[index] = static_cast<float>(10.0 * std::log10(mean[index] / frame_count));
  }
}

Frame SoapyDevice::make_iq_frame(std::size_t count, bool gap) {
  Frame frame;
  frame.stream = "iq";
  frame.settings_sequence = settings_sequence;
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(block_s));
  frame.x = Axis{.points = Grid{.start = iq_time_s, .stop = iq_time_s + block_s, .count = static_cast<std::uint32_t>(count)}, .unit = "s"};
  frame.gap = gap;
  frame.overload = block_clipped; // the block reached full scale (§3)
  frame.provenance = provenance_now();
  std::vector<std::complex<float>> samples(read_buffer.begin(), read_buffer.begin() + static_cast<long>(count));
  frame.channels.push_back(Channel{.id = "rx[1]", .unit = "", .data = std::move(samples)});
  return frame;
}

std::vector<float> SoapyDevice::trace_magnitude(std::size_t count) {
  // The FFT of the block: window, radix-2, fft-shift, magnitude in dBFS (§3). No allocation but the result's own.
  std::copy_n(read_buffer.begin(), static_cast<long>(count), fft_buffer.begin());
  apply_window(fft_buffer, window_coefficients);
  radix2_fft(fft_buffer);
  fft_shift(fft_buffer);
  return magnitude_dbfs(fft_buffer, window_gain);
}

Frame SoapyDevice::make_trace_frame(std::size_t count, bool gap) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  std::vector<float> magnitude = trace_magnitude(count);
  // The FFT is cropped to the sweep window (§3b step 7): the frame's x axis is exactly start…stop, the window itself; a
  // window that holds no bin centre — one narrower than a bin — delivers the single bin centre nearest start.
  double const start = center_hz - (span_hz / 2);
  double const stop = center_hz + (span_hz / 2);
  std::size_t first = 0;
  std::size_t last = magnitude.size() - 1;
  if (sample_rate > 0 && fft_size > 0) {
    CropIndices const crop = crop_indices(frequency, start, stop);
    first = crop.first;
    last = crop.last;
  }
  std::vector<float> cropped(magnitude.begin() + static_cast<long>(first), magnitude.begin() + static_cast<long>(last) + 1);
  // The detector combines the cropped bins into the frame's points, and the trace mode acts on the whole frame (§3).
  std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), cropped.size());
  std::vector<float> detected = detect_points(cropped, detector, point_count);
  apply_trace_mode(detected);
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(detected.size())}, .unit = "Hz"};
  frame.gap = gap;
  frame.overload = block_clipped; // the block reached full scale (§3)
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBFS", .data = std::move(detected)});
  return frame;
}

std::size_t SoapyDevice::zero_span_blocks() const {
  if (sample_rate <= 0 || fft_size <= 0) {
    return 1;
  }
  double const blocks = sweep_time_s * sample_rate / static_cast<double>(fft_size);
  return std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(blocks)));
}

// One fresh block's delivery of the zero-span run (§3): the level of the block's bin at the center frequency — the crop
// of §3b step 7's zero span — feeds the sweep's envelope, and at the sweep's end the frame goes out: the envelope
// decimated to the points by the detector, the trace mode over it, `x` in s from 0 to the sweep time.
void SoapyDevice::accumulate_zero_span(Sink &sink, std::size_t count, bool gap) {
  std::vector<float> magnitude = trace_magnitude(count);
  CropIndices const crop = crop_indices(frequency, center_hz, center_hz);
  zero_span_levels.push_back(magnitude[crop.first]);
  zero_span_gap = zero_span_gap || gap;
  if (zero_span_levels.size() < zero_span_blocks()) {
    return; // the sweep is not over yet
  }
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                    std::chrono::duration<double>(sweep_time_s));
  std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), zero_span_levels.size());
  std::vector<float> detected = detect_points(zero_span_levels, detector, point_count);
  apply_trace_mode(detected);
  frame.x = Axis{.points = Grid{.start = 0, .stop = sweep_time_s, .count = static_cast<std::uint32_t>(detected.size())},
                 .unit = "s"};
  frame.gap = zero_span_gap;
  frame.overload = zero_span_clipped; // any block of the sweep reached full scale (§3)
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBFS", .data = std::move(detected)});
  sink.frame(std::move(frame));
  zero_span_levels.clear();
  zero_span_gap = false;
  zero_span_clipped = false;
}

// One stepped sweep's block read (§3): the stop is seen between the reads, and the stale samples — the blocks that still
// carry the previous LO — are dropped. The sample count on success; `dropped` says a stop ended the read; the error
// carries readStream's failure.
Result<std::size_t> SoapyDevice::read_step_block(Sink &sink, bool &dropped) {
  for (;;) {
    StopReason const read_stop = sink.stop_requested();
    if (read_stop != StopReason::none) {
      dropped = true;
      return 0;
    }
    void *const target = cs16 ? static_cast<void *>(cs16_buffer.data()) : static_cast<void *>(read_buffer.data());
    StreamRead const read = sdr->read_stream(stream, target, read_block, read_timeout_us);
    if (read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
      continue; // no data yet or samples were lost: retry within the stop slices (§3)
    }
    if (read.result < 0) {
      // map the SoapySDR error code (§3): stream/corruption are I/O, not-supported is unsupported, the rest device errors
      return std::unexpected{Error{.code = error_code_of(read.result),
                                   .message = "soapy: readStream failed with code " + std::to_string(read.result),
                                   .id = ""}};
    }
    auto const count = static_cast<std::size_t>(read.result);
    if (count == 0) {
      continue;
    }
    if (cs16) {
      // The module's CS16 path memcpy's raw int16 I/Q pairs; convert to full-scale complex floats (§6d).
      for (std::size_t const sample : iota(std::size_t{0}, count)) {
        read_buffer[sample] = std::complex<float>(static_cast<float>(cs16_buffer[2 * sample]) / cs16_full_scale,
                                                  static_cast<float>(cs16_buffer[(2 * sample) + 1]) / cs16_full_scale);
      }
    }
    block_clipped = block_clips({read_buffer.data(), count}); // the clipping check of §3 runs on the converted buffer
    bool const stale = stale_before_ns != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns;
    if (stale) {
      continue; // this block still carries the settings before the write (§3)
    }
    stale_before_ns = 0;
    return count;
  }
}

// The stop's end of a run (§4.5): close ends it with the cancellation, idle stops the hardware stream (device model §4.5;
// the next acquire re-activates it), pause keeps the stream running without aborting it.
Result<void> SoapyDevice::finish_run(StopReason stop) {
  if (stop == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: acquire was ended by close", .id = ""}};
  }
  if (stop == StopReason::idle && stream_active) {
    if (auto const deactivated = sdr->deactivate_stream(stream); !deactivated.has_value()) {
      return std::unexpected(deactivated.error());
    }
    stream_active = false;
  }
  return {};
}

// The geometry one stepped sweep runs with (§3b step 8): the LO sits at least the near-LO strip below its sub-window
// when that strip fits the step rate, keeping the biased near-LO region out of the frame; a step rate too low for the
// strip keeps the ordinary guard. The step count is the window in sub-window widths.
SweepPlan SoapyDevice::sweep_plan() const {
  double const enbw = enbw_of(window);
  double const guard = lo_guard_hz + (lo_guard_bins * rbw_target_hz / enbw);
  double const lo_dist =
      sample_rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  double const sub_width = sample_rate > 0 ? ((sample_rate * usable_band_fraction / 2) - lo_dist) : 0;
  std::size_t const n_steps = sub_width > 0 && span_hz > 0 ? static_cast<std::size_t>(std::ceil(span_hz / sub_width)) : 1;
  return SweepPlan{.start = center_hz - (span_hz / 2),
                   .stop = center_hz + (span_hz / 2),
                   .span = span_hz,
                   .n_steps = n_steps,
                   .lo_dist = lo_dist};
}

// One step of the sweep (§3b step 8): the LO placed outside the sub-window, below it when that is inside the range, else
// above it (§3b step 3); then the step's block read and its FFT, cropped to the sub-window (§3b step 7, per step) and
// appended to the frame's bins — a sub-window that holds no bin centre delivers the single bin centre nearest its start.
Result<void> SoapyDevice::sweep_step(std::size_t step, SweepPlan const &plan, Sink &sink, std::vector<float> &bins,
                                     bool &dropped) {
  StopReason const step_stop = sink.stop_requested(); // the stop is seen between the steps (§3)
  if (step_stop != StopReason::none) {
    dropped = true;
    return {};
  }
  double const sub_start = plan.start + (plan.span * static_cast<double>(step) / static_cast<double>(plan.n_steps));
  double const sub_stop = plan.start + (plan.span * static_cast<double>(step + 1) / static_cast<double>(plan.n_steps));
  auto const freq_bounds = bounds_of(frequency_range);
  // The LO sits outside the sub-window, below it when that is inside the range, else above it (§3b step 3).
  double const lo_hz = freq_bounds.has_value() && sub_start - plan.lo_dist >= freq_bounds->min
                           ? sub_start - plan.lo_dist
                           : sub_stop + plan.lo_dist;
  if (auto const set = sdr->set_frequency(soapysdr_rx, channel, lo_hz); !set.has_value()) {
    return std::unexpected(set.error());
  }
  stale_before_ns = sdr->stream_time_ns(stream); // the blocks before this stream time carry the previous LO (§3)
  // The step's one block, dropping the stale samples and seeing the stop within the read (§3).
  bool dropped_read = false;
  auto const block = read_step_block(sink, dropped_read);
  if (dropped_read) {
    dropped = true;
    return {};
  }
  if (!block.has_value()) {
    return std::unexpected(block.error());
  }
  auto const count = block.value();
  step_clipped = step_clipped || block_clipped; // the sweep's frame carries overload when any step's block clipped (§3)
  std::copy_n(read_buffer.begin(), static_cast<long>(count), fft_buffer.begin());
  apply_window(fft_buffer, window_coefficients);
  radix2_fft(fft_buffer);
  fft_shift(fft_buffer);
  std::vector<float> const magnitude = magnitude_dbfs(fft_buffer, window_gain);
  CropIndices const crop = crop_indices(lo_hz, sub_start, sub_stop);
  bins.insert(bins.end(), magnitude.begin() + static_cast<long>(crop.first),
             magnitude.begin() + static_cast<long>(crop.last) + 1);
  sink.report(static_cast<double>(step + 1) / static_cast<double>(plan.n_steps), "sweep"); // the sweep's progress (§3)
  return {};
}

// One acquire of a window wider than one capture (§3b step 8): the window in equal sub-windows, each on its own LO,
// stitched into one trace frame. The iq stream delivers nothing while the LO jumps between steps. A write or a stop drops
// the partial sweep — no frame is delivered — and the next acquire starts the sweep again.
Result<void> SoapyDevice::acquire_stepped(Sink &sink) {
  for (;;) {
    StopReason const stop = sink.stop_requested();
    if (stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink); // the sensor poll of §3a, at most once per second of host clock
    if (settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      provenance_valid = false; // the frame of the new run carries the new values (§3)
      stale_before_ns = 0;
    }
    SweepPlan const plan = sweep_plan();
    std::vector<float> bins;
    bool dropped = false;
    step_clipped = false; // the new sweep's own clipping (§3)
    for (std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
      auto const stepped = sweep_step(step, plan, sink, bins, dropped);
      if (!stepped.has_value()) {
        return std::unexpected(stepped.error());
      }
      if (dropped) {
        break; // the partial sweep is dropped; the top of the loop sees the stop and returns (§3)
      }
    }
    if (dropped) {
      continue;
    }
    sink.frame(make_stepped_trace_frame(plan.start, plan.stop, std::move(bins)));
  }
}

Frame SoapyDevice::make_stepped_trace_frame(double start, double stop, std::vector<float> bins) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  // The detector combines the stitched bins into the frame's points, and the trace mode acts on the whole frame (§3).
  std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), bins.size());
  std::vector<float> detected = detect_points(bins, detector, point_count);
  apply_trace_mode(detected);
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(detected.size())}, .unit = "Hz"};
  frame.gap = false;
  frame.overload = step_clipped; // any step's block reached full scale (§3)
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBFS", .data = std::move(detected)});
  return frame;
}

// One block's delivery of the iq run (§3): the cs16 conversion, the driver clock's jump check, the stale drop, the iq
// frame and, at the trace rate, the trace frame. The caller has seen the stop and checked the read's result.
void SoapyDevice::deliver_block(Sink &sink, StreamRead const &read) {
  auto const count = static_cast<std::size_t>(read.result);
  if (count == 0) {
    return;
  }
  if (cs16) {
    // The module's CS16 path memcpy's raw int16 I/Q pairs; convert to the full-scale complex floats the Device model
    // delivers (§6d), so the frames and the FFT see the same buffer as on a CF32 stream.
    for (std::size_t const sample : iota(std::size_t{0}, count)) {
      read_buffer[sample] = std::complex<float>(static_cast<float>(cs16_buffer[2 * sample]) / cs16_full_scale,
                                                static_cast<float>(cs16_buffer[(2 * sample) + 1]) / cs16_full_scale);
    }
  }
  block_clipped = block_clips({read_buffer.data(), count}); // the clipping check of §3 runs on the converted buffer
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  long long const half_sample_ns = sample_rate > 0 ? static_cast<long long>(0.5e9 / sample_rate) : 0;
  bool const stale = stale_before_ns != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns;
  // The driver's own clock: a jump of more than half a sample means samples were dropped, and readStream never says so
  // (§3); the frame's time moves by the real jump.
  if (have_stream_time && read.time_ns > 0 && expected_time_ns > 0 && read.time_ns - expected_time_ns > half_sample_ns) {
    gap_pending = true;
    iq_time_s += static_cast<double>(read.time_ns - expected_time_ns) / 1e9;
  }
  if (read.time_ns > 0) {
    expected_time_ns = read.time_ns + static_cast<long long>(block_s * 1e9);
    have_stream_time = true;
  }
  if (stale) {
    return; // this block still carries the settings before the write (§3)
  }
  stale_before_ns = 0;
  bool const gap = gap_pending;
  gap_pending = false;
  if (span_hz == 0) {
    // The zero-span run: the block feeds the sweep's envelope at the center frequency instead of an iq or a trace frame
    // (§3); a partial block cannot be transformed, so it only moves the stream time on.
    zero_span_clipped = zero_span_clipped || block_clipped; // the sweep's frame carries overload when any block clipped
    if (std::cmp_equal(count, fft_size)) {
      accumulate_zero_span(sink, count, gap);
    }
    iq_time_s += block_s;
    return;
  }
  sink.frame(make_iq_frame(count, gap));
  // One trace frame per 1/30 s of stream time at most; the iq frames stay complete (§3).
  if (std::cmp_equal(count, static_cast<std::size_t>(fft_size)) && iq_time_s - last_trace_s >= trace_min_interval_s) {
    last_trace_s = iq_time_s;
    sink.frame(make_trace_frame(count, gap));
  }
  iq_time_s += block_s;
}

Result<void> SoapyDevice::acquire(Sink &sink) {
  if (stream == nullptr || !stream_active) {
    // The rate and the bandwidth the window derives go with the stream's moment (§2c): SoapyLMS7 needs the rate
    // configured before activateStream, and the open wrote neither.
    if (auto const ok = apply_stream_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (stream == nullptr) {
    if (auto const opened = setup_and_activate(true); !opened.has_value()) {
      return std::unexpected(opened.error());
    }
  } else if (!stream_active) {
    if (auto const activated = sdr->activate_stream(stream); !activated.has_value()) {
      return std::unexpected(activated.error());
    }
    stream_active = true;
  }
  if (stepped) {
    return acquire_stepped(sink); // the window is wider than one capture: swept in LO steps into one frame (§3b step 8)
  }
  for (;;) {
    StopReason const stop = sink.stop_requested();
    if (stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink); // the sensor poll of §3a, at most once per second of host clock
    if (settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      iq_time_s = 0; // the iq stream restarts and x starts again at 0 (§6.3)
      gap_pending = false;
      last_trace_s = -trace_min_interval_s;
      have_stream_time = false; // the restarted run has a clock of its own
      provenance_valid = false;
      zero_span_levels.clear(); // the zero-span sweep restarts with the run (§3)
      zero_span_gap = false;
      zero_span_clipped = false;
    }
    void *const read_target = cs16 ? static_cast<void *>(cs16_buffer.data()) : static_cast<void *>(read_buffer.data());
    StreamRead const read = sdr->read_stream(stream, read_target, read_block, read_timeout_us);
    if (read.result == soapysdr_overflow) {
      // Samples were lost before the next block: mark it gap and skip one block of iq time (§3); the stream clock is
      // re-baselined, so the jump check does not count the same loss a second time.
      gap_pending = true;
      have_stream_time = false;
      iq_time_s += sample_rate > 0 ? static_cast<double>(read_block) / sample_rate : 0;
      continue;
    }
    if (read.result == soapysdr_timeout) {
      continue; // no data yet; retry within the stop slices
    }
    if (read.result < 0) {
      // map the SoapySDR error code (§3): stream/corruption are I/O, not-supported is unsupported, the rest device errors
      return std::unexpected{Error{.code = error_code_of(read.result),
                                   .message = "soapy: readStream failed with code " + std::to_string(read.result),
                                   .id = ""}};
    }
    deliver_block(sink, read);
  }
}

} // namespace rfbench::plugins::soapy