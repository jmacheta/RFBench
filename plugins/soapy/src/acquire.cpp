// The acquire loop and the frames of the soapy plugin: the RX stream's setup and teardown, the iq and trace frames, the
// detector and the trace modes, and the stepped sweep that stitches a wide window from captures.

#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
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

// The read timeout of one read_stream call, in microseconds: short enough that a close is seen within ~50 ms.
constexpr long read_timeout_us = 50000;

// The clipping threshold: a sample at 0.99 of full scale in the converted float buffer clips the ADC. CF32 is
// normalised to 1.0 and the CS16 path divides by the module's full scale 2048, so the one threshold covers both wire
// formats.
constexpr float clip_threshold = 0.99F;

/**
 * Returns whether a block's samples reach the ADC's full scale.
 *
 * @param samples the block's complex samples in the converted float buffer, at full scale 1.0
 *
 * @return true when any sample's real or imaginary part stands at or above the clip threshold
 */
bool block_clips(std::span<std::complex<float> const> samples) {
  return std::ranges::any_of(
      samples, [](auto const &sample) { return std::abs(sample.real()) >= clip_threshold || std::abs(sample.imag()) >= clip_threshold; });
}

// The device error a readStream result code maps to: stream and corruption are I/O, not-supported is unsupported, the
// rest device errors.
Code error_code_of(long result) {
  if(result == soapysdr_stream_error || result == soapysdr_corruption) {
    return Code::io_error;
  }
  if(result == soapysdr_not_supported) {
    return Code::unsupported;
  }
  return Code::device_error;
}

/**
 * Combines the frame's bins into `points` points by the detector. The bins are split into `points` groups as evenly as
 * possible by index; peak takes the group's maximum, neg_peak its minimum, rms the power mean of its bins, and sample
 * the group's middle bin — the bin nearest the point's centre.
 *
 * @param bins the cropped (or stitched) frame's bins, in frequency order
 * @param detector the detector's choice id: peak, neg_peak, sample or rms
 * @param points the output point count, at most bins.size() — a larger request is one bin per point
 *
 * @return points values in the frame's unit (dBFS)
 */
std::vector<float> detect_points(std::span<float const> bins, std::string const &detector, std::size_t points) {
  std::size_t const bin_count = bins.size();
  if(points == 0 || points >= bin_count) {
    return {bins.begin(), bins.end()}; // one bin per point
  }
  std::vector<float> out;
  out.reserve(points);
  for(std::size_t const index : iota(std::size_t{0}, points)) {
    std::size_t const first = index * bin_count / points;
    std::size_t const last = (index + 1) * bin_count / points; // exclusive; the groups tile [0, bin_count) and none is empty
    auto const group = bins.subspan(first, last - first);
    if(detector == "neg_peak") {
      out.push_back(*std::ranges::min_element(group));
    } else if(detector == "sample") {
      out.push_back(group[(last - first) / 2]);
    } else if(detector == "rms") {
      double power = 0;
      for(float const bin : group) {
        power += std::pow(10.0, static_cast<double>(bin) / 10.0);
      }
      out.push_back(static_cast<float>(10.0 * std::log10(power / static_cast<double>(group.size()))));
    } else { // peak — the default
      out.push_back(*std::ranges::max_element(group));
    }
  }
  return out;
}

Error stalled_receiver() { return Error{.code = Code::timeout, .message = "soapy: the RX stream delivers no samples", .id = ""}; }

// The mean power in dB of every group of neighbouring bins: narrow enough that a gap in a tracking sweep's signal shows,
// wide enough that noise stays well within lost_step_db from one capture to the next.
void append_group_levels(std::span<float const> magnitude, std::vector<float> &levels) {
  std::size_t const width = std::min(lost_group_bins, magnitude.size());
  for(std::size_t first = 0; first < magnitude.size(); first += width) {
    float power = 0;
    // the last group reaches back so it is as wide as the others
    for(float const level : magnitude.subspan(std::min(first, magnitude.size() - width), width)) {
      power += std::pow(10.0F, level / 10);
    }
    levels.push_back(10 * std::log10(power / static_cast<float>(width)));
  }
}

} // namespace

