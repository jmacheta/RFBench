// acquire: one frame per acquisition cycle (librevna.md §2d). The settings packet starts the device's sweep, the
// points accumulate by their point number, and the cycle ends after average_count passes with SetIdle and the frame.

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
  if (cycle.counts.size() < size) {
    cycle.counts.resize(size, 0);
  }
  if (cycle.level_sums.size() < size) {
    cycle.level_sums.resize(size, 0);
  }
  if (cycle.frequencies.size() < size) {
    cycle.frequencies.resize(size, nan());
  }
  if (cycle.times_us.size() < size) {
    cycle.times_us.resize(size, nan());
  }
  for (auto &channel : cycle.sums) {
    if (channel.size() < size) {
      channel.resize(size, {0.0, 0.0});
    }
  }
}

} // namespace

void LibreVnaDevice::accumulate_datapoint(VnaDatapoint const &point, Cycle &cycle) {
  if (cycle.passes >= cycle.settings.average_count) {
    return; // the mean is over the cycle's passes; passes beyond it do not join
  }
  if (!std::cmp_less(point.point_num, cycle.points)) {
    cycle.lost = true;
    return;
  }
  auto const index = static_cast<std::size_t>(point.point_num);
  if (point.point_num != cycle.next_point) {
    cycle.lost = true;
  }
  cycle.next_point = static_cast<std::uint16_t>(point.point_num + 1);
  if (cycle.sums.empty()) {
    cycle.sums.resize(cycle.channels.size());
  }
  grow_cycle(cycle, index + 1);
  cycle.counts.at(index) += 1;
  cycle.frequencies.at(index) = static_cast<double>(point.frequency_or_us);
  if (cycle.zero_span) {
    cycle.times_us.at(index) = static_cast<double>(point.frequency_or_us);
  }
  auto const values = sparameters_of(point, excited_ports(cycle.settings.sparameters));
  for (std::size_t channel = 0; channel < cycle.sums.size(); ++channel) {
    cycle.sums.at(channel).at(index) += values.at(channel);
  }
  if (point.point_num + 1 == cycle.points) {
    cycle.passes += 1;
    cycle.next_point = 0;
  }
}

void LibreVnaDevice::accumulate_result(SpectrumAnalyzerPoint const &point, Cycle &cycle) {
  if (cycle.passes >= cycle.settings.average_count) {
    return;
  }
  if (!std::cmp_less(point.point_num, cycle.points)) {
    cycle.lost = true;
    return;
  }
  auto const index = static_cast<std::size_t>(point.point_num);
  if (point.point_num != cycle.next_point) {
    cycle.lost = true;
  }
  cycle.next_point = static_cast<std::uint16_t>(point.point_num + 1);
  grow_cycle(cycle, index + 1);
  cycle.counts.at(index) += 1;
  cycle.frequencies.at(index) = static_cast<double>(point.frequency_or_us);
  if (cycle.zero_span) {
    cycle.times_us.at(index) = static_cast<double>(point.frequency_or_us);
  }
  cycle.level_sums.at(index) += point.levels.at(0); // port 1, linear, the device's receiver correction applied
  if (point.point_num + 1 == cycle.points) {
    cycle.passes += 1;
    cycle.next_point = 0;
  }
}

Result<void> LibreVnaDevice::start_cycle(device::Sink &sink) {
  if (pending.has_value() || sweeping) {
    // A sweep a session left running is dropped, the stale datapoints are discarded (librevna.md §2d).
    link->discard_input();
    if (auto const done = set_idle(); !done.has_value()) {
      pending.reset();
      sweeping = false;
      return done;
    }
    pending.reset();
    sweeping = false;
  }
  Cycle cycle;
  cycle.started = steady_now();
  cycle.wall_started = std::chrono::system_clock::now();
  cycle.last_packet = cycle.started;
  cycle.last_progress = cycle.started;
  cycle.sequence = settings_sequence;
  cycle.settings = active();
  cycle.provenance = provenance_now();
  cycle.channels = mode == Mode::vna ? sparameter_channels(cycle.settings.sparameters) : std::vector<std::string>{"trace[1]"};
  cycle.zero_span = cycle.settings.start_hz == cycle.settings.stop_hz;
  cycle.points = mode == Mode::vna ? cycle.settings.points : analyzer_points;
  pending = std::move(cycle); // before the settings packet: its own datapoints join it
  if (auto const done = command(sweep_packet(), &sink); !done.has_value()) {
    pending.reset();
    return done;
  }
  sweeping = true;
  armed = false;
  return {};
}

void LibreVnaDevice::report_progress(Cycle const &cycle, device::Sink &sink) {
  auto const points = static_cast<double>(cycle.points);
  auto const averages = static_cast<double>(std::max<std::int64_t>(cycle.settings.average_count, 1));
  auto const fraction =
      std::clamp((static_cast<double>(cycle.passes) * points + static_cast<double>(cycle.next_point)) / (averages * points), 0.0, 1.0);
  sink.report(fraction, "sweeping");
}

