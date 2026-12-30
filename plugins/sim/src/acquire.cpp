#include "rfbench/transport/contract.hpp"
#include "sim_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

// Each detector's offset and noise sigma.
constexpr double peak_offset_db = 5.0;
constexpr double peak_sigma_db = 1.0;
constexpr double sample_offset_db = -2.51;
constexpr double sample_sigma_db = 5.6;
constexpr double half_power_db = 3.01; // the RBW filter at half its width
constexpr double rms_offset_db = 0.0;
constexpr double rms_sigma_db = 0.5;

// So that a zero-span frame carries a visible envelope; the depth is a fraction of the carrier.
constexpr double zero_span_mod_depth = 0.5;
constexpr double zero_span_mod_hz = 100.0;

struct DetectorShape {
  double offset_db;
  double sigma_db;
};

DetectorShape detector_shape(std::string_view detector) {
  if(detector == "peak") {
    return DetectorShape{.offset_db = peak_offset_db, .sigma_db = peak_sigma_db};
  }
  if(detector == "sample") {
    return DetectorShape{.offset_db = sample_offset_db, .sigma_db = sample_sigma_db};
  }
  return DetectorShape{.offset_db = rms_offset_db, .sigma_db = rms_sigma_db};
}

// A signal the analyzer hears.
struct Signal {
  double hz;
  double dbm;
  bool pulsed; // the tone and its harmonics
};

std::vector<Signal> signals_of(double tone_hz, double tone_dbm, Extras const &extras) {
  std::vector<Signal> out{{.hz = tone_hz, .dbm = tone_dbm, .pulsed = true}};
  if(extras.harmonics_dbc > no_signal_db) {
    for(auto const harmonic : iota(2, highest_harmonic + 1)) {
      out.push_back({.hz = tone_hz * harmonic, .dbm = tone_dbm + extras.harmonics_dbc, .pulsed = true});
    }
  }
  if(extras.spur_dbm > no_signal_db) {
    out.push_back({.hz = extras.spur_hz, .dbm = extras.spur_dbm, .pulsed = false});
  }
  return out;
}

// The moment and place of one point of a sweep.
struct Heard {
  double at_hz;
  double rbw_hz;
  double time_s;
  bool zero_span;
  bool pulse_on;
};

// What a sweeping detector reads of pulses: the peak their top, the RMS their mean, a sample one or nothing.
double pulse_db(std::string_view detector, double duty, std::mt19937_64 &rng) {
  if(duty >= 1 || detector == "peak") {
    return 0;
  }
  if(detector == "rms") {
    return 10 * std::log10(duty);
  }
  return std::bernoulli_distribution{duty}(rng) ? 0 : no_signal_db;
}

double signal_db(Signal const &signal, Heard const &heard, std::string_view detector, double duty, std::mt19937_64 &rng) {
  double const detune = (heard.at_hz - signal.hz) / (heard.rbw_hz / 2);
  double const level = signal.dbm - (half_power_db * detune * detune);
  if(heard.zero_span && signal.pulsed && duty < 1) {
    return heard.pulse_on ? level : no_signal_db;
  }
  if(heard.zero_span) {
    return level + (20.0 * std::log10(1.0 + (zero_span_mod_depth * std::cos(two_pi * zero_span_mod_hz * heard.time_s))));
  }
  return signal.pulsed ? level + pulse_db(detector, duty, rng) : level;
}

} // namespace

std::complex<double> modulated_tone(ToneModulation const &modulation, double offset_hz, double time_s) {
  double phase = two_pi * offset_hz * time_s;
  double amplitude = 1;
  if(modulation.kind == "am") {
    double const depth = modulation.am_depth / 100;
    amplitude = (1 + (depth * std::sin(two_pi * modulation.am_rate_hz * time_s))) / (1 + depth);
  } else if(modulation.kind == "fm") {
    // The phase is the integral of the frequency offset deviation * cos.
    phase += modulation.fm_deviation_hz / modulation.fm_rate_hz * std::sin(two_pi * modulation.fm_rate_hz * time_s);
  } else if(modulation.kind == "pm") {
    phase += modulation.pm_deviation_rad * std::sin(two_pi * modulation.pm_rate_hz * time_s);
  } else if(modulation.kind == "psk") {
    auto const symbol = static_cast<std::uint64_t>(std::floor(time_s * modulation.psk_rate_hz));
    auto const quadrant = (symbol * 0x9E3779B97F4A7C15ULL) >> 62U; // the same symbols in every run
    phase += two_pi * (static_cast<double>(quadrant) + 0.5) / 4;
  }
  return std::polar(amplitude, phase);
}