// Re-sizes the read and FFT buffers and recomputes the window table and its coherent gain: only when the FFT size or
// the window changes, never per block.
void SoapyDevice::prepare_trace() {
  read_buffer.assign(read_block, std::complex<float>{});
  read_buffer2.assign(mimo ? read_block : 0, std::complex<float>{}); // the second channel's block, when the stream runs on both
  if(cs16) {
    cs16_buffer.assign(2 * read_block, 0); // the module's CS16 read fills interleaved I/Q int16 pairs
    cs16_buffer2.assign(mimo ? 2 * read_block : 0, 0);
  }
  fft_buffer.assign(static_cast<std::size_t>(fft_size), std::complex<float>{});
  window_coefficients = window_table(effective_window(), static_cast<std::size_t>(fft_size));
  double coefficient_sum = 0;
  for(double const coefficient : window_coefficients) {
    coefficient_sum += coefficient;
  }
  window_gain = coefficient_sum;
}

// Clears the held and averaged state of every channel.
void SoapyDevice::clear_trace_hold() {
  for(std::vector<double> &held : max_hold) {
    held.clear();
  }
  for(std::vector<double> &held : min_hold) {
    held.clear();
  }
  for(std::deque<std::vector<double>> &ring : power_ring) {
    ring.clear();
  }
}

// Runs the trace mode over one channel's detected points: max/min hold keep the running per-point extreme, the average
// mode delivers the mean of the power of the last average_count frames. Hold and average restart with the settings
// sequence; the state is per channel, so the channels' frames do not mix.
void SoapyDevice::apply_trace_mode(std::vector<float> &values, std::size_t slot) {
  if(held_sequence != settings_sequence) {
    held_sequence = settings_sequence;
    clear_trace_hold();
  }
  if(values.empty()) {
    return;
  }
  if(trace_mode == "max_hold" || trace_mode == "min_hold") {
    std::vector<double> &held = trace_mode == "max_hold" ? max_hold[slot] : min_hold[slot];
    if(held.size() != values.size()) {
      held.assign(values.begin(), values.end()); // a point-count change restarts the hold
    } else {
      for(std::size_t const index : iota(std::size_t{0}, values.size())) {
        held[index] = trace_mode == "max_hold" ? std::max(held[index], static_cast<double>(values[index]))
                                               : std::min(held[index], static_cast<double>(values[index]));
      }
    }
    for(std::size_t const index : iota(std::size_t{0}, values.size())) {
      values[index] = static_cast<float>(held[index]);
    }
  } else if(trace_mode == "average") {
    average_frame(values, slot);
  }
  // clear_write: the frame passes through.
}

