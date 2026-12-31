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
// The library rounds an RBW or VBW by a few ppm (3 kHz reads 2999.98 Hz): that is the value asked for.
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

/** A zero span keeps the spectrum setting valid at the narrowest span the RBW and the center allow. */
int send_settings(Api const &api, WriteState const &state, v::Spectrum_Limits const &limits, bool sweep_given) {
  v::Spectrum_Settings settings = state.settings;
  settings.rbw = std::clamp(settings.rbw, limits.minRBW, limits.maxRBW); // a zero span may hold a wider IQ bandwidth
  if(state.zero_span) {
    settings.span = std::max(limits.minSpan, std::min(settings.rbw, 2 * state.center_hz));
    settings.rbw = std::min(settings.rbw, settings.span);
  } else if(sweep_given) {
    settings.span = state.span_hz;
  }
  return api.SPECTRUM_SetSettings(settings);
}

// A failed level switches the output off again.
int switch_generator_on(Api const &api, double level_dbm, char const *&function) {
  function = "TRKGEN_SetEnable";
  int status = api.TRKGEN_SetEnable(true);
  if(status == v::noError) {
    function = "TRKGEN_SetOutputLevel";
    status = api.TRKGEN_SetOutputLevel(level_dbm);
    if(status != v::noError) {
      api.TRKGEN_SetEnable(false); // the cleanup call is always made
    }
  }
  return status;
}

} // namespace

/**
 * The library aborts the process on an IQ block with the spectrum measurement on, so that is disabled first. The bandwidth is the RBW,
 * and the record holds the sweep time at its rate, up to the longest record.
 */