void SimDevice::set_busy(Progress &progress, SteadyTime until) {
  busy_set = true;
  progress.busy_until(until, "sweep in progress");
}

void SimDevice::clear_busy(Progress &progress) {
  if(busy_set) {
    busy_set = false;
    progress.not_busy();
  }
}

StopReason SimDevice::wait_until(SteadyTime deadline, Progress &progress) {
  for(;;) {
    // The stop is asked first: a deadline the device has already passed must not hide a cancel.
    if(StopReason const stop = progress.stop_requested(); stop != StopReason::none) {
      return stop;
    }
    if(clock.now() >= deadline) {
      return StopReason::none;
    }
    std::this_thread::sleep_for(wait_slice);
  }
}

bool SimDevice::sleep_real(std::chrono::nanoseconds span, Progress &progress) {
  auto const until = std::chrono::steady_clock::now() + span;
  while(std::chrono::steady_clock::now() < until) {
    if(progress.stop_requested() != StopReason::none) {
      return false;
    }
    std::this_thread::sleep_for(iq_slice);
  }
  return true;
}

std::optional<Error> SimDevice::wait_for_pending_sweep(Progress &progress) {
  if(pending.running && clock.now() < pending.end) {
    if(pending.clock_duration_s > busy_report_s && !busy_set) {
      set_busy(progress, pending.end);
    }
    if(StopReason const stop = wait_until(pending.end, progress); stop != StopReason::none) {
      char const *why = stop == StopReason::close ? "close" : "cancel";
      return Error{.code = Code::cancelled, .message = std::string{"sim: the wait for the pending sweep ended on "} + why, .id = ""};
    }
    clear_busy(progress); // the sweep is over; its frame stays for the next acquire
  }
  return std::nullopt;
}

void SimDevice::arm_sweep() {
  recompute_derived();
  pending = Sweep{};
  pending.running = true;
  double const duration_s = std::max(sweep_time_s / options.speed, min_sweep_s);
  pending.clock_duration_s = duration_s; // the busy rule works on the scaled duration
  pending.end = clock.now() + seconds_duration(duration_s);
  pending.wall_start = std::chrono::system_clock::now();
  pending.start_hz = start_hz;
  pending.stop_hz = stop_hz;
  pending.points = points;
  pending.rbw_hz = rbw_hz;
  pending.rbw_auto = rbw_auto;
  pending.detector = detector;
  pending.trace_mode = trace_mode;
  pending.unit = unit;
  pending.trace2 = trace2;
  pending.tone_hz = tone_hz;
  pending.tone_dbm = tone_dbm;
  pending.extras = extras;
  pending.vbw_hz = vbw_hz;
  pending.vbw_auto = vbw_auto;
  pending.ref_dbm = to_dbm(unit, ref_level); // the overload rule compares the tone against the reference in dBm
  pending.sweep_time_s = sweep_time_s;
  pending.sweep_time_auto = sweep_time_auto;
  pending.sequence = settings_sequence;
}

