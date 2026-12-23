// Acquire: one frame per acquisition cycle. The settings packet starts the device's sweep, the points accumulate by
// their point number, and the cycle ends after average_count passes with SetIdle and the frame.

#include "compute.hpp"
#include "librevna_internal.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

[[nodiscard]] double nan() { return std::numeric_limits<double>::quiet_NaN(); }

Error stopped() { return Error{.code = Code::cancelled, .message = "librevna: stopped", .id = ""}; }

// Grows the cycle's per-point arrays to `size`; the frequencies and times of a point that has not arrived are NaN.
void grow_cycle(Cycle &cycle, std::size_t size) {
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

} // namespace

void LibreVnaDevice::accumulate_datapoint(VnaDatapoint const &point, Cycle &cycle) {
  if(cycle.passes >= cycle.settings.average_count) {
    return; // the mean is over the cycle's passes; passes beyond it do not join
  }
  if(!std::cmp_less(point.point_num, cycle.points)) {
    cycle.lost = true;
    return;
  }
  auto const index = static_cast<std::size_t>(point.point_num);
  if(point.point_num != cycle.next_point) {
    cycle.lost = true;
  }
  cycle.next_point = static_cast<std::uint16_t>(point.point_num + 1);
  if(cycle.sums.empty()) {
    cycle.sums.resize(cycle.channels.size());
  }
  grow_cycle(cycle, index + 1);
  cycle.counts.at(index) += 1;
  cycle.frequencies.at(index) = static_cast<double>(point.frequency_or_us);
  cycle.power_dbm.at(index) = static_cast<double>(point.cdbm) / 100.0; // the excitation the firmware reports per point
  if(cycle.zero_span) {
    cycle.times_us.at(index) = static_cast<double>(point.frequency_or_us);
  }
  auto const values = sparameters_of(point, excited_ports(cycle.settings.sparameters));
  for(std::size_t channel = 0; channel < cycle.sums.size(); ++channel) {
    cycle.sums.at(channel).at(index) += values.at(channel);
  }
  if(point.point_num + 1 == cycle.points) {
    cycle.passes += 1;
    cycle.next_point = 0;
  }
}

void LibreVnaDevice::accumulate_result(SpectrumAnalyzerPoint const &point, Cycle &cycle) {
  if(cycle.passes >= cycle.settings.average_count) {
    return;
  }
  if(!std::cmp_less(point.point_num, cycle.points)) {
    cycle.lost = true;
    return;
  }
  auto const index = static_cast<std::size_t>(point.point_num);
  if(point.point_num != cycle.next_point) {
    cycle.lost = true;
  }
  cycle.next_point = static_cast<std::uint16_t>(point.point_num + 1);
  grow_cycle(cycle, index + 1);
  cycle.counts.at(index) += 1;
  cycle.frequencies.at(index) = static_cast<double>(point.frequency_or_us);
  if(cycle.zero_span) {
    cycle.times_us.at(index) = static_cast<double>(point.frequency_or_us);
  }
  cycle.level_sums.at(index) += point.levels.at(0);  // port 1, linear, the device's receiver correction applied
  cycle.level2_sums.at(index) += point.levels.at(1); // port 2, trace[2]
  if(point.point_num + 1 == cycle.points) {
    cycle.passes += 1;
    cycle.next_point = 0;
  }
}

bool LibreVnaDevice::acquisition_limit_reached() const { return continuous && acquisition_limit > 0 && frames_delivered >= acquisition_limit; }

void LibreVnaDevice::announce_sweeping(device::Sink &sink) {
  if(sweeping != told_sweeping) {
    told_sweeping = sweeping;
    sink.changed({{"sweeping", sweeping}}, settings_sequence);
  }
}

