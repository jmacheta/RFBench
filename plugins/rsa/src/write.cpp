// The write of the rsa plugin: the mode, the vendor calls of the accepted entries in request order, and the read-back
// that decides every entry's outcome.

#include "rsa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

namespace {

// Frequencies agree within 1e-9 relative, other reals within 1e-6 relative, absolute 1e-9.
constexpr double frequency_tolerance = 1e-9;
constexpr double real_tolerance = 1e-6;
// The library rounds an RBW or VBW by a few ppm (bench 2026-12-14: 3 kHz reads 2999.98 Hz); that is the value asked for.
constexpr double bandwidth_tolerance = 1e-4;
constexpr double absolute_tolerance = 1e-9;

// linear_level: the reference level is in W, V or A, where the absolute tolerance would swallow every value.
bool same_as_requested(Id const &id, Value const &requested, Value const &actual, bool linear_level) {
  auto const requested_real = as_number(requested);
  auto const actual_real = as_number(actual);
  if(!requested_real.has_value() || !actual_real.has_value()) {
    return same_value(requested, actual);
  }
  bool const frequency = id.starts_with("sweep.") || id == "iq.center";
  bool const bandwidth = id == "rbw" || id == "vbw";
  double relative = real_tolerance;
  if(bandwidth) {
    relative = bandwidth_tolerance;
  } else if(frequency) {
    relative = frequency_tolerance;
  }
  return std::abs(requested_real.value() - actual_real.value()) <=
         (relative * std::max(std::abs(requested_real.value()), std::abs(actual_real.value()))) +
             (linear_level && id == "ref_level" ? 0.0 : absolute_tolerance);
}

// Which entries of a SPECTRUM_SetSettings call a rejecting status names.
bool settings_entry_hit(std::string_view entry, int status) {
  if(status == v::errorParameterTraceLength) {
    return entry == "sweep.points";
  }
  if(status == v::errorSpanIsLessThanRBW) {
    return entry == "sweep.span" || entry == "rbw";
  }
  if(status == v::errorFrequencyOutOfRange) {
    return entry == "sweep.span" || entry == "sweep.start" || entry == "sweep.stop";
  }
  return true;
}

} // namespace

/**
 * Configures the IQ block of the zero span: the spectrum measurement is disabled first (the library aborts the process
 * on an IQ block with it enabled, also when the plugin never enabled it), the bandwidth is the RBW clamped to the
 * library's range, and the record holds the sweep time at the rate that bandwidth gives, up to the longest record.
 *
 * @param state the working values of the write
 * @param function receives the name of the vendor function that failed
 *
 * @return the first failing status, or noError
 */
int RsaDevice::configure_iq(WriteState const &state, char const *&function) {
  if(spectrum_enabled || !spectrum_set) {
    function = "SPECTRUM_SetEnable";
    if(int const status = api.SPECTRUM_SetEnable(false); status != v::noError) {
      return status;
    }
    spectrum_enabled = false;
    spectrum_set = true;
  }
  function = "IQBLK_SetIQBandwidth";
  read_back.iq_bandwidth_hz = std::clamp(state.rbw_hz, read_back.iq_min_bandwidth_hz, read_back.iq_max_bandwidth_hz);
  if(int const status = api.IQBLK_SetIQBandwidth(read_back.iq_bandwidth_hz); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetIQSampleRate";
  if(int const status = api.IQBLK_GetIQSampleRate(&read_back.iq_rate_hz); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetMaxIQRecordLength";
  int longest = 0;
  if(int const status = api.IQBLK_GetMaxIQRecordLength(&longest); status != v::noError) {
    return status;
  }
  auto const wanted = static_cast<std::int64_t>(std::llround(state.sweep_time_s * read_back.iq_rate_hz));
  read_back.iq_length = static_cast<int>(std::clamp<std::int64_t>(wanted, min_iq_length, longest));
  function = "IQBLK_SetIQRecordLength";
  return api.IQBLK_SetIQRecordLength(read_back.iq_length);
}

// The device stops before the first call that needs it, then every call goes out in request order; a status of the
// disconnected, unsupported, transfer or timeout set ends the write with its Error.
Result<void> RsaDevice::send_calls(Values const &changes, WriteState &state) {
  for(WriteCall const &call : state.calls) {
    char const *function = "";
    int const status = call.send(function);
    if(status == v::noError) {
      continue;
    }
    if(ends_write(classify(status))) {
      Id const id = call.entries.size() == 1 ? changes[call.entries.front()].first : Id{};
      return std::unexpected{status_error(api, function, status, id)};
    }
    reject_call_entries(call, status, status_text(api, function, status), changes, state);
    if(call.kind == CallKind::generator_on) {
      state.generator_failed = true;
    }
  }
  return {};
}

// A rejecting status makes the entries of its call rejected with the vendor text; a SetSettings status names only the
// spectrum entries it is about.
void RsaDevice::reject_call_entries(WriteCall const &call, int status, std::string const &message, Values const &changes, WriteState &state) {
  if(call.kind == CallKind::settings) {
    for(std::size_t const index : call.entries) {
      if(settings_entry_hit(changes[index].first, status)) {
        state.rejected[index] = message;
      }
    }
    return;
  }
  for(std::size_t const index : call.entries) {
    state.rejected[index] = message;
  }
}

// A failed switch on rejects the generator entries of the write and the kept level goes back to what it was.
void RsaDevice::fail_generator_entries(WriteState &state, Values const &changes, std::optional<double> const &level_before) {
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((entry.first == "generator.level" || entry.first == "generator.output") && !state.rejected[index].has_value()) {
      state.rejected[index] = "the tracking generator could not be switched on";
    }
  }
  generator_level_copy = level_before;
}

// Every accepted entry is applied when the read-back equals the request, else coerced; changed holds every value that
// differs from before the write, and the settings sequence rises once when one that shapes the data did.
WriteReport RsaDevice::build_report(Values const &changes, WriteState const &state, Values const &before) {
  WriteReport report;
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    Id const &id = entry.first;
    Value const &requested = entry.second;
    WriteResult result;
    result.id = id;
    result.value = value_of(id);
    auto const &rejection = state.rejected[index];
    bool const coerced_window = state.window_coerced && std::ranges::find(state.sweep_entries, index) != state.sweep_entries.end();
    if(rejection.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = rejection.value();
    } else if(coerced_window || !same_as_requested(id, requested, result.value, unit_is_linear(read_back.settings.verticalUnit))) {
      // The entries of a coerced window write report the window the library holds, whatever the read-back equality
      // would say.
      result.outcome = Outcome::coerced;
    } else {
      result.outcome = Outcome::applied;
    }
    report.results.push_back(std::move(result));
  }
  Values const after = snapshot();
  bool shaped = false;
  for(auto const [position, value] : enumerate(after)) {
    auto const index = static_cast<std::size_t>(position);
    // A mode change gives the schema other parameters: the value before is found by id.
    auto const old = index < before.size() && before[index].first == value.first ? before.begin() + position
                                                                                 : std::ranges::find(before, value.first, &Values::value_type::first);
    if(old != before.end() && same_value(old->second, value.second)) {
      continue;
    }
    report.changed.push_back(value);
    Parameter const &parameter = built_schema.parameters[index];
    shaped = shaped || parameter.shapes_data;
  }
  if(shaped) {
    ++settings_sequence;
    held_frame.reset(); // a frame of the settings before is no longer wanted
  }
  report.settings_sequence = settings_sequence;
  return report;
}