Frame SimDevice::make_frame(Sweep const &sweep) {
  Frame frame{};
  frame.stream = "spectrum";
  frame.settings_sequence = sweep.sequence;
  frame.device_sweep_count = sweeps_done;
  // The flag follows the frame, it is not sticky.
  frame.overload = sweep.tone_dbm - sweep.ref_dbm > overload_margin_db;
  bool const zero_span = sweep.stop_hz == sweep.start_hz;
  auto const count = static_cast<std::uint32_t>(sweep.points);
  if(zero_span) { // zero span: the axis is time from 0 to the sweep time
    frame.x = Axis{.points = Grid{.start = 0, .stop = sweep.sweep_time_s, .count = count}, .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = sweep.start_hz, .stop = sweep.stop_hz, .count = count}, .unit = "Hz"};
  }
  frame.time_start = sweep.wall_start;
  frame.time = std::chrono::system_clock::now();
  frame.provenance = {
      {Id{"mode"}, Value{std::string{"analyzer"}}},
      {Id{"sweep.start"}, Value{sweep.start_hz}},
      {Id{"sweep.stop"}, Value{sweep.stop_hz}},
      {Id{"sweep.center"}, Value{(sweep.start_hz + sweep.stop_hz) / 2}},
      {Id{"sweep.span"}, Value{sweep.stop_hz - sweep.start_hz}},
      {Id{"sweep.points"}, Value{sweep.points}},
      {Id{"rbw"}, Value{sweep.rbw_hz}},
      {Id{"rbw.auto"}, Value{sweep.rbw_auto}},
      {Id{"vbw"}, Value{sweep.vbw_hz}},
      {Id{"vbw.auto"}, Value{sweep.vbw_auto}},
      {Id{"enbw_ratio"}, Value{enbw_ratio}},
      {Id{"detector"}, Value{sweep.detector}},
      {Id{"trace[1].mode"}, Value{sweep.trace_mode}},
      {Id{"sweep_time"}, Value{sweep.sweep_time_s}},
      {Id{"sweep_time.auto"}, Value{sweep.sweep_time_auto}},
      {Id{"unit.power"}, Value{sweep.unit}},
      {Id{"trace[2].enabled"}, Value{sweep.trace2}},
  };
  auto const point_count = static_cast<std::size_t>(sweep.points);
  std::vector<std::string> detectors = {sweep.detector};
  if(sweep.trace2) {
    detectors.emplace_back("sample"); // trace[2] always carries the sample detector
  }
  if(sweep.sequence != held_sequence) {
    power_history.clear();
    max_hold_dbm.clear();
    held_sequence = sweep.sequence; // hold and average restart with a new settings sequence
  }
  double const floor_dbm = noise_floor_dbm(sweep.rbw_hz);
  double const center_hz = (sweep.start_hz + sweep.stop_hz) / 2;
  auto const signals = signals_of(sweep.tone_hz, sweep.tone_dbm, sweep.extras);
  double const duty = sweep.extras.duty_percent / 100;
  double const smoothing = std::sqrt(std::min(1.0, sweep.vbw_hz / sweep.rbw_hz)); // of the noise, by the video filter
  std::normal_distribution<double> unit_noise(0.0, 1.0);
  std::exponential_distribution<double> sample_power(1.0);
  for(auto [index, detector_name] : enumerate(detectors)) {
    DetectorShape const shape = detector_shape(detector_name);
    std::vector<double> raw(point_count);
    for(auto point : iota(std::size_t{0}, point_count)) {
      // The power of one sample is exponential: its level has the mean and scatter of sample_offset_db and sample_sigma_db.
      double const noise_db = detector_name == "sample" && smoothing >= 1
                                  ? floor_dbm + (10.0 * std::log10(sample_power(rng)))
                                  : floor_dbm + shape.offset_db + (shape.sigma_db * smoothing * unit_noise(rng));
      double const place = static_cast<double>(point) / static_cast<double>(point_count - 1);
      double const at_hz = zero_span ? center_hz : sweep.start_hz + ((sweep.stop_hz - sweep.start_hz) * place);
      double const time_s = sweep.sweep_time_s * place;
      Heard const heard{.at_hz = at_hz,
                        .rbw_hz = sweep.rbw_hz,
                        .time_s = time_s,
                        .zero_span = zero_span,
                        .pulse_on = std::fmod(time_s, sweep.extras.period_s) < duty * sweep.extras.period_s};
      double power = std::pow(10.0, noise_db / 10.0);
      for(Signal const &signal : signals) {
        power += std::pow(10.0, signal_db(signal, heard, detector_name, duty, rng) / 10.0);
      }
      raw[point] = 10.0 * std::log10(power);
    }
    std::vector<double> const trace = processed_trace(sweep, static_cast<std::size_t>(index), detectors.size(), std::move(raw));
    std::vector<float> data(point_count);
    for(auto [point, level] : enumerate(trace)) {
      data[static_cast<std::size_t>(point)] = static_cast<float>(from_dbm(level, sweep.unit)); // the frame carries the selected unit
    }
    frame.channels.push_back(Channel{.id = (index == 0 ? Id{"trace[1]"} : Id{"trace[2]"}), .unit = sweep.unit, .data = std::move(data)});
  }
  return frame;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) channel_index and channel_count are the slot and the buffer size at the one call site; a slot type would be noise