// The average mode's frame of one channel: the power of every point, the mean over the last average_count frames'
// power, back to dBFS; a point-count change restarts the ring.
void SoapyDevice::average_frame(std::vector<float> &values, std::size_t slot) {
  std::deque<std::vector<double>> &ring = power_ring[slot];
  if(!ring.empty() && ring.front().size() != values.size()) {
    ring.clear();
  }
  std::vector<double> power(values.size());
  for(std::size_t const index : iota(std::size_t{0}, values.size())) {
    power[index] = std::pow(10.0, static_cast<double>(values[index]) / 10.0);
  }
  ring.push_back(std::move(power));
  if(ring.size() > static_cast<std::size_t>(average_count)) {
    ring.pop_front();
  }
  std::vector<double> mean(values.size(), 0.0);
  for(std::vector<double> const &frame_power : ring) {
    for(std::size_t const index : iota(std::size_t{0}, values.size())) {
      mean[index] += frame_power[index];
    }
  }
  auto const frame_count = static_cast<double>(ring.size());
  for(std::size_t const index : iota(std::size_t{0}, values.size())) {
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
  frame.overload = block_clipped; // the block reached full scale
  frame.provenance = provenance_now();
  std::vector<std::complex<float>> samples(read_buffer.begin(), read_buffer.begin() + static_cast<long>(count));
  frame.channels.push_back(Channel{.id = "rx[1]", .unit = "", .data = std::move(samples)});
  if(mimo) {
    std::vector<std::complex<float>> second(read_buffer2.begin(), read_buffer2.begin() + static_cast<long>(count));
    frame.channels.push_back(Channel{.id = "rx[2]", .unit = "", .data = std::move(second)});
  }
  return frame;
}

std::vector<float> SoapyDevice::trace_magnitude(std::size_t count, std::span<std::complex<float> const> samples) {
  // The FFT of the block: window, radix-2, fft-shift, magnitude in dBFS. No allocation but the result's own.
  std::copy_n(samples.begin(), static_cast<long>(count), fft_buffer.begin());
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
  // The FFT is cropped to the sweep window: the frame's x axis is exactly start…stop, the window itself; a window that
  // holds no bin centre — one narrower than a bin — delivers the single bin centre nearest start. The crop is the one
  // of the shared LO, so every channel's frame carries the same axis.
  double const start = center_hz - (span_hz / 2);
  double const stop = center_hz + (span_hz / 2);
  std::size_t first = 0;
  std::size_t last = 0;
  if(sample_rate > 0 && fft_size > 0) {
    CropIndices const crop = crop_indices(frequency, start, stop);
    first = crop.first;
    last = crop.last;
  }
  // The detector combines the cropped bins into the frame's points, and the trace mode acts on the whole frame of each
  // channel; the hold and the average state are per channel.
  auto points_of = [&](std::span<std::complex<float> const> samples) {
    std::vector<float> magnitude = trace_magnitude(count, samples);
    std::size_t const crop_last = sample_rate > 0 && fft_size > 0 ? last : magnitude.size() - 1;
    std::vector<float> cropped(magnitude.begin() + static_cast<long>(first), magnitude.begin() + static_cast<long>(crop_last) + 1);
    std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), cropped.size());
    return detect_points(cropped, detector, point_count);
  };
  std::vector<float> detected = points_of(read_buffer);
  apply_trace_mode(detected, 0);
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(detected.size())}, .unit = "Hz"};
  frame.gap = gap;
  frame.overload = block_clipped; // the block reached full scale
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBFS", .data = std::move(detected)});
  if(mimo) {
    std::vector<float> second = points_of(read_buffer2);
    apply_trace_mode(second, 1);
    frame.channels.push_back(Channel{.id = "trace[2]", .unit = "dBFS", .data = std::move(second)});
  }
  return frame;
}

std::size_t SoapyDevice::zero_span_blocks() const {
  if(sample_rate <= 0 || fft_size <= 0) {
    return 1;
  }
  double const blocks = sweep_time_s * sample_rate / static_cast<double>(fft_size);
  return std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(blocks)));
}

// One fresh block's delivery of the zero-span run: the level of the block's bin at the center frequency feeds each
// channel's envelope, and at the sweep's end the frame goes out: every envelope decimated to the points by the
// detector, the trace mode over each, `x` in s from 0 to the sweep time.
void SoapyDevice::accumulate_zero_span(Sink &sink, std::size_t count, bool gap) {
  CropIndices const crop = crop_indices(frequency, center_hz, center_hz);
  std::vector<float> magnitude = trace_magnitude(count, read_buffer);
  zero_span_levels[0].push_back(magnitude[crop.first]);
  if(mimo) {
    std::vector<float> second = trace_magnitude(count, read_buffer2);
    zero_span_levels[1].push_back(second[crop.first]);
  }
  zero_span_gap = zero_span_gap || gap;
  if(zero_span_levels[0].size() < zero_span_blocks()) {
    return; // the sweep is not over yet
  }
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(sweep_time_s));
  std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), zero_span_levels[0].size());
  std::size_t const channel_count = mimo ? 2 : 1;
  std::size_t frame_points = 0;
  for(std::size_t const slot : iota(std::size_t{0}, channel_count)) {
    std::vector<float> detected = detect_points(zero_span_levels[slot], detector, point_count);
    apply_trace_mode(detected, slot);
    frame_points = detected.size();
    frame.channels.push_back(Channel{.id = "trace[" + std::to_string(slot + 1) + "]", .unit = "dBFS", .data = std::move(detected)});
  }
  frame.x = Axis{.points = Grid{.start = 0, .stop = sweep_time_s, .count = static_cast<std::uint32_t>(frame_points)}, .unit = "s"};
  frame.gap = zero_span_gap;
  frame.overload = zero_span_clipped; // any block of the sweep reached full scale
  frame.provenance = provenance_now();
  sink.frame(std::move(frame));
  for(std::vector<float> &levels : zero_span_levels) {
    levels.clear();
  }
  zero_span_gap = false;
  zero_span_clipped = false;
}

