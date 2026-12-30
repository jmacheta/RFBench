#include "compute.hpp"
#include "librevna_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

[[nodiscard]] double nan() { return std::numeric_limits<double>::quiet_NaN(); }

// A point that has not arrived has a NaN frequency and time.
void grow_cycle(Cycle &cycle, std::size_t size) RFBENCH_PRE(std::cmp_less_equal(size, cycle.points)) {
  if(cycle.counts.size() < size) {
    cycle.counts.resize(size, 0);
  }
  if(cycle.level_sums.size() < size) {
    cycle.level_sums.resize(size, 0);
  }
  if(cycle.level2_sums.size() < size) {
    cycle.level2_sums.resize(size, 0);
  }
  if(cycle.power_dbm.size() < size) {
    cycle.power_dbm.resize(size, nan());
  }
  if(cycle.frequencies.size() < size) {
    cycle.frequencies.resize(size, nan());
  }
  if(cycle.times_us.size() < size) {
    cycle.times_us.resize(size, nan());
  }
  for(auto &channel : cycle.sums) {
    if(channel.size() < size) {
      channel.resize(size, {0.0, 0.0});
    }
  }
}

// Nothing when the cycle takes no such point.
std::optional<std::size_t> take_point(Cycle &cycle, std::uint16_t point_num, double frequency_or_us) {
  if(cycle.passes >= cycle.passes_wanted) {
    return std::nullopt; // the mean is over the cycle's passes; passes beyond it do not join
  }
  if(!std::cmp_less(point_num, cycle.part_points)) {
    cycle.lost = true;
    return std::nullopt;
  }
  auto const index = static_cast<std::size_t>(cycle.part_start + point_num);
  if(point_num != cycle.next_point) {
    cycle.lost = true;
  }
  cycle.next_point = static_cast<std::uint16_t>(point_num + 1);
  grow_cycle(cycle, index + 1);
  cycle.counts.at(index) += 1;
  cycle.frequencies.at(index) = frequency_or_us;
  if(cycle.zero_span) {
    cycle.times_us.at(index) = frequency_or_us;
  }
  if(point_num + 1 == cycle.part_points) {
    cycle.passes += 1;
    cycle.next_point = 0;
  }
  return index;
}

// The coordinate of a point that never came: on the line through the nearest two that did.
void bridge_gaps(std::vector<double> &values) {
  std::vector<std::size_t> known;
  for(std::size_t index = 0; index < values.size(); ++index) {
    if(std::isfinite(values[index])) {
      known.push_back(index);
    }
  }
  if(known.size() < 2) {
    return;
  }
  std::size_t next = 1;
  for(std::size_t index = 0; index < values.size(); ++index) {
    while(next + 1 < known.size() && known[next] < index) {
      ++next;
    }
    if(!std::isfinite(values[index])) {
      double const at = (static_cast<double>(index) - static_cast<double>(known[next - 1])) / static_cast<double>(known[next] - known[next - 1]);
      values[index] = std::lerp(values[known[next - 1]], values[known[next]], at);
    }
  }
}

} // namespace

void LibreVnaDevice::accumulate_datapoint(VnaDatapoint const &point, Cycle &cycle) {
  if(cycle.sums.empty()) {
    cycle.sums.resize(cycle.channels.size());
  }
  auto const index = take_point(cycle, point.point_num, static_cast<double>(point.frequency_or_us));
  if(!index.has_value()) {
    return;
  }
  cycle.power_dbm.at(*index) = static_cast<double>(point.cdbm) / 100.0; // the excitation the firmware reports per point
  auto const values = sparameters_of(point, excited_ports(cycle.settings.sparameters));
  RFBENCH_ASSERT(values.size() == cycle.sums.size());
  for(std::size_t channel = 0; channel < cycle.sums.size(); ++channel) {
    cycle.sums.at(channel).at(*index) += values.at(channel);
  }
}

void LibreVnaDevice::accumulate_result(SpectrumAnalyzerPoint const &point, Cycle &cycle) {
  auto const index = take_point(cycle, point.point_num, static_cast<double>(point.frequency_or_us));
  if(!index.has_value()) {
    return;
  }
  cycle.level_sums.at(*index) += point.levels.at(0);  // port 1, linear, the device's receiver correction applied
  cycle.level2_sums.at(*index) += point.levels.at(1); // port 2, trace[2]
}

bool LibreVnaDevice::acquisition_limit_reached() const { return continuous && acquisition_limit > 0 && frames_delivered >= acquisition_limit; }

