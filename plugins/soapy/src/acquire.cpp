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
#include <utility>
#include <vector>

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

std::chrono::system_clock::duration system_duration(double seconds) {
  return std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(seconds));
}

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

Error stalled_receiver() { return Error{.code = Code::timeout, .message = "soapy: the RX stream delivers no samples", .id = ""}; }

// Narrow enough that a gap in a tracking sweep's signal shows, wide enough that noise stays well within lost_step_db
// from one capture to the next.
void append_group_levels(std::span<float const> spectrum, std::vector<float> &levels) {
  std::size_t const width = std::min(lost_group_bins, spectrum.size());
  for(std::size_t first = 0; first < spectrum.size(); first += width) {
    // the last group reaches back so it is as wide as the others
    auto const group = spectrum.subspan(std::min(first, spectrum.size() - width), width);
    levels.push_back(std::ranges::fold_left(group, 0.0F, std::plus{}) / static_cast<float>(width));
  }
  to_db(levels);
}

} // namespace

void SoapyDevice::prepare_trace() {
  block_fill = 0;
  read_buffer.assign(block_size(), std::complex<float>{});
  read_buffer2.assign(mimo ? block_size() : 0, std::complex<float>{});
  if(cs16) {
    cs16_buffer.assign(2 * block_size(), 0); // interleaved I/Q
    cs16_buffer2.assign(mimo ? 2 * block_size() : 0, 0);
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
  for(TraceHold &hold : trace_holds) {
    hold.restart();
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

Bins SoapyDevice::bins_of(std::span<std::complex<float> const> samples, double lo_hz) {
  std::ranges::copy(samples, fft_buffer.begin());
  apply_window(fft_buffer, window_coefficients);
  radix2_fft(fft_buffer);
  fft_shift(fft_buffer);
  spectrum = power_spectrum(fft_buffer, window_gain);
  return {.power = spectrum, .first = lo_hz - (sample_rate / 2), .spacing = sample_rate / static_cast<double>(fft_size)};
}

PointGrid SoapyDevice::frequency_grid() const {
  return {.start = center_hz - (span_hz / 2),
          .stop = center_hz + (span_hz / 2),
          .count = std::clamp(frame_bin_count(), std::size_t{1}, static_cast<std::size_t>(points))};
}

Frame SoapyDevice::make_trace_frame(std::span<PointAccumulator const> traces, std::string_view unit, std::optional<double> until) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  PointGrid const &grid = traces.front().axis();
  frame.x = Axis{.points = Grid{.start = grid.start, .stop = grid.stop, .count = static_cast<std::uint32_t>(grid.count)}, .unit = std::string{unit}};
  frame.provenance = provenance_now();
  std::size_t const whole = until.has_value() ? traces.front().whole_until(*until) : grid.count;
  auto const mode = trace_mode_of(trace_mode);
  auto const count = static_cast<std::size_t>(average_count);
  for(auto const &[slot, trace] : enumerate(traces)) {
    TraceHold &hold = trace_holds.at(static_cast<std::size_t>(slot));
    std::vector<float> const power = trace.points();
    std::vector<float> levels = until.has_value() ? hold.preview(power, mode, count) : hold.add(power, mode, count);
    to_db(levels);
    std::ranges::fill(levels | std::views::drop(whole), std::numeric_limits<float>::quiet_NaN());
    frame.channels.push_back(Channel{.id = "trace[" + std::to_string(slot + 1) + "]", .unit = "dBFS", .data = std::move(levels)});
  }
  if(until.has_value()) {
    frame.complete = false;
    frame.swept = static_cast<std::uint32_t>(whole);
  }
  return frame;
}

Frame SoapyDevice::make_block_trace_frame(bool gap) {
  std::vector<PointAccumulator> traces;
  for(auto const &samples : received()) {
    traces.emplace_back(frequency_grid(), detector_of(detector))
        .add(bins_of(samples, frequency), center_hz - (span_hz / 2), center_hz + (span_hz / 2));
  }
  Frame frame = make_trace_frame(traces, "Hz", std::nullopt);
  frame.time_start = frame.time - system_duration(static_cast<double>(block_size()) / sample_rate);
  frame.gap = gap;
  frame.overload = block_clipped;
  return frame;
}

std::size_t SoapyDevice::zero_span_blocks() const {
  if(sample_rate <= 0 || fft_size <= 0) {
    return 1;
  }
  double const blocks = sweep_time_s * sample_rate / static_cast<double>(fft_size);
  return std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(blocks)));
}