int RsaDevice::configure_iq(WriteState const &state, char const *&function) {
  function = "SPECTRUM_SetEnable";
  if(int const status = engine.set_spectrum(api, false); status != v::noError) {
    return status;
  }
  function = "IQBLK_SetIQBandwidth";
  double const bandwidth = std::clamp(state.settings.rbw, read_back.iq_min_bandwidth_hz, read_back.iq_max_bandwidth_hz);
  if(int const status = api.IQBLK_SetIQBandwidth(bandwidth); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetIQSampleRate";
  double rate = 0; // held once the library took the record
  if(int const status = api.IQBLK_GetIQSampleRate(&rate); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetMaxIQRecordLength";
  int longest = 0;
  if(int const status = api.IQBLK_GetMaxIQRecordLength(&longest); status != v::noError) {
    return status;
  }
  // whole samples that stay inside the range of sweep_time
  auto const fewest = std::max<std::int64_t>(min_iq_length, std::llround(std::ceil(min_sweep_time_s * rate)));
  auto const most = std::max(fewest, std::min<std::int64_t>(longest, std::llround(std::floor(max_sweep_time_s * rate))));
  auto const length = static_cast<int>(std::clamp<std::int64_t>(std::llround(state.sweep_time_s * rate), fewest, most));
  function = "IQBLK_SetIQRecordLength";
  if(int const status = api.IQBLK_SetIQRecordLength(length); status != v::noError) {
    return status;
  }
  read_back.iq_bandwidth_hz = bandwidth;
  read_back.iq_rate_hz = rate;
  read_back.iq_length = length;
  return v::noError;
}

int RsaDevice::send_step(Step const &step, WriteState &state, char const *&function) {
  switch(step.op) {
  case Step::Op::center: {
    function = "CONFIG_SetCenterFreq";
    int const status = api.CONFIG_SetCenterFreq(state.center_hz);
    if(status == v::noError) {
      read_back.center_hz = state.center_hz; // the DPX span is fitted to it
    }
    return status;
  }
  case Step::Op::settings:
    function = "SPECTRUM_SetSettings";
    {
    int const status = send_settings(api, state, limits, !state.sweep_entries.empty() && state.sweep_problem.empty());
    if(status == v::noError) {
      rbw_asked_hz = state.zero_span ? state.settings.rbw : std::clamp(state.settings.rbw, limits.minRBW, limits.maxRBW);
    }
    return status;
  }
  case Step::Op::setter:
    function = step.setter->function;
    return step.setter->send(api, step.number);
  case Step::Op::trace: { // the enabled flag and the detector of a trace share the call
    auto const slot = static_cast<std::size_t>(step.number);
    function = "SPECTRUM_SetTraceType";
    return api.SPECTRUM_SetTraceType(static_cast<v::SpectrumTraces>(slot), state.trace_enabled[slot], state.trace_detector[slot]);
  }
  case Step::Op::stream_bandwidth:
    function = "IQSTREAM_SetAcqBandwidth";
    return api.IQSTREAM_SetAcqBandwidth(state.stream_bandwidth_hz);
  case Step::Op::dpx:
    return configure_dpx(state.dpx, function);
  case Step::Op::iq_config:
    return configure_iq(state, function);
  case Step::Op::level: {
    function = "TRKGEN_SetOutputLevel";
    int const status = api.TRKGEN_SetOutputLevel(step.number);
    if(status == v::noError) {
      generator_level_copy = step.number; // the copy follows every successful level write
    }
    return status;
  }
  case Step::Op::output_on:
    return switch_generator_on(api, step.number, function);
  case Step::Op::output_off:
    function = "TRKGEN_SetEnable";
    return api.TRKGEN_SetEnable(false);
  case Step::Op::continuous:
    continuous = step.number != 0;
    break;
  case Step::Op::display_range:
    display_range_db = step.number;
    break;
  case Step::Op::sweep_time:
    sweep_time_s = step.number;
    break;
  case Step::Op::keep_level:
    generator_level_copy = step.number;
    break;
  case Step::Op::nothing:
    break;
  }
  return v::noError;
}

// In request order. The device stops before the first call that needs it; a lost connection, a timeout or a failed transfer ends the
// write with its Error.
Result<void> RsaDevice::send_steps(Values const &changes, WriteState &state) {
  for(Step const &step : state.steps) {
    if(step.entries.empty()) {
      continue; // its entries were rejected with the window
    }
    char const *function = "";
    int const status = send_step(step, state, function);
    if(status == v::noError) {
      continue;
    }
    if(ends_write(classify(status))) {
      Id const id = step.entries.size() == 1 ? changes[step.entries.front()].first : Id{};
      return std::unexpected{status_error(api, function, status, id)};
    }
    std::string const message = status_text(api, function, status);
    for(std::size_t const index : step.entries) {
      state.rejected[index] = message;
    }
    if(step.op == Step::Op::settings) {
      if(auto const restored = restore_center(changes, message, state); !restored.has_value()) {
        return restored;
      }
    }
    if(step.op == Step::Op::center && !state.sweep_entries.empty()) {
      drop_window(message, state);
    }
    if(step.op == Step::Op::iq_config && !zero_span) { // the dummy span of zero span is taken back
      state.zero_span = false;
      state.span_hz = state.initial_span_hz;
      if(int const sent = send_settings(api, state, limits, true); ends_write(classify(sent))) {
        return std::unexpected{status_error(api, "SPECTRUM_SetSettings", sent)};
      }
    }
    if(step.op == Step::Op::output_on) {
      state.generator_failed = true;
    }
  }
  return {};
}

// A window is taken whole or not at all: after a refused center nothing of it is sent.
void RsaDevice::drop_window(std::string const &message, WriteState &state) const {
  for(std::size_t const index : state.sweep_entries) {
    state.rejected[index] = message;
  }
  state.center_hz = state.initial_center_hz;
  state.span_hz = state.initial_span_hz;
  state.zero_span = zero_span;
  for(Step &step : state.steps) {
    if(step.op != Step::Op::center) {
      std::erase_if(step.entries, [&](std::size_t index) { return std::ranges::contains(state.sweep_entries, index); });
    }
  }
}

// After a refused SetSettings the center sent before it goes back.
Result<void> RsaDevice::restore_center(Values const &changes, std::string const &message, WriteState &state) {
  auto const center = std::ranges::find(state.steps, Step::Op::center, &Step::op);
  if(state.sweep_entries.empty() || center == state.steps.end() || center->entries.empty()) {
    return {};
  }
  for(std::size_t const index : center->entries) {
    state.rejected[index] = message;
  }
  state.center_hz = state.initial_center_hz;
  if(int const status = api.CONFIG_SetCenterFreq(state.center_hz); ends_write(classify(status))) {
    return std::unexpected{status_error(api, "CONFIG_SetCenterFreq", status, changes[center->entries.front()].first)};
  }
  return {};
}

// The kept level goes back to what it was.
void RsaDevice::fail_generator_entries(WriteState &state, Values const &changes, std::optional<double> const &level_before) {
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((entry.first == "generator.level" || entry.first == "generator.output") && !state.rejected[index].has_value()) {
      state.rejected[index] = "the tracking generator could not be switched on";
    }
  }
  generator_level_copy = level_before;
}

// Applied when the read-back equals the request, else coerced; the sequence rises once when a shaping value changed.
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
    } else if(coerced_window || !same_as_requested(id, requested, result.value, unit_is_linear(level_unit(read_back.settings.verticalUnit)))) {
      // The entries of a coerced window report the window the library holds, whatever the read-back equality would say.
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

// The library took none of the sweep entries or of the IQ configuration.
bool span_mode_rejected(WriteState const &state) {
  auto const rejected = [&](std::size_t index) { return state.rejected[index].has_value(); };
  return std::ranges::any_of(state.sweep_entries, rejected) || std::ranges::any_of(state.steps, [&](Step const &step) {
           return step.op == Step::Op::iq_config && std::ranges::any_of(step.entries, rejected);
         });
}

} // namespace

