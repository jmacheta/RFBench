// acquire: single sweeps, polled, one frame per sweep (librevna.md §2d).

#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr double uniform_tolerance_hz = 1.0; // a frequency list this close to a grid is one
constexpr std::size_t longest_quoted_reply = 80;

Error stopped() { return Error{.code = Code::cancelled, .message = "librevna: stopped", .id = ""}; }

bool is_uniform(std::vector<double> const &frequencies) {
  if (frequencies.size() < 2) {
    return true;
  }
  double const step = (frequencies.back() - frequencies.front()) / static_cast<double>(frequencies.size() - 1);
  return std::ranges::all_of(enumerate(frequencies), [&](auto const &entry) {
    return std::abs(std::get<1>(entry) - (frequencies.front() + (static_cast<double>(std::get<0>(entry)) * step))) <= uniform_tolerance_hz;
  });
}

} // namespace

Result<void> LibreVnaDevice::stop_sweep() {
  pending.reset();
  sweeping = false;
  if (mode == Mode::gen) {
    return {};
  }
  Current const no_abort{*this, nullptr}; // the stop is sent although the caller asked to stop
  return check(std::string{mode_prefix(mode)} + ":ACQ:STOP");
}

// What a sweep needs of the GUI: single sweep mode, so that the GUI stops on the last point and the trace is stable when it is read, and
// for the network analyzer a linear frequency axis.
Result<void> LibreVnaDevice::prepare_sweep() {
  bool &single = mode == Mode::vna ? gui_state.single_vna : gui_state.single_sa;
  if (!single) {
    if (auto const done = check(std::string{mode_prefix(mode)} + ":ACQ:SINGLE TRUE"); !done.has_value()) {
      return done;
    }
    single = true;
  }
  if (mode == Mode::vna && (upper(gui_state.sweep) != "FREQUENCY" || upper(gui_state.sweep_type) != "LIN")) {
    for (std::string_view const command : {"VNA:SWEEP FREQUENCY", "VNA:SWEEPTYPE LIN"}) {
      if (auto const done = check(command); !done.has_value()) {
        return done;
      }
    }
    gui_state.sweep = "FREQUENCY";
    gui_state.sweep_type = "LIN";
  }
  return {};
}

Result<void> LibreVnaDevice::start_sweep() {
  std::string const prefix{mode_prefix(mode)};
  if (fresh_session) { // a GUI that has run since before this session may not start the sweep a RUN asks for
    if (auto const stopped_first = check(prefix + ":ACQ:STOP"); !stopped_first.has_value()) {
      return stopped_first;
    }
    fresh_session = false;
  }
  if (auto const prepared = prepare_sweep(); !prepared.has_value()) {
    return prepared;
  }
  if (auto const done = check(std::string{mode_prefix(mode)} + ":ACQ:RUN"); !done.has_value()) {
    return done;
  }
  auto const now = std::chrono::steady_clock::now();
  pending = Pending{.started = now,
                    .wall_started = std::chrono::system_clock::now(),
                    .sequence = settings_sequence,
                    .settings = settings,
                    .provenance = provenance_now(),
                    .uncalibrated = mode == Mode::vna && upper(settings.calibration) == "NONE",
                    .channels = channels(),
                    .last_frequency_hz = -1,
                    .last_moved = now,
                    .last_progress = now,
                    .last_connection = now};
  sweeping = true;
  armed = false;
  return {};
}

void LibreVnaDevice::report_progress(Sink &sink, Pending &sweep) {
  std::string const prefix{mode_prefix(mode)};
  auto const frequency = ask_number(prefix + ":ACQ:FREQ?");
  auto const level = ask_number(prefix + ":ACQ:AVGLEV?");
  if (!frequency.has_value() || !level.has_value()) {
    return;
  }
  if (frequency.value() != sweep.last_frequency_hz) {
    sweep.last_frequency_hz = frequency.value();
    sweep.last_moved = std::chrono::steady_clock::now();
  }
  double const span = sweep.settings.stop_hz - sweep.settings.start_hz;
  double fraction = std::nan("");
  if (span > 0) {
    double const averages = static_cast<double>(std::max<std::int64_t>(sweep.settings.average_count, 1));
    fraction = std::clamp((level.value() + ((frequency.value() - sweep.settings.start_hz) / span)) / averages, 0.0, 1.0);
  }
  sink.report(fraction, "sweeping");
}

