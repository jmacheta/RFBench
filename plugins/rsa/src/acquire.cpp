#include "rsa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr int acquire_slice_ms = 40;            // SPECTRUM_WaitForTraceReady's timeout
constexpr auto acquire_timeout = 10min;         // a longer wait ends in Code::timeout
constexpr auto report_every = 250ms;            // the progress report of an acquiring acquire comes at most this often
constexpr auto status_every = 10s;              // the status poll of the stopped device comes at most this often
constexpr double busy_margin_s = 2.0;           // a wait expected to last longer announces busy
constexpr auto align_busy = 5s;                 // ALIGN_RunAlignment takes about 2 s
constexpr std::uint16_t acq_status_mask = 0x33; // the acqDataStatus bits the frame reports
// After a settings change the base plus the rate per GHz of span; later the last duration grown by the margin.
constexpr double first_estimate_base_s = 1.0;
constexpr double first_estimate_per_ghz_s = 3.0;
constexpr double estimate_span_hz = 1e9;
constexpr double estimate_growth = 1.2;
constexpr double max_report_fraction = 0.99;
// Still not ready this long after its estimate, a triggered acquisition waits for its trigger: acquire returns without a frame.
constexpr auto trigger_wait_slice = 1s;
// The six non-sticky bits.
constexpr std::uint32_t stream_status_mask = 0x3F;

// The filter's settling and the transfer (bench: 10 to 130 ms).
constexpr double zero_span_overhead_s = 0.5;
constexpr double watt_to_dbm_offset = 30.0;
constexpr double iq_power_divisor = 2.0 * iq_load_ohm; // W = (I^2 + Q^2) / (2 R) for peak-amplitude I and Q

// Interleaved I, Q samples.
float reduce_group(std::span<float const> group, v::SpectrumDetectors detector, v::SpectrumVerticalUnits unit)
    RFBENCH_PRE(group.size() >= 2 && group.size() % 2 == 0) {
  std::size_t const count = group.size() / 2;
  auto const watts = iota(std::size_t{0}, count) | std::views::transform([&](std::size_t sample) {
                       double const i_sample = group[2 * sample];
                       double const q_sample = group[(2 * sample) + 1];
                       return ((i_sample * i_sample) + (q_sample * q_sample)) / iq_power_divisor;
                     });
  double power = *watts.begin(); // sample: the first of the group
  if(detector == v::SpectrumDetector_PosPeak) {
    power = *std::ranges::max_element(watts);
  } else if(detector == v::SpectrumDetector_NegPeak) {
    power = *std::ranges::min_element(watts);
  } else if(detector == v::SpectrumDetector_AverageVRMS) {
    power = std::ranges::fold_left(watts, 0.0, std::plus<>{}) / static_cast<double>(count);
  }
  constexpr double floor_w = 1e-30; // the log of an exact zero
  return static_cast<float>(from_dbm((10.0 * std::log10(std::max(power, floor_w))) + watt_to_dbm_offset, unit));
}

void report_wait(Progress &progress, bool waiting_for_trigger, double fraction) {
  if(waiting_for_trigger) {
    progress.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
  } else {
    progress.report(std::min(max_report_fraction, fraction), "acquiring");
  }
}

// Acquire ends with "stopped" (a close is an error), read and run end with cancelled.
std::optional<Result<Wait>> stop_outcome(StopReason reason, bool acquiring) {
  if(reason == StopReason::none) {
    return std::nullopt;
  }
  if(!acquiring) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "cancelled while waiting for an acquisition", .id = {}}};
  }
  if(reason == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "closed during an acquisition", .id = {}}};
  }
  return Wait::stopped;
}

} // namespace

