// The acquire loop and the frames of the rsa plugin (doc/plugins/rsa.md §2f): one acquisition per
// SPECTRUM_AcquireTrace, the slice wait that a stop is seen within, and the frame the ready trace becomes.

#include "rsa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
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
// The status bits of an IQ block the frame reports (rsa.md §4 IQ mode): the six non-sticky bits, 0x3F.
constexpr std::uint32_t stream_status_mask = 0x3F;

// The first estimate of a zero-span block: its length plus the filter's settling and the transfer (bench: 10 to 130 ms).
constexpr double zero_span_overhead_s = 0.5;
constexpr double watt_to_dbm_offset = 30.0;
constexpr double iq_power_divisor = 2.0 * iq_load_ohm; // W = (I^2 + Q^2) / (2 R) for peak-amplitude I and Q

/**
 * Reduces one group of a zero-span block to a level in the vertical unit (rsa.md §4 zero span); the power of each sample
 * is computed here from the group's interleaved I, Q pairs.
 *
 * @param group the interleaved I, Q samples of the group, at least one pair
 * @param detector how the powers of the group become one level
 * @param unit the vertical unit of the level
 *
 * @return the level of the group in the unit
 */
float reduce_group(std::span<float const> group, v::SpectrumDetectors detector, v::SpectrumVerticalUnits unit) {
  std::size_t const count = group.size() / 2;
  auto const watts = iota(std::size_t{0}, count) | std::views::transform([&](std::size_t sample) {
                       double const i_sample = group[2 * sample];
                       double const q_sample = group[(2 * sample) + 1];
                       return ((i_sample * i_sample) + (q_sample * q_sample)) / iq_power_divisor;
                     });
  double power = *watts.begin(); // sample: the first of the group
  if (detector == v::SpectrumDetector_PosPeak) {
    power = *std::ranges::max_element(watts);
  } else if (detector == v::SpectrumDetector_NegPeak) {
    power = *std::ranges::min_element(watts);
  } else if (detector == v::SpectrumDetector_AverageVRMS) {
    power = std::ranges::fold_left(watts, 0.0, std::plus<>{}) / static_cast<double>(count);
  }
  constexpr double floor_w = 1e-30; // the log of an exact zero
  return static_cast<float>(from_dbm((10.0 * std::log10(std::max(power, floor_w))) + watt_to_dbm_offset, unit));
}

// The 250 ms progress report: past its estimate a triggered sweep waits for the trigger, as the fsh plugin reports it.
void report_wait(Progress &progress, bool waiting_for_trigger, double fraction) {
  if (waiting_for_trigger) {
    progress.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
  } else {
    progress.report(std::min(max_report_fraction, fraction), "acquiring");
  }
}

