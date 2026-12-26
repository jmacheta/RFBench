#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <limits>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "fft.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// readStream codes (SoapySDR/Errors.h)
constexpr long soapysdr_timeout = -1;
constexpr long soapysdr_stream_error = -2;
constexpr long soapysdr_corruption = -3;
constexpr long soapysdr_overflow = -4;
constexpr long soapysdr_not_supported = -5;

// Short enough that a close is seen within ~50 ms.
constexpr long read_timeout_us = 50000;

// The CF32 path is normalised to 1.0 and the CS16 path divides by the module's full scale, so one threshold covers both.
constexpr float clip_threshold = 0.99F;

bool block_clips(std::span<std::complex<float> const> samples) {
  return std::ranges::any_of(
      samples, [](auto const &sample) { return std::abs(sample.real()) >= clip_threshold || std::abs(sample.imag()) >= clip_threshold; });
}

Code error_code_of(long result) {
  if(result == soapysdr_stream_error || result == soapysdr_corruption) {
    return Code::io_error;
  }
  if(result == soapysdr_not_supported) {
    return Code::unsupported;
  }
  return Code::device_error;
}

std::vector<float> detect_points(std::span<float const> bins, std::string const &detector, std::size_t points) {
  std::size_t const bin_count = bins.size();
  if(points == 0 || points >= bin_count) {
    return {bins.begin(), bins.end()};
  }
  std::vector<float> out;
  out.reserve(points);
  for(std::size_t const index : iota(std::size_t{0}, points)) {
    std::size_t const first = index * bin_count / points;
    std::size_t const last = (index + 1) * bin_count / points; // exclusive
    RFBENCH_ASSERT(first < last && last <= bin_count);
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
    } else {
      out.push_back(*std::ranges::max_element(group));
    }
  }
  return out;
}

Error stalled_receiver() { return Error{.code = Code::timeout, .message = "soapy: the RX stream delivers no samples", .id = ""}; }

// Narrow enough that a gap in a tracking sweep's signal shows, wide enough that noise stays well within lost_step_db
// from one capture to the next.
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

void SoapyDevice::prepare_trace() {
  read_buffer.assign(read_block, std::complex<float>{});
  read_buffer2.assign(mimo ? read_block : 0, std::complex<float>{});
  if(cs16) {
    cs16_buffer.assign(2 * read_block, 0); // interleaved I/Q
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

// The hold is per channel and restarts with the settings sequence.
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
}

// The mean of the power, not of the dB values.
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
  frame.overload = block_clipped;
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
  // A window narrower than a bin delivers the bin centre nearest start.
  double const start = center_hz - (span_hz / 2);
  double const stop = center_hz + (span_hz / 2);
  std::size_t first = 0;
  std::size_t last = 0;
  if(sample_rate > 0 && fft_size > 0) {
    CropIndices const crop = crop_indices(frequency, start, stop);
    first = crop.first;
    last = crop.last;
  }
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
  frame.overload = block_clipped;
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

// One bin's level per block, decimated to the points at the sweep's end; x runs from 0 to the sweep time.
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
    return;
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
  frame.overload = zero_span_clipped;
  frame.provenance = provenance_now();
  sink.frame(std::move(frame));
  for(std::vector<float> &levels : zero_span_levels) {
    levels.clear();
  }
  zero_span_gap = false;
  zero_span_clipped = false;
}

// Drops the blocks that still carry the previous LO. `dropped`: a stop ended the read.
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
      continue;
    }
    if(read.result < 0) {
      stream_died = true;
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
  block_clipped = block_clips({read_buffer.data(), filled});
  if(mimo) {
    block_clipped = block_clipped || block_clips({read_buffer2.data(), filled});
  }
  return filled;
}

// idle stops the hardware stream, pause keeps it running.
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

