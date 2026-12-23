// The DPX mode of the rsa plugin: its schema and values, the configuration the library takes while the device is stopped,
// and the frame loop that delivers the three traces, the persistence bitmap and the spectrogram.

#include "rsa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr int dpx_slice_ms = 40;    // DPX_WaitForDataReady's timeout
constexpr auto dpx_timeout = 10min; // no frame for this long ends acquire in Error{Code::timeout}
constexpr std::size_t stream_trace = 0;
constexpr std::size_t stream_persistence = 1;
constexpr std::size_t stream_spectrogram = 2;

// The choice of `allowed` (ascending, not empty) nearest to the value.
double nearest(auto const &allowed, double value) {
  return *std::ranges::min_element(allowed, {}, [value](double choice) { return std::abs(choice - value); });
}

Parameter parameter(Id id, std::string label, std::string description, Type type, std::string unit, std::string tag) {
  Parameter out;
  out.id = std::move(id);
  out.label = std::move(label);
  out.description = std::move(description);
  out.type = type;
  out.unit = std::move(unit);
  out.shapes_data = true;
  out.tag = std::move(tag);
  return out;
}

void add_types(Parameter &out, auto const &table) {
  for(Named const &named : table) {
    out.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.tag_value});
  }
}

// Takes one number of the DPX configuration into the settings, coerced into its range.
std::string set_dpx_number(Id const &id, double number, DpxSettings &settings) {
  if(id == "sweep.span") {
    if(number < 0) {
      return "a span above 0 is expected";
    }
    settings.span_hz = number; // clamped by the configuration, which knows the smallest span
  } else if(id == "rbw") {
    settings.rbw_hz = number;
  } else if(id == "sweep.points") {
    settings.width = nearest(dpx_widths, number);
  } else if(id == "dpx.points_per_pixel") {
    settings.points_per_pixel = nearest(dpx_points_per_pixel, number);
  } else if(id == "dpx.level_top") { // the written level wins; the other keeps the smallest range
    settings.top_dbm = std::clamp(number, dpx_min_level_dbm + dpx_min_level_range_db, dpx_max_level_dbm);
    settings.bottom_dbm = std::min(settings.bottom_dbm, settings.top_dbm - dpx_min_level_range_db);
  } else if(id == "dpx.level_bottom") {
    settings.bottom_dbm = std::clamp(number, dpx_min_level_dbm, dpx_max_level_dbm - dpx_min_level_range_db);
    settings.top_dbm = std::max(settings.top_dbm, settings.bottom_dbm + dpx_min_level_range_db);
  } else if(id == "dpx.persistence") {
    settings.persistence_s = std::clamp(number, dpx_min_persistence_s, dpx_max_persistence_s);
  } else if(id == "dpx.spectrogram.line_time") {
    settings.line_time_s = std::clamp(number, dpx_min_line_time_s, dpx_max_line_time_s);
  } else {
    return "unknown parameter";
  }
  return "";
}

Frame dpx_frame(char const *stream, std::uint64_t sequence, Values const &provenance, WallTime &last) {
  Frame frame;
  frame.stream = stream;
  frame.settings_sequence = sequence;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = last == WallTime{} ? frame.time : last; // the frames are consecutive
  last = frame.time;
  frame.provenance = provenance;
  frame.complete = true;
  return frame;
}

} // namespace