std::vector<double> SimDevice::processed_trace(Sweep const &sweep, std::size_t channel_index, std::size_t channel_count, std::vector<double> raw) {
  RFBENCH_ASSERT(channel_index < channel_count && !raw.empty());
  if(sweep.trace_mode == "max_hold") {
    if(max_hold_dbm.size() < channel_count) {
      max_hold_dbm.resize(channel_count);
    }
    std::vector<double> &held = max_hold_dbm[channel_index];
    if(held.size() != raw.size()) {
      held = raw;
    } else {
      for(auto [point, value] : enumerate(raw)) {
        held[static_cast<std::size_t>(point)] = std::max(held[static_cast<std::size_t>(point)], value);
      }
    }
    return held;
  }
  if(sweep.trace_mode == "average") {
    if(power_history.size() < channel_count) {
      power_history.resize(channel_count);
    }
    std::deque<std::vector<double>> &ring = power_history[channel_index];
    if(!ring.empty() && ring.front().size() != raw.size()) {
      ring.clear(); // a point-count change restarts the average, as max_hold does
    }
    std::vector<double> powers(raw.size());
    for(auto [point, value] : enumerate(raw)) {
      powers[static_cast<std::size_t>(point)] = std::pow(10.0, value / 10.0);
    }
    ring.push_back(std::move(powers));
    if(ring.size() > 10) {
      ring.pop_front(); // the simulator averages the last ten sweeps in power
    }
    std::vector<double> mean(raw.size(), 0);
    for(auto const &sweep_powers : ring) {
      for(auto point : iota(std::size_t{0}, raw.size())) {
        mean[point] += sweep_powers[point];
      }
    }
    for(double &value : mean) {
      value = 10.0 * std::log10(value / static_cast<double>(ring.size()));
    }
    return mean;
  }
  return raw; // the implicit move on return
}

namespace {

// 6 dB weaker, as a second antenna would hear them.
std::vector<std::complex<float>> half_of(std::vector<std::complex<float>> samples) {
  for(auto &sample : samples) {
    sample *= 0.5F;
  }
  return samples;
}

} // namespace

Result<void> SimDevice::acquire_iq(Sink &sink) {
  constexpr auto max_lag = std::chrono::milliseconds{100};
  auto due = std::chrono::steady_clock::now();
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::close) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
      }
      return Result<void>{}; // pause and idle stop the block loop without losing the stream position
    }
    double const block_s = static_cast<double>(iq_block_samples) / iq_sample_rate_hz;
    bool const gap = iq_overflow_every > 0 && ((iq_blocks + 1) % static_cast<std::uint64_t>(iq_overflow_every)) == 0;
    ++iq_blocks;
    if(gap) {
      iq_time_s += block_s; // the overflow loses one block of time before this block
    }
    Frame frame{};
    frame.stream = "rx";
    frame.settings_sequence = settings_sequence;
    frame.x = Axis{.points = Grid{.start = iq_time_s, .stop = iq_time_s + block_s, .count = iq_block_samples}, .unit = "s"};
    frame.time = std::chrono::system_clock::now();
    frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(block_s));
    frame.gap = gap;
    frame.provenance = {
        {Id{"mode"}, Value{std::string{"iq"}}},
        {Id{"iq.center"}, Value{iq_center_hz}},
        {Id{"iq.sample_rate"}, Value{iq_sample_rate_hz}},
    };
    auto const [signal_hz, amplitude] = options.cable ? hear_cable(frame) : std::pair{tone_hz, 1.0};
    double const delta_hz = signal_hz - iq_center_hz;
    bool const tone_on = std::abs(delta_hz) <= iq_sample_rate_hz / 2 && amplitude > 0;
    std::normal_distribution<double> noise(0.0, 0.001); // -60 dBFS
    std::vector<std::complex<float>> samples{};
    samples.reserve(iq_block_samples);
    for(auto sample_index : iota(std::uint32_t{0}, iq_block_samples)) {
      double const time_s = iq_time_s + (static_cast<double>(sample_index) / iq_sample_rate_hz);
      std::complex<double> const tone = tone_on ? amplitude * modulated_tone(modulation, delta_hz, time_s) : std::complex<double>{};
      double const real_part = noise(rng) + tone.real();
      double const imaginary_part = noise(rng) + tone.imag();
      samples.emplace_back(static_cast<float>(real_part), static_cast<float>(imaginary_part));
    }
    auto second = options.two_receivers ? half_of(samples) : std::vector<std::complex<float>>{};
    frame.channels.push_back(Channel{.id = Id{"rx[1]"}, .unit = "", .data = std::move(samples)}); // complex samples are linear, unit ""
    if(options.two_receivers) {
      frame.channels.push_back(Channel{.id = Id{"rx[2]"}, .unit = "", .data = std::move(second)});
    }
    iq_time_s += block_s; // x continues across blocks
    sink.frame(std::move(frame));
    if(options.disconnect_after != 0 && iq_blocks >= options.disconnect_after) {
      return std::unexpected(Error{.code = Code::disconnected, .message = "sim: the simulated device went away", .id = ""});
    }
    auto const now = std::chrono::steady_clock::now();
    due = std::max(due + seconds_duration(block_s), now - max_lag);
    if(due > now && !sleep_real(due - now, sink)) {
      if(sink.stop_requested() == StopReason::close) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
      }
      return Result<void>{}; // blocks come at the real sample rate; pause or idle ends acquire
    }
  }
}

