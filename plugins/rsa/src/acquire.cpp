// The acquire loop and the frames of the rsa plugin (doc/plugins/rsa.md §2f): one acquisition per
// SPECTRUM_AcquireTrace, the slice wait that a stop is seen within, and the frame the ready trace becomes.

#include "rsa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr int acquire_slice_ms = 40;      // SPECTRUM_WaitForTraceReady's timeout (§2f step 4)
constexpr auto acquire_timeout = 10min;  // a wait longer than this ends in Error{Code::timeout} (§2f step 4)
constexpr auto report_every = 250ms;     // the progress report of an acquiring acquire comes at most this often (§2f)
constexpr auto status_every = 10s;       // the status poll of the stopped device comes at most this often (§2f step 1)
constexpr double busy_margin_s = 2.0;    // a wait expected to last longer announces busy (§2f)
constexpr auto align_busy = 5s;          // the busy window announced for ALIGN_RunAlignment, which takes about 2 s (§2i)
constexpr std::uint16_t acq_status_mask = 0x33; // the acqDataStatus bits the frame reports (§2f)
// The estimate of an acquisition (§2f): the first after a settings change expects the base plus the rate per GHz of
// span; the later ones expect the last duration grown by the margin.
constexpr double first_estimate_base_s = 1.0;
constexpr double first_estimate_per_ghz_s = 3.0;
constexpr double estimate_span_hz = 1e9;
constexpr double estimate_growth = 1.2;
// The progress report of an acquisition never announces more than this fraction (§2f step 4).
constexpr double max_report_fraction = 0.99;
// A triggered acquisition still not ready this long after acquire entered and after its estimate is waiting for its
// trigger: acquire returns without a frame and the next call keeps waiting (device model §4.5, rsa.md §2f).
constexpr auto trigger_wait_slice = 1s;

} // namespace