// The DPX mode's schema: the sweep's parameters give way to the DPX's own center, span, RBW, bitmap, levels, persistence,
// traces and spectrogram; the receiver, generator, reference and status parameters stay. There is no trigger: the DPX
// runs free.
Schema RsaDevice::build_dpx_schema(Schema schema) const {
  Parameter span;
  Parameter rbw;
  for(Parameter const &existing : schema.parameters) {
    if(existing.id == "sweep.span") {
      span = existing;
    } else if(existing.id == "rbw") {
      rbw = existing;
    }
  }
  std::erase_if(schema.parameters, [](Parameter const &existing) {
    Id const &id = existing.id;
    return (id.starts_with("sweep.") && id != "sweep.center") || id.starts_with("trace[") || id.starts_with("trigger.") || id == "sweep_time" ||
           id == "rbw" || id == "window" || id == "vbw" || id == "vbw.enabled" || id == "unit.power" || id == "display.range" || id == "detector" ||
           id == "continuous";
  });
  std::vector<Parameter> own;
  span.description = "the width of the DPX spectrum.";
  span.ranges = {Range{.min = limits.minSpan, .max = dpx_max_span_hz, .step = 0}};
  own.push_back(std::move(span));
  rbw.description = "the resolution bandwidth of the DPX; its range follows the span.";
  rbw.ranges = {Range{.min = dpx_min_rbw_hz, .max = dpx_max_rbw_hz, .step = 0}};
  own.push_back(std::move(rbw));
  auto width = parameter("sweep.points", "Points", "the columns of the persistence bitmap; the traces hold points per column each.", Type::integer,
                         "", "spectrum.points");
  width.allowed.assign(dpx_widths.begin(), dpx_widths.end());
  own.push_back(std::move(width));
  auto per_pixel = parameter("dpx.points_per_pixel", "Points per column", "trace points per bitmap column.", Type::integer, "", "");
  per_pixel.allowed.assign(dpx_points_per_pixel.begin(), dpx_points_per_pixel.end());
  own.push_back(std::move(per_pixel));
  for(auto const &[id, label, description] : {std::tuple{"dpx.level_top", "Top level", "the level of the bitmap's first row."},
                                              std::tuple{"dpx.level_bottom", "Bottom level", "the level of the bitmap's last row."}}) {
    auto level = parameter(id, label, description, Type::real, "dBm", "");
    level.ranges = {Range{.min = dpx_min_level_dbm, .max = dpx_max_level_dbm, .step = 0}};
    own.push_back(std::move(level));
  }
  auto persistence = parameter("dpx.persistence", "Persistence", "how long a hit stays in the bitmap.", Type::real, "s", "");
  persistence.ranges = {Range{.min = dpx_min_persistence_s, .max = dpx_max_persistence_s, .step = 0}};
  persistence.log_scale = true;
  own.push_back(std::move(persistence));
  own.push_back(parameter("dpx.persistence.infinite", "Infinite persistence", "hits never fade.", Type::boolean, "", ""));
  for(int const trace : {1, 2, 3}) {
    std::string const number = std::to_string(trace);
    auto mode_of_trace = parameter("trace[" + number + "].mode", trace == 1 ? "Trace mode" : "Trace " + number + " mode",
                                   "what trace " + number + " holds over the frames.", Type::choice, "", "spectrum.trace_mode");
    add_types(mode_of_trace, dpx_trace_types);
    own.push_back(std::move(mode_of_trace));
  }
  own.push_back(parameter("dpx.spectrogram", "Spectrogram", "adds the spectrogram stream.", Type::boolean, "", ""));
  auto line_time = parameter("dpx.spectrogram.line_time", "Time per line", "the time one line of the spectrogram covers.", Type::real, "s", "");
  line_time.ranges = {Range{.min = dpx_min_line_time_s, .max = dpx_max_line_time_s, .step = 0}};
  line_time.log_scale = true;
  own.push_back(std::move(line_time));
  auto line_type = parameter("dpx.spectrogram.detector", "Line detector", "how a spectrogram line combines its spectra.", Type::choice, "", "");
  add_types(line_type, sogram_trace_types);
  own.push_back(std::move(line_type));
  // after mode and center
  schema.parameters.insert(schema.parameters.begin() + 2, std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
  std::erase_if(schema.actions, [](Action const &action) { return action.id == "single_sweep"; });
  schema.streams.clear();
  auto const add_stream = [&](char const *id, char const *label, std::vector<Id> channels, char const *y_unit) {
    Stream stream;
    stream.id = id;
    stream.label = label;
    stream.kind = StreamKind::trace;
    stream.channels = std::move(channels);
    stream.y_unit = y_unit;
    schema.streams.push_back(std::move(stream));
  };
  add_stream("spectrum", "Spectrum", {"trace[1]", "trace[2]", "trace[3]"}, "");
  add_stream("persistence", "Persistence", {"persistence"}, "dBm");
  if(dpx.spectrogram) {
    add_stream("spectrogram", "Spectrogram", {"spectrogram"}, "s");
  }
  return schema;
}

// The value of an id the DPX mode holds itself, nothing for the others.
std::optional<Value> RsaDevice::dpx_value_of(Id const &id) const {
  if(id == "sweep.span") {
    return Value{dpx.span_hz};
  }
  if(id == "rbw") {
    return Value{dpx.rbw_hz};
  }
  if(id == "sweep.points") {
    return Value{static_cast<std::int64_t>(dpx.width)};
  }
  if(id == "dpx.points_per_pixel") {
    return Value{static_cast<std::int64_t>(dpx.points_per_pixel)};
  }
  if(id == "dpx.level_top") {
    return Value{dpx.top_dbm};
  }
  if(id == "dpx.level_bottom") {
    return Value{dpx.bottom_dbm};
  }
  if(id == "dpx.persistence") {
    return Value{dpx.persistence_s};
  }
  if(id == "dpx.persistence.infinite") {
    return Value{dpx.infinite_persistence};
  }
  for(int const trace : {1, 2, 3}) {
    if(id == "trace[" + std::to_string(trace) + "].mode") {
      return Value{name_of(dpx_trace_types, dpx.traces[static_cast<std::size_t>(trace - 1)])};
    }
  }
  if(id == "dpx.spectrogram") {
    return Value{dpx.spectrogram};
  }
  if(id == "dpx.spectrogram.line_time") {
    return Value{dpx.line_time_s};
  }
  if(id == "dpx.spectrogram.detector") {
    return Value{name_of(sogram_trace_types, dpx.spectrogram_trace)};
  }
  return std::nullopt;
}

// Takes one entry of the DPX configuration into the working settings: numbers are coerced into their ranges (the RBW
// when the configuration knows the range of the span), and every entry shares the one configuration call.
std::string RsaDevice::check_dpx_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  DpxSettings &settings = state.dpx;
  if(id == "dpx.persistence.infinite" || id == "dpx.spectrogram") {
    auto const *const flag = std::get_if<bool>(&value);
    if(flag == nullptr) {
      return "a boolean is expected";
    }
    (id == "dpx.spectrogram" ? settings.spectrogram : settings.infinite_persistence) = *flag;
  } else if(id.starts_with("trace[") || id == "dpx.spectrogram.detector") {
    auto const *const text = std::get_if<std::string>(&value);
    Named const *named = nullptr;
    if(text != nullptr) {
      named = id.starts_with("trace[") ? find_named(dpx_trace_types, *text) : find_named(sogram_trace_types, *text);
    }
    if(named == nullptr) {
      return "not one of the trace type choices";
    }
    auto const type = static_cast<v::TraceType>(named->value);
    if(id.starts_with("trace[")) {
      settings.traces[static_cast<std::size_t>(id[std::string_view{"trace["}.size()] - '1')] = type;
    } else {
      settings.spectrogram_trace = type;
    }
  } else {
    double number = 0;
    if(auto const *real = std::get_if<double>(&value); real != nullptr) {
      number = *real;
    } else if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
      number = static_cast<double>(*integer);
    } else {
      return "a number is expected";
    }
    if(!std::isfinite(number)) {
      return "a number is expected";
    }
    if(std::string problem = set_dpx_number(id, number, settings); !problem.empty()) {
      return problem;
    }
  }
  if(!state.dpx_call) {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::dpx, .number = 0, .flag = false, .entries = {}});
    state.dpx_call_index = state.calls.size() - 1;
    state.dpx_call = true;
  }
  state.calls[state.dpx_call_index].entries.push_back(index);
  return "";
}