// One stepped sweep's block read: the stop is seen between the reads, and the stale samples — the blocks that still
// carry the previous LO — are dropped. A driver may return a block in pieces, so the reads go on until the FFT's block is
// whole. The sample count on success; `dropped` says a stop ended the read; the error carries readStream's failure.
Result<std::size_t> SoapyDevice::read_step_block(Sink &sink, bool &dropped) {
  std::size_t filled = 0;
  auto progressed = std::chrono::steady_clock::now();
  while(filled < read_block) {
    StopReason const read_stop = sink.stop_requested();
    if(read_stop != StopReason::none) {
      dropped = true;
      return 0;
    }
    std::array const buffs = read_buffers(filled);
    StreamRead const read = sdr->read_stream(stream, buffs.data(), read_block - filled, read_timeout_us);
    if(read.result == soapysdr_overflow) {
      filled = 0; // samples were lost: the block starts again
    }
    if(read.result == 0 || read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
      if(std::chrono::steady_clock::now() - progressed >= stall_limit) {
        stream_died = true;
        return std::unexpected{stalled_receiver()};
      }
      continue; // no data yet: retry within the stop slices
    }
    if(read.result < 0) {
      stream_died = true;
      // Map the SoapySDR error code: stream/corruption are I/O, not-supported is unsupported, the rest device errors
      return std::unexpected{
          Error{.code = error_code_of(read.result), .message = "soapy: readStream failed with code " + std::to_string(read.result), .id = ""}};
    }
    progressed = std::chrono::steady_clock::now();
    stream_died = false;
    dead_runs = 0;
    bool const stale = stale_before_ns != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns;
    if(stale) {
      filled = 0; // this block still carries the settings before the write
      continue;
    }
    if(stale_samples > 0) {
      stale_samples -= std::min(stale_samples, static_cast<std::size_t>(read.result));
      filled = 0;
      continue;
    }
    filled += static_cast<std::size_t>(read.result);
  }
  stale_before_ns = 0;
  if(cs16) {
    convert_cs16(filled);
  }
  watch_for_constant(sink, filled);
  block_clipped = block_clips({read_buffer.data(), filled}); // the clipping check runs on the converted buffer
  if(mimo) {
    block_clipped = block_clipped || block_clips({read_buffer2.data(), filled});
  }
  return filled;
}

// The stop's end of a run: close ends it with the cancellation, idle stops the hardware stream (the next acquire
// re-activates it), pause keeps the stream running without aborting it.
Result<void> SoapyDevice::finish_run(StopReason stop) {
  // A tracking output belongs to the sweep: it goes off when the sweep stops.
  if(stop == StopReason::idle && tracking() && generator->reads_on()) {
    (void)generator->off(); // NOLINT(bugprone-unused-return-value): the fault says why the off failed
  }
  if(stop == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: acquire was ended by close", .id = ""}};
  }
  if(stop == StopReason::idle && stream_active) {
    if(auto const deactivated = sdr->deactivate_stream(stream); !deactivated.has_value()) {
      return std::unexpected(deactivated.error());
    }
    stream_active = false;
  }
  return {};
}