// In slices of acquire_slice_ms.
Result<Wait> RsaDevice::wait_ready(Progress &progress, bool acquiring) {
  if(!pending.has_value()) {
    return Wait::ready; // every caller waits only for an acquisition it armed or found pending
  }
  Pending const &acquisition = *pending;
  RFBENCH_ASSERT(acquisition.estimate_s >= 0);
  auto const entered = clock.now();
  auto last_report = entered;
  auto const expected_end =
      acquisition.start + std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(acquisition.estimate_s));
  auto next_extension =
      std::max(expected_end, entered + std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(busy_margin_s)));
  if(!acquiring && std::chrono::duration<double>(expected_end - entered).count() > busy_margin_s) {
    progress.busy_until(expected_end, "waiting for an acquisition");
    busy_set = true;
  }
  for(;;) {
    if(auto const stopped = stop_outcome(progress.stop_requested(), acquiring); stopped.has_value()) {
      return *stopped;
    }
    bool ready = false;
    auto const waited = acquisition.zero_span ? check("IQBLK_WaitForIQDataReady", api.IQBLK_WaitForIQDataReady(acquire_slice_ms, &ready))
                                              : check("SPECTRUM_WaitForTraceReady", api.SPECTRUM_WaitForTraceReady(acquire_slice_ms, &ready));
    if(!waited.has_value()) {
      return std::unexpected{waited.error()};
    }
    auto const now = clock.now();
    if(acquiring && now - last_report >= report_every) {
      report_wait(progress, read_back.trigger_mode == v::triggered && now >= expected_end,
                  std::chrono::duration<double>(now - acquisition.start).count() / acquisition.estimate_s);
      last_report = now;
    }
    if(ready) {
      return Wait::ready;
    }
    if(acquiring && read_back.trigger_mode == v::triggered && now >= expected_end && now - entered >= trigger_wait_slice) {
      return Wait::waiting_for_trigger;
    }
    if(!acquiring && now >= next_extension) {
      next_extension = now + std::chrono::duration_cast<SteadyTime::duration>((now - acquisition.start) / 2);
      progress.busy_until(next_extension, "waiting for an acquisition");
      busy_set = true;
    }
    if(now - entered >= acquire_timeout) {
      return std::unexpected{Error{.code = Code::timeout, .message = "the acquisition did not finish within 10 minutes", .id = {}}};
    }
  }
}