// The LO stays the near-LO strip below its sub-window when the step rate holds that, else the ordinary guard. While tracking,
// each side's tones cover the bins of all steps, so the waveform stays the same from step to step.
SweepPlan SoapyDevice::sweep_plan() const {
  double const enbw = enbw_of(effective_window());
  double const guard = lo_guard_hz + (lo_guard_bins * rbw_target_hz / enbw);
  double const lo_dist = lo_distance(sample_rate, guard);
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

// The LO sits below the sub-window when that is inside the range, else above it.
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

Result<void> SoapyDevice::sweep_step(std::size_t step, SweepPlan const &plan, Sink &sink, std::vector<std::vector<float>> &bins, bool &dropped) {
  StopReason const step_stop = sink.stop_requested();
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
  // A tracking step with a part far below the same part in the sweep before has lost some of the transmitter's signal: it is
  // captured once more and the second capture stands.
  CropIndices const crop = crop_indices(lo_hz, sub_start, sub_stop);
  std::array<std::vector<float>, 2> magnitude;
  RFBENCH_ASSERT(!bins.empty() && bins.size() <= magnitude.size());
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
  step_clipped = step_clipped || block_clipped;
  for(std::size_t const slot : iota(std::size_t{0}, bins.size())) {
    bins[slot].insert(bins[slot].end(), magnitude.at(slot).begin(), magnitude.at(slot).end());
  }
  sink.report(static_cast<double>(step + 1) / static_cast<double>(plan.n_steps), "sweep");
  return {};
}

// The iq stream delivers nothing while the LO jumps. A write or a stop drops the partial sweep.
Result<void> SoapyDevice::acquire_stepped(Sink &sink) {
  for(;;) {
    StopReason const stop = sink.stop_requested();
    if(stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink);
    if(settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      provenance_valid = false;
      stale_before_ns = 0;
      tracked_levels.clear(); // the sweep before was taken with other settings
    }
    SweepPlan const plan = sweep_plan();
    std::vector<std::vector<float>> bins(stream_channels().size());
    bool dropped = false;
    step_clipped = false;
    auto shown = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
    for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
      auto const stepped = sweep_step(step, plan, sink, bins, dropped);
      if(!stepped.has_value()) {
        return std::unexpected(stepped.error());
      }
      if(dropped) {
        break;
      }
      auto const now = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
      if(step + 1 < plan.n_steps && now - shown >= running_interval) {
        shown = now;
        sink.frame(make_running_trace_frame(plan.start, plan.stop, bins));
      }
    }
    if(dropped) {
      continue;
    }
    sink.frame(make_stepped_trace_frame(plan.start, plan.stop, std::move(bins)));
  }
}

// The holds and averages count only whole sweeps.
Frame SoapyDevice::make_running_trace_frame(double start, double stop, std::vector<std::vector<float>> bins) {
  constexpr float unmeasured = std::numeric_limits<float>::quiet_NaN();
  std::size_t const measured = bins.front().size();
  std::size_t const total = std::max(measured, frame_bin_count());
  for(auto &one : bins) {
    one.resize(total, unmeasured);
  }
  auto const kept = std::tuple{max_hold, min_hold, power_ring};
  Frame frame = make_stepped_trace_frame(start, stop, std::move(bins));
  std::tie(max_hold, min_hold, power_ring) = kept;
  frame.complete = false;
  auto const count = std::get<Grid>(frame.x.points).count;
  frame.swept = static_cast<std::uint32_t>(measured * count / total);
  RFBENCH_ASSERT(*frame.swept <= count);
  for(auto &channel : frame.channels) {
    std::ranges::fill(std::get<std::vector<float>>(channel.data) | std::views::drop(*frame.swept), unmeasured);
  }
  return frame;
}

Frame SoapyDevice::make_stepped_trace_frame(double start, double stop, std::vector<std::vector<float>> bins) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  std::size_t frame_points = 0;
  for(auto const &[slot, slot_bins] : enumerate(bins)) {
    auto const index = static_cast<std::size_t>(slot);
    std::size_t const point_count = std::min<std::size_t>(static_cast<std::size_t>(points), slot_bins.size());
    std::vector<float> detected = detect_points(slot_bins, detector, point_count);
    apply_trace_mode(detected, index);
    frame_points = detected.size();
    frame.channels.push_back(Channel{.id = "trace[" + std::to_string(index + 1) + "]", .unit = "dBFS", .data = std::move(detected)});
  }
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(frame_points)}, .unit = "Hz"};
  frame.gap = false;
  frame.overload = step_clipped;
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