// The geometry one stepped sweep runs with: the LO sits at least the near-LO strip below its sub-window when that strip
// fits the step rate, keeping the biased near-LO region out of the frame; a step rate too low for the strip keeps the
// ordinary guard. The step count is the window in sub-window widths. While tracking, each side's tones cover the bins of
// all its steps, so the waveform stays the same from step to step.
SweepPlan SoapyDevice::sweep_plan() const {
  double const enbw = enbw_of(effective_window());
  double const guard = lo_guard_hz + (lo_guard_bins * rbw_target_hz / enbw);
  double const lo_dist = sample_rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  double const sub_width = sample_rate > 0 ? ((sample_rate * usable_band_fraction / 2) - lo_dist) : 0;
  std::size_t const n_steps = sub_width > 0 && span_hz > 0 ? static_cast<std::size_t>(std::ceil(span_hz / sub_width)) : 1;
  SweepPlan plan{.start = center_hz - (span_hz / 2), .stop = center_hz + (span_hz / 2), .span = span_hz, .n_steps = n_steps, .lo_dist = lo_dist};
  if(tracking()) {
    for(std::size_t const step : iota(std::size_t{0}, n_steps)) {
      SweepStep const here = step_of(plan, step);
      Comb &comb = here.lo < here.start ? plan.below : plan.above;
      CropIndices const crop = crop_indices(here.lo, here.start, here.stop);
      bool const first = comb.size == 0;
      comb = Comb{.first = first ? crop.first : std::min(comb.first, crop.first),
                  .last = first ? crop.last : std::max(comb.last, crop.last),
                  .size = static_cast<std::size_t>(fft_size)};
    }
  }
  return plan;
}

// The LO sits outside the sub-window, below it when that is inside the range, else above it.
SweepStep SoapyDevice::step_of(SweepPlan const &plan, std::size_t step) const {
  double const start = plan.start + (plan.span * static_cast<double>(step) / static_cast<double>(plan.n_steps));
  double const stop = plan.start + (plan.span * static_cast<double>(step + 1) / static_cast<double>(plan.n_steps));
  auto const freq_bounds = bounds_of(frequency_range);
  double const lo_hz = freq_bounds.has_value() && start - plan.lo_dist >= freq_bounds->min ? start - plan.lo_dist : stop + plan.lo_dist;
  return SweepStep{.start = start, .stop = stop, .lo = lo_hz};
}

std::size_t SoapyDevice::wanted_buffer() const {
  if(driver_key != "PlutoSDR" || !stepped || sample_rate <= 0) {
    return 0;
  }
  // About 2 ms of samples: a transfer each costs less than that.
  constexpr double buffers_per_second = 500;
  constexpr std::size_t shortest = 4096;
  return std::bit_ceil(std::max(shortest, static_cast<std::size_t>(sample_rate / buffers_per_second)));
}

// One step of the sweep: the LO placed outside the sub-window, below it when that is inside the range, else above it —
// shared by every channel of the stream; then the step's block read and each channel's FFT, cropped to the sub-window
// and appended to the frame's bins — a sub-window that holds no bin centre delivers the single bin centre nearest its
// start.
Result<void> SoapyDevice::sweep_step(std::size_t step, SweepPlan const &plan, Sink &sink, std::vector<std::vector<float>> &bins, bool &dropped) {
  StopReason const step_stop = sink.stop_requested(); // the stop is seen between the steps
  if(step_stop != StopReason::none) {
    dropped = true;
    return {};
  }
  auto const [sub_start, sub_stop, lo_hz] = step_of(plan, step);
  for(std::size_t const channel_index : stream_channels()) {
    if(auto const set = tune_receiver(channel_index, lo_hz); !set.has_value()) {
      return std::unexpected(set.error());
    }
  }
  if(tracking()) {
    generator->track(lo_hz, lo_hz < sub_start ? plan.below : plan.above);
  }
  // The step's one block, dropping the stale samples and seeing the stop within the read; its bins cropped to the
  // sub-window. A tracking step with a part far below the same part in the sweep before has lost some of the signal the
  // transmitter sends (a gap in it): the step is captured once more and the second capture stands, whatever it reads.
  CropIndices const crop = crop_indices(lo_hz, sub_start, sub_stop);
  std::array<std::vector<float>, 2> magnitude;
  std::vector<float> levels;
  for(bool again = false;; again = true) {
    mark_stale(); // the previous LO and the retune; on the second capture, the blocks queued while the signal was lost
    stale_samples = stale_before_ns == 0 ? plutosdr_stale_buffers * stream_buffer : 0;
    bool dropped_read = false;
    auto const block = read_step_block(sink, dropped_read);
    if(dropped_read) {
      dropped = true;
      return {};
    }
    if(!block.has_value()) {
      return std::unexpected(block.error());
    }
    levels.clear();
    for(std::size_t const slot : iota(std::size_t{0}, bins.size())) {
      std::vector<float> const whole = trace_magnitude(block.value(), slot == 0 ? read_buffer : read_buffer2);
      magnitude.at(slot).assign(whole.begin() + static_cast<long>(crop.first), whole.begin() + static_cast<long>(crop.last) + 1);
      append_group_levels(magnitude.at(slot), levels);
    }
    bool const lost = tracking() && generator->reads_on() && step < tracked_levels.size() &&
                      !std::ranges::equal(levels, tracked_levels[step], [](float now, float before) { return now >= before - lost_step_db; });
    if(again || !lost) {
      break;
    }
  }
  if(tracking()) {
    tracked_levels.resize(std::max(tracked_levels.size(), step + 1));
    tracked_levels[step] = std::move(levels);
  }
  step_clipped = step_clipped || block_clipped; // the sweep's frame carries overload when any step's block clipped
  for(std::size_t const slot : iota(std::size_t{0}, bins.size())) {
    bins[slot].insert(bins[slot].end(), magnitude.at(slot).begin(), magnitude.at(slot).end());
  }
  sink.report(static_cast<double>(step + 1) / static_cast<double>(plan.n_steps), "sweep"); // the sweep's progress
  return {};
}