// The IQ block is configured last when the write ends in zero span and touched the sweep, the RBW or the sweep time.
void RsaDevice::add_iq_config_step(Values const &changes, WriteState &state) {
  if(!state.zero_span) {
    return;
  }
  std::vector<std::size_t> entries;
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((is_window_id(entry.first) || entry.first == "rbw" || entry.first == "sweep_time") && !state.rejected[index].has_value()) {
      entries.push_back(index);
    }
  }
  if(!entries.empty()) {
    state.steps.push_back({.op = Step::Op::iq_config, .entries = std::move(entries)});
  }
}

// The DPX is configured after the center, also by a center alone that leaves its span no room.
void RsaDevice::fit_dpx_step(WriteState &state) {
  auto const center = std::ranges::find(state.steps, Step::Op::center, &Step::op);
  if(center == state.steps.end()) {
    return;
  }
  auto const configure = std::ranges::find(state.steps, Step::Op::dpx, &Step::op);
  if(configure != state.steps.end()) {
    std::rotate(configure, configure + 1, state.steps.end());
  } else if(state.dpx.span_hz > 2 * state.center_hz) {
    state.steps.push_back({.op = Step::Op::dpx, .entries = center->entries});
  }
}

// The center may have moved in another mode: a held span that starts below 0 Hz would be refused with every later setting.
Result<void> RsaDevice::fit_window() {
  v::Spectrum_Settings settings = read_back.settings;
  double const widest = std::max(limits.minSpan, 2 * read_back.center_hz);
  if(zero_span || settings.actualStopFreq - settings.actualStartFreq <= widest + window_change_hz) {
    return {};
  }
  settings.span = widest;
  settings.rbw = std::min(rbw_asked_hz, widest);
  if(auto const sent = check("SPECTRUM_SetSettings", api.SPECTRUM_SetSettings(settings), "mode"); !sent.has_value()) {
    return sent;
  }
  rbw_asked_hz = settings.rbw;
  return refresh(settings_group);
}

/**
 * Before the validation, so the other entries are checked against the new mode's schema. The DPX is configured on the way in; the mode
 * stays when the library refuses.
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
    if(mode == Mode::iq) { // only a spectrum reports these
      read_back.ref_osc_unlock = false;
      read_back.low_supply = false;
    }
    built_schema = build_schema();
    if(mode == Mode::analyzer) {
      if(auto const fitted = fit_window(); !fitted.has_value()) {
        return std::unexpected{fitted.error()};
      }
    }
    if(auto const refreshed = refresh(stream_group); !refreshed.has_value()) {
      return std::unexpected{refreshed.error()};
    }
  }
  return mode_changed;
}

// A write that fails on the way may have changed the device: the next frame is not of the settings before.
Result<WriteReport> RsaDevice::write(Values const &changes, [[maybe_unused]] Progress &progress) {
  auto report = write_changes(changes);
  if(!report.has_value()) {
    ++settings_sequence;
    held_frame.reset();
  }
  return report;
}

Result<WriteReport> RsaDevice::write_changes(Values const &changes) {
  Values const before = snapshot();
  auto const traces_before = enabled_traces();
  auto const unit_before = read_back.settings.verticalUnit;
  std::optional<double> const level_before = generator_level_copy;
  bool const zero_span_before = zero_span;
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
  state.settings = settings;
  state.settings.rbw = rbw_asked_hz;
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
  plan_sweep(changes, state);
  if(!state.sweep_entries.empty() && state.sweep_problem.empty()) {
    state.zero_span = state.span_hz == 0;
  }
  if(mode == Mode::analyzer) {
    add_iq_config_step(changes, state);
  }

  std::erase_if(state.steps, [](Step const &step) { return step.entries.empty(); });
  // SPECTRUM_SetSettings goes after CONFIG_SetCenterFreq, whatever the entry order: a wide span is valid only at the new center.
  auto const center_at = std::ranges::find(state.steps, Step::Op::center, &Step::op);
  auto const settings_at = std::ranges::find(state.steps, Step::Op::settings, &Step::op);
  if(center_at != state.steps.end() && settings_at < center_at) {
    std::rotate(settings_at, settings_at + 1, center_at + 1);
  }
  if(mode == Mode::dpx) {
    fit_dpx_step(state);
  }
  bool const needs_call = std::ranges::any_of(state.steps, [](Step const &step) { return step.op < Step::Op::continuous; });

  if(needs_call) {
    if(auto const stopped = stop_run(); !stopped.has_value()) {
      return std::unexpected{stopped.error()};
    }
  }

  if(auto const sent = send_steps(changes, state); !sent.has_value()) {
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

  // A write that made no call reads nothing, so a pending acquisition sees no Get.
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
  // The stream's channels and the unit strings follow the enabled traces and the unit.
  bool const schema_changed = mode_changed || zero_span != zero_span_before || enabled_traces() != traces_before ||
                              read_back.settings.verticalUnit != unit_before ||
                              (mode == Mode::dpx && dpx_shape() != dpx_shape_before);
  if(schema_changed) {
    built_schema = build_schema();
  }
  WriteReport report = build_report(changes, state, before);
  report.schema_changed = schema_changed;
  return report;
}

} // namespace rfbench::plugins::rsa