/**
 * Sends the whole DPX configuration, in the order the bench probed: the spectrum measurement off, the parameters, the
 * configuration, the trace types, the spectrogram's parameters, and the read-back of the actual RBW. The device is
 * stopped. The settings are kept only when every call succeeded.
 *
 * @param settings the wanted settings; the span and the RBW are clamped to their ranges
 * @param function receives the name of the vendor function that failed
 *
 * @return the first failing status, or noError
 */
int RsaDevice::configure_dpx(DpxSettings settings, char const *&function) {
  settings.span_hz = std::clamp(settings.span_hz, limits.minSpan, dpx_max_span_hz);
  if(spectrum_enabled || !spectrum_set) {
    function = "SPECTRUM_SetEnable";
    if(int const status = api.SPECTRUM_SetEnable(false); status != v::noError) {
      return status;
    }
    spectrum_enabled = false;
    spectrum_set = true;
  }
  function = "DPX_GetRBWRange";
  double min_rbw = 0;
  double max_rbw = 0;
  if(int const status = api.DPX_GetRBWRange(settings.span_hz, &min_rbw, &max_rbw); status != v::noError) {
    return status;
  }
  settings.rbw_hz = std::clamp(settings.rbw_hz, min_rbw, max_rbw);
  function = "DPX_SetParameters";
  if(int const status = api.DPX_SetParameters(settings.span_hz, settings.rbw_hz, static_cast<std::int32_t>(settings.width),
                                              static_cast<std::int32_t>(settings.points_per_pixel), v::VerticalUnit_dBm, settings.top_dbm,
                                              settings.bottom_dbm, settings.infinite_persistence, settings.persistence_s, false);
     status != v::noError) {
    return status;
  }
  function = "DPX_Configure";
  if(int const status = api.DPX_Configure(true, settings.spectrogram); status != v::noError) {
    return status;
  }
  function = "DPX_SetSpectrumTraceType";
  for(int trace = 0; trace < dpx_trace_count; ++trace) {
    if(int const status = api.DPX_SetSpectrumTraceType(trace, settings.traces[static_cast<std::size_t>(trace)]); status != v::noError) {
      return status;
    }
  }
  if(settings.spectrogram) {
    function = "DPX_SetSogramParameters";
    if(int const status = api.DPX_SetSogramParameters(settings.line_time_s, dpx_min_line_time_s, settings.top_dbm, settings.bottom_dbm);
       status != v::noError) {
      return status;
    }
    function = "DPX_SetSogramTraceType";
    if(int const status = api.DPX_SetSogramTraceType(settings.spectrogram_trace); status != v::noError) {
      return status;
    }
  }
  function = "DPX_GetSettings";
  v::DPX_SettingsStruct actual{};
  if(int const status = api.DPX_GetSettings(&actual); status != v::noError) {
    return status;
  }
  settings.rbw_hz = actual.actualRBW;
  dpx = settings;
  dpx_min_rbw_hz = min_rbw;
  dpx_max_rbw_hz = max_rbw;
  return v::noError;
}