void LibreVnaDevice::announce(device::Sink &sink) {
  Values changes;
  auto const tell = [&](char const *id, bool now, bool &was) {
    if(now != was) {
      was = now;
      changes.emplace_back(id, now);
    }
  };
  tell("sweeping", flags.sweeping, told.sweeping);
  tell("status.pll_unlocked", flags.pll_unlocked, told.pll_unlocked);
  tell("status.level_error", flags.level_error, told.level_error);
  tell("status.adc_overload", flags.adc_overload, told.adc_overload);
  if(!changes.empty()) {
    sink.changed(std::move(changes), settings_sequence);
  }
}

Result<bool> LibreVnaDevice::begin_cycle(device::Sink &sink) {
  if((!continuous && !armed) || acquisition_limit_reached()) {
    // No arm, or the limit is reached. A SetIdle that was not confirmed is sent again.
    if(flags.sweeping) {
      if(auto const done = set_idle(); !done.has_value()) {
        return std::unexpected{done.error()};
      }
    }
    announce(sink);
    if(auto const done = read_pass(sink); !done.has_value()) {
      return std::unexpected{done.error()};
    }
    return false;
  }
  if(auto const done = start_cycle(sink); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  return true;
}

Result<void> LibreVnaDevice::start_cycle(device::Sink &sink) {
  if(pending.has_value() || flags.sweeping) {
    // A sweep a session left running is dropped, the stale datapoints are discarded.
    link->discard_input();
    pending.reset();
    if(auto const done = set_idle(); !done.has_value()) {
      return done;
    }
  }
  // A single sweep is started by the settings packet too: the firmware's standby flow did not work on the bench.
  Cycle cycle;
  cycle.started = steady_now();
  cycle.wall_started = std::chrono::system_clock::now();
  cycle.last_packet = cycle.started;
  cycle.last_progress = cycle.started;
  cycle.sequence = settings_sequence;
  cycle.settings = active();
  cycle.passes_wanted = mode == Mode::vna ? std::max<std::int64_t>(cycle.settings.average_count, 1) : 1;
  cycle.provenance = provenance_now();
  cycle.channels = channels_of(mode, cycle.settings);
  // The firmware's zero-span rule: both edges and both excitations equal (FW VNA.cpp:217). In a power sweep the edges always are.
  cycle.zero_span = cycle.settings.sweeps(SweepType::power) ? cycle.settings.power_start_dbm == cycle.settings.power_stop_dbm
                                                            : cycle.settings.start_hz == cycle.settings.stop_hz;
  cycle.points = cycle.settings.points;
  cycle.part_points = cycle.points;
  if(cycle.settings.sweeps(SweepType::segments)) {
    cycle.zero_span = false;
    cycle.points = std::ranges::fold_left(cycle.settings.segments | std::views::transform(&SweepSegment::points), std::int64_t{0}, std::plus{});
    cycle.part_points = cycle.settings.segments.front().points;
  }
  pending = std::move(cycle); // before the settings packet: its own datapoints join it
  flags.sweeping = true;            // the device may take a packet whose Ack is lost
  if(auto const done = command(sweep_packet(0)); !done.has_value()) {
    pending.reset();
    return done;
  }
  armed = false;
  announce(sink);
  return {};
}

Result<bool> LibreVnaDevice::next_segment(device::Sink &sink) {
  if(!pending.has_value() || !pending->settings.sweeps(SweepType::segments) || pending->segment + 1 == pending->settings.segments.size()) {
    return false;
  }
  auto const sent = [&]() -> Result<void> {
    // The segment's own points still on their way are beyond its passes and do not join.
    if(auto const done = send_idle(); !done.has_value()) {
      return done;
    }
    Cycle &cycle = pending.value();
    cycle.part_start += cycle.part_points;
    ++cycle.segment;
    cycle.part_points = cycle.settings.segments.at(cycle.segment).points;
    cycle.passes = 0;
    cycle.next_point = 0;
    cycle.last_packet = steady_now();
    return command(sweep_packet(cycle.segment));
  }();
  if(!sent.has_value()) {
    pending.reset();
    return std::unexpected{sent.error()};
  }
  return true;
}

void LibreVnaDevice::report_progress(Cycle const &cycle, device::Sink &sink) {
  auto const points = static_cast<double>(cycle.points);
  auto const averages = static_cast<double>(cycle.passes_wanted);
  auto const taken = static_cast<double>((cycle.part_start * cycle.passes_wanted) + (cycle.passes * cycle.part_points) + cycle.next_point);
  auto const fraction = std::clamp(taken / (averages * points), 0.0, 1.0);
  sink.report(fraction, "sweeping");
  // The other axes are known only from a whole sweep, the time axis only at the end.
  bool const axis_known = !cycle.zero_span && (whole_axis.has_value() || cycle.settings.sweeps(SweepType::segments) ||
                                               (cycle.settings.sweeps(SweepType::frequency) && !cycle.settings.log_spacing));
  if(axis_known && (cycle.part_start > 0 || cycle.passes > 0 || cycle.next_point > 0)) {
    sink.frame(build_frame(cycle, std::chrono::system_clock::now(), true));
  }
}

Result<bool> LibreVnaDevice::wait_for_cycle(device::Sink &sink) {
  while(pending.has_value()) {
    Cycle &cycle = pending.value(); // only this function drops it below, and returns when it does
    if(cycle.passes >= cycle.passes_wanted) {
      auto const more = next_segment(sink);
      if(!more.has_value()) {
        return std::unexpected{more.error()};
      }
      if(!more.value()) {
        return true;
      }
    }
    if(sink.stop_requested() != StopReason::none) {
      return false; // the caller's stop switch handles it; the cycle stays pending
    }
    auto const received = link->receive(link_slice);
    auto const now = steady_now();
    if(!received.has_value()) {
      pending.reset();
      return std::unexpected{received.error()};
    }
    if(now - cycle.last_progress >= progress_interval) {
      cycle.last_progress = now;
      report_progress(cycle, sink);
    }
    if(received->has_value()) {
      cycle.last_packet = now;
      handle_packet(received->value());
      announce(sink);
      continue;
    }
    if(now - cycle.last_packet >= options.stall_limit) {
      std::ignore = set_idle(); // best effort
      pending.reset();
      return std::unexpected{Error{.code = Code::timeout, .message = "librevna: the sweep stalled", .id = ""}};
    }
  }
  return false;
}

Result<void> LibreVnaDevice::finish_cycle(device::Sink &sink) {
  if(!pending.has_value()) {
    return {}; // wait_for_cycle delivers true only with a cycle in; the guard keeps the access checked
  }
  Cycle const cycle = std::move(pending.value());
  pending.reset();
  armed = false;
  if(auto const done = set_idle(); !done.has_value()) {
    // set_idle does not ask the caller's stop.
    return done;
  }
  sink.frame(build_frame(cycle, std::chrono::system_clock::now()));
  ++frames_delivered;
  if(!continuous || acquisition_limit_reached()) {
    announce(sink); // no cycle follows
  }
  return {};
}

Result<void> LibreVnaDevice::read_pass(device::Sink &sink) {
  auto const deadline = steady_now() + read_pass_limit;
  while(steady_now() < deadline) {
    if(sink.stop_requested() != StopReason::none) {
      return {};
    }
    auto const received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady_now())));
    if(!received.has_value()) {
      return std::unexpected{received.error()};
    }
    if(received->has_value()) {
      handle_packet(received->value());
      announce(sink);
    }
  }
  return {};
}