Result<void> SimDevice::acquire_dpx(Sink &sink) {
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::close) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
      }
      return Result<void>{};
    }
    if(dpx_sequence != settings_sequence) { // the history belongs to one window
      dpx_sequence = settings_sequence;
      dpx_hits.assign(std::size_t{dpx_columns} * dpx_rows, 0.0F);
      dpx_history.clear();
    }
    double const span = stop_hz - start_hz;
    double const floor_dbm = noise_floor_dbm(std::max(span / 500, 1.0));
    std::normal_distribution<double> noise(0.0, sample_sigma_db);
    std::vector<float> line(dpx_columns);
    for(auto column : iota(std::uint32_t{0}, dpx_columns)) {
      double const frequency = start_hz + (span * column / (dpx_columns - 1));
      double const detune = (frequency - tone_hz) / std::max(span / (dpx_columns - 1), 1.0); // the tone is one column wide
      double const power = std::pow(10.0, (floor_dbm + noise(rng)) / 10.0) + std::pow(10.0, (tone_dbm - (half_power_db * detune * detune)) / 10.0);
      line[column] = static_cast<float>(10.0 * std::log10(power));
    }
    for(float &hits : dpx_hits) {
      hits *= static_cast<float>(dpx_decay);
    }
    for(auto [column, level] : enumerate(line)) {
      double const row = (dpx_top_dbm - level) / (dpx_top_dbm - dpx_bottom_dbm) * (dpx_rows - 1);
      if(row >= 0 && row <= dpx_rows - 1) { // a level outside the axis is no hit
        dpx_hits[(static_cast<std::size_t>(std::lround(row)) * dpx_columns) + static_cast<std::size_t>(column)] += 1.0F;
      }
    }
    dpx_history.push_front(line);
    if(dpx_history.size() > dpx_lines) {
      dpx_history.pop_back();
    }

    auto const now = std::chrono::system_clock::now();
    auto const make = [&](char const *stream, Channel channel) {
      Frame frame{};
      frame.stream = stream;
      frame.settings_sequence = settings_sequence;
      frame.time_start = now - dpx_period;
      frame.time = now;
      frame.x = Axis{.points = Grid{.start = start_hz, .stop = stop_hz, .count = dpx_columns}, .unit = "Hz"};
      frame.provenance = {
          {Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"sweep.center"}, Value{(start_hz + stop_hz) / 2}}, {Id{"sweep.span"}, Value{span}}};
      frame.channels.push_back(std::move(channel));
      return frame;
    };
    sink.frame(make("spectrum", Channel{.id = "trace[1]", .unit = "dBm", .data = line}));
    Frame persistence = make("persistence", Channel{.id = "persistence", .unit = "", .data = dpx_hits});
    persistence.y = Axis{.points = Grid{.start = dpx_top_dbm, .stop = dpx_bottom_dbm, .count = dpx_rows}, .unit = "dBm"};
    sink.frame(std::move(persistence));
    std::vector<float> lines;
    std::vector<double> times;
    for(auto [index, held] : enumerate(dpx_history)) {
      lines.insert(lines.end(), held.begin(), held.end());
      times.push_back(-std::chrono::duration<double>(dpx_period).count() * static_cast<double>(index));
    }
    Frame spectrogram = make("spectrogram", Channel{.id = "spectrogram", .unit = "dBm", .data = std::move(lines)});
    spectrogram.y = Axis{.points = std::move(times), .unit = "s"};
    sink.frame(std::move(spectrogram));

    static_cast<void>(sleep_real(dpx_period, sink)); // the top of the loop handles the stop
  }
}