// One acquire of a window wider than one capture: the window in equal sub-windows, each on its own LO, stitched into
// one trace frame. The iq stream delivers nothing while the LO jumps between steps. A write or a stop drops the partial
// sweep — no frame is delivered — and the next acquire starts the sweep again.
Result<void> SoapyDevice::acquire_stepped(Sink &sink) {
  for(;;) {
    StopReason const stop = sink.stop_requested();
    if(stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink); // the sensor poll, at most once per second of host clock
    if(settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      provenance_valid = false; // the frame of the new run carries the new values
      stale_before_ns = 0;
      tracked_levels.clear(); // the sweep before was taken with other settings
    }
    SweepPlan const plan = sweep_plan();
    std::vector<std::vector<float>> bins(stream_channels().size()); // one stitched bin vector per channel
    bool dropped = false;
    step_clipped = false; // the new sweep's own clipping
    for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
      auto const stepped = sweep_step(step, plan, sink, bins, dropped);
      if(!stepped.has_value()) {
        return std::unexpected(stepped.error());
      }
      if(dropped) {
        break; // the partial sweep is dropped; the top of the loop sees the stop and returns
      }
    }
    if(dropped) {
      continue;
    }
    sink.frame(make_stepped_trace_frame(plan.start, plan.stop, std::move(bins)));
  }
}

Frame SoapyDevice::make_stepped_trace_frame(double start, double stop, std::vector<std::vector<float>> bins) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  // The detector combines each channel's stitched bins into the frame's points, and the trace mode acts on the whole
  // frame of each channel; the hold and the average state are per channel.
  std::size_t frame_points = 0;
  for(auto const &[slot, slot_bins] : enumerate(bins)) {
    auto const index = static_cast<std::size_t>(slot); // the enumerate index is signed; the slots are unsigned
    std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), slot_bins.size());
    std::vector<float> detected = detect_points(slot_bins, detector, point_count);
    apply_trace_mode(detected, index);
    frame_points = detected.size();
    frame.channels.push_back(Channel{.id = "trace[" + std::to_string(index + 1) + "]", .unit = "dBFS", .data = std::move(detected)});
  }
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(frame_points)}, .unit = "Hz"};
  frame.gap = false;
  frame.overload = step_clipped; // any step's block reached full scale
  frame.provenance = provenance_now();
  return frame;
}