Axis LibreVnaDevice::frame_axis(Cycle const &cycle, bool partial) const {
  auto const size = static_cast<std::size_t>(cycle.points);
  // A lost point has no coordinate either: take what is known from before or from the settings.
  bool const incomplete = partial || cycle.lost;
  if(incomplete && whole_axis.has_value()) {
    return *whole_axis;
  }
  if(incomplete && cycle.settings.sweeps(SweepType::segments)) {
    return frequency_axis(segment_frequencies(cycle.settings.segments));
  }
  if(partial || (incomplete && !cycle.zero_span && cycle.settings.sweeps(SweepType::frequency) && !cycle.settings.log_spacing)) {
    // The device interpolates the frequencies of the points still to come linearly.
    return Axis{
        .points =
            Grid{.start = std::round(cycle.settings.start_hz), .stop = std::round(cycle.settings.stop_hz), .count = static_cast<std::uint32_t>(size)},
        .unit = "Hz"};
  }
  auto const whole = [size](std::vector<double> values) {
    values.resize(size, nan());
    bridge_gaps(values);
    return values;
  };
  if(cycle.zero_span) {
    return time_axis(whole(cycle.times_us));
  }
  // A power sweep's axis is the excitation in dBm; a log sweep's frequencies lie on no grid.
  return cycle.settings.sweeps(SweepType::power) ? power_axis(whole(cycle.power_dbm)) : frequency_axis(whole(cycle.frequencies));
}