// The DPX is configured, enabled and the device runs.
Result<void> RsaDevice::start_dpx() {
  if(dpx_enabled) {
    return {};
  }
  if(auto const stopped = stop_run(); !stopped.has_value()) {
    return std::unexpected{stopped.error()};
  }
  char const *function = "";
  if(int const status = configure_dpx(dpx, function); status != v::noError) {
    return std::unexpected{status_error(api, function, status)};
  }
  if(auto const checked = check("DPX_SetEnable", api.DPX_SetEnable(true)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  dpx_enabled = true;
  dpx_image_time.reset();
  dpx_frame_time = {};
  if(auto const checked = check("DEVICE_Run", api.DEVICE_Run()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  running = true;
  return {};
}

/**
 * Takes the ready DPX frame buffer and delivers its frames: the traces every time, the persistence bitmap and the
 * spectrogram at most every 100 ms (the bitmap holds its history, so a skipped one loses nothing). The buffer is given
 * back before anything else happens.
 *
 * @param sink receives the frames
 * @param provenance the settings the run was configured with
 *
 * @return the Error of the failing vendor call, or of a buffer of another size than the configuration's
 */
Result<void> RsaDevice::take_dpx_frame(Sink &sink, Values const &provenance) {
  v::DPX_FrameBuffer buffer{};
  if(auto const checked = check("DPX_GetFrameBuffer", api.DPX_GetFrameBuffer(&buffer)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  auto const now = clock.now();
  bool const images = !dpx_image_time.has_value() || now - *dpx_image_time >= dpx_image_every;
  auto const points = static_cast<std::size_t>(dpx.width * dpx.points_per_pixel);
  auto const width = static_cast<std::size_t>(dpx.width);
  bool const bad = std::cmp_not_equal(buffer.numSpectrumTraces, dpx_trace_count) || buffer.spectrumTraces == nullptr ||
                   buffer.spectrumBitmap == nullptr || std::cmp_not_equal(buffer.spectrumTraceLength, points) ||
                   std::cmp_not_equal(buffer.spectrumBitmapWidth, width) || buffer.spectrumBitmapHeight < 2 ||
                   buffer.spectrumBitmapSize != buffer.spectrumBitmapWidth * buffer.spectrumBitmapHeight;
  std::vector<Channel> traces;
  std::vector<float> bitmap;
  std::vector<float> lines;
  std::vector<double> line_times;
  std::size_t columns = 0;
  if(!bad) {
    for(int trace = 0; trace < dpx_trace_count; ++trace) { // the library gives W, the frames dBm
      std::vector<float> data(points);
      std::ranges::transform(std::span<float const>{buffer.spectrumTraces[trace], points}, data.begin(), [](float watt) {
        constexpr double floor_w = 1e-30; // the log of an exact zero
        constexpr double dbm_of_1w = 30.0;
        return static_cast<float>((10.0 * std::log10(std::max(static_cast<double>(watt), floor_w))) + dbm_of_1w);
      });
      traces.push_back(Channel{.id = "trace[" + std::to_string(trace + 1) + "]", .unit = "dBm", .data = std::move(data)});
    }
    if(images) {
      bitmap.assign(buffer.spectrumBitmap, buffer.spectrumBitmap + buffer.spectrumBitmapSize);
      // The spectrogram's rows are newest first; only the valid ones go out, scaled back to dBm.
      if(dpx.spectrogram && buffer.sogramBitmap != nullptr && buffer.sogramBitmapTimestampArray != nullptr && buffer.sogramBitmapWidth > 0 &&
         buffer.sogramBitmapSize == buffer.sogramBitmapWidth * buffer.sogramBitmapHeight) {
        columns = static_cast<std::size_t>(buffer.sogramBitmapWidth);
        auto const valid = static_cast<std::size_t>(std::clamp(buffer.sogramBitmapNumValidLines, 0, buffer.sogramBitmapHeight));
        double const step = (dpx.top_dbm - dpx.bottom_dbm) / sogram_steps;
        lines.resize(columns * valid);
        std::ranges::transform(std::span<std::uint8_t const>{buffer.sogramBitmap, lines.size()}, lines.begin(),
                               [&](std::uint8_t value) { return static_cast<float>(dpx.bottom_dbm + (value * step)); });
        line_times.resize(valid);
        for(auto const line : iota(std::size_t{0}, valid)) { // seconds before the newest line
          line_times[line] = (buffer.sogramBitmapTimestampArray[line] - buffer.sogramBitmapTimestampArray[0]) / stream_tick_hz;
        }
      }
    }
  }
  auto const bitmap_rows = static_cast<std::uint32_t>(std::max(buffer.spectrumBitmapHeight, 0));
  auto const status = buffer.acqDataStatus;
  auto const fft_count = buffer.fftCount;
  auto const fft_per_frame = buffer.fftPerFrame;
  if(auto const checked = check("DPX_FinishFrameBuffer", api.DPX_FinishFrameBuffer()); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(bad) {
    return std::unexpected{
        Error{.code = Code::device_error, .message = "RSA DPX_GetFrameBuffer returned a buffer of another size than set", .id = {}}};
  }
  read_back.adc_overrange = (status & v::AcqDataStatus_ADC_OVERRANGE) != 0;
  read_back.ref_osc_unlock = (status & v::AcqDataStatus_REF_OSC_UNLOCK) != 0;
  read_back.low_supply = (status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) != 0;
  read_back.data_lost = (status & v::AcqDataStatus_ADC_DATA_LOST) != 0;
  auto const flag = [&](Frame &frame) {
    frame.gap = read_back.data_lost;
    frame.overload = read_back.adc_overrange;
    frame.uncalibrated = read_back.ref_osc_unlock;
    frame.info.emplace_back("acq_status", Value{static_cast<std::int64_t>(status)});
    frame.info.emplace_back("fft_count", Value{static_cast<std::int64_t>(fft_count)});
    frame.info.emplace_back("fft_per_frame", Value{static_cast<std::int64_t>(fft_per_frame)});
  };
  double const low = read_back.center_hz - (dpx.span_hz / 2);
  double const high = read_back.center_hz + (dpx.span_hz / 2);
  auto const frequency_axis = [&](std::size_t count) {
    return Axis{.points = Grid{.start = low, .stop = high, .count = static_cast<std::uint32_t>(count)}, .unit = "Hz"};
  };
  Frame spectrum = dpx_frame("spectrum", settings_sequence, provenance, dpx_frame_time[stream_trace]);
  spectrum.x = frequency_axis(points);
  spectrum.channels = std::move(traces);
  flag(spectrum);
  sink.frame(std::move(spectrum));
  if(!images) {
    return {};
  }
  dpx_image_time = now;
  Frame persistence = dpx_frame("persistence", settings_sequence, provenance, dpx_frame_time[stream_persistence]);
  persistence.x = frequency_axis(width);
  // row 0 is the top level
  persistence.y = Axis{.points = Grid{.start = dpx.top_dbm, .stop = dpx.bottom_dbm, .count = bitmap_rows}, .unit = "dBm"};
  persistence.channels = {Channel{.id = "persistence", .unit = "", .data = std::move(bitmap)}};
  flag(persistence);
  sink.frame(std::move(persistence));
  if(!line_times.empty()) {
    Frame spectrogram = dpx_frame("spectrogram", settings_sequence, provenance, dpx_frame_time[stream_spectrogram]);
    spectrogram.x = frequency_axis(columns);
    spectrogram.y = Axis{.points = std::move(line_times), .unit = "s"};
    spectrogram.channels = {Channel{.id = "spectrogram", .unit = "dBm", .data = std::move(lines)}};
    flag(spectrogram);
    sink.frame(std::move(spectrogram));
  }
  return {};
}

// The DPX mode's acquire: the frame buffers of the running DPX until a stop request. A pause leaves it running, idle stops
// it, close ends with the cancellation.
Result<void> RsaDevice::acquire_dpx(Sink &sink) {
  auto last_frame = clock.now();
  Values provenance;
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::close) {
        return std::unexpected{Error{.code = Code::cancelled, .message = "closed during the DPX stream", .id = {}}};
      }
      return stop == StopReason::idle ? stop_run() : Result<void>{};
    }
    if(auto const started = start_dpx(); !started.has_value()) {
      return std::unexpected{started.error()};
    }
    if(provenance.empty()) {
      provenance = provenance_now();
    }
    bool ready = false;
    if(auto const checked = check("DPX_WaitForDataReady", api.DPX_WaitForDataReady(dpx_slice_ms, &ready)); !checked.has_value()) {
      return std::unexpected{checked.error()};
    }
    if(!ready) {
      if(clock.now() - last_frame >= dpx_timeout) {
        return std::unexpected{Error{.code = Code::timeout, .message = "the DPX delivered no frame within 10 minutes", .id = {}}};
      }
      continue;
    }
    last_frame = clock.now();
    if(auto const taken = take_dpx_frame(sink, provenance); !taken.has_value()) {
      return std::unexpected{taken.error()};
    }
    report_acquisition_flags(sink);
  }
}

} // namespace rfbench::plugins::rsa