namespace {

// True when the library took none of the sweep entries or of the IQ configuration.
bool span_mode_rejected(WriteState const &state) {
  auto const rejected = [&](std::size_t index) { return state.rejected[index].has_value(); };
  return std::ranges::any_of(state.sweep_entries, rejected) || std::ranges::any_of(state.calls, [&](WriteCall const &call) {
           return call.kind == CallKind::iq_config && std::ranges::any_of(call.entries, rejected);
         });
}

} // namespace

// The IQ block is configured last when the write ends in zero span and touched the sweep, the RBW or the sweep time.
void RsaDevice::add_iq_config_call(Values const &changes, WriteState &state) {
  if(!state.zero_span) {
    return;
  }
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((is_window_id(entry.first) || entry.first == "rbw" || entry.first == "sweep_time") && !state.rejected[index].has_value()) {
      state.calls.push_back(WriteCall{
          .kind = CallKind::iq_config, .send = [this, &state](char const *&function) { return configure_iq(state, function); }, .entries = {index}});
      return;
    }
  }
}

/**
 * Settles the mode entry before the validation, so the other entries are validated against the schema of the mode it asks
 * for. A change stops the device and rebuilds the schema; the DPX mode is configured on the way in, which reads its RBW
 * range and leaves the mode as it was when the library refuses.
 *
 * @param changes the requested entries, in request order
 * @param state receives the rejection of an invalid mode entry
 *
 * @return whether the mode changed, or the Error of the vendor call that stops or configures the device
 */
Result<bool> RsaDevice::apply_mode(Values const &changes, WriteState &state) {
  bool mode_changed = false;
  for(auto const [position, entry] : enumerate(changes)) {
    if(entry.first != "mode") {
      continue;
    }
    if(auto const problem = check_change(built_schema.parameters, entry.first, entry.second); problem.has_value()) {
      state.rejected[static_cast<std::size_t>(position)] = *problem;
      continue;
    }
    auto const &text = std::get<std::string>(entry.second);
    Mode wanted = Mode::analyzer;
    if(text != "analyzer") {
      wanted = text == "iq" ? Mode::iq : Mode::dpx;
    }
    if(wanted == mode) {
      continue;
    }
    if(auto const stopped = stop_run(); !stopped.has_value()) {
      return std::unexpected{stopped.error()};
    }
    held_frame.reset(); // a frame of the other mode is no longer wanted
    if(wanted == Mode::dpx) {
      char const *function = "";
      if(int const status = configure_dpx(dpx, function); status != v::noError) {
        return std::unexpected{status_error(api, function, status, "mode")};
      }
    }
    mode = wanted;
    mode_changed = true;
    built_schema = build_schema();
    if(auto const refreshed = refresh(stream_group); !refreshed.has_value()) {
      return std::unexpected{refreshed.error()};
    }
  }
  return mode_changed;
}