void SoapyDevice::deliver_block(Sink &sink, StreamRead const &read) {
  auto const count = static_cast<std::size_t>(read.result);
  if(count == 0) {
    return;
  }
  if(cs16) {
    convert_cs16(count);
  }
  watch_for_constant(sink, count);
  block_clipped = block_clips({read_buffer.data(), count});
  if(mimo) {
    block_clipped = block_clipped || block_clips({read_buffer2.data(), count});
  }
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  long long const half_sample_ns = sample_rate > 0 ? static_cast<long long>(0.5e9 / sample_rate) : 0;
  bool const stale = stale_before_ns != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns;
  // A jump of more than half a sample means dropped samples; readStream never says so.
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
    // A partial block cannot be transformed: it only moves the stream time on.
    zero_span_clipped = zero_span_clipped || block_clipped;
    if(std::cmp_equal(count, fft_size)) {
      accumulate_zero_span(sink, count, gap);
    }
    iq_time_s += block_s;
    return;
  }
  sink.frame(make_iq_frame(count, gap));
  // At most one trace frame per 1/30 s of stream time.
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
  // An unplugged radio is a stream without samples, and its handle stays dead when the radio is back.
  constexpr int lost_after = 2;
  if(!run.has_value() && run.error().code != Code::cancelled && stream_died && ++dead_runs >= lost_after) {
    return std::unexpected(Error{.code = Code::disconnected, .message = run.error().message + ": unplugged or hung", .id = ""});
  }
  return run;
}

Result<void> SoapyDevice::start_stream() {
  if(stream == nullptr || !stream_active) {
    // SoapyLMS7 needs the rate configured before activateStream, and the open wrote neither.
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
  if(stream == nullptr || !stream_active) {
    Values const before = reported_values();
    auto const started = start_stream();
    WriteReport report;
    report_changes(report, before, false); // the open wrote nothing: the device held another rate until now
    if(!report.changed.empty()) {
      sink.changed(std::move(report.changed), settings_sequence);
    }
    if(!started.has_value()) {
      return std::unexpected(started.error());
    }
  } else if(auto const started = start_stream(); !started.has_value()) {
    return std::unexpected(started.error());
  }
  if(stepped) {
    return acquire_stepped(sink);
  }
  auto progressed = std::chrono::steady_clock::now();
  for(;;) {
    StopReason const stop = sink.stop_requested();
    if(stop != StopReason::none) {
      return finish_run(stop);
    }
    poll_sensors(sink);
    if(settings_sequence != stream_sequence) {
      stream_sequence = settings_sequence;
      iq_time_s = 0;
      gap_pending = false;
      last_trace_s = -trace_min_interval_s;
      have_stream_time = false; // the restarted run has a clock of its own
      host_origin.reset();
      provenance_valid = false;
      for(std::vector<float> &levels : zero_span_levels) {
        levels.clear();
      }
      zero_span_gap = false;
      zero_span_clipped = false;
    }
    std::array const buffs = read_buffers();
    StreamRead const read = sdr->read_stream(stream, buffs.data(), read_block, read_timeout_us);
    if(read.result == soapysdr_overflow) {
      // The stream clock starts anew, so the jump check does not count the same loss twice.
      gap_pending = true;
      have_stream_time = false;
      iq_time_s += sample_rate > 0 ? static_cast<double>(read_block) / sample_rate : 0;
    }
    if(read.result == 0 || read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
      if(std::chrono::steady_clock::now() - progressed >= stall_limit) {
        stream_died = true;
        return std::unexpected{stalled_receiver()};
      }
      continue;
    }
    if(read.result < 0) {
      stream_died = true;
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