// What a stop request does to a wait: acquire ends with "stopped" (a close is an error), read and run end with cancelled.
std::optional<Result<Wait>> stop_outcome(StopReason reason, bool acquiring) {
  if (reason == StopReason::none) {
    return std::nullopt;
  }
  if (!acquiring) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "cancelled while waiting for an acquisition", .id = {}}};
  }
  if (reason == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "closed during an acquisition", .id = {}}};
  }
  return Wait::stopped;
}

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
    if (auto const stopped = stop_outcome(progress.stop_requested(), acquiring); stopped.has_value()) {
      return *stopped;
    }
    bool ready = false;
    auto const waited = acquisition.zero_span ? check("IQBLK_WaitForIQDataReady", api.IQBLK_WaitForIQDataReady(acquire_slice_ms, &ready))
                                              : check("SPECTRUM_WaitForTraceReady", api.SPECTRUM_WaitForTraceReady(acquire_slice_ms, &ready));
    if (!waited.has_value()) {
      return std::unexpected{waited.error()};
    }
    auto const now = clock.now();
    if (acquiring && now - last_report >= report_every) {
      report_wait(progress, read_back.trigger_mode == v::triggered && now >= expected_end,
                  std::chrono::duration<double>(now - acquisition.start).count() / acquisition.estimate_s);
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
  if (zero_span == spectrum_enabled || (zero_span && !spectrum_set)) { // zero span needs it off (also once after open), the spectrum on
    if (auto const checked = check("SPECTRUM_SetEnable", api.SPECTRUM_SetEnable(!zero_span)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    spectrum_enabled = !zero_span;
    spectrum_set = true;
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
  acquisition.zero_span = zero_span;
  auto const started = zero_span ? check("IQBLK_AcquireIQData", api.IQBLK_AcquireIQData()) : check("SPECTRUM_AcquireTrace", api.SPECTRUM_AcquireTrace());
  if (!started.has_value()) {
    return std::unexpected{started.error()};
  }
  double const span = read_back.settings.actualStopFreq - read_back.settings.actualStartFreq;
  double const block_s = zero_span ? static_cast<double>(read_back.iq_length) / read_back.iq_rate_hz : 0.0;
  if (last_duration.has_value() && last_duration_sequence == settings_sequence) {
    acquisition.estimate_s = std::chrono::duration<double>(last_duration.value()).count() * estimate_growth;
  } else if (zero_span) {
    acquisition.estimate_s = block_s + zero_span_overhead_s;
  } else {
    acquisition.estimate_s = first_estimate_base_s + ((first_estimate_per_ghz_s * span) / estimate_span_hz);
  }
  acquisition.settings_sequence = settings_sequence;
  if (zero_span) { // the block's samples are reduced to the points: x is time from 0 to the block's length (device model §6)
    acquisition.iq_length = read_back.iq_length;
    acquisition.grid = Grid{.start = 0.0,
                            .stop = block_s,
                            .count = static_cast<std::uint32_t>(std::min<std::int64_t>(read_back.settings.traceLength, read_back.iq_length))};
  } else {
    acquisition.grid = Grid{.start = read_back.settings.actualStartFreq,
                            .stop = read_back.settings.actualStopFreq,
                            .count = static_cast<std::uint32_t>(read_back.settings.traceLength)};
  }
  acquisition.detectors = read_back.trace_detector;
  acquisition.vertical_unit = read_back.settings.verticalUnit;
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

// Reads the traces of the ready spectrum acquisition and the status bits of its trace info (§2f step 5).
Result<std::vector<Channel>> RsaDevice::read_spectrum_channels(Pending const &acquisition, std::uint16_t &status) {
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
  status = static_cast<std::uint16_t>(trace_info.acqDataStatus & acq_status_mask);
  return channels;
}

/**
 * Reads the ready IQ block of a zero-span acquisition (rsa.md §4): the samples are grouped into the grid's points and each
 * enabled trace reduces a group with its own detector. The block's status bits map onto the flags of a spectrum frame.
 *
 * @param acquisition the pending acquisition: block length, grid, detectors, unit
 * @param status receives the acqDataStatus bits the block maps to
 *
 * @return the channels of the enabled traces, or the Error of the failing vendor call
 */
Result<std::vector<Channel>> RsaDevice::read_iq_channels(Pending const &acquisition, std::uint16_t &status) {
  auto const length = static_cast<std::size_t>(acquisition.iq_length);
  std::vector<float> samples(2 * length);
  int out = 0;
  if (auto const checked = check("IQBLK_GetIQData", api.IQBLK_GetIQData(samples.data(), &out, acquisition.iq_length)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  v::IQBLK_ACQINFO info{};
  if (auto const checked = check("IQBLK_GetIQAcqInfo", api.IQBLK_GetIQAcqInfo(&info)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (auto const checked = check("IQBLK_FinishedIQData", api.IQBLK_FinishedIQData()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if (out != acquisition.iq_length) {
    return std::unexpected{Error{.code = Code::device_error,
                                 .message = "RSA IQBLK_GetIQData returned " + std::to_string(out) + " samples, not " + std::to_string(acquisition.iq_length),
                                 .id = {}}};
  }
  status = 0;
  if ((info.acqStatus & v::IQBLK_STATUS_INPUT_OVERRANGE) != 0) {
    status |= v::AcqDataStatus_ADC_OVERRANGE;
  }
  if ((info.acqStatus & v::IQBLK_STATUS_FREQREF_UNLOCKED) != 0) {
    status |= v::AcqDataStatus_REF_OSC_UNLOCK;
  }
  if ((info.acqStatus & (v::IQBLK_STATUS_ACQ_SYS_ERROR | v::IQBLK_STATUS_DATA_XFER_ERROR)) != 0) {
    status |= v::AcqDataStatus_ADC_DATA_LOST;
  }
  std::vector<Channel> channels;
  std::size_t const points = acquisition.grid.count;
  for (v::SpectrumTraces const trace : acquisition.traces) {
    std::vector<float> data(points);
    for (auto const point : iota(std::size_t{0}, points)) {
      std::size_t const begin = point * length / points;
      std::size_t const end = (point + 1) * length / points; // points <= length: every group holds at least one sample
      data[point] = reduce_group(std::span<float const>{samples}.subspan(2 * begin, 2 * (end - begin)), acquisition.detectors[static_cast<std::size_t>(trace)],
                                 acquisition.vertical_unit);
    }
    channels.push_back(Channel{.id = "trace[" + std::to_string(trace + 1) + "]", .unit = acquisition.unit, .data = std::move(data)});
  }
  return channels;
}

// Reads the trace of the ready acquisition into a frame (§2f step 5).
Result<Frame> RsaDevice::take_trace(Pending acquisition) {
  last_duration = clock.now() - acquisition.start;
  last_duration_sequence = acquisition.settings_sequence;
  std::uint16_t status = 0;
  auto channels = acquisition.zero_span ? read_iq_channels(acquisition, status) : read_spectrum_channels(acquisition, status);
  if (!channels.has_value()) {
    return std::unexpected{channels.error()};
  }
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
  frame.x = Axis{.points = acquisition.grid, .unit = acquisition.zero_span ? "s" : "Hz"};
  frame.channels = std::move(channels.value());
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

// Ends what the device is doing before a vendor call that needs it idle: the IQ stream, then the run and its pending acquisition.
Result<void> RsaDevice::stop_run() {
  if (streaming) {
    if (auto const checked = check("IQSTREAM_Stop", api.IQSTREAM_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    streaming = false;
  }
  if (pending.has_value() || running) {
    if (auto const checked = check("DEVICE_Stop", api.DEVICE_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = false;
    pending.reset();
  }
  return {};
}

/**
 * Starts the IQ stream (rsa.md §4 IQ mode): the spectrum measurement is switched off (once after open even when the plugin
 * believes it is off, the library aborts the process on IQ with it on), the device runs, and the library delivers blocks of
 * CF32 samples to the client until IQSTREAM_Stop.
 *
 * @return nothing, or the Error of the first failing vendor call
 */
Result<void> RsaDevice::start_stream() {
  if (spectrum_enabled || !spectrum_set) {
    if (auto const checked = check("SPECTRUM_SetEnable", api.SPECTRUM_SetEnable(false)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    spectrum_enabled = false;
    spectrum_set = true;
  }
  if (!running) {
    if (auto const checked = check("DEVICE_Run", api.DEVICE_Run()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = true;
  }
  if (!streaming) {
    if (auto const checked = check("IQSTREAM_SetOutputConfiguration", api.IQSTREAM_SetOutputConfiguration(v::IQSOD_CLIENT, v::IQSODT_SINGLE));
        !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    api.IQSTREAM_ClearAcqStatus();
    if (auto const checked = check("IQSTREAM_Start", api.IQSTREAM_Start()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    streaming = true;
  }
  return {};
}

/**
 * Stops the IQ stream when it runs; the device keeps running.
 *
 * @return nothing, or the Error of IQSTREAM_Stop
 */
Result<void> RsaDevice::stop_stream() {
  if (!streaming) {
    return {};
  }
  if (auto const checked = check("IQSTREAM_Stop", api.IQSTREAM_Stop()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  streaming = false;
  return {};
}

/**
 * The end of an IQ run on a stop request (device model §4.5): close ends it with the cancellation, idle stops the hardware
 * stream, pause leaves the stream running so the next block carries the gap of the samples lost meanwhile.
 *
 * @param stop the stop request, not none
 *
 * @return nothing, or the cancellation of a close, or the Error of IQSTREAM_Stop
 */
Result<void> RsaDevice::finish_stream(StopReason stop) {
  if (stop == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "closed during the IQ stream", .id = {}}};
  }
  if (stop == StopReason::idle) {
    return stop_stream();
  }
  return {};
}

/**
 * The IQ mode's acquire (rsa.md §4 IQ mode): one frame per block the library delivers, `x` in s from the first block of the
 * settings sequence by the blocks' timestamps, until a stop request ends the run.
 *
 * @param sink receives the frames and the changed values, and tells the stop request
 *
 * @return nothing when a pause or idle ended the run, the cancellation on close, or the Error of the failing vendor call
 */
Result<void> RsaDevice::acquire_stream(Sink &sink) {
  if (StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
    return finish_stream(stop);
  }
  if (auto const started = start_stream(); !started.has_value()) {
    return std::unexpected{started.error()};
  }
  int block = 0;
  if (auto const checked = check("IQSTREAM_GetIQDataBufferSize", api.IQSTREAM_GetIQDataBufferSize(&block)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  std::vector<float> samples(2 * static_cast<std::size_t>(block));
  auto const sequence = settings_sequence;
  Values const provenance = provenance_now();
  double const rate = read_back.stream_rate_hz;
  auto last_block = clock.now();
  for (;;) {
    if (StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      return finish_stream(stop);
    }
    bool ready = false;
    if (auto const checked = check("IQSTREAM_WaitForIQDataReady", api.IQSTREAM_WaitForIQDataReady(acquire_slice_ms, &ready)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if (!ready) {
      if (clock.now() - last_block >= acquire_timeout) {
        return std::unexpected{Error{.code = Code::timeout, .message = "the IQ stream delivered no block within 10 minutes", .id = {}}};
      }
      continue;
    }
    last_block = clock.now();
    int length = 0;
    v::IQSTRMIQINFO info{};
    if (auto const checked = check("IQSTREAM_GetIQData", api.IQSTREAM_GetIQData(samples.data(), &length, &info)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if (!stream_origin_set || stream_origin_sequence != sequence) {
      stream_origin_ticks = info.timestamp;
      stream_origin_sequence = sequence;
      stream_origin_set = true;
    }
    auto const count = static_cast<std::size_t>(std::clamp(length, 0, block));
    std::uint32_t const status = info.acqStatus & stream_status_mask;
    Frame frame;
    frame.stream = "rx";
    frame.settings_sequence = sequence;
    double const start = static_cast<double>(info.timestamp - stream_origin_ticks) / stream_tick_hz;
    double const duration = static_cast<double>(count) / rate;
    frame.x = Axis{.points = Grid{.start = start, .stop = start + duration, .count = static_cast<std::uint32_t>(count)}, .unit = "s"};
    frame.time = std::chrono::system_clock::now();
    frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(duration));
    std::vector<std::complex<float>> data(count);
    std::memcpy(data.data(), samples.data(), count * sizeof(std::complex<float>));
    frame.channels.push_back(Channel{.id = "rx[1]", .unit = "V", .data = std::move(data)});
    frame.provenance = provenance;
    frame.info.emplace_back("acq_status", Value{static_cast<std::int64_t>(status)});
    frame.complete = true;
    frame.gap = (status & (v::IQSTRM_STATUS_XFER_DISCONTINUITY | v::IQSTRM_STATUS_IBUFFOVFLOW | v::IQSTRM_STATUS_OBUFFOVFLOW)) != 0;
    frame.overload = (status & v::IQSTRM_STATUS_OVERRANGE) != 0;
    read_back.adc_overrange = frame.overload;
    read_back.data_lost = frame.gap;
    sink.frame(std::move(frame));
    report_acquisition_flags(sink);
  }
}

Result<void> RsaDevice::acquire(Sink &sink) {
  if (iq_mode) {
    return acquire_stream(sink);
  }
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
  if (auto const stopped = stop_run(); !stopped.has_value()) {
    return std::unexpected{stopped.error()};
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
  if (action != "single_sweep" || iq_mode) {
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