Result<WriteReport> RsaDevice::write(Values const &changes, [[maybe_unused]] Progress &progress) {
  Values const before = snapshot();
  auto const traces_before = enabled_traces();
  auto const unit_before = read_back.settings.verticalUnit;
  std::optional<double> const level_before = generator_level_copy;
  // Validate in order against the working values.
  WriteState state;
  state.rejected.assign(changes.size(), std::nullopt);
  auto const mode_switched = apply_mode(changes, state);
  if(!mode_switched.has_value()) {
    return std::unexpected{mode_switched.error()};
  }
  bool const mode_changed = *mode_switched;
  state.stream_bandwidth_hz = read_back.stream_bandwidth_hz;
  v::Spectrum_Settings const &settings = read_back.settings;
  state.start_hz = settings.actualStartFreq;
  state.stop_hz = settings.actualStopFreq;
  state.center_hz = read_back.center_hz;
  state.span_hz = settings.actualStopFreq - settings.actualStartFreq;
  state.rbw_hz = settings.actualRBW;
  state.points = settings.traceLength;
  state.window = settings.window;
  state.vbw_enabled = settings.enableVBW;
  state.vbw_hz = settings.vbw;
  state.unit = settings.verticalUnit;
  state.trace_enabled = read_back.trace_enabled;
  state.trace_detector = read_back.trace_detector;
  state.auto_attenuation = read_back.auto_attenuation;
  state.generator_on = read_back.generator_on;
  state.level_dbm = generator_level_copy;
  state.sweep_time_s = sweep_time_s;
  state.zero_span = zero_span;
  if(zero_span) { // the window of a zero span is the center
    state.start_hz = state.stop_hz = state.center_hz;
    state.span_hz = 0;
  }
  state.initial_center_hz = state.center_hz;
  state.initial_span_hz = state.span_hz;
  state.dpx = dpx;
  // A change of the DPX's RBW range or of its streams is a schema change.
  auto const dpx_shape = [this] { return std::tuple{dpx_min_rbw_hz, dpx_max_rbw_hz, dpx.spectrogram}; };
  auto const dpx_shape_before = dpx_shape();
  validate_entries(changes, state);
  reject_sweep_entries(state);
  if(!state.sweep_entries.empty() && state.sweep_problem.empty()) {
    state.zero_span = state.span_hz == 0;
  }
  if(mode == Mode::analyzer) {
    add_iq_config_call(changes, state);
  }

  // The calls with entries left are sent.
  std::erase_if(state.calls, [](WriteCall const &call) { return call.entries.empty(); });
  // SPECTRUM_SetSettings goes after CONFIG_SetCenterFreq, whatever the entry order: a wide span is valid only at the new center.
  auto const center_at = std::ranges::find(state.calls, CallKind::center, &WriteCall::kind);
  auto const settings_at = std::ranges::find(state.calls, CallKind::settings, &WriteCall::kind);
  if(center_at != state.calls.end() && settings_at < center_at) {
    std::rotate(settings_at, settings_at + 1, center_at + 1);
  }
  bool const needs_call = std::ranges::any_of(state.calls, [](WriteCall const &call) { return call.kind != CallKind::local; });

  // The device stops before the calls that need it.
  if(needs_call) {
    if(auto const stopped = stop_run(); !stopped.has_value()) {
      return std::unexpected{stopped.error()};
    }
  }

  // The calls go out; a failed generator switch rejects the generator entries.
  if(auto const sent = send_calls(changes, state); !sent.has_value()) {
    return std::unexpected{sent.error()};
  }
  if(state.generator_failed) {
    fail_generator_entries(state, changes, level_before);
  }
  // The span mode follows the write unless the library took none of its sweep entries or its IQ configuration.
  bool const sweep_rejected = span_mode_rejected(state);
  if(!sweep_rejected) {
    zero_span = state.zero_span;
  }

  // Read back the groups the write touched; a write that made no call reads nothing, so a pending acquisition sees no
  // Get.
  if(needs_call) {
    GroupFlags groups = mode == Mode::iq ? (write_groups | stream_group) : write_groups;
    for(auto const &entry : changes) {
      if((groups_of(entry.first) & family_groups) != 0) {
        groups |= family_groups; // a clock, GNSS or GPS entry reads the whole family back
      }
    }
    if(auto const refreshed = refresh(groups); !refreshed.has_value()) {
      return std::unexpected{refreshed.error()};
    }
  }
  // A change of the enabled traces or of the unit is a schema change: the stream's channels and the unit strings
  // follow; the parameters keep their order.
  bool const schema_changed = mode_changed || enabled_traces() != traces_before || read_back.settings.verticalUnit != unit_before ||
                              (mode == Mode::dpx && dpx_shape() != dpx_shape_before);
  if(schema_changed) {
    built_schema = build_schema();
  }
  WriteReport report = build_report(changes, state, before);
  report.schema_changed = schema_changed;
  return report;
}

} // namespace rfbench::plugins::rsa
