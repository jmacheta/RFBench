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

std::chrono::system_clock::duration system_duration(double seconds) {
  return std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(seconds));
}

// Narrow enough that a gap in a tracking sweep's signal shows, wide enough that noise stays well within lost_step_db
// from one capture to the next.
void append_group_levels(std::span<float const> spectrum, std::vector<float> &levels) {
  std::size_t const width = std::min(lost_group_bins, spectrum.size());
  std::size_t const before = levels.size(); // the other receiver's are in dB already
  for(std::size_t first = 0; first < spectrum.size(); first += width) {
    // the last group reaches back so it is as wide as the others
    auto const group = spectrum.subspan(std::min(first, spectrum.size() - width), width);
    levels.push_back(std::ranges::fold_left(group, 0.0F, std::plus{}) / static_cast<float>(width));
  }
  to_db(std::span{levels}.subspan(before));
}

} // namespace

void SoapyDevice::prepare_trace() {
  rx.resize(block_size(), stream_channels().size());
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

Frame SoapyDevice::make_iq_frame(Block const &block) {
  Frame frame;
  frame.stream = "iq";
  frame.settings_sequence = settings_sequence;
  std::size_t const count = block_size();
  double const block_s = sample_rate > 0 ? static_cast<double>(count) / sample_rate : 0;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(block_s));
  frame.x = Axis{.points = Grid{.start = block.time_s, .stop = block.time_s + block_s, .count = static_cast<std::uint32_t>(count)}, .unit = "s"};
  frame.gap = block.gap;
  frame.overload = block_clipped;
  frame.provenance = provenance_now();
  for(auto const &[slot, samples] : enumerate(received())) {
    frame.channels.push_back(
        Channel{.id = "rx[" + std::to_string(slot + 1) + "]", .unit = "", .data = std::vector<std::complex<float>>{samples.begin(), samples.end()}});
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

// One level per block, combined into the points; x runs from 0 to the sweep time.
void SoapyDevice::accumulate_zero_span(Sink &sink, bool gap) {
  if(zero_span_traces.empty()) {
    zero_span_taken = 0;
    zero_span_total = zero_span_blocks();
    zero_span_shown_s = 0;
    PointGrid const grid{.start = 0, .stop = sweep_time_s, .count = std::min(static_cast<std::size_t>(points), zero_span_total)};
    zero_span_traces.assign(received().size(), PointAccumulator{grid, detector_of(detector)});
  }
  double const duration_s = zero_span_traces.front().axis().stop;
  double const block_s = duration_s / static_cast<double>(zero_span_total);
  double const from = block_s * static_cast<double>(zero_span_taken);
  double const until = from + block_s;
  for(auto &&[trace, samples] : std::views::zip(zero_span_traces, received())) {
    std::array const power{tone_power(samples, window_coefficients, (center_hz - frequency) / sample_rate)};
    trace.add({.power = power, .first = from + (block_s / 2), .spacing = block_s}, from, until);
  }
  zero_span_gap = zero_span_gap || gap;
  bool const whole = ++zero_span_taken >= zero_span_total;
  if(!whole && until - zero_span_shown_s < std::chrono::duration<double>(running_interval).count()) {
    return;
  }
  zero_span_shown_s = until;
  Frame frame = make_trace_frame(zero_span_traces, "s", whole ? std::nullopt : std::optional{until});
  frame.time_start = frame.time - system_duration(whole ? duration_s : until);
  frame.gap = zero_span_gap;
  frame.overload = zero_span_clipped;
  sink.frame(std::move(frame));
  if(whole) {
    zero_span_traces.clear();
    zero_span_gap = false;
    zero_span_clipped = false;
  }
}

void SoapyDevice::take_block(Sink &sink, Block const &block) {
  watch_for_constant(sink);
  block_clipped = block.clipped;
}

Result<bool> SoapyDevice::read_step_block(Sink &sink) {
  auto const block = rx.read_block(ReceiveStream::Holes::drop, [&] { return sink.stop_requested() == StopReason::none; });
  if(!block.has_value()) {
    return std::unexpected(block.error());
  }
  if(!block->has_value()) {
    return false;
  }
  take_block(sink, **block);
  return true;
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
  if(stop == StopReason::idle) {
    return rx.deactivate();
  }
  return {};
}

// The LO stays the near-LO strip below its sub-window when the step rate holds that, else the ordinary guard.
SweepPlan SoapyDevice::plan_of(Derivation const &derived) const {
  double const bin_hz = derived.rate / static_cast<double>(derived.fft_size);
  double const lo_dist = lo_distance(derived.rate, profile.lo_guard_hz + (lo_guard_bins * bin_hz));
  double const sub_width = derived.rate > 0 ? ((derived.rate * usable_band_fraction / 2) - lo_dist) : 0;
  std::size_t const n_steps = sub_width > 0 && derived.span > 0 ? static_cast<std::size_t>(std::ceil(derived.span / sub_width)) : 1;
  return SweepPlan{.start = derived.center - (derived.span / 2),
                   .stop = derived.center + (derived.span / 2),
                   .span = derived.span,
                   .n_steps = n_steps,
                   .lo_dist = lo_dist};
}

// While tracking, each side's tones cover the bins of all steps, so the waveform stays the same from step to step.
SweepPlan SoapyDevice::sweep_plan() const {
  SweepPlan plan = plan_of({.center = center_hz, .span = span_hz, .rate = sample_rate, .fft_size = fft_size});
  if(tracking()) {
    for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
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
  if(!profile.short_step_buffers || !stepped || sample_rate <= 0) {
    return 0;
  }
  // About 2 ms of samples: a transfer each costs less than that.
  constexpr double buffers_per_second = 500;
  constexpr std::size_t shortest = 4096;
  return std::bit_ceil(std::max(shortest, static_cast<std::size_t>(sample_rate / buffers_per_second)));
}

Result<bool> SoapyDevice::sweep_step(std::size_t step, SweepPlan const &plan, Sink &sink, std::vector<PointAccumulator> &traces) {
  StopReason const step_stop = sink.stop_requested();
  if(step_stop != StopReason::none) {
    return false;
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
    rx.retuned(); // the previous LO and the retune; on the second capture, the blocks queued while the signal was lost
    auto const block = read_step_block(sink);
    if(!block.has_value() || !*block) {
      return block;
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
  return true;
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
      tracked_levels.clear(); // the sweep before was taken with other settings
      clear_trace_hold();
    }
    SweepPlan const plan = sweep_plan();
    std::vector<PointAccumulator> traces(stream_channels().size(), PointAccumulator{frequency_grid(), detector_of(detector)});
    bool dropped = false;
    step_clipped = false;
    sweep_started = std::chrono::system_clock::now();
    auto shown = clock.now();
    for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
      auto const taken = sweep_step(step, plan, sink, traces);
      if(!taken.has_value()) {
        return std::unexpected(taken.error());
      }
      if(!*taken) {
        dropped = true;
        break;
      }
      auto const now = clock.now();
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

// A real converter's noise never repeats one value for this long: the receiver stands still, and nothing else says so.
void SoapyDevice::watch_for_constant(Sink &sink) {
  constexpr std::size_t limit = std::size_t{1} << 16U; // 33 ms at 2 MS/s
  if(!profile.watch_constant) {
    return;
  }
  std::span const block = rx.samples(0);
  std::size_t const count = block.size();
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
  if(!fault.empty()) {
    host.log(Level::warning, "soapy: " + fault);
  }
  sink.changed({{Id{"status.receiver_fault"}, Value{fault}}}, settings_sequence);
}

void SoapyDevice::deliver_block(Sink &sink, Block const &block) {
  take_block(sink, block);
  if(span_hz == 0) {
    zero_span_clipped = zero_span_clipped || block_clipped;
    accumulate_zero_span(sink, block.gap);
    return;
  }
  sink.frame(make_iq_frame(block));
  // At most one trace frame per 1/30 s of stream time.
  if(block.time_s - last_trace_s >= trace_min_interval_s) {
    last_trace_s = block.time_s;
    sink.frame(make_block_trace_frame(block.gap));
  }
}

Result<void> SoapyDevice::acquire(Sink &sink) {
  auto run = acquire_run(sink);
  if(!run.has_value() && run.error().code != Code::cancelled && generator != nullptr) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): a failed or lost receiver switches the output off too; the receiver's error is reported
    (void)generator->off();
  }
  if(!run.has_value() && run.error().code != Code::cancelled && rx.lost()) {
    return std::unexpected(Error{.code = Code::disconnected, .message = run.error().message + ": unplugged or hung", .id = ""});
  }
  return run;
}

Result<void> SoapyDevice::start_stream() {
  if(!rx.active()) {
    // SoapyLMS7 needs the rate configured before activateStream, and the open wrote neither.
    if(auto const ok = apply_stream_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if(rx.is_open() && rx.buffer() != wanted_buffer()) {
    if(auto const torn = teardown_stream(); !torn.has_value()) {
      return std::unexpected(torn.error());
    }
  }
  if(!rx.is_open()) {
    if(auto const opened = setup_and_activate(true); !opened.has_value()) {
      return std::unexpected(opened.error());
    }
  } else if(!rx.active()) {
    if(auto const activated = rx.activate(); !activated.has_value()) {
      return std::unexpected(activated.error());
    }
    // Nobody received meanwhile, and SoapyLMS7 starts its clock anew: the run does too, its holds with it.
    stream_sequence = 0;
  }
  if(!(sample_rate > 0)) { // every axis divides by it
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: the device reports no sample rate", .id = ""}};
  }
  return {};
}

void SoapyDevice::restart_run() {
  stream_sequence = settings_sequence;
  clear_trace_hold();
  rx.restart();
  last_trace_s = -trace_min_interval_s;
  provenance_valid = false;
  zero_span_traces.clear();
  zero_span_gap = false;
  zero_span_clipped = false;
}

Result<void> SoapyDevice::acquire_run(Sink &sink) {
  Values const before = unreported.has_value() ? std::move(*unreported) : reported_values();
  unreported.reset();
  auto const started = start_stream();
  WriteReport report;
  report_changes(report, before, false); // the open wrote nothing: the device held another rate until now
  if(!report.changed.empty()) {
    sink.changed(std::move(report.changed), settings_sequence);
  }
  if(!started.has_value()) {
    return std::unexpected(started.error());
  }
  if(stepped) {
    return acquire_stepped(sink);
  }
  for(;;) {
    StopReason stop = StopReason::none;
    auto const block = rx.read_block(ReceiveStream::Holes::mark, [&] {
      stop = sink.stop_requested();
      if(stop != StopReason::none) {
        return false;
      }
      poll_sensors(sink);
      if(settings_sequence != stream_sequence) {
        restart_run();
      }
      return true;
    });
    if(!block.has_value()) {
      return std::unexpected(block.error());
    }
    if(!block->has_value()) {
      return finish_run(stop);
    }
    deliver_block(sink, **block);
  }
}

} // namespace rfbench::plugins::soapy