Result<bool> LibreVnaDevice::begin_cycle(device::Sink &sink) {
  if((!continuous && !armed) || acquisition_limit_reached()) {
    // Nothing starts a cycle: no arm, or the limit is reached — the device is idle by then (the cycle ended with
    // SetIdle) and acquire does its read passes; a write of the limit or `continuous`, a mode switch or an arm starts
    // the count over.
    announce_sweeping(sink);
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
  if(pending.has_value() || sweeping) {
    // A sweep a session left running is dropped, the stale datapoints are discarded.
    link->discard_input();
    if(auto const done = set_idle(); !done.has_value()) {
      pending.reset();
      sweeping = false;
      return done;
    }
    pending.reset();
    sweeping = false;
  }
  // The armed single sweep runs on the flow every sweep uses: the settings packet starts the sweep and the cycle ends
  // with SetIdle. The bench rejected the firmware's standby flow.
  Cycle cycle;
  cycle.started = steady_now();
  cycle.wall_started = std::chrono::system_clock::now();
  cycle.last_packet = cycle.started;
  cycle.last_progress = cycle.started;
  cycle.sequence = settings_sequence;
  cycle.settings = active();
  cycle.provenance = provenance_now();
  if(mode == Mode::vna) {
    cycle.channels = sparameter_channels(cycle.settings.sparameters);
  } else {
    cycle.channels = cycle.settings.port2_trace ? std::vector<std::string>{"trace[1]", "trace[2]"} : std::vector<std::string>{"trace[1]"};
  }
  // The firmware's zero-span rule: the edges equal and the two excitations equal (FW VNA.cpp:217); in a power sweep the
  // edges always are, so the rule is the power endpoints' equality.
  cycle.zero_span = cycle.settings.power_sweep ? cycle.settings.power_start_dbm == cycle.settings.power_stop_dbm
                                               : cycle.settings.start_hz == cycle.settings.stop_hz;
  cycle.points = cycle.settings.points;
  pending = std::move(cycle); // before the settings packet: its own datapoints join it
  if(auto const done = command(sweep_packet(), &sink); !done.has_value()) {
    pending.reset();
    return done;
  }
  sweeping = true;
  armed = false;
  announce_sweeping(sink);
  return {};
}

void LibreVnaDevice::report_progress(Cycle const &cycle, device::Sink &sink) {
  auto const points = static_cast<double>(cycle.points);
  auto const averages = static_cast<double>(std::max<std::int64_t>(cycle.settings.average_count, 1));
  auto const fraction =
      std::clamp((static_cast<double>(cycle.passes) * points + static_cast<double>(cycle.next_point)) / (averages * points), 0.0, 1.0);
  sink.report(fraction, "sweeping");
  // The first sweep of new settings grows on the screen; later sweeps replace the trace when they are complete.
  bool const first_sweep = mode == Mode::sa && trace_hold.empty() && !cycle.zero_span;
  if(first_sweep && (cycle.passes > 0 || cycle.next_point > 0)) {
    sink.frame(build_frame(cycle, std::chrono::system_clock::now(), true));
  }
}

Result<bool> LibreVnaDevice::wait_for_cycle(device::Sink &sink) {
  while(pending.has_value()) {
    Cycle &cycle = pending.value(); // only this function drops it below, and returns when it does
    if(cycle.passes >= cycle.settings.average_count) {
      return true; // the cycle's passes are all in
    }
    if(sink.stop_requested() != StopReason::none) {
      return false; // the caller's stop switch handles it; the cycle stays pending
    }
    auto const received = link->receive(link_slice);
    auto const now = steady_now();
    if(!received.has_value()) {
      pending.reset();
      sweeping = false;
      return std::unexpected{received.error()};
    }
    if(now - cycle.last_progress >= progress_interval) {
      cycle.last_progress = now;
      report_progress(cycle, sink);
    }
    if(received->has_value()) {
      cycle.last_packet = now;
      handle_packet(received->value(), &sink);
      continue;
    }
    if(now - cycle.last_packet >= options.stall_limit) {
      std::ignore = set_idle(); // best effort
      pending.reset();
      sweeping = false;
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
  sweeping = false;
  armed = false;
  if(auto const done = set_idle(); !done.has_value()) {
    // The device goes idle, the stimulus off; set_idle does not ask the caller's stop.
    return done;
  }
  sink.frame(build_frame(cycle, std::chrono::system_clock::now()));
  ++frames_delivered;
  if(!continuous || acquisition_limit_reached()) {
    announce_sweeping(sink); // no cycle follows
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
      handle_packet(received->value(), &sink);
    }
  }
  return {};
}

Frame LibreVnaDevice::build_frame(Cycle const &cycle, WallTime finished, bool partial) {
  Frame frame;
  frame.stream = mode == Mode::vna ? "s_parameters" : "spectrum";
  frame.settings_sequence = cycle.sequence;
  frame.time_start = cycle.wall_started;
  frame.time = finished;
  auto const size = static_cast<std::size_t>(cycle.points);
  std::vector<double> frequencies = cycle.frequencies;
  frequencies.resize(size, nan());
  std::vector<double> times = cycle.times_us;
  times.resize(size, nan());
  std::vector<double> powers = cycle.power_dbm;
  powers.resize(size, nan());
  // A power sweep's axis is the per-point excitation in dBm; a log sweep's frequencies do not lie on a grid, so
  // frequency_axis carries them as the device's list.
  if(partial) {
    // The frequencies of the points still to come are the window's: the device interpolates them linearly.
    frame.x = Axis{.points = Grid{.start = std::round(cycle.settings.start_hz),
                                  .stop = std::round(cycle.settings.stop_hz),
                                  .count = static_cast<std::uint32_t>(size)},
                   .unit = "Hz"};
  } else if(cycle.zero_span) {
    frame.x = time_axis(times);
  } else if(cycle.settings.power_sweep) {
    frame.x = power_axis(powers);
  } else {
    frame.x = frequency_axis(frequencies);
  }
  std::vector<std::uint32_t> counts = cycle.counts;
  counts.resize(size, 0);
  if(mode == Mode::vna) {
    std::vector<std::vector<std::complex<double>>> sums = cycle.sums;
    sums.resize(cycle.channels.size());
    for(auto &channel : sums) {
      channel.resize(size, {0.0, 0.0});
    }
    auto const means = mean_complex(sums, counts);
    sparameter_hold.resize(cycle.channels.size());
    for(std::size_t index = 0; index < cycle.channels.size(); ++index) {
      apply_trace_hold(cycle.settings.trace_mode, means.at(index), sparameter_hold.at(index));
      frame.channels.push_back(Channel{.id = cycle.channels.at(index), .unit = "", .data = sparameter_hold.at(index)});
    }
  } else {
    std::vector<double> level_sums = cycle.level_sums;
    level_sums.resize(size, 0);
    auto const means = mean_per_point(level_sums, counts);
    if(!partial) {
      apply_trace_hold(cycle.settings.trace_mode, means, trace_hold); // the hold lives on the linear levels
    }
    std::vector<float> levels;
    levels.reserve(size);
    for(std::size_t index = 0; index < size; ++index) {
      levels.push_back(to_dbm(partial ? static_cast<float>(means.at(index)) : trace_hold.at(index)));
    }
    frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(levels)});
    if(cycle.settings.port2_trace) {
      // `trace[2]` is written fresh: the plugin's hold modes apply to trace[1] only.
      std::vector<double> level2_sums = cycle.level2_sums;
      level2_sums.resize(size, 0);
      auto const means2 = mean_per_point(level2_sums, counts);
      std::vector<float> levels2;
      levels2.reserve(size);
      for(double const &mean : means2) {
        levels2.push_back(to_dbm(static_cast<float>(mean)));
      }
      frame.channels.push_back(Channel{.id = "trace[2]", .unit = "dBm", .data = std::move(levels2)});
    }
  }
  frame.provenance = cycle.provenance;
  // There is no error correction anywhere in the plugin; in the analyzer mode the frame is uncalibrated while the
  // receiver correction is off, because the device applies its stored table only with the bit.
  frame.uncalibrated = mode == Mode::vna || !cycle.settings.arc;
  frame.overload = adc_overload;
  frame.complete = !partial && !cycle.lost;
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
      sweeping = false;
      return std::unexpected{stopped()};
    case StopReason::pause:
      return {};
    case StopReason::idle:
      if(pending.has_value() || sweeping) {
        if(auto const done = set_idle(); !done.has_value()) {
          return done;
        }
        pending.reset();
        sweeping = false;
        announce_sweeping(sink);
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