Result<bool> LibreVnaDevice::wait_for_cycle(device::Sink &sink) {
  while (pending.has_value()) {
    if (pending->passes >= pending->settings.average_count) {
      return true; // the cycle's passes are all in
    }
    if (sink.stop_requested() != StopReason::none) {
      return false; // the caller's stop switch handles it; the cycle stays pending
    }
    auto const received = link->receive(link_slice);
    auto const now = steady_now();
    if (!received.has_value()) {
      pending.reset();
      sweeping = false;
      return std::unexpected{received.error()};
    }
    if (received->has_value()) {
      pending->last_packet = now;
      handle_packet(received->value(), &sink);
      continue;
    }
    if (now - pending->last_packet >= options.stall_limit) {
      std::ignore = set_idle(); // best effort (librevna.md §2d)
      pending.reset();
      sweeping = false;
      return std::unexpected{Error{.code = Code::timeout, .message = "librevna: the sweep stalled", .id = ""}};
    }
    if (now - pending->last_progress >= progress_interval) {
      pending->last_progress = now;
      report_progress(pending.value(), sink);
    }
  }
  return false;
}

Result<void> LibreVnaDevice::finish_cycle(device::Sink &sink) {
  if (!pending.has_value()) {
    return {}; // wait_for_cycle delivers true only with a cycle in; the guard keeps the access checked
  }
  Cycle const cycle = std::move(pending.value());
  pending.reset();
  sweeping = false;
  armed = false;
  // The device goes idle, the stimulus off (librevna.md §2d); set_idle does not ask the caller's stop.
  if (auto const done = set_idle(); !done.has_value()) {
    return done;
  }
  sink.frame(build_frame(cycle, std::chrono::system_clock::now()));
  return {};
}

Result<void> LibreVnaDevice::read_pass(device::Sink &sink) {
  auto const deadline = steady_now() + read_pass_limit;
  while (steady_now() < deadline) {
    if (sink.stop_requested() != StopReason::none) {
      return {};
    }
    auto const received =
        link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady_now())));
    if (!received.has_value()) {
      return std::unexpected{received.error()};
    }
    if (received->has_value()) {
      handle_packet(received->value(), &sink);
    }
  }
  return {};
}

Frame LibreVnaDevice::build_frame(Cycle const &cycle, WallTime finished) {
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
  frame.x = cycle.zero_span ? time_axis(times) : frequency_axis(frequencies);
  std::vector<std::uint32_t> counts = cycle.counts;
  counts.resize(size, 0);
  if (mode == Mode::vna) {
    std::vector<std::vector<std::complex<double>>> sums = cycle.sums;
    sums.resize(cycle.channels.size());
    for (auto &channel : sums) {
      channel.resize(size, {0.0, 0.0});
    }
    auto const means = mean_complex(sums, counts);
    for (std::size_t index = 0; index < cycle.channels.size(); ++index) {
      std::vector<std::complex<float>> data;
      data.reserve(size);
      for (std::complex<double> const &value : means.at(index)) {
        data.emplace_back(static_cast<float>(std::real(value)), static_cast<float>(std::imag(value)));
      }
      frame.channels.push_back(Channel{.id = cycle.channels.at(index), .unit = "", .data = std::move(data)});
    }
  } else {
    std::vector<double> level_sums = cycle.level_sums;
    level_sums.resize(size, 0);
    auto const means = mean_per_point(level_sums, counts);
    apply_trace_hold(cycle.settings.trace_mode, means, trace_hold); // the hold lives on the linear levels (librevna.md §2e)
    std::vector<float> levels;
    levels.reserve(trace_hold.size());
    for (float const &held : trace_hold) {
      levels.push_back(to_dbm(held));
    }
    frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(levels)});
  }
  frame.provenance = cycle.provenance;
  frame.uncalibrated = mode == Mode::vna; // there is no error correction anywhere in the plugin until Q8
  frame.overload = adc_overload;
  frame.complete = !cycle.lost;
  frame.gap = false;
  return frame;
}

Result<void> LibreVnaDevice::acquire(device::Sink &sink) {
  Current const guard{*this, &sink};
  while (true) {
    switch (sink.stop_requested()) {
    case StopReason::close:
    case StopReason::cancel:
      pending.reset();
      sweeping = false;
      return std::unexpected{stopped()};
    case StopReason::pause:
      return {};
    case StopReason::idle:
      if (pending.has_value() || sweeping) {
        if (auto const done = set_idle(); !done.has_value()) {
          return done;
        }
        pending.reset();
        sweeping = false;
      }
      return {};
    case StopReason::none:
      break;
    }
    if (mode == Mode::gen) {
      return read_pass(sink); // the generator mode delivers no frames (librevna.md §2d)
    }
    if (!pending.has_value()) {
      if (!continuous && !armed) {
        return read_pass(sink);
      }
      if (auto const done = start_cycle(sink); !done.has_value()) {
        return done;
      }
    }
    auto const finished = wait_for_cycle(sink);
    if (!finished.has_value()) {
      return std::unexpected{finished.error()};
    }
    if (!finished.value()) {
      continue; // a stop ended the wait; the top of the loop handles it
    }
    if (auto const done = finish_cycle(sink); !done.has_value()) {
      return done;
    }
  }
}

} // namespace rfbench::plugins::librevna