// One level per block, combined into the points at the sweep's end; x runs from 0 to the sweep time.
void SoapyDevice::accumulate_zero_span(Sink &sink, bool gap) {
  for(auto const &[slot, samples] : enumerate(received())) {
    zero_span_power.at(static_cast<std::size_t>(slot)).push_back(tone_power(samples, window_coefficients, (center_hz - frequency) / sample_rate));
  }
  zero_span_gap = zero_span_gap || gap;
  std::size_t const blocks = zero_span_power[0].size();
  if(blocks < zero_span_blocks()) {
    return;
  }
  double const block_s = sweep_time_s / static_cast<double>(blocks);
  PointGrid const grid{.start = 0, .stop = sweep_time_s, .count = std::min(static_cast<std::size_t>(points), blocks)};
  std::vector<PointAccumulator> traces;
  for(auto &power : zero_span_power | std::views::take(received().size())) {
    traces.emplace_back(grid, detector_of(detector)).add({.power = power, .first = block_s / 2, .spacing = block_s}, grid.start, grid.stop);
    power.clear();
  }
  Frame frame = make_trace_frame(traces, "s", std::nullopt);
  frame.time_start = frame.time - system_duration(sweep_time_s);
  frame.gap = zero_span_gap;
  frame.overload = zero_span_clipped;
  sink.frame(std::move(frame));
  zero_span_gap = false;
  zero_span_clipped = false;
}