// A sweep that shows no start after the start limit is stopped and started once more.
Result<void> LibreVnaDevice::restart_if_not_started(Pending &sweep) {
  auto const now = std::chrono::steady_clock::now();
  if (sweep.restarted || sweep.last_frequency_hz > 0 || now - sweep.started < options.start_limit) {
    return {};
  }
  sweep.restarted = true;
  sweep.last_moved = now;
  std::string const prefix{mode_prefix(mode)};
  for (std::string const &command : {prefix + ":ACQ:STOP", prefix + ":ACQ:RUN"}) {
    if (auto const done = check(command); !done.has_value()) {
      return done;
    }
  }
  return {};
}

Result<bool> LibreVnaDevice::wait_for_sweep(Sink &sink) {
  std::string const prefix{mode_prefix(mode)};
  while (pending.has_value()) {
    auto const finished = ask_bool(prefix + ":ACQ:FIN?");
    if (!finished.has_value()) {
      if (finished.error().code == Code::cancelled) {
        return false;
      }
      return std::unexpected{finished.error()};
    }
    if (finished.value()) {
      return true;
    }
    if (!pending.has_value()) {
      return false;
    }
    Pending &sweep = pending.value();
    auto const now = std::chrono::steady_clock::now();
    if (now - sweep.last_progress >= progress_interval) {
      sweep.last_progress = now;
      report_progress(sink, sweep);
    }
    if (now - sweep.last_connection >= connection_interval) {
      sweep.last_connection = now;
      auto const connected = ask("DEV:CONN?");
      if (connected.has_value() && trim(connected.value()) == not_connected) {
        return std::unexpected{Error{.code = Code::disconnected, .message = "librevna: the LibreVNA is no longer connected", .id = ""}};
      }
    }
    if (auto const restarted = restart_if_not_started(sweep); !restarted.has_value()) {
      return std::unexpected{restarted.error()};
    }
    bool const zero_span = sweep.settings.stop_hz <= sweep.settings.start_hz;
    if (!zero_span && now - sweep.last_moved >= options.stall_limit) {
      std::ignore = stop_sweep();
      return std::unexpected{Error{.code = Code::timeout, .message = "librevna: the sweep stalled", .id = ""}};
    }
    if (!sleep_checked(poll_interval).has_value()) {
      return false;
    }
  }
  return false;
}

Frame LibreVnaDevice::build_frame(Pending const &sweep, std::vector<TracePoints> const &data, WallTime finished) const {
  Frame frame;
  frame.stream = mode == Mode::vna ? "s_parameters" : "spectrum";
  frame.settings_sequence = sweep.sequence;
  frame.time_start = sweep.wall_started;
  frame.time = finished;
  auto const &frequencies = data.front().frequency_hz;
  bool const zero_span = sweep.settings.stop_hz <= sweep.settings.start_hz;
  frame.x.unit = zero_span ? "s" : "Hz";
  if (is_uniform(frequencies)) {
    frame.x.points = Grid{.start = frequencies.front(), .stop = frequencies.back(), .count = static_cast<std::uint32_t>(frequencies.size())};
  } else {
    frame.x.points = frequencies;
  }
  for (auto const &[index, entry] : enumerate(sweep.channels)) {
    auto const &points = data.at(static_cast<std::size_t>(index));
    Channel channel{.id = entry.first, .unit = mode == Mode::vna ? "" : "dBm", .data = points.first};
    if (mode == Mode::vna) {
      std::vector<std::complex<float>> values;
      for (auto const &[position, real] : enumerate(points.first)) {
        values.emplace_back(real, points.second.at(static_cast<std::size_t>(position)));
      }
      channel.data = std::move(values);
    }
    frame.channels.push_back(std::move(channel));
  }
  frame.provenance = sweep.provenance;
  frame.uncalibrated = sweep.uncalibrated;
  frame.overload = adc_overload;
  return frame;
}