void SoapyDevice::count_by_host_clock(double block_s) {
  constexpr double loss_s = 0.25;    // above what the driver's and the link's buffers hold back (4 buffers of 1/60 s)
  constexpr double account_s = 60.0; // a fresh origin after this: the two clocks drift apart
  auto const now = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
  double const elapsed = host_origin.has_value() ? std::chrono::duration<double>(now - *host_origin).count() : account_s;
  if(elapsed >= account_s) {
    host_origin = now;
    host_stream_s = 0;
    host_least_lag_s = 0;
    return;
  }
  host_stream_s += block_s;
  double const lag = elapsed - host_stream_s;
  host_least_lag_s = std::min(host_least_lag_s, lag);
  if(lag - host_least_lag_s > loss_s) {
    gap_pending = true;
    iq_time_s += lag - host_least_lag_s;
    host_origin.reset();
  }
}

// A real converter's noise never repeats one value for this long: the receiver stands still, and nothing else says so.
void SoapyDevice::watch_for_constant(Sink &sink, std::size_t count) {
  constexpr std::size_t limit = std::size_t{1} << 16U; // 33 ms at 2 MS/s
  if(driver_key != "PlutoSDR" || count == 0) {
    return;
  }
  std::span const block{read_buffer.data(), count};
  if(std::ranges::all_of(block, [this](auto const &sample) { return sample == repeated; })) {
    repeated_samples += count;
  } else {
    repeated = block.back();
    repeated_samples = std::ranges::all_of(block, [this](auto const &sample) { return sample == repeated; }) ? count : 0;
  }
  std::string const fault = repeated_samples < limit ? "" : "the receiver delivers constant data; opening the unit over ip: restores its radio state";
  if(fault == receiver_fault) {
    return;
  }
  receiver_fault = fault;
  if(!fault.empty() && host != nullptr) {
    host->log(Level::warning, "soapy: " + fault);
  }
  sink.changed({{Id{"status.receiver_fault"}, Value{fault}}}, settings_sequence);
}

// One block's delivery of the iq run: the cs16 conversion, the driver clock's jump check, the stale drop, the iq frame
// and, at the trace rate, the trace frame. The caller has seen the stop and checked the read's result.
void SoapyDevice::deliver_block(Sink &sink, StreamRead const &read) {
  auto const count = static_cast<std::size_t>(read.result);
  if(count == 0) {
    return;
  }
  if(cs16) {
    convert_cs16(count);
  }
  watch_for_constant(sink, count);
  block_clipped = block_clips({read_buffer.data(), count}); // the clipping check runs on the converted buffer
  if(mimo) {
    block_clipped = block_clipped || block_clips({read_buffer2.data(), count});
  }
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  long long const half_sample_ns = sample_rate > 0 ? static_cast<long long>(0.5e9 / sample_rate) : 0;
  bool const stale = stale_before_ns != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns;
  // The driver's own clock: a jump of more than half a sample means samples were dropped, and readStream never says so;
  // the frame's time moves by the real jump.
  if(have_stream_time && read.time_ns > 0 && expected_time_ns > 0 && read.time_ns - expected_time_ns > half_sample_ns) {
    gap_pending = true;
    iq_time_s += static_cast<double>(read.time_ns - expected_time_ns) / 1e9;
  }
  if(read.time_ns > 0) {
    expected_time_ns = read.time_ns + static_cast<long long>(block_s * 1e9);
    have_stream_time = true;
  } else {
    count_by_host_clock(block_s);
  }
  if(stale) {
    return; // this block still carries the settings before the write
  }
  stale_before_ns = 0;
  bool const gap = gap_pending;
  gap_pending = false;
  if(span_hz == 0) {
    // The zero-span run: the block feeds the sweep's envelope at the center frequency instead of an iq or a trace
    // frame; a partial block cannot be transformed, so it only moves the stream time on.
    zero_span_clipped = zero_span_clipped || block_clipped; // the sweep's frame carries overload when any block clipped
    if(std::cmp_equal(count, fft_size)) {
      accumulate_zero_span(sink, count, gap);
    }
    iq_time_s += block_s;
    return;
  }
  sink.frame(make_iq_frame(count, gap));
  // One trace frame per 1/30 s of stream time at most; the iq frames stay complete.
  if(std::cmp_equal(count, static_cast<std::size_t>(fft_size)) && iq_time_s - last_trace_s >= trace_min_interval_s) {
    last_trace_s = iq_time_s;
    sink.frame(make_trace_frame(count, gap));
  }
  iq_time_s += block_s;
}