// Drops the blocks that still carry the previous LO. `dropped`: a stop ended the read.
Result<std::size_t> SoapyDevice::read_step_block(Sink &sink, bool &dropped) {
  std::size_t filled = 0;
  long long expected_ns = 0; // of the next read
  auto progressed = std::chrono::steady_clock::now();
  while(filled < block_size()) {
    StopReason const read_stop = sink.stop_requested();
    if(read_stop != StopReason::none) {
      dropped = true;
      return 0;
    }
    std::array const buffs = read_buffers(filled);
    StreamRead const read = sdr->read_stream(stream, buffs.data(), block_size() - filled, read_timeout_us);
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
    bool const stale = read.has_time() && read.time_ns < stale_before_ns;
    if(stale) {
      filled = 0; // this block still carries the settings before the write
      continue;
    }
    if(stale_samples > 0) {
      stale_samples -= std::min(stale_samples, static_cast<std::size_t>(read.result));
      filled = 0;
      continue;
    }
    bool const jumped = filled > 0 && read.has_time() && static_cast<double>(read.time_ns - expected_ns) > 0.5e9 / sample_rate;
    expected_ns = read.time_ns + std::llround(static_cast<double>(read.result) / sample_rate * 1e9);
    if(jumped) {
      filled = 0; // the driver says nothing of lost samples: the block starts again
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
  double const lo_dist = lo_distance(sample_rate, profile.lo_guard_hz + (lo_guard_bins * sample_rate / static_cast<double>(fft_size)));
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
  double const lo_hz = lo_beside(frequency_range, start, stop, plan.lo_dist).value_or(stop + plan.lo_dist);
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

Result<void> SoapyDevice::sweep_step(std::size_t step, SweepPlan const &plan, Sink &sink, std::vector<PointAccumulator> &traces, bool &dropped) {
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
  std::array<std::vector<float>, 2> spectra;
  RFBENCH_ASSERT(!traces.empty() && traces.size() <= spectra.size());
  double const bin_hz = sample_rate / static_cast<double>(fft_size);
  std::vector<float> levels;
  for(bool again = false;; again = true) {
    mark_stale(); // the previous LO and the retune; on the second capture, the blocks queued while the signal was lost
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
    for(auto const &[one, samples] : std::views::zip(spectra, received())) {
      Bins const bins = bins_of(samples, lo_hz);
      one.assign(bins.power.begin(), bins.power.end());
      append_group_levels(bins.power.subspan(crop.first, crop.last + 1 - crop.first), levels);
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
  for(auto const &[trace, one] : std::views::zip(traces, spectra)) {
    trace.add({.power = one, .first = lo_hz - (sample_rate / 2), .spacing = bin_hz}, sub_start, sub_stop);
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
      clear_trace_hold();
    }
    SweepPlan const plan = sweep_plan();
    std::vector<PointAccumulator> traces(stream_channels().size(), PointAccumulator{frequency_grid(), detector_of(detector)});
    bool dropped = false;
    step_clipped = false;
    sweep_started = std::chrono::system_clock::now();
    auto shown = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
    for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
      auto const stepped = sweep_step(step, plan, sink, traces, dropped);
      if(!stepped.has_value()) {
        return std::unexpected(stepped.error());
      }
      if(dropped) {
        break;
      }
      auto const now = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
      if(step + 1 < plan.n_steps && now - shown >= running_interval) {
        shown = now;
        sink.frame(make_stepped_trace_frame(traces, step_of(plan, step).stop));
      }
    }
    if(dropped) {
      continue;
    }
    sink.frame(make_stepped_trace_frame(traces, std::nullopt));
  }
}

// `until`: the sweep is under way and has come this far. The holds and averages count only whole sweeps.
Frame SoapyDevice::make_stepped_trace_frame(std::span<PointAccumulator const> traces, std::optional<double> until) {
  Frame frame = make_trace_frame(traces, "Hz", until);
  frame.time_start = sweep_started;
  frame.overload = step_clipped;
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

bool SoapyDevice::accept_samples(StreamRead const &read) {
  auto const count = static_cast<std::size_t>(read.result);
  double const read_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  long long const half_sample_ns = sample_rate > 0 ? static_cast<long long>(0.5e9 / sample_rate) : 0;
  // A jump of more than half a sample means dropped samples; readStream never says so.
  bool const jumped = have_stream_time && read.has_time() && expected_time_ns > 0 && read.time_ns - expected_time_ns > half_sample_ns;
  if(jumped) {
    gap_pending = true;
    iq_time_s += static_cast<double>(read.time_ns - expected_time_ns) / 1e9;
  }
  if(read.has_time()) {
    expected_time_ns = read.time_ns + static_cast<long long>(read_s * 1e9);
    have_stream_time = true;
  } else {
    count_by_host_clock(read_s);
  }
  if((read.has_time() && read.time_ns < stale_before_ns) || stale_samples > 0) {
    stale_samples -= std::min(stale_samples, count);
    iq_time_s += gap_pending ? read_s : 0; // a new run starts after them
    return false;
  }
  stale_before_ns = 0;
  if(jumped && block_fill > 0) { // no block holds the jump
    iq_time_s += (static_cast<double>(block_fill) / sample_rate) + read_s;
    block_fill = 0;
    return false;
  }
  block_fill += count;
  if(block_fill < block_size()) {
    return false;
  }
  block_fill = 0;
  return true;
}

void SoapyDevice::deliver_block(Sink &sink) {
  std::size_t const count = block_size();
  if(cs16) {
    convert_cs16(count);
  }
  watch_for_constant(sink, count);
  block_clipped = block_clips({read_buffer.data(), count});
  if(mimo) {
    block_clipped = block_clipped || block_clips({read_buffer2.data(), count});
  }
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  bool const gap = gap_pending;
  gap_pending = false;
  if(span_hz == 0) {
    zero_span_clipped = zero_span_clipped || block_clipped;
    accumulate_zero_span(sink, gap);
    iq_time_s += block_s;
    return;
  }
  sink.frame(make_iq_frame(count, gap));
  // At most one trace frame per 1/30 s of stream time.
  if(iq_time_s - last_trace_s >= trace_min_interval_s) {
    last_trace_s = iq_time_s;
    sink.frame(make_block_trace_frame(gap));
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
  if(!(sample_rate > 0)) { // every axis divides by it
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: the device reports no sample rate", .id = ""}};
  }
  return {};
}

void SoapyDevice::restart_run() {
  stream_sequence = settings_sequence;
  clear_trace_hold();
  block_fill = 0;
  iq_time_s = 0;
  gap_pending = false;
  last_trace_s = -trace_min_interval_s;
  have_stream_time = false; // the restarted run has a clock of its own
  host_origin.reset();
  provenance_valid = false;
  for(std::vector<float> &power : zero_span_power) {
    power.clear();
  }
  zero_span_gap = false;
  zero_span_clipped = false;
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
      restart_run();
    }
    std::array const buffs = read_buffers(block_fill);
    StreamRead const read = sdr->read_stream(stream, buffs.data(), block_size() - block_fill, read_timeout_us);
    if(read.result == soapysdr_overflow) {
      // The stream clock starts anew, so the jump check does not count the same loss twice.
      gap_pending = true;
      block_fill = 0;
      have_stream_time = false;
      iq_time_s += sample_rate > 0 ? static_cast<double>(block_size()) / sample_rate : 0;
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
    if(accept_samples(read)) {
      deliver_block(sink);
    }
    progressed = std::chrono::steady_clock::now(); // after the delivery: a slow sink is no stall of the stream
    stream_died = false;
    dead_runs = 0;
  }
}

} // namespace rfbench::plugins::soapy