// Waits for the pending acquisition in slices of acquire_slice_ms (§2f step 4): acquire reports progress and returns
// "stopped" on a stop request; read and run follow the busy rule and return Error{cancelled} on one.
Result<Wait> RsaDevice::wait_ready(Progress &progress, bool acquiring) {
  if (!pending.has_value()) {
    return Wait::ready; // every caller waits only for an acquisition it armed or found pending
  }
  Pending const &acquisition = *pending;
  auto const entered = clock.now();
  auto last_report = entered;
  auto const expected_end =
      acquisition.start + std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(acquisition.estimate_s));
  auto next_extension = std::max(expected_end,
                                 entered + std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(busy_margin_s)));
  if (!acquiring && std::chrono::duration<double>(expected_end - entered).count() > busy_margin_s) {
    progress.busy_until(expected_end, "waiting for an acquisition");
    busy_set = true;
  }
  for (;;) {
    StopReason const reason = progress.stop_requested();
    if (acquiring) {
      if (reason == StopReason::close) {
        return std::unexpected{Error{.code = Code::cancelled, .message = "closed during an acquisition", .id = {}}};
      }
      if (reason != StopReason::none) {
        return Wait::stopped;
      }
    } else if (reason != StopReason::none) {
      return std::unexpected{Error{.code = Code::cancelled, .message = "cancelled while waiting for an acquisition", .id = {}}};
    }
    bool ready = false;
    if (auto const checked = check("SPECTRUM_WaitForTraceReady", api.SPECTRUM_WaitForTraceReady(acquire_slice_ms, &ready)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    auto const now = clock.now();
    if (acquiring && now - last_report >= report_every) {
      if (read_back.trigger_mode == v::triggered && now >= expected_end) { // past its estimate a triggered sweep waits for the trigger
        progress.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger"); // as the fsh plugin reports it
      } else {
        progress.report(std::min(max_report_fraction, std::chrono::duration<double>(now - acquisition.start).count() / acquisition.estimate_s),
                        "acquiring");
      }
      last_report = now;
    }
    if (ready) {
      return Wait::ready;
    }
    if (acquiring && read_back.trigger_mode == v::triggered && now >= expected_end && now - entered >= trigger_wait_slice) {
      return Wait::waiting_for_trigger;
    }
    if (!acquiring && now >= next_extension) {
      next_extension = now + std::chrono::duration_cast<SteadyTime::duration>((now - acquisition.start) / 2);
      progress.busy_until(next_extension, "waiting for an acquisition");
      busy_set = true;
    }
    if (now - entered >= acquire_timeout) {
      return std::unexpected{Error{.code = Code::timeout, .message = "the acquisition did not finish within 10 minutes", .id = {}}};
    }
  }
}

// §2f step 2: the spectrum measurement is enabled and the device runs before an acquisition starts.
Result<void> RsaDevice::start_measurement() {
  if (!spectrum_enabled) {
    if (auto const checked = check("SPECTRUM_SetEnable", api.SPECTRUM_SetEnable(true)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    spectrum_enabled = true;
  }
  if (!running) {
    if (auto const checked = check("DEVICE_Run", api.DEVICE_Run()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = true;
  }
  return {};
}

// §2f step 3: one acquisition is armed when none is pending, with the grid, the provenance and the estimate its frame
// carries.
Result<void> RsaDevice::arm_acquisition() {
  if (pending.has_value()) {
    return {};
  }
  Pending acquisition;
  acquisition.time_start = std::chrono::system_clock::now();
  acquisition.start = clock.now();
  if (auto const checked = check("SPECTRUM_AcquireTrace", api.SPECTRUM_AcquireTrace()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  double const span = read_back.settings.actualStopFreq - read_back.settings.actualStartFreq;
  if (last_duration.has_value() && last_duration_sequence == settings_sequence) {
    acquisition.estimate_s = std::chrono::duration<double>(last_duration.value()).count() * estimate_growth;
  } else {
    acquisition.estimate_s = first_estimate_base_s + ((first_estimate_per_ghz_s * span) / estimate_span_hz);
  }
  acquisition.settings_sequence = settings_sequence;
  acquisition.grid = Grid{.start = read_back.settings.actualStartFreq,
                          .stop = read_back.settings.actualStopFreq,
                          .count = static_cast<std::uint32_t>(read_back.settings.traceLength)};
  acquisition.provenance = provenance_now();
  acquisition.traces = enabled_traces();
  acquisition.unit = name_of(units, read_back.settings.verticalUnit);
  pending = std::move(acquisition);
  return {};
}

// The traces of the stream (§2f): trace 1 and each enabled trace after it, in order.
std::vector<v::SpectrumTraces> RsaDevice::enabled_traces() const {
  std::vector<v::SpectrumTraces> out{v::SpectrumTrace1};
  if (read_back.trace_enabled[1]) {
    out.push_back(v::SpectrumTrace2);
  }
  if (read_back.trace_enabled[2]) {
    out.push_back(v::SpectrumTrace3);
  }
  return out;
}

// Reads the trace of the ready acquisition into a frame (§2f step 5).
Result<Frame> RsaDevice::take_trace(Pending acquisition) {
  last_duration = clock.now() - acquisition.start;
  last_duration_sequence = acquisition.settings_sequence;
  auto const points = static_cast<int>(acquisition.grid.count);
  std::vector<Channel> channels;
  for (v::SpectrumTraces const trace : acquisition.traces) { // a disabled trace is never read: it returns zeros (§3)
    std::vector<float> data(acquisition.grid.count);
    int out = 0;
    if (auto const checked = check("SPECTRUM_GetTrace", api.SPECTRUM_GetTrace(trace, points, data.data(), &out)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if (out != points) {
      return std::unexpected{Error{.code = Code::device_error,
                                   .message = "RSA SPECTRUM_GetTrace returned " + std::to_string(out) + " points, not " + std::to_string(points),
                                   .id = {}}};
    }
    channels.push_back(Channel{.id = "trace[" + std::to_string(trace + 1) + "]", .unit = acquisition.unit, .data = std::move(data)});
  }
  v::Spectrum_TraceInfo trace_info{};
  if (auto const checked = check("SPECTRUM_GetTraceInfo", api.SPECTRUM_GetTraceInfo(&trace_info)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  auto const status = static_cast<std::uint16_t>(trace_info.acqDataStatus & acq_status_mask);
  read_back.adc_overrange = (status & v::AcqDataStatus_ADC_OVERRANGE) != 0;
  read_back.ref_osc_unlock = (status & v::AcqDataStatus_REF_OSC_UNLOCK) != 0;
  read_back.low_supply = (status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) != 0;
  read_back.data_lost = (status & v::AcqDataStatus_ADC_DATA_LOST) != 0;
  if (auto const events = read_events(); !events.has_value()) {
    return std::unexpected{events.error()};
  }
  if ((status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) != 0 && !low_supply_logged) {
    low_supply_logged = true;
    host.log(Level::warning, "RSA reports a low supply voltage (power or USB)");
  }
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = acquisition.settings_sequence;
  frame.time_start = acquisition.time_start;
  frame.time = std::chrono::system_clock::now();
  frame.x = Axis{.points = acquisition.grid, .unit = "Hz"};
  frame.channels = std::move(channels);
  frame.provenance = acquisition.provenance;
  frame.info.emplace_back("acq_status", Value{static_cast<std::int64_t>(status)});
  frame.complete = true;
  frame.gap = (status & v::AcqDataStatus_ADC_DATA_LOST) != 0;
  frame.overload = (status & v::AcqDataStatus_ADC_OVERRANGE) != 0;
  frame.uncalibrated = (status & v::AcqDataStatus_REF_OSC_UNLOCK) != 0;
  if (!continuous) {
    armed = false;
  }
  return frame;
}

// The event status after a frame (§2f step 5): overrange, trigger and 1PPS, each the latest answer.
Result<void> RsaDevice::read_events() {
  for (auto const &[event, id, flag] : {std::tuple{v::DEVEVENT_OVERRANGE, "status.event_overrange", &read_back.event_overrange},
                                        std::tuple{v::DEVEVENT_TRIGGER, "status.event_trigger", &read_back.event_trigger},
                                        std::tuple{v::DEVEVENT_1PPS, "status.event_1pps", &read_back.event_1pps}}) {
    std::uint64_t timestamp = 0;
    if (auto const checked = check("DEVICE_GetEventStatus", api.DEVICE_GetEventStatus(event, flag, &timestamp), id); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  return {};
}

// Reports the acquisition flags that differ from what the sink last heard (§2f step 5); the settings sequence is not
// raised, the flags are no shapes_data.
void RsaDevice::report_acquisition_flags(Sink &sink) {
  Values now;
  Values changed;
  for (auto const [index, id] : enumerate(acquisition_flag_ids)) {
    now.emplace_back(id, value_of(id));
    if (!values_equal(acquisition_flags_reported[static_cast<std::size_t>(index)].second, now.back().second)) {
      changed.push_back(now.back());
    }
  }
  acquisition_flags_reported = std::move(now);
  if (!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
}

// Finishes a pending acquisition for read and run: the frame is held for the next acquire (§2f busy rule).
Result<void> RsaDevice::finish_pending(Progress &progress) {
  if (!pending.has_value()) {
    return {};
  }
  if (read_back.trigger_mode == v::triggered) {
    // A triggered acquisition may wait for ever: read and run end it instead, and the next acquire arms a new one.
    if (auto const checked = check("DEVICE_Stop", api.DEVICE_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = false;
    pending.reset();
    return {};
  }
  Pending &acquisition = *pending; // no call between the check and the move-out ends the pending acquisition
  busy_set = false;
  auto const waited = wait_ready(progress, false);
  if (!waited.has_value()) {
    return std::unexpected{waited.error()};
  }
  auto frame = take_trace(std::move(acquisition));
  pending.reset();
  if (!frame.has_value()) {
    return std::unexpected{frame.error()};
  }
  held_frame = std::move(frame.value());
  if (busy_set) {
    progress.not_busy();
    busy_set = false;
  }
  return {};
}

// The status values of the stopped device (the three status Gets, the receiver, its position and corrections, the
// reference time and the power status), polled every status_every and reported when one differs (§2f step 1).
Result<void> RsaDevice::poll_status(Sink &sink) {
  if (clock.now() - last_poll < status_every) {
    return {};
  }
  Values before;
  for (Parameter const &parameter : built_schema.parameters) {
    if ((groups_of(parameter.id) & poll_groups) != 0) {
      before.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  if (auto const refreshed = refresh(poll_groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  last_poll = clock.now();
  Values changed;
  for (auto const &[id, old_value] : before) {
    if (Value now = value_of(id); !values_equal(old_value, now)) {
      changed.emplace_back(id, std::move(now));
    }
  }
  if (!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
  return {};
}

Result<void> RsaDevice::acquire(Sink &sink) {
  for (;;) {
    if (held_frame.has_value()) {
      sink.frame(std::move(held_frame.value()));
      held_frame.reset();
      report_acquisition_flags(sink);
    }
    if (!pending.has_value()) {
      if (sink.stop_requested() != StopReason::none) {
        return {};
      }
      if (!continuous && !armed) {
        return poll_status(sink);
      }
    }
    if (auto const started = start_measurement(); !started.has_value()) {
      return std::unexpected{started.error()};
    }
    if (auto const armed_pending = arm_acquisition(); !armed_pending.has_value()) {
      return std::unexpected{armed_pending.error()};
    }
    auto const waited = wait_ready(sink, true);
    if (!waited.has_value()) {
      return std::unexpected{waited.error()};
    }
    if (waited.value() == Wait::stopped) {
      return {};
    }
    if (waited.value() == Wait::waiting_for_trigger) {
      return poll_status(sink); // responsive while it waits: no frame, the status values that are due (device model §4.5)
    }
    if (pending.has_value()) { // the ready wait ended the acquisition this loop armed or found pending
      auto frame = take_trace(std::move(pending.value()));
      pending.reset();
      if (!frame.has_value()) {
        return std::unexpected{frame.error()};
      }
      sink.frame(std::move(frame.value()));
      report_acquisition_flags(sink);
    }
  }
}

// The align action (§2i): the acquisition ends first as a write ends it, the library aligns while the device is deaf, and
// the status values are read again so status.alignment_needed follows.
Result<Values> RsaDevice::align(Progress &progress) {
  if (pending.has_value() || running) {
    if (auto const checked = check("DEVICE_Stop", api.DEVICE_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = false;
    pending.reset();
  }
  progress.busy_until(clock.now() + align_busy, "aligning the analyzer");
  auto const aligned = check("ALIGN_RunAlignment", api.ALIGN_RunAlignment());
  progress.not_busy();
  if (!aligned.has_value()) {
    return std::unexpected{aligned.error()};
  }
  if (auto const refreshed = refresh(status_groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  return Values{};
}

Result<Values> RsaDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  if (action == "align") {
    return align(progress);
  }
  if (action != "single_sweep") {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "rsa: unknown action " + action, .id = action}};
  }
  if (continuous) {
    return Values{};
  }
  if (auto const finished = finish_pending(progress); !finished.has_value()) {
    return std::unexpected{finished.error()};
  }
  armed = true;
  return Values{};
}

} // namespace rfbench::plugins::rsa