void SimDevice::show_running_sweep(Sink &sink) {
  if(!pending.frame.has_value()) {
    pending.frame = make_frame(pending);
  }
  RFBENCH_ASSERT(pending.clock_duration_s > 0);
  Frame frame = *pending.frame;
  double const left = std::chrono::duration<double>(pending.end - clock.now()).count() / pending.clock_duration_s;
  frame.swept = static_cast<std::uint32_t>(std::clamp(1 - left, 0.0, 1.0) * static_cast<double>(pending.points));
  frame.complete = false;
  frame.device_sweep_count = sweeps_done + 1;
  for(auto &channel : frame.channels) {
    std::ranges::fill(std::get<std::vector<float>>(channel.data) | std::views::drop(*frame.swept), std::numeric_limits<float>::quiet_NaN());
  }
  sink.frame(std::move(frame));
}

bool SimDevice::deliver_sweep(Sink &sink) {
  pending.running = false;
  ++sweeps_done;
  Frame frame = pending.frame.has_value() ? std::move(*pending.frame) : make_frame(pending);
  pending.frame.reset();
  frame.device_sweep_count = sweeps_done;
  frame.time = std::chrono::system_clock::now();
  sink.frame(std::move(frame));
  // A next sweep announces its own end, so a continuous run of long sweeps does not flicker through not_busy.
  bool const will_arm = continuous || armed_once;
  recompute_derived(); // the next arm's sweep time is what it will announce
  if(!will_arm || std::max(sweep_time_s / options.speed, min_sweep_s) <= busy_report_s) {
    clear_busy(sink);
  }
  return options.disconnect_after == 0 || sweeps_done < options.disconnect_after;
}

StopReason SimDevice::run_sweep(Sink &sink) {
  while(clock.now() < pending.end) {
    if(auto const stop = wait_until(std::min(pending.end, clock.now() + running_interval), sink); stop != StopReason::none) {
      return stop;
    }
    if(clock.now() < pending.end) {
      show_running_sweep(sink);
    }
  }
  return StopReason::none;
}

Result<void> SimDevice::acquire(Sink &sink) {
  if(mode == Mode::generator) {
    return Result<void>{}; // generator mode has no stream
  }
  if(mode == Mode::iq) {
    return acquire_iq(sink);
  }
  if(mode == Mode::dpx) {
    return acquire_dpx(sink);
  }
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::close) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
      }
      if(!pending.running) {
        clear_busy(sink); // without a pending sweep the device is responsive: busy must not linger
      }
      return Result<void>{}; // pause and idle are the returns the runner asked for, not failures
    }
    if(!pending.running) {
      bool const arm = continuous || armed_once;
      armed_once = false;
      if(!arm) {
        return Result<void>{}; // stopped: the runner calls acquire again after 1 s
      }
      arm_sweep();
      if(pending.clock_duration_s > busy_report_s) {
        set_busy(sink, pending.end);
      }
    }
    if(StopReason const stop = run_sweep(sink); stop != StopReason::none) {
      if(stop == StopReason::close) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""}); // the sweep stays pending
      }
      return Result<void>{}; // pause and idle keep the sweep pending for the next acquire
    }
    if(!deliver_sweep(sink)) {
      return std::unexpected(Error{.code = Code::disconnected, .message = "sim: the simulated device went away", .id = ""});
    }
  }
}

} // namespace rfbench::plugins::sim