Result<void> RsaDevice::start_measurement() {
  if(zero_span == spectrum_enabled || (zero_span && !spectrum_set)) { // zero span needs it off (also once after open), the spectrum on
    if(auto const checked = check("SPECTRUM_SetEnable", api.SPECTRUM_SetEnable(!zero_span)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    spectrum_enabled = !zero_span;
    spectrum_set = true;
  }
  if(!running) {
    if(auto const checked = check("DEVICE_Run", api.DEVICE_Run()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = true;
  }
  return {};
}

Result<void> RsaDevice::arm_acquisition() {
  if(pending.has_value()) {
    return {};
  }
  Pending acquisition;
  acquisition.time_start = std::chrono::system_clock::now();
  acquisition.start = clock.now();
  acquisition.zero_span = zero_span;
  auto const started =
      zero_span ? check("IQBLK_AcquireIQData", api.IQBLK_AcquireIQData()) : check("SPECTRUM_AcquireTrace", api.SPECTRUM_AcquireTrace());
  if(!started.has_value()) {
    return std::unexpected{started.error()};
  }
  double const span = read_back.settings.actualStopFreq - read_back.settings.actualStartFreq;
  double const block_s = zero_span ? static_cast<double>(read_back.iq_length) / read_back.iq_rate_hz : 0.0;
  if(last_duration.has_value() && last_duration_sequence == settings_sequence) {
    acquisition.estimate_s = std::chrono::duration<double>(last_duration.value()).count() * estimate_growth;
  } else if(zero_span) {
    acquisition.estimate_s = block_s + zero_span_overhead_s;
  } else {
    acquisition.estimate_s = first_estimate_base_s + ((first_estimate_per_ghz_s * span) / estimate_span_hz);
  }
  acquisition.settings_sequence = settings_sequence;
  if(zero_span) { // the block's samples are reduced to the points: x is time from 0 to the block's length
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

// Trace 1 and each enabled trace after it, in order.
std::vector<v::SpectrumTraces> RsaDevice::enabled_traces() const {
  std::vector<v::SpectrumTraces> out{v::SpectrumTrace1};
  if(read_back.trace_enabled[1]) {
    out.push_back(v::SpectrumTrace2);
  }
  if(read_back.trace_enabled[2]) {
    out.push_back(v::SpectrumTrace3);
  }
  return out;
}

Result<std::vector<Channel>> RsaDevice::read_spectrum_channels(Pending const &acquisition, std::uint16_t &status) {
  auto const points = static_cast<int>(acquisition.grid.count);
  std::vector<Channel> channels;
  for(v::SpectrumTraces const trace : acquisition.traces) { // a disabled trace is never read: it returns zeros
    std::vector<float> data(acquisition.grid.count);
    int out = 0;
    if(auto const checked = check("SPECTRUM_GetTrace", api.SPECTRUM_GetTrace(trace, points, data.data(), &out)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if(out != points) {
      return std::unexpected{Error{.code = Code::device_error,
                                   .message = "RSA SPECTRUM_GetTrace returned " + std::to_string(out) + " points, not " + std::to_string(points),
                                   .id = {}}};
    }
    channels.push_back(Channel{.id = "trace[" + std::to_string(trace + 1) + "]", .unit = acquisition.unit, .data = std::move(data)});
  }
  v::Spectrum_TraceInfo trace_info{};
  if(auto const checked = check("SPECTRUM_GetTraceInfo", api.SPECTRUM_GetTraceInfo(&trace_info)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  status = static_cast<std::uint16_t>(trace_info.acqDataStatus & acq_status_mask);
  return channels;
}

/** Each enabled trace reduces a group with its own detector; the block's status bits map onto the flags of a spectrum frame. */
Result<std::vector<Channel>> RsaDevice::read_iq_channels(Pending const &acquisition, std::uint16_t &status) {
  auto const length = static_cast<std::size_t>(acquisition.iq_length);
  std::vector<float> samples(2 * length);
  int out = 0;
  if(auto const checked = check("IQBLK_GetIQData", api.IQBLK_GetIQData(samples.data(), &out, acquisition.iq_length)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  v::IQBLK_ACQINFO info{};
  if(auto const checked = check("IQBLK_GetIQAcqInfo", api.IQBLK_GetIQAcqInfo(&info)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("IQBLK_FinishedIQData", api.IQBLK_FinishedIQData()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(out != acquisition.iq_length) {
    return std::unexpected{
        Error{.code = Code::device_error,
              .message = "RSA IQBLK_GetIQData returned " + std::to_string(out) + " samples, not " + std::to_string(acquisition.iq_length),
              .id = {}}};
  }
  status = 0;
  if((info.acqStatus & v::IQBLK_STATUS_INPUT_OVERRANGE) != 0) {
    status |= v::AcqDataStatus_ADC_OVERRANGE;
  }
  if((info.acqStatus & v::IQBLK_STATUS_FREQREF_UNLOCKED) != 0) {
    status |= v::AcqDataStatus_REF_OSC_UNLOCK;
  }
  if((info.acqStatus & (v::IQBLK_STATUS_ACQ_SYS_ERROR | v::IQBLK_STATUS_DATA_XFER_ERROR)) != 0) {
    status |= v::AcqDataStatus_ADC_DATA_LOST;
  }
  std::vector<Channel> channels;
  std::size_t const points = acquisition.grid.count;
  for(v::SpectrumTraces const trace : acquisition.traces) {
    std::vector<float> data(points);
    for(auto const point : iota(std::size_t{0}, points)) {
      std::size_t const begin = point * length / points;
      std::size_t const end = (point + 1) * length / points; // points <= length: every group holds at least one sample
      data[point] = reduce_group(std::span<float const>{samples}.subspan(2 * begin, 2 * (end - begin)),
                                 acquisition.detectors[static_cast<std::size_t>(trace)], acquisition.vertical_unit);
    }
    channels.push_back(Channel{.id = "trace[" + std::to_string(trace + 1) + "]", .unit = acquisition.unit, .data = std::move(data)});
  }
  return channels;
}

Result<Frame> RsaDevice::take_trace(Pending acquisition) {
  if(read_back.trigger_mode != v::triggered) { // a wait for a trigger is no sweep time
    last_duration = clock.now() - acquisition.start;
    last_duration_sequence = acquisition.settings_sequence;
  }
  std::uint16_t status = 0;
  auto channels = acquisition.zero_span ? read_iq_channels(acquisition, status) : read_spectrum_channels(acquisition, status);
  if(!channels.has_value()) {
    return std::unexpected{channels.error()};
  }
  read_back.adc_overrange = (status & v::AcqDataStatus_ADC_OVERRANGE) != 0;
  read_back.ref_osc_unlock = (status & v::AcqDataStatus_REF_OSC_UNLOCK) != 0;
  read_back.low_supply = (status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) != 0;
  read_back.data_lost = (status & v::AcqDataStatus_ADC_DATA_LOST) != 0;
  if(auto const events = read_events(); !events.has_value()) {
    return std::unexpected{events.error()};
  }
  if((status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) != 0 && !low_supply_logged) {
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
  if(!continuous) {
    armed = false;
  }
  return frame;
}

Result<void> RsaDevice::read_events() {
  for(auto const &[event, id, flag] : {std::tuple{v::DEVEVENT_OVERRANGE, "status.event_overrange", &read_back.event_overrange},
                                       std::tuple{v::DEVEVENT_TRIGGER, "status.event_trigger", &read_back.event_trigger},
                                       std::tuple{v::DEVEVENT_1PPS, "status.event_1pps", &read_back.event_1pps}}) {
    std::uint64_t timestamp = 0;
    if(auto const checked = check("DEVICE_GetEventStatus", api.DEVICE_GetEventStatus(event, flag, &timestamp), id); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
  }
  return {};
}

// The settings sequence is not raised: the flags are no shapes_data.
void RsaDevice::report_acquisition_flags(Sink &sink) {
  Values now;
  Values changed;
  for(auto const [index, id] : enumerate(acquisition_flag_ids)) {
    now.emplace_back(id, value_of(id));
    if(!same_value(acquisition_flags_reported[static_cast<std::size_t>(index)].second, now.back().second)) {
      changed.push_back(now.back());
    }
  }
  acquisition_flags_reported = std::move(now);
  if(!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
}

// The frame is held for the next acquire.
Result<void> RsaDevice::finish_pending(Progress &progress) {
  if(!pending.has_value()) {
    return {};
  }
  if(read_back.trigger_mode == v::triggered) {
    // A triggered acquisition may wait for ever: read and run end it instead, and the next acquire arms a new one.
    if(auto const checked = check("DEVICE_Stop", api.DEVICE_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = false;
    pending.reset();
    return {};
  }
  Pending &acquisition = *pending; // no call between the check and the move-out ends the pending acquisition
  busy_set = false;
  auto const waited = wait_ready(progress, false);
  auto frame = waited.has_value() ? take_trace(std::move(acquisition)) : Result<Frame>{std::unexpected{waited.error()}};
  if(busy_set) { // the plugin accepts commands again, whatever the wait ended with
    progress.not_busy();
    busy_set = false;
  }
  if(waited.has_value()) { // a cancelled or timed out wait keeps the acquisition pending
    pending.reset();
  }
  if(!frame.has_value()) {
    return std::unexpected{frame.error()};
  }
  held_frame = std::move(frame.value());
  return {};
}

// At most every status_every.
Result<void> RsaDevice::poll_status(Sink &sink) {
  if(clock.now() - last_poll < status_every) {
    return {};
  }
  Values before;
  for(Parameter const &parameter : built_schema.parameters) {
    if((groups_of(parameter.id) & poll_groups) != 0) {
      before.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  if(auto const refreshed = refresh(poll_groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  last_poll = clock.now();
  Values changed;
  for(auto const &[id, old_value] : before) {
    if(Value now = value_of(id); !same_value(old_value, now)) {
      changed.emplace_back(id, std::move(now));
    }
  }
  if(!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
  return {};
}

// For a vendor call that needs the device idle: the IQ stream or the DPX first, then the run and its pending acquisition.
Result<void> RsaDevice::stop_run() {
  if(dpx_enabled) {
    if(auto const checked = check("DPX_SetEnable", api.DPX_SetEnable(false)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    dpx_enabled = false;
  }
  if(streaming) {
    if(auto const checked = check("IQSTREAM_Stop", api.IQSTREAM_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    streaming = false;
  }
  if(pending.has_value() || running) {
    if(auto const checked = check("DEVICE_Stop", api.DEVICE_Stop()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = false;
    pending.reset();
  }
  return {};
}

/** The library aborts the process on IQ with the spectrum measurement on, so it is switched off, also once after open. */
Result<void> RsaDevice::start_stream() {
  if(spectrum_enabled || !spectrum_set) {
    if(auto const checked = check("SPECTRUM_SetEnable", api.SPECTRUM_SetEnable(false)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    spectrum_enabled = false;
    spectrum_set = true;
  }
  if(!running) {
    if(auto const checked = check("DEVICE_Run", api.DEVICE_Run()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    running = true;
  }
  if(!streaming) {
    if(auto const checked = check("IQSTREAM_SetOutputConfiguration", api.IQSTREAM_SetOutputConfiguration(v::IQSOD_CLIENT, v::IQSODT_SINGLE));
       !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    api.IQSTREAM_ClearAcqStatus();
    if(auto const checked = check("IQSTREAM_Start", api.IQSTREAM_Start()); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    streaming = true;
    stream_restarted = true;
  }
  return {};
}

/** The device keeps running. */
Result<void> RsaDevice::stop_stream() {
  if(!streaming) {
    return {};
  }
  if(auto const checked = check("IQSTREAM_Stop", api.IQSTREAM_Stop()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  streaming = false;
  return {};
}

/** A pause leaves the stream running, so the next block carries the gap of the samples lost meanwhile. */
Result<void> RsaDevice::finish_stream(StopReason stop) {
  if(stop == StopReason::close) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "closed during the IQ stream", .id = {}}};
  }
  if(stop == StopReason::idle) {
    return stop_stream();
  }
  return {};
}

/** `x` runs in s from the first block of the settings sequence, by the blocks' timestamps. */
Result<void> RsaDevice::acquire_stream(Sink &sink) {
  if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
    return finish_stream(stop);
  }
  if(auto const started = start_stream(); !started.has_value()) {
    return std::unexpected{started.error()};
  }
  int block = 0;
  if(auto const checked = check("IQSTREAM_GetIQDataBufferSize", api.IQSTREAM_GetIQDataBufferSize(&block)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  std::vector<float> samples(2 * static_cast<std::size_t>(block));
  auto const sequence = settings_sequence;
  Values const provenance = provenance_now();
  double const rate = read_back.stream_rate_hz;
  auto last_block = clock.now();
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      return finish_stream(stop);
    }
    if(auto const polled = poll_status(sink); !polled.has_value()) {
      return polled;
    }
    bool ready = false;
    if(auto const checked = check("IQSTREAM_WaitForIQDataReady", api.IQSTREAM_WaitForIQDataReady(acquire_slice_ms, &ready)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if(!ready) {
      if(clock.now() - last_block >= acquire_timeout) {
        return std::unexpected{Error{.code = Code::timeout, .message = "the IQ stream delivered no block within 10 minutes", .id = {}}};
      }
      continue;
    }
    last_block = clock.now();
    int length = 0;
    v::IQSTRMIQINFO info{};
    if(auto const checked = check("IQSTREAM_GetIQData", api.IQSTREAM_GetIQData(samples.data(), &length, &info)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    bool const restarted = std::exchange(stream_restarted, false);
    bool const continued = stream_origin.has_value() && stream_origin->sequence == sequence;
    // the device's clock may start again with a run: a timestamp before the origin starts a new one
    if(!continued || info.timestamp < stream_origin->ticks) {
      stream_origin = StreamOrigin{.ticks = info.timestamp, .sequence = sequence};
    }
    auto const count = static_cast<std::size_t>(std::clamp(length, 0, block));
    std::uint32_t const status = info.acqStatus & stream_status_mask;
    Frame frame;
    frame.stream = "rx";
    frame.settings_sequence = sequence;
    double const start = static_cast<double>(info.timestamp - stream_origin->ticks) / stream_tick_hz;
    double const duration = static_cast<double>(count) / rate;
    frame.x = Axis{.points = Grid{.start = start, .stop = start + duration, .count = static_cast<std::uint32_t>(count)}, .unit = "s"};
    frame.time = std::chrono::system_clock::now();
    frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(duration));
    std::vector<std::complex<float>> data(count);
    std::memcpy(static_cast<void *>(data.data()), samples.data(), count * sizeof(std::complex<float>));
    frame.channels.push_back(Channel{.id = "rx[1]", .unit = "V", .data = std::move(data)});
    frame.provenance = provenance;
    frame.info.emplace_back("acq_status", Value{static_cast<std::int64_t>(status)});
    frame.complete = true;
    frame.gap = (restarted && continued) ||
                (status & (v::IQSTRM_STATUS_XFER_DISCONTINUITY | v::IQSTRM_STATUS_IBUFFOVFLOW | v::IQSTRM_STATUS_OBUFFOVFLOW)) != 0;
    frame.overload = (status & v::IQSTRM_STATUS_OVERRANGE) != 0;
    read_back.adc_overrange = frame.overload;
    read_back.data_lost = frame.gap;
    sink.frame(std::move(frame));
    report_acquisition_flags(sink);
  }
}

Result<void> RsaDevice::acquire(Sink &sink) {
  if(mode == Mode::iq) {
    return acquire_stream(sink);
  }
  if(mode == Mode::dpx) {
    return acquire_dpx(sink);
  }
  for(;;) {
    if(held_frame.has_value()) {
      sink.frame(std::move(held_frame.value()));
      held_frame.reset();
      report_acquisition_flags(sink);
    }
    if(!pending.has_value()) {
      if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
        return stop == StopReason::idle ? stop_run() : Result<void>{};
      }
      if(!continuous && !armed) {
        return poll_status(sink);
      }
      if(auto const polled = poll_status(sink); !polled.has_value()) {
        return polled;
      }
    }
    if(auto const started = start_measurement(); !started.has_value()) {
      return std::unexpected{started.error()};
    }
    if(auto const armed_pending = arm_acquisition(); !armed_pending.has_value()) {
      return std::unexpected{armed_pending.error()};
    }
    auto const waited = wait_ready(sink, true);
    if(!waited.has_value()) {
      return std::unexpected{waited.error()};
    }
    if(waited.value() == Wait::stopped) {
      // the last watcher went: a sweep left pending would be delivered later as a new one
      return sink.stop_requested() == StopReason::idle ? stop_run() : Result<void>{};
    }
    if(waited.value() == Wait::waiting_for_trigger) {
      return poll_status(sink); // no frame, only the status values that are due
    }
    if(pending.has_value()) { // the ready wait ended the acquisition this loop armed or found pending
      auto frame = take_trace(std::move(pending.value()));
      pending.reset();
      if(!frame.has_value()) {
        return std::unexpected{frame.error()};
      }
      sink.frame(std::move(frame.value()));
      report_acquisition_flags(sink);
    }
  }
}

// The device is deaf while it aligns; the status is read again so that status.alignment_needed follows.
Result<Values> RsaDevice::align(Progress &progress) {
  if(auto const stopped = stop_run(); !stopped.has_value()) {
    return std::unexpected{stopped.error()};
  }
  progress.busy_until(clock.now() + align_busy, "aligning the analyzer");
  auto const aligned = check("ALIGN_RunAlignment", api.ALIGN_RunAlignment());
  progress.not_busy();
  if(!aligned.has_value()) {
    return std::unexpected{aligned.error()};
  }
  if(auto const refreshed = refresh(status_groups); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  return Values{};
}

Result<Values> RsaDevice::store_reference() {
  if(auto const stopped = stop_run(); !stopped.has_value()) {
    return std::unexpected{stopped.error()};
  }
  if(auto const stored = check("CONFIG_SetFreqRefUserSetting", api.CONFIG_SetFreqRefUserSetting(nullptr)); !stored.has_value()) {
    return std::unexpected{stored.error()};
  }
  return Values{};
}

Result<Values> RsaDevice::preset() {
  if(auto const stopped = stop_run(); !stopped.has_value()) {
    return std::unexpected{stopped.error()};
  }
  if(auto const done = check("CONFIG_Preset", api.CONFIG_Preset()); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  if(auto const done = check("SPECTRUM_SetDefault", api.SPECTRUM_SetDefault()); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  zero_span = false;
  held_frame.reset();
  ++settings_sequence;
  if(auto const refreshed = refresh(all_groups & ~power_group); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  built_schema = build_schema();
  return Values{};
}

Result<Values> RsaDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  if(action == "align") {
    return align(progress);
  }
  if(action == "preset") {
    return preset();
  }
  if(action == "store_reference") {
    return store_reference();
  }
  if(action != "single_sweep" || mode != Mode::analyzer) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "rsa: unknown action " + action, .id = action}};
  }
  if(auto const finished = finish_pending(progress); !finished.has_value()) {
    return std::unexpected{finished.error()};
  }
  armed = true;
  return Values{};
}

} // namespace rfbench::plugins::rsa