Result<void> SoapyDevice::acquire(Sink &sink) {
  auto run = acquire_run(sink);
  if(!run.has_value() && run.error().code != Code::cancelled && generator != nullptr) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): a failed or lost receiver switches the output off too; the receiver's error is reported
    (void)generator->off();
  }
  // A driver reports an unplugged radio as a stream without samples, and its handle stays dead when the radio is back:
  // a stream that dies and does not come back with the next run is a lost device.
  constexpr int lost_after = 2;
  if(!run.has_value() && run.error().code != Code::cancelled && stream_died && ++dead_runs >= lost_after) {
    return std::unexpected(Error{.code = Code::disconnected, .message = run.error().message + ": unplugged or hung", .id = ""});
  }
  return run;
}

// The stream as the acquisition needs it: set up and active.
Result<void> SoapyDevice::start_stream() {
  if(stream == nullptr || !stream_active) {
    // The rate and the bandwidth the window derives go with the stream's moment: SoapyLMS7 needs the rate configured
    // before activateStream, and the open wrote neither.
    if(auto const ok = apply_stream_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if(stream != nullptr && stream_buffer != wanted_buffer()) {
    if(auto const torn = teardown_stream(); !torn.has_value()) {
      return std::unexpected(torn.error());
    }
  }
  if(stream == nullptr) {
    if(auto const opened = setup_and_activate(true); !opened.has_value()) {
      return std::unexpected(opened.error());
    }
  } else if(!stream_active) {
    if(auto const activated = sdr->activate_stream(stream); !activated.has_value()) {
      return std::unexpected(activated.error());
    }
    stream_active = true;
    host_origin.reset();
  }
  return {};
}

Result<void> SoapyDevice::acquire_run(Sink &sink) {
  if(auto const started = start_stream(); !started.has_value()) {
    return std::unexpected(started.error());
  }
  if(stepped) {
    return acquire_stepped(sink); // the window is wider than one capture: swept in LO steps into one frame
  }
  auto progressed = std::chrono::steady_clock::now();
  for(;;) {
    StopReason const stop = sink.stop_requested();
    if(stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink); // the sensor poll, at most once per second of host clock
    if(settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      iq_time_s = 0; // the iq stream restarts and x starts again at 0
      gap_pending = false;
      last_trace_s = -trace_min_interval_s;
      have_stream_time = false; // the restarted run has a clock of its own
      host_origin.reset();
      provenance_valid = false;
      for(std::vector<float> &levels : zero_span_levels) {
        levels.clear(); // the zero-span sweep restarts with the run
      }
      zero_span_gap = false;
      zero_span_clipped = false;
    }
    std::array const buffs = read_buffers();
    StreamRead const read = sdr->read_stream(stream, buffs.data(), read_block, read_timeout_us);
    if(read.result == soapysdr_overflow) {
      // Samples were lost before the next block: mark it gap and skip one block of iq time; the stream clock is
      // re-baselined, so the jump check does not count the same loss a second time.
      gap_pending = true;
      have_stream_time = false;
      iq_time_s += sample_rate > 0 ? static_cast<double>(read_block) / sample_rate : 0;
    }
    if(read.result == 0 || read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
      if(std::chrono::steady_clock::now() - progressed >= stall_limit) {
        stream_died = true;
        return std::unexpected{stalled_receiver()};
      }
      continue; // no data yet; retry within the stop slices
    }
    if(read.result < 0) {
      stream_died = true;
      // Map the SoapySDR error code: stream/corruption are I/O, not-supported is unsupported, the rest device errors
      return std::unexpected{
          Error{.code = error_code_of(read.result), .message = "soapy: readStream failed with code " + std::to_string(read.result), .id = ""}};
    }
    deliver_block(sink, read);
    progressed = std::chrono::steady_clock::now(); // after the delivery: a slow sink is no stall of the stream
    stream_died = false;
    dead_runs = 0;
  }
}

} // namespace rfbench::plugins::soapy