Frame LibreVnaDevice::build_frame(Cycle const &cycle, WallTime finished, bool partial) {
  Frame frame;
  frame.stream = mode == Mode::vna ? "s_parameters" : "spectrum";
  frame.settings_sequence = cycle.sequence;
  frame.time_start = cycle.wall_started;
  frame.time = finished;
  auto const size = static_cast<std::size_t>(cycle.points);
  std::int64_t const arrived = cycle.part_start + (cycle.passes > 0 ? cycle.part_points : cycle.next_point);
  std::size_t const swept = partial ? std::min(static_cast<std::size_t>(arrived), size) : size;
  frame.x = frame_axis(cycle, partial);
  std::vector<std::uint32_t> counts = cycle.counts;
  counts.resize(size, 0);
  if(mode == Mode::vna) {
    std::vector<std::vector<std::complex<double>>> sums = cycle.sums;
    sums.resize(cycle.channels.size());
    for(auto &channel : sums) {
      channel.resize(size, {0.0, 0.0});
    }
    auto const means = mean_complex(sums, counts);
    auto hold = sparameter_hold;
    hold.resize(cycle.channels.size());
    for(std::size_t index = 0; index < cycle.channels.size(); ++index) {
      apply_trace_hold(cycle.settings.trace_mode, means.at(index), hold.at(index));
      auto shown = hold.at(index);
      std::ranges::fill(shown | std::views::drop(swept), std::complex<float>{std::numeric_limits<float>::quiet_NaN(), 0});
      frame.channels.push_back(Channel{.id = cycle.channels.at(index), .unit = "", .data = std::move(shown)});
    }
    if(!partial) {
      sparameter_hold = std::move(hold);
    }
  } else {
    std::vector<double> level_sums = cycle.level_sums;
    level_sums.resize(size, 0);
    auto const means = mean_per_point(level_sums, counts);
    auto hold = trace_hold; // on the linear levels
    auto const sweeps = hold.size() == size ? std::min(averaged_sweeps + 1, cycle.settings.average_count) : 1;
    if(cycle.settings.trace_mode == "average") {
      average_levels(means, sweeps, hold);
    } else {
      apply_trace_hold(cycle.settings.trace_mode, means, hold);
    }
    std::vector<float> levels;
    levels.reserve(size);
    for(std::size_t index = 0; index < size; ++index) {
      levels.push_back(index < swept ? to_dbm(hold.at(index)) : std::numeric_limits<float>::quiet_NaN());
    }
    if(!partial) {
      averaged_sweeps = sweeps;
      trace_hold = std::move(hold);
    }
    frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(levels)});
    if(cycle.settings.port2_trace) {
      // The plugin's trace modes apply to trace[1] only.
      std::vector<double> level2_sums = cycle.level2_sums;
      level2_sums.resize(size, 0);
      std::vector<float> levels2(size);
      std::ranges::transform(mean_per_point(level2_sums, counts), levels2.begin(), [](auto mean) { return to_dbm(static_cast<float>(mean)); });
      frame.channels.push_back(Channel{.id = "trace[2]", .unit = "dBm", .data = std::move(levels2)});
    }
  }
  frame.provenance = cycle.provenance;
  // The plugin corrects no errors; the analyzer applies its stored table only with the receiver correction bit.
  frame.uncalibrated = mode == Mode::vna || !cycle.settings.arc;
  frame.overload = flags.adc_overload;
  frame.complete = !partial && !cycle.lost;
  if(partial) {
    frame.swept = static_cast<std::uint32_t>(swept);
  } else if(!cycle.lost) {
    whole_axis = frame.x;
  }
  frame.gap = false;
  return frame;
}

Result<void> LibreVnaDevice::acquire(device::Sink &sink) {
  Current const guard{*this, &sink};
  if(schema_unannounced) {
    schema_unannounced = false;
    sink.schema_changed();
  }
  while(true) {
    switch(sink.stop_requested()) {
    case StopReason::close:
    case StopReason::cancel:
      pending.reset();
      return std::unexpected{stopped()};
    case StopReason::pause:
      return {};
    case StopReason::idle:
      if(pending.has_value() || flags.sweeping) {
        if(auto const done = set_idle(); !done.has_value()) {
          return done;
        }
        announce(sink);
      }
      return {};
    case StopReason::none:
      break;
    }
    if(mode == Mode::gen) {
      return read_pass(sink); // the generator mode delivers no frames
    }
    if(!pending.has_value()) {
      auto const begun = begin_cycle(sink);
      if(!begun.has_value()) {
        return std::unexpected{begun.error()};
      }
      if(!begun.value()) {
        return {};
      }
    }
    auto const finished = wait_for_cycle(sink);
    if(!finished.has_value()) {
      return std::unexpected{finished.error()};
    }
    if(!finished.value()) {
      continue; // a stop ended the wait; the top of the loop handles it
    }
    if(auto const done = finish_cycle(sink); !done.has_value()) {
      return done;
    }
  }
}

} // namespace rfbench::plugins::librevna