Result<void> LibreVnaDevice::deliver_sweep(Sink &sink) {
  if (!pending.has_value()) {
    return {};
  }
  Pending const sweep = pending.value();
  auto const finished = std::chrono::system_clock::now();
  std::string const prefix{mode_prefix(mode)};
  std::vector<TracePoints> data;
  for (auto const &[channel, trace] : sweep.channels) {
    auto const reply = ask(std::format("{}:TRAC:DATA? {}", prefix, trace));
    if (!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    auto points = parse_trace_data(reply.value(), mode == Mode::vna ? 3 : 2);
    if (!points.has_value() || points->frequency_hz.empty() || (!data.empty() && points->frequency_hz != data.front().frequency_hz)) {
      return std::unexpected{device_error("the trace '" + trace + "' answers '" + reply.value().substr(0, longest_quoted_reply) +
                                          "', not a list of points with one frequency list for every channel")};
    }
    data.push_back(std::move(points.value()));
  }
  auto const overload = ask_bool("DEV:STA:ADCOVER?");
  if (!overload.has_value()) {
    return std::unexpected{overload.error()};
  }
  adc_overload = overload.value();
  pending.reset();
  sweeping = false;
  sink.frame(build_frame(sweep, data, finished));
  return {};
}

Result<bool> LibreVnaDevice::poll_status(Sink &sink) {
  last_status = std::chrono::steady_clock::now();
  auto const reply = ask("DEV:MODE?");
  auto const unlocked = ask_bool("DEV:STA:UNLO?");
  auto const level = ask_bool("DEV:STA:UNLEV?");
  auto const connected = ask("DEV:CONN?");
  for (Error const *error : {reply.has_value() ? nullptr : &reply.error(), unlocked.has_value() ? nullptr : &unlocked.error(),
                             level.has_value() ? nullptr : &level.error(), connected.has_value() ? nullptr : &connected.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  if (trim(connected.value()) == not_connected) {
    return std::unexpected{Error{.code = Code::disconnected, .message = "librevna: the LibreVNA is no longer connected", .id = ""}};
  }
  auto const active = mode_from_command(trim(reply.value()));
  if (!active.has_value()) {
    return std::unexpected{device_error("the GUI reports the mode '" + reply.value() + "', which this plugin does not know")};
  }
  if (active.value() != mode) {
    pending.reset();
    sweeping = false;
    if (auto const done = read_mode_state(active.value()); !done.has_value()) {
      return std::unexpected{done.error()};
    }
    ++settings_sequence;
    sink.changed(Values{{"mode", std::string{mode_id(mode)}}}, settings_sequence);
    sink.schema_changed();
    return true;
  }
  Values changes;
  if (unlocked.value() != pll_unlocked) {
    pll_unlocked = unlocked.value();
    changes.emplace_back("status.pll_unlocked", pll_unlocked);
  }
  if (level.value() != level_error) {
    level_error = level.value();
    changes.emplace_back("status.level_error", level_error);
  }
  if (mode == Mode::vna) {
    auto const calibration = ask("VNA:CAL:ACTIVE?");
    if (!calibration.has_value()) {
      return std::unexpected{calibration.error()};
    }
    if (trim(calibration.value()) != settings.calibration) {
      settings.calibration = std::string{trim(calibration.value())};
      ++settings_sequence;
      changes.emplace_back("calibration.active", settings.calibration);
    }
  }
  if (!changes.empty()) {
    sink.changed(std::move(changes), settings_sequence);
  }
  return false;
}

// With nothing pending: polls the status when it is due and starts a sweep when one is wanted. True when acquire has nothing to wait for.
Result<bool> LibreVnaDevice::begin_sweep(Sink &sink) {
  if (std::chrono::steady_clock::now() - last_status >= options.status_interval) {
    auto const changed = poll_status(sink);
    if (!changed.has_value()) {
      return std::unexpected{changed.error()};
    }
    if (changed.value()) {
      return true;
    }
  }
  if (mode == Mode::gen || !(continuous || armed)) {
    return true;
  }
  if (auto const started = start_sweep(); !started.has_value()) {
    return std::unexpected{started.error()};
  }
  return false;
}

Result<void> LibreVnaDevice::acquire(Sink &sink) {
  Current const guard{*this, &sink};
  if (traces_changed) { // a read found traces the schema does not describe
    traces_changed = false;
    current_schema = build_schema(mode);
    sink.schema_changed();
    return {};
  }
  while (true) {
    switch (sink.stop_requested()) {
    case StopReason::close:
    case StopReason::cancel:
      return std::unexpected{stopped()};
    case StopReason::pause:
      return {};
    case StopReason::idle:
      return pending.has_value() || sweeping ? stop_sweep() : Result<void>{};
    case StopReason::none:
      break;
    }
    if (!pending.has_value()) {
      auto const nothing_to_wait_for = begin_sweep(sink);
      if (!nothing_to_wait_for.has_value()) {
        return std::unexpected{nothing_to_wait_for.error()};
      }
      if (nothing_to_wait_for.value()) {
        return {};
      }
    }
    auto const finished = wait_for_sweep(sink);
    if (!finished.has_value()) {
      pending.reset();
      sweeping = false;
      return std::unexpected{finished.error()};
    }
    if (finished.value()) {
      if (auto const delivered = deliver_sweep(sink); !delivered.has_value()) {
        if (delivered.error().code == Code::cancelled) {
          continue; // the sweep stays pending and the stop reason is handled at the top
        }
        pending.reset();
        sweeping = false;
        return delivered;
      }
    }
  }
}

} // namespace rfbench::plugins::librevna
