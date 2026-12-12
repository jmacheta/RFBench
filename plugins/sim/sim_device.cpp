// The simulated device of doc/plugins/sim.md: a spectrum analyzer, a generator and an IQ receiver in one mode-switching
// device, with long sweeps, coerced values and cancellable actions.

#include "sim_device.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <complex>
#include <deque>
#include <initializer_list>
#include <limits>
#include <optional>
#include <random>
#include <thread>
#include <tuple>
#include <utility>

namespace rfbench::plugins::sim {
namespace {

using namespace rfbench::device;
using steady_time = std::chrono::steady_clock::time_point;

constexpr double two_pi = 6.283185307179586; // 2 * pi, M_PI is not standard
// One timed-wait slice: every wait checks stop_requested() at least this often, in real time (§4.1).
constexpr auto wait_slice = std::chrono::milliseconds(10);
// A sweep longer than this on the clock is deaf and reports busy (sim.md).
constexpr double busy_report_s = 2.0;
// A sweep is never shorter than this on the clock.
constexpr double min_sweep_s = 0.010;
// The shortest real-time slice an IQ block waits in.
constexpr auto iq_slice = std::chrono::milliseconds(2);
// The IQ block size in samples (sim.md).
constexpr std::uint32_t iq_block_samples = 4096;

// The device mode; a change of it changes the schema (sim.md). The device class is private to this file.
enum class Mode { analyzer, generator, iq };

std::string mode_name(Mode mode) {
  switch (mode) {
  case Mode::analyzer:
    return "analyzer";
  case Mode::generator:
    return "generator";
  case Mode::iq:
    return "iq";
  }
  return "";
}

Mode mode_from(std::string_view name) {
  if (name == "generator") {
    return Mode::generator;
  }
  if (name == "iq") {
    return Mode::iq;
  }
  return Mode::analyzer;
}

// One simulated device. Every method runs on the runner's one thread; no locks inside (§4.1).
class SimDevice final : public Device {
public:
  /**
   * Creates the device in its default state: analyzer mode, 88-108 MHz, 1001 points, everything auto.
   *
   * @param clock the time source for waits; a sweep lasts max(sweep_time / speed, 10 ms) on it
   * @param options the address options
   */
  SimDevice(Clock const &clock, SimOptions const &options);

  Schema schema() override;
  Result<Values> read(std::span<const Id> ids, Progress &progress) override;
  Result<WriteReport> write(Values const &changes, Progress &progress) override;
  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override;
  Result<void> acquire(Sink &sink) override;

private:
  // The values a running sweep was taken under; its frame reports them as provenance (§6.2).
  struct Sweep {
    bool running = false;
    std::chrono::steady_clock::time_point end{};
    double clock_duration_s = 0; // the sweep's length on the clock; over 2 s reports busy
    std::chrono::system_clock::time_point wall_start{};
    double start_hz = 0;
    double stop_hz = 0;
    std::int64_t points = 0;
    double rbw_hz = 0;
    bool rbw_auto = true;
    std::string detector;
    std::string trace_mode;
    std::string unit; // the level symbol the frame's numbers come in (sim.md)
    bool trace2 = false;
    double tone_hz = 0;
    double tone_dbm = 0;
    double sweep_time_s = 0;
    bool sweep_time_auto = true;
    std::uint64_t sequence = 1;
  };

  /**
   * Builds the schema for one mode; it reads no device state beyond the current settings (§7).
   *
   * @param mode the mode whose parameters, actions and stream the device has now
   *
   * @return the schema describing the device in that mode
   */
  [[nodiscard]] Schema schema_for(Mode mode) const;
  [[nodiscard]] Value value_of(Id const &id) const; // the value as the settings have it now
  void recompute_derived();                         // auto RBW and auto sweep time from span and RBW

  /** Snapshots the current settings into a sweep and starts it; the frame it delivers reports them as provenance. */
  void arm_sweep();

  /**
   * Builds the spectrum frame for a finished sweep from its settings snapshot.
   *
   * @param sweep the sweep whose values and sequence the frame carries
   *
   * @return the frame, with one channel per enabled trace and the trace-mode hold applied
   */
  [[nodiscard]] Frame make_frame(Sweep const &sweep);

  /** Delivers IQ blocks at the real sample rate until a stop is requested; the analyzer loop's counterpart (§4.5). */
  [[nodiscard]] Result<void> acquire_iq(Sink &sink);

  /**
   * The deaf wait of read, run and non-shaping writes: waits out a pending sweep and keeps its frame for the next acquire.
   *
   * @param progress the caller's Progress, on which busy_until is reported for a long pending sweep
   *
   * @return an error when a close or cancel ended the wait, nullopt otherwise
   */
  [[nodiscard]] std::optional<Error> wait_for_pending_sweep(Progress &progress);
  void set_busy(Progress &progress, std::chrono::steady_clock::time_point until);
  void clear_busy(Progress &progress);

  /**
   * Waits until the clock reaches the deadline; the slice is real time so a close or cancel is seen within ~10 ms.
   *
   * @return the stop that ended the wait early, or StopReason::none when the deadline was reached
   */
  StopReason wait_until(std::chrono::steady_clock::time_point deadline, Progress &progress);

  /**
   * Waits out a span of real time; used for IQ blocks, which are not scaled by speed.
   *
   * @return false when a stop was requested before the span elapsed
   */
  bool sleep_real(std::chrono::nanoseconds span, Progress &progress);

  Clock const &clock_;
  SimOptions options_;
  std::mt19937_64 rng_;

  Mode mode_ = Mode::analyzer;
  // analyzer settings
  double start_hz_ = 88e6;
  double stop_hz_ = 108e6;
  std::int64_t points_ = 1001;
  double rbw_hz_ = 0;   // resolved by recompute_derived() from span/500 when rbw_auto_
  bool rbw_auto_ = true;
  std::string detector_ = "peak";
  std::string trace_mode_ = "clear_write";
  double sweep_time_s_ = 0; // resolved by recompute_derived() from span and RBW when sweep_time_auto_
  bool sweep_time_auto_ = true;
  double ref_level_ = -20;        // top of the display's level axis, in unit_; plugin-side, shapes no data (sim.md)
  std::string unit_ = "dBm";      // the level unit (sim.md); a write of it is a schema change
  double display_range_db_ = 100; // level span from the reference level down; plugin-side
  bool trace2_ = false;
  bool continuous_ = true;
  // signal and generator settings
  double tone_hz_ = 100e6;
  double tone_dbm_ = -40;
  double generator_hz_ = 100e6;
  double generator_dbm_ = -30;
  bool generator_output_ = false;
  // iq settings
  double iq_center_hz_ = 100e6;
  double iq_sample_rate_hz_ = 1e6;
  std::int64_t iq_overflow_every_ = 0;
  // bookkeeping
  std::uint64_t settings_sequence_ = 1; // increments on every shapes_data change (§6.1)
  std::uint64_t sweeps_done_ = 0;       // device_sweep_count
  Sweep pending_;                       // the sweep in progress or finished and not yet delivered
  bool armed_once_ = false;             // single_sweep armed one sweep
  bool busy_set_ = false;               // the busy state currently reported to the Progress
  std::uint64_t iq_blocks_ = 0;         // blocks of the current stream run
  double iq_time_s_ = 0;                // x position of the next IQ block, in s from the stream start
  bool first_read_done_ = false;
  std::uint64_t held_sequence_ = 0;      // the sequence the trace hold buffers belong to
  std::vector<std::deque<std::vector<double>>> power_history_; // per channel: up to 10 sweeps in mW for trace_mode average
  std::vector<std::vector<double>> max_hold_dbm_;              // per channel: the held trace of trace_mode max_hold
};

// The RBW ladder of the simulator: 1-3-10 steps from 10 Hz to 3 MHz (sim.md).
std::vector<double> const &rbw_ladder() {
  static std::vector<double> const values = [] {
    std::vector<double> ladder;
    for (double decade = 10; decade <= 3e6; decade *= 10) {
      ladder.push_back(decade);
      ladder.push_back(3 * decade);
    }
    return ladder;
  }();
  return values;
}

/**
 * Returns the nearest allowed value on a log scale; sim.md coerces RBW this way.
 *
 * @param wanted the requested value; a non-positive one gives the smallest allowed
 * @param allowed the ladder, ascending
 *
 * @return the entry of allowed nearest to wanted on a log scale
 */
double nearest_on_log_scale(double wanted, std::vector<double> const &allowed) {
  double best = allowed.front();
  if (wanted > 0) {
    double best_distance = std::numeric_limits<double>::infinity();
    for (double value : allowed) {
      double const distance = std::abs(std::log(value) - std::log(wanted));
      if (distance < best_distance) {
        best = value;
        best_distance = distance;
      }
    }
  }
  return best;
}

// The noise floor in dBm: -174 + 10 log10(RBW * 1.065) + 10 dB noise figure (sim.md).
double noise_floor_dbm(double rbw_hz) {
  return -174.0 + 10.0 * std::log10(rbw_hz * 1.065) + 10.0;
}

// The detector's offset and noise sigma in dB (sim.md).
void detector_shape(std::string_view detector, double &offset_db, double &sigma_db) {
  if (detector == "peak") {
    offset_db = 5;
    sigma_db = 1;
  } else if (detector == "sample") {
    offset_db = -2.51;
    sigma_db = 5.6;
  } else { // rms
    offset_db = 0;
    sigma_db = 0.5;
  }
}

// A choice option whose label and tag_value are its id, as sim.md spells the detector and trace-mode options.
Choice option(std::string_view id) {
  return Choice{std::string{id}, std::string{id}, std::string{id}};
}

// A level in the sim's unit back to dBm and a dBm level into the unit (sim.md): 0 dBm is 223.6 mV at 50 Ω, so
// dBµV = dBm + 106.99, dBmV = dBm + 46.99, V and W linear.
double to_dbm(std::string_view unit, double value) {
  if (unit == "dBµV") {
    return value - 106.99;
  }
  if (unit == "dBmV") {
    return value - 46.99;
  }
  if (unit == "V") {
    return 20.0 * std::log10(value) + 13.01;
  }
  if (unit == "W") {
    return 10.0 * std::log10(value) + 30.0;
  }
  return value; // dBm
}

double from_dbm(double dbm, std::string_view unit) {
  if (unit == "dBµV") {
    return dbm + 106.99;
  }
  if (unit == "dBmV") {
    return dbm + 46.99;
  }
  if (unit == "V") {
    return std::pow(10.0, (dbm - 13.01) / 20.0);
  }
  if (unit == "W") {
    return std::pow(10.0, (dbm - 30.0) / 10.0);
  }
  return dbm;
}

// The entries of one write that move the sweep window; an inverted window is coerced onto the written edge (sim.md).
bool is_window_id(std::string_view id) {
  return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span";
}

Parameter param(std::string_view id, std::string_view label, Type type, std::string unit, std::string group) {
  Parameter p;
  p.id = std::string{id};
  p.label = std::string{label};
  p.type = type;
  p.unit = std::move(unit);
  p.group = std::string{group};
  return p;
}

// One row of the sim.md parameter table: the id, its type, whether it shapes data, and in which modes it exists.
struct Spec {
  std::string_view id;
  Type type;
  bool shapes;
  bool read_only;
  bool analyzer;
  bool generator;
  bool iq;
};

constexpr std::array specs = {
    Spec{"mode", Type::choice, true, false, true, true, true},
    Spec{"sweep.start", Type::real, true, false, true, false, false},
    Spec{"sweep.stop", Type::real, true, false, true, false, false},
    Spec{"sweep.center", Type::real, true, false, true, false, false},
    Spec{"sweep.span", Type::real, true, false, true, false, false},
    Spec{"sweep.points", Type::integer, true, false, true, false, false},
    Spec{"rbw", Type::real, true, false, true, false, false},
    Spec{"rbw.auto", Type::boolean, true, false, true, false, false},
    Spec{"detector", Type::choice, true, false, true, false, false},
    Spec{"trace[1].mode", Type::choice, true, false, true, false, false},
    Spec{"sweep_time", Type::real, true, false, true, false, false},
    Spec{"sweep_time.auto", Type::boolean, true, false, true, false, false},
    Spec{"unit.power", Type::choice, true, false, true, false, false},
    Spec{"ref_level", Type::real, false, false, true, false, false},
    Spec{"display.range", Type::real, false, false, true, false, false},
    Spec{"trace[2].enabled", Type::boolean, true, false, true, false, false},
    Spec{"continuous", Type::boolean, false, false, true, false, false},
    Spec{"tone.frequency", Type::real, false, false, true, true, true},
    Spec{"tone.level", Type::real, false, false, true, true, true},
    Spec{"noise_floor", Type::real, false, true, true, true, true},
    Spec{"enbw_ratio", Type::real, false, true, true, true, true},
    Spec{"generator.frequency", Type::real, true, false, false, true, false},
    Spec{"generator.level", Type::real, true, false, false, true, false},
    Spec{"generator.output", Type::boolean, true, false, false, true, false},
    Spec{"iq.center", Type::real, true, false, false, false, true},
    Spec{"iq.sample_rate", Type::real, true, false, false, false, true},
    Spec{"iq.overflow_every", Type::integer, false, false, false, false, true},
};

// The sample-rate choices of iq mode (sim.md).
std::vector<double> const iq_sample_rates = {1e6, 2e6, 4e6};

// What a write must know about an id in the current mode.
struct IdInfo {
  Type type = Type::real;
  bool exists = false;
  bool shapes = false;
  bool read_only = false;
};

IdInfo inspect(std::string_view id, Mode mode) {
  for (Spec const &row : specs) {
    if (row.id == id) {
      bool const in_mode =
          (mode == Mode::analyzer && row.analyzer) || (mode == Mode::generator && row.generator) || (mode == Mode::iq && row.iq);
      return {row.type, in_mode, row.shapes, row.read_only};
    }
  }
  return {};
}

// A real as a finite double; non-finite values are rejected (a device would silently misinterpret them).
std::optional<double> as_real(Value const &value) {
  if (auto const *d = std::get_if<double>(&value)) {
    if (std::isfinite(*d)) {
      return *d;
    }
    return std::nullopt;
  }
  if (auto const *i = std::get_if<std::int64_t>(&value)) {
    return static_cast<double>(*i);
  }
  return std::nullopt;
}

std::optional<std::int64_t> as_integer(Value const &value) {
  if (auto const *i = std::get_if<std::int64_t>(&value)) {
    return *i;
  }
  if (auto const *d = std::get_if<double>(&value); d && std::isfinite(*d) && std::floor(*d) == *d) { // inf -> int64 is UB
    return static_cast<std::int64_t>(*d);
  }
  return std::nullopt;
}

std::optional<bool> as_bool(Value const &value) {
  if (auto const *b = std::get_if<bool>(&value)) {
    return *b;
  }
  return std::nullopt;
}

std::optional<std::string> as_choice(Value const &value) {
  if (auto const *s = std::get_if<std::string>(&value)) {
    return *s;
  }
  return std::nullopt;
}

std::optional<double> parse_double(std::string_view text) {
  double value = 0;
  auto const *last = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(text.data(), last, value);
  if (ec == std::errc{} && ptr == last) {
    return value;
  }
  return std::nullopt;
}

std::optional<std::uint64_t> parse_count(std::string_view text) {
  std::uint64_t value = 0;
  auto const *last = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(text.data(), last, value);
  if (ec == std::errc{} && ptr == last) {
    return value;
  }
  return std::nullopt;
}

// A duration in seconds as the steady clock's duration.
steady_time::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<steady_time::duration>(std::chrono::duration<double>(seconds));
}

// Value equality; the variant's own == needs one for Table, which the SDK does not declare.
bool value_equals(Value const &a, Value const &b) {
  if (a.index() != b.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &x) -> bool {
        using Alternative = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<Alternative, Table>) {
          Table const &other = std::get<Table>(b);
          return x.columns == other.columns && x.rows == other.rows;
        } else {
          return x == std::get<Alternative>(b);
        }
      },
      a);
}

SimDevice::SimDevice(Clock const &clock, SimOptions const &options)
  : clock_(clock), options_(options), rng_(static_cast<std::uint64_t>(options.seed)) {
  recompute_derived(); // the auto RBW and sweep time follow the default window (sim.md)
}

Schema SimDevice::schema_for(Mode mode) const {
  Schema s;
  s.device_label = "Simulated analyzer (sim)";
  auto add = [&](Parameter p) { s.parameters.push_back(std::move(p)); };
  if (mode == Mode::analyzer) {
    s.groups.push_back(Group{"spectrum", "Spectrum", ""});
  } else if (mode == Mode::generator) {
    s.groups.push_back(Group{"generator", "Generator", ""});
  } else {
    s.groups.push_back(Group{"iq", "IQ", ""});
  }
  s.groups.push_back(Group{"tone", "Tone", ""});
  {
    Parameter p = param("mode", "Mode", Type::choice, "", "");
    p.description = "What the device does; changing it changes the schema.";
    p.tag = "device.mode";
    p.shapes_data = true;
    p.choices = {Choice{"analyzer", "Spectrum analyzer", ""}, Choice{"generator", "Generator", ""}, Choice{"iq", "IQ", ""}};
    add(p);
  }
  if (mode == Mode::analyzer) {
    for (auto const &[id, label, tag] : {std::tuple{"sweep.start", "Start", "spectrum.start"},
                                         std::tuple{"sweep.stop", "Stop", "spectrum.stop"},
                                         std::tuple{"sweep.center", "Center", "spectrum.center"},
                                         std::tuple{"sweep.span", "Span", "spectrum.span"}}) {
      Parameter p = param(id, label, Type::real, "Hz", "spectrum");
      p.description = "Part of the sweep window, in Hz.";
      p.ranges = {{0, 6e9, 0}};
      p.tag = tag;
      p.shapes_data = true;
      add(p);
    }
    Parameter points = param("sweep.points", "Points", Type::integer, "", "spectrum");
    points.description = "Points per trace.";
    points.ranges = {{11, 10001, 0}};
    points.tag = "spectrum.points";
    points.shapes_data = true;
    add(points);
    Parameter rbw = param("rbw", "RBW", Type::real, "Hz", "spectrum");
    rbw.description = "Resolution bandwidth; requests are coerced to the 1-3-10 ladder.";
    rbw.allowed = rbw_ladder();
    rbw.tag = "spectrum.rbw";
    rbw.shapes_data = true;
    add(rbw);
    Parameter rbw_auto = param("rbw.auto", "RBW auto", Type::boolean, "", "spectrum");
    rbw_auto.description = "RBW = span / 500, coerced to the ladder.";
    rbw_auto.auto_of = "rbw";
    rbw_auto.shapes_data = true;
    add(rbw_auto);
    Parameter detector = param("detector", "Detector", Type::choice, "", "spectrum");
    detector.description = "What each point of the trace holds.";
    detector.tag = "spectrum.detector";
    detector.shapes_data = true;
    detector.choices = {option("peak"), option("sample"), option("rms")};
    add(detector);
    Parameter trace_mode = param("trace[1].mode", "Trace mode", Type::choice, "", "spectrum");
    trace_mode.description = "Device-side trace processing; frames arrive already held.";
    trace_mode.tag = "spectrum.trace_mode";
    trace_mode.shapes_data = true;
    trace_mode.choices = {option("clear_write"), option("max_hold"), option("average")};
    add(trace_mode);
    Parameter sweep_time = param("sweep_time", "Sweep time", Type::real, "s", "spectrum");
    sweep_time.description = "Duration of one sweep.";
    sweep_time.ranges = {{0.01, 600, 0}};
    sweep_time.tag = "spectrum.sweep_time";
    sweep_time.shapes_data = true;
    add(sweep_time);
    Parameter sweep_time_auto = param("sweep_time.auto", "Sweep time auto", Type::boolean, "", "spectrum");
    sweep_time_auto.description = "Sweep time = 2 * span / RBW squared, clamped to 0.01-600 s.";
    sweep_time_auto.auto_of = "sweep_time";
    sweep_time_auto.shapes_data = true;
    add(sweep_time_auto);
    Parameter unit_power = param("unit.power", "Unit", Type::choice, "", "spectrum");
    unit_power.description = "The unit of the level axis; the reference level and the frames follow it.";
    unit_power.tag = "spectrum.level_unit";
    unit_power.shapes_data = true; // a write of it moves the settings sequence and drops a pending sweep (sim.md)
    unit_power.choices = {option("dBm"), option("dBµV"), option("dBmV"), option("V"), option("W")};
    add(unit_power);
    Parameter ref_level = param("ref_level", "Reference level", Type::real, unit_, "spectrum");
    ref_level.description = "Top of the display's level axis; the plugin holds it, it shapes no data.";
    ref_level.tag = "spectrum.ref_level";
    add(ref_level);
    Parameter display_range = param("display.range", "Display range", Type::real, "dB", "spectrum");
    display_range.description = "Level span from the reference level down; the plot's y axis follows it.";
    display_range.ranges = {{10, 200, 0}};
    display_range.tag = "spectrum.display_range";
    add(display_range);
    Parameter trace2 = param("trace[2].enabled", "Trace 2", Type::boolean, "", "spectrum");
    trace2.description = "Adds a second channel with the sample detector to every frame.";
    trace2.shapes_data = true;
    add(trace2);
    Parameter continuous = param("continuous", "Continuous", Type::boolean, "", "spectrum");
    continuous.description = "The device sweeps on its own; when off it sweeps only when armed.";
    continuous.tag = "spectrum.continuous";
    add(continuous);
    Action single;
    single.id = "single_sweep";
    single.label = "Single sweep";
    single.description = "Arms one sweep; its frame comes from acquire.";
    single.tag = "spectrum.single_sweep";
    single.group = "spectrum";
    s.actions.push_back(single);
    Stream spectrum;
    spectrum.id = "spectrum";
    spectrum.label = "Spectrum";
    spectrum.kind = StreamKind::trace;
    spectrum.group = "spectrum";
    spectrum.channels = trace2_ ? std::vector<Id>{"trace[1]", "trace[2]"} : std::vector<Id>{"trace[1]"};
    s.streams.push_back(spectrum);
  } else if (mode == Mode::generator) {
    for (auto const &[id, label, unit, tag] : {std::tuple{"generator.frequency", "Frequency", "Hz", "generator.frequency"},
                                               std::tuple{"generator.level", "Level", "dBm", "generator.level"}}) {
      Parameter p = param(id, label, Type::real, unit, "generator");
      p.description = "The generated signal.";
      if (unit == std::string_view{"Hz"}) {
        p.ranges = {{0, 6e9, 0}};
      }
      p.tag = tag;
      p.shapes_data = true; // the generated signal shapes what a measurement sees (device model §5)
      add(p);
    }
    Parameter output = param("generator.output", "Output", Type::boolean, "", "generator");
    output.description = "Switches the generator output on.";
    output.tag = "generator.output";
    output.shapes_data = true;
    add(output);
  } else {
    Parameter center = param("iq.center", "Center", Type::real, "Hz", "iq");
    center.description = "Center frequency of the received block.";
    center.ranges = {{0, 6e9, 0}};
    center.shapes_data = true;
    add(center);
    Parameter rate = param("iq.sample_rate", "Sample rate", Type::real, "Hz", "iq");
    rate.description = "Samples per second; requests are coerced to one of the allowed rates.";
    rate.allowed = iq_sample_rates;
    rate.shapes_data = true;
    add(rate);
    Parameter overflow = param("iq.overflow_every", "Overflow every", Type::integer, "", "iq");
    overflow.description = "Every n-th block skips one block of time and sets gap; 0 never.";
    overflow.ranges = {{0, 1000, 0}};
    add(overflow);
    Stream rx;
    rx.id = "rx";
    rx.label = "IQ receiver";
    rx.kind = StreamKind::iq;
    rx.group = "iq";
    rx.channels = {Id{"rx[1]"}};
    s.streams.push_back(rx);
  }
  {
    Parameter frequency = param("tone.frequency", "Tone frequency", Type::real, "Hz", "tone");
    frequency.description = "Frequency of the simulated tone.";
    frequency.ranges = {{0, 6e9, 0}};
    add(frequency);
    Parameter level = param("tone.level", "Tone level", Type::real, "dBm", "tone");
    level.description = "Level of the simulated tone.";
    add(level);
    Parameter noise = param("noise_floor", "Noise floor", Type::real, "dBm", "");
    noise.description = "Noise floor: -174 dBm/Hz + 10 log10(RBW * ENBW) + a 10 dB noise figure.";
    noise.access = Access::read;
    add(noise);
    Parameter enbw = param("enbw_ratio", "ENBW ratio", Type::real, "", "");
    enbw.description = "Equivalent noise bandwidth divided by RBW.";
    enbw.access = Access::read;
    enbw.tag = "spectrum.enbw_ratio";
    add(enbw);
  }
  Action self_test;
  self_test.id = "self_test";
  self_test.label = "Self test";
  self_test.description = "Runs for five seconds and reports pass.";
  self_test.long_running = true;
  self_test.cancellable = true;
  self_test.results.push_back(param("result", "Result", Type::text, "", ""));
  s.actions.push_back(self_test);
  return s;
}

Schema SimDevice::schema() { return schema_for(mode_); }

Value SimDevice::value_of(Id const &id) const {
  if (id == "mode") {
    return Value{mode_name(mode_)};
  }
  if (id == "sweep.start") {
    return Value{start_hz_};
  }
  if (id == "sweep.stop") {
    return Value{stop_hz_};
  }
  if (id == "sweep.center") {
    return Value{(start_hz_ + stop_hz_) / 2};
  }
  if (id == "sweep.span") {
    return Value{stop_hz_ - start_hz_};
  }
  if (id == "sweep.points") {
    return Value{points_};
  }
  if (id == "rbw") {
    return Value{rbw_hz_};
  }
  if (id == "rbw.auto") {
    return Value{rbw_auto_};
  }
  if (id == "detector") {
    return Value{detector_};
  }
  if (id == "trace[1].mode") {
    return Value{trace_mode_};
  }
  if (id == "sweep_time") {
    return Value{sweep_time_s_};
  }
  if (id == "sweep_time.auto") {
    return Value{sweep_time_auto_};
  }
  if (id == "unit.power") {
    return Value{unit_};
  }
  if (id == "ref_level") {
    return Value{ref_level_};
  }
  if (id == "display.range") {
    return Value{display_range_db_};
  }
  if (id == "trace[2].enabled") {
    return Value{trace2_};
  }
  if (id == "continuous") {
    return Value{continuous_};
  }
  if (id == "tone.frequency") {
    return Value{tone_hz_};
  }
  if (id == "tone.level") {
    return Value{tone_dbm_};
  }
  if (id == "noise_floor") {
    return Value{noise_floor_dbm(rbw_hz_)};
  }
  if (id == "enbw_ratio") {
    return Value{1.065};
  }
  if (id == "generator.frequency") {
    return Value{generator_hz_};
  }
  if (id == "generator.level") {
    return Value{generator_dbm_};
  }
  if (id == "generator.output") {
    return Value{generator_output_};
  }
  if (id == "iq.center") {
    return Value{iq_center_hz_};
  }
  if (id == "iq.sample_rate") {
    return Value{iq_sample_rate_hz_};
  }
  if (id == "iq.overflow_every") {
    return Value{iq_overflow_every_};
  }
  return Value{};
}

void SimDevice::recompute_derived() {
  double const span = stop_hz_ - start_hz_;
  if (rbw_auto_) {
    rbw_hz_ = nearest_on_log_scale(span / 500.0, rbw_ladder());
  }
  if (sweep_time_auto_) {
    double const time = span <= 0 ? min_sweep_s : 2.0 * span / (rbw_hz_ * rbw_hz_);
    sweep_time_s_ = std::clamp(time, 0.01, 600.0);
  }
}

void SimDevice::set_busy(Progress &progress, steady_time until) {
  busy_set_ = true;
  progress.busy_until(until, "sweep in progress");
}

void SimDevice::clear_busy(Progress &progress) {
  if (busy_set_) {
    busy_set_ = false;
    progress.not_busy();
  }
}

StopReason SimDevice::wait_until(steady_time deadline, Progress &progress) {
  for (;;) {
    if (clock_.now() >= deadline) {
      return StopReason::none;
    }
    if (StopReason const stop = progress.stop_requested(); stop != StopReason::none) {
      return stop;
    }
    std::this_thread::sleep_for(wait_slice);
  }
}

bool SimDevice::sleep_real(std::chrono::nanoseconds span, Progress &progress) {
  auto const until = std::chrono::steady_clock::now() + span;
  while (std::chrono::steady_clock::now() < until) {
    if (progress.stop_requested() != StopReason::none) {
      return false;
    }
    std::this_thread::sleep_for(iq_slice);
  }
  return true;
}

std::optional<Error> SimDevice::wait_for_pending_sweep(Progress &progress) {
  if (pending_.running && clock_.now() < pending_.end) {
    if (pending_.clock_duration_s > busy_report_s && !busy_set_) {
      set_busy(progress, pending_.end);
    }
    if (StopReason const stop = wait_until(pending_.end, progress); stop != StopReason::none) {
      char const *why = stop == StopReason::close ? "close" : "cancel";
      return Error{Code::cancelled, std::string{"sim: the wait for the pending sweep ended on "} + why, ""};
    }
    clear_busy(progress); // the sweep is over; its frame stays for the next acquire (§4.5)
  }
  return std::nullopt;
}

void SimDevice::arm_sweep() {
  recompute_derived();
  pending_ = Sweep{};
  pending_.running = true;
  double const duration_s = std::max(sweep_time_s_ / options_.speed, min_sweep_s);
  pending_.clock_duration_s = duration_s; // the busy rule works on the scaled duration (sim.md)
  pending_.end = clock_.now() + seconds_duration(duration_s);
  pending_.wall_start = std::chrono::system_clock::now();
  pending_.start_hz = start_hz_;
  pending_.stop_hz = stop_hz_;
  pending_.points = points_;
  pending_.rbw_hz = rbw_hz_;
  pending_.rbw_auto = rbw_auto_;
  pending_.detector = detector_;
  pending_.trace_mode = trace_mode_;
  pending_.unit = unit_;
  pending_.trace2 = trace2_;
  pending_.tone_hz = tone_hz_;
  pending_.tone_dbm = tone_dbm_;
  pending_.sweep_time_s = sweep_time_s_;
  pending_.sweep_time_auto = sweep_time_auto_;
  pending_.sequence = settings_sequence_;
}

Frame SimDevice::make_frame(Sweep const &sweep) {
  Frame f;
  f.stream = "spectrum";
  f.settings_sequence = sweep.sequence;
  f.device_sweep_count = sweeps_done_;
  auto const count = static_cast<std::uint32_t>(sweep.points);
  f.x = Axis{Grid{sweep.start_hz, sweep.stop_hz, count}, "Hz"};
  f.time_start = sweep.wall_start;
  f.time = std::chrono::system_clock::now();
  f.provenance = {
      {Id{"mode"}, Value{std::string{"analyzer"}}},
      {Id{"sweep.start"}, Value{sweep.start_hz}},
      {Id{"sweep.stop"}, Value{sweep.stop_hz}},
      {Id{"sweep.center"}, Value{(sweep.start_hz + sweep.stop_hz) / 2}},
      {Id{"sweep.span"}, Value{sweep.stop_hz - sweep.start_hz}},
      {Id{"sweep.points"}, Value{sweep.points}},
      {Id{"rbw"}, Value{sweep.rbw_hz}},
      {Id{"rbw.auto"}, Value{sweep.rbw_auto}},
      {Id{"detector"}, Value{sweep.detector}},
      {Id{"trace[1].mode"}, Value{sweep.trace_mode}},
      {Id{"sweep_time"}, Value{sweep.sweep_time_s}},
      {Id{"sweep_time.auto"}, Value{sweep.sweep_time_auto}},
      {Id{"unit.power"}, Value{sweep.unit}},
      {Id{"trace[2].enabled"}, Value{sweep.trace2}},
  };
  std::size_t const n = static_cast<std::size_t>(sweep.points);
  std::vector<std::string> detectors = {sweep.detector};
  if (sweep.trace2) {
    detectors.push_back("sample"); // trace[2] always carries the sample detector (sim.md)
  }
  if (sweep.sequence != held_sequence_) {
    power_history_.clear();
    max_hold_dbm_.clear();
    held_sequence_ = sweep.sequence; // hold and average restart with a new settings sequence
  }
  double const floor_dbm = noise_floor_dbm(sweep.rbw_hz);
  std::normal_distribution<double> unit_noise(0.0, 1.0);
  for (std::size_t ch = 0; ch < detectors.size(); ++ch) {
    double offset_db = 0;
    double sigma_db = 0;
    detector_shape(detectors[ch], offset_db, sigma_db);
    std::vector<double> raw(n);
    for (std::size_t i = 0; i < n; ++i) {
      double const frequency_hz =
          sweep.start_hz + (sweep.stop_hz - sweep.start_hz) * static_cast<double>(i) / static_cast<double>(n - 1);
      double const noise_db = floor_dbm + offset_db + sigma_db * unit_noise(rng_);
      double const detune = (frequency_hz - sweep.tone_hz) / (sweep.rbw_hz / 2);
      double const tone_shape_db = sweep.tone_dbm - 3.01 * detune * detune;
      double const power = std::pow(10.0, noise_db / 10.0) + std::pow(10.0, tone_shape_db / 10.0);
      raw[i] = 10.0 * std::log10(power);
    }
    std::vector<double> out;
    if (sweep.trace_mode == "max_hold") {
      if (max_hold_dbm_.size() < detectors.size()) {
        max_hold_dbm_.resize(detectors.size());
      }
      std::vector<double> &held = max_hold_dbm_[ch];
      if (held.size() != n) {
        held = raw;
      } else {
        for (std::size_t i = 0; i < n; ++i) {
          held[i] = std::max(held[i], raw[i]);
        }
      }
      out = held;
    } else if (sweep.trace_mode == "average") {
      if (power_history_.size() < detectors.size()) {
        power_history_.resize(detectors.size());
      }
      std::deque<std::vector<double>> &ring = power_history_[ch];
      if (!ring.empty() && ring.front().size() != n) {
        ring.clear(); // a point-count change restarts the average, as max_hold does
      }
      std::vector<double> powers(n);
      for (std::size_t i = 0; i < n; ++i) {
        powers[i] = std::pow(10.0, raw[i] / 10.0);
      }
      ring.push_back(std::move(powers));
      if (ring.size() > 10) {
        ring.pop_front(); // the simulator averages the last ten sweeps in power (sim.md)
      }
      std::vector<double> mean(n, 0);
      for (auto const &sweep_powers : ring) {
        for (std::size_t i = 0; i < n; ++i) {
          mean[i] += sweep_powers[i];
        }
      }
      for (double &value : mean) {
        value = 10.0 * std::log10(value / static_cast<double>(ring.size()));
      }
      out = std::move(mean);
    } else {
      out = std::move(raw);
    }
    std::vector<float> data(n);
    for (std::size_t i = 0; i < n; ++i) {
      data[i] = static_cast<float>(from_dbm(out[i], sweep.unit)); // the frame carries the selected unit (sim.md)
    }
    f.channels.push_back(Channel{ch == 0 ? Id{"trace[1]"} : Id{"trace[2]"}, sweep.unit, std::move(data)});
  }
  return f;
}

Result<void> SimDevice::acquire_iq(Sink &sink) {
  for (;;) {
    if (StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if (stop == StopReason::close) {
        return std::unexpected(Error{Code::cancelled, "sim: acquire was ended by close", ""}); // §4.1
      }
      return Result<void>{}; // pause and idle stop the block loop without losing the stream position (§4.5)
    }
    double const block_s = static_cast<double>(iq_block_samples) / iq_sample_rate_hz_;
    bool const gap = iq_overflow_every_ > 0 &&
                     ((iq_blocks_ + 1) % static_cast<std::uint64_t>(iq_overflow_every_)) == 0; // every n-th block overflows
    ++iq_blocks_;
    if (gap) {
      iq_time_s_ += block_s; // the overflow loses one block of time before this block (sim.md, §6 gap)
    }
    Frame f;
    f.stream = "rx";
    f.settings_sequence = settings_sequence_;
    f.x = Axis{Grid{iq_time_s_, iq_time_s_ + block_s, iq_block_samples}, "s"};
    f.time = std::chrono::system_clock::now();
    f.time_start = f.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(
                               std::chrono::duration<double>(block_s));
    f.gap = gap;
    f.provenance = {
        {Id{"mode"}, Value{std::string{"iq"}}},
        {Id{"iq.center"}, Value{iq_center_hz_}},
        {Id{"iq.sample_rate"}, Value{iq_sample_rate_hz_}},
    };
    double const delta_hz = tone_hz_ - iq_center_hz_;
    bool const tone_on = std::abs(delta_hz) <= iq_sample_rate_hz_ / 2;
    std::normal_distribution<double> noise(0.0, 0.001); // -60 dBFS (sim.md)
    std::vector<std::complex<float>> samples;
    samples.reserve(iq_block_samples);
    for (std::uint32_t i = 0; i < iq_block_samples; ++i) {
      double const time_s = iq_time_s_ + static_cast<double>(i) / iq_sample_rate_hz_;
      double const re = noise(rng_) + (tone_on ? std::cos(two_pi * delta_hz * time_s) : 0.0);
      double const im = noise(rng_) + (tone_on ? std::sin(two_pi * delta_hz * time_s) : 0.0);
      samples.emplace_back(static_cast<float>(re), static_cast<float>(im));
    }
    f.channels.push_back(Channel{Id{"rx[1]"}, "", std::move(samples)}); // complex samples are linear, unit "" (device model §6)
    iq_time_s_ += block_s; // x continues across blocks (§6.3)
    sink.frame(std::move(f));
    if (options_.disconnect_after != 0 && iq_blocks_ >= options_.disconnect_after) {
      return std::unexpected(Error{Code::disconnected, "sim: the simulated device went away", ""});
    }
    if (!sleep_real(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::duration<double>(block_s)), sink)) {
      if (sink.stop_requested() == StopReason::close) {
        return std::unexpected(Error{Code::cancelled, "sim: acquire was ended by close", ""}); // §4.1
      }
      return Result<void>{}; // blocks come at the real sample rate; pause or idle ends acquire (sim.md)
    }
  }
}

Result<void> SimDevice::acquire(Sink &sink) {
  if (mode_ == Mode::generator) {
    return Result<void>{}; // generator mode has no stream (sim.md)
  }
  if (mode_ == Mode::iq) {
    return acquire_iq(sink);
  }
  for (;;) {
    if (StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      if (stop == StopReason::close) {
        return std::unexpected(Error{Code::cancelled, "sim: acquire was ended by close", ""}); // §4.1
      }
      if (!pending_.running) {
        clear_busy(sink); // returning with no pending sweep means the device is responsive; busy must not linger (§4.5)
      }
      return Result<void>{}; // pause and idle are the returns the runner asked for, not failures (§4.5)
    }
    if (!pending_.running) {
      bool const arm = continuous_ || armed_once_;
      armed_once_ = false;
      if (!arm) {
        return Result<void>{}; // stopped: the runner calls acquire again after 1 s (§4.5)
      }
      arm_sweep();
      if (pending_.clock_duration_s > busy_report_s) {
        set_busy(sink, pending_.end);
      }
    }
    if (StopReason const stop = wait_until(pending_.end, sink); stop != StopReason::none) {
      if (stop == StopReason::close) {
        return std::unexpected(Error{Code::cancelled, "sim: acquire was ended by close", ""}); // the sweep stays pending (§4.1)
      }
      return Result<void>{}; // pause and idle keep the sweep pending for the next acquire (§4.5)
    }
    pending_.running = false;
    ++sweeps_done_;
    Frame frame = make_frame(pending_);
    sink.frame(std::move(frame));
    // sim.md: not_busy when the sweep's output is delivered, unless the next sweep calls busy_until at once — so a
    // continuous run of long sweeps announces its new end instead of flickering through not_busy every cycle.
    bool const will_arm = continuous_ || armed_once_;
    recompute_derived(); // the next arm's sweep time is what it will announce
    if (!will_arm || std::max(sweep_time_s_ / options_.speed, min_sweep_s) <= busy_report_s) {
      clear_busy(sink);
    }
    if (options_.disconnect_after != 0 && sweeps_done_ >= options_.disconnect_after) {
      return std::unexpected(Error{Code::disconnected, "sim: the simulated device went away", ""});
    }
  }
}

Result<Values> SimDevice::read(std::span<const Id> ids, Progress &progress) {
  if (!first_read_done_) {
    first_read_done_ = true;
    if (options_.fail_open) {
      return std::unexpected(Error{Code::io_error, "sim: the first read failed", ""});
    }
  }
  if (auto const error = wait_for_pending_sweep(progress); error) {
    return std::unexpected(*error);
  }
  recompute_derived();
  Values values;
  if (ids.empty()) {
    for (Parameter const &p : schema_for(mode_).parameters) {
      if (p.access != Access::write) {
        values.emplace_back(p.id, value_of(p.id));
      }
    }
    return values;
  }
  for (Id const &id : ids) {
    if (!inspect(id, mode_).exists) {
      return std::unexpected(
          Error{Code::invalid_argument, "sim: not a parameter of this mode", id});
    }
    values.emplace_back(id, value_of(id));
  }
  return values;
}

Result<WriteReport> SimDevice::write(Values const &changes, Progress &progress) {
  WriteReport report;
  std::vector<std::pair<Id, Value>> touched; // each id at most once, with the value it had before this write
  auto touch = [&](Id const &id) {
    if (inspect(id, mode_).exists && std::none_of(touched.begin(), touched.end(), [&](auto const &e) { return e.first == id; })) {
      touched.emplace_back(id, value_of(id));
    }
  };
  for (Id const &id :
       {Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rbw.auto"},
        Id{"sweep_time"}, Id{"sweep_time.auto"}, Id{"ref_level"}}) {
    touch(id); // the side effects of a change land on these (sim.md); a unit write converts ref_level
  }

  // The window this write would end with: its window entries applied in request order on the current window; entries
  // the branches below reject move nothing. A written edge outside the range is clamped to the nearest limit first
  // (device model §4.2). An edge entry that would invert the window wins and the other edge collapses onto it — the
  // sim's smallest span is 0 (sim.md, device model §4.2).
  double window_start = start_hz_;
  double window_stop = stop_hz_;
  bool window_coerced = false;
  bool window_rejected = false; // a negative span inverts the window and there is no edge to keep: every window entry is rejected
  for (auto const &[id, value] : changes) {
    auto const wanted = as_real(value);
    if (id == "sweep.span" && wanted && *wanted < 0) {
      window_rejected = true; // device model §4.2: the write inverts without a written edge entry
      continue;
    }
    if (!is_window_id(id) || !wanted) {
      continue;
    }
    if (id == "sweep.start") {
      window_start = std::clamp(*wanted, 0.0, 6e9);
    } else if (id == "sweep.stop") {
      window_stop = std::clamp(*wanted, 0.0, 6e9);
    } else if (id == "sweep.center") { // the center keeps the current span, clamped to the schema range
      double const width = window_stop - window_start;
      window_start = std::clamp(*wanted - width / 2, 0.0, 6e9);
      window_stop = std::clamp(*wanted + width / 2, 0.0, 6e9);
    } else { // the span keeps the current center
      double const middle = (window_start + window_stop) / 2;
      window_start = std::clamp(middle - *wanted / 2, 0.0, 6e9);
      window_stop = std::clamp(middle + *wanted / 2, 0.0, 6e9);
    }
    if (window_start > window_stop) { // only an edge entry can invert the window; it wins, the other edge moves to it
      if (id == "sweep.start") {
        window_stop = window_start;
      } else {
        window_start = window_stop;
      }
      window_coerced = true;
    } else if (id == "sweep.start" || id == "sweep.stop") {
      window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  }

  for (auto const &[id, value] : changes) {
    touch(id);
    WriteResult result{id, Outcome::rejected, Value{}, ""};
    IdInfo const info = inspect(id, mode_);
    if (!info.exists) {
      result.message = "not a parameter in this mode";
    } else if (info.read_only) {
      result.message = "read-only";
    } else if (id == "mode") {
      if (auto const wanted = as_choice(value); wanted && (*wanted == "analyzer" || *wanted == "generator" || *wanted == "iq")) {
        mode_ = mode_from(*wanted);
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else {
        result.message = "not one of analyzer, generator, iq";
      }
    } else if (info.type == Type::real) {
      auto wanted = as_real(value);
      if (is_window_id(id) && window_rejected) {
        result.message = "the window must end above its start"; // the negative span rejects every window entry of the write
      } else if (!wanted) {
        result.message = "not a number";
      } else if (id == "rbw") {
        double const coerced = nearest_on_log_scale(*wanted, rbw_ladder());
        rbw_hz_ = coerced;
        rbw_auto_ = false;
        result = {id, *wanted == coerced ? Outcome::applied : Outcome::coerced, Value{coerced}, ""};
      } else if (id == "iq.sample_rate") {
        double const coerced = nearest_on_log_scale(*wanted, iq_sample_rates);
        iq_sample_rate_hz_ = coerced;
        result = {id, *wanted == coerced ? Outcome::applied : Outcome::coerced, Value{coerced}, ""};
      } else if ((id == "tone.frequency" || id == "generator.frequency" || id == "iq.center") &&
                 (*wanted < 0 || *wanted > 6e9)) {
        double const clamped = std::clamp(*wanted, 0.0, 6e9); // device model §4.2: coerced to the nearest limit
        if (id == "tone.frequency") {
          tone_hz_ = clamped;
        } else if (id == "generator.frequency") {
          generator_hz_ = clamped;
        } else {
          iq_center_hz_ = clamped;
        }
        result = {id, Outcome::coerced, Value{clamped}, "outside 0-6 GHz, clamped"};
      } else if (is_window_id(id)) {
        if (window_coerced) {
          // The window entries of a coerced write report the window the device holds, not their own value (§4.2).
          double const ends_with = id == "sweep.start"    ? window_start
                                   : id == "sweep.stop"   ? window_stop
                                   : id == "sweep.center" ? (window_start + window_stop) / 2
                                                          : window_stop - window_start;
          result = {id, Outcome::coerced, Value{ends_with}, "the window collapsed onto the written edge"};
        } else if (id == "sweep.start") {
          double const edge = std::clamp(*wanted, 0.0, 6e9);
          start_hz_ = edge;
          result = edge == *wanted ? WriteResult{id, Outcome::applied, Value{edge}, ""}
                                   : WriteResult{id, Outcome::coerced, Value{edge}, "the window was clamped to 0-6 GHz"};
        } else if (id == "sweep.stop") {
          double const edge = std::clamp(*wanted, 0.0, 6e9);
          stop_hz_ = edge;
          result = edge == *wanted ? WriteResult{id, Outcome::applied, Value{edge}, ""}
                                   : WriteResult{id, Outcome::coerced, Value{edge}, "the window was clamped to 0-6 GHz"};
        } else if (id == "sweep.center") {
          double const span = stop_hz_ - start_hz_;
          auto const raw_start = *wanted - span / 2; // the derived window stays inside 0-6 GHz (the schema range)
          auto const raw_stop = *wanted + span / 2;
          start_hz_ = std::clamp(raw_start, 0.0, 6e9);
          stop_hz_ = std::clamp(raw_stop, 0.0, 6e9);
          bool const moved = start_hz_ != raw_start || stop_hz_ != raw_stop; // §4.2: report the value as read back
          result = {id, moved ? Outcome::coerced : Outcome::applied, Value{(start_hz_ + stop_hz_) / 2},
                    moved ? "the window was clamped to 0-6 GHz" : ""};
        } else {
          double const center = (start_hz_ + stop_hz_) / 2;
          auto const raw_start = center - *wanted / 2;
          auto const raw_stop = center + *wanted / 2;
          start_hz_ = std::clamp(raw_start, 0.0, 6e9);
          stop_hz_ = std::clamp(raw_stop, 0.0, 6e9);
          bool const moved = start_hz_ != raw_start || stop_hz_ != raw_stop;
          result = {id, moved ? Outcome::coerced : Outcome::applied, Value{stop_hz_ - start_hz_},
                    moved ? "the window was clamped to 0-6 GHz" : ""};
        }
      } else if (id == "ref_level") {
        ref_level_ = *wanted;
        result = {id, Outcome::applied, value, ""};
      } else if (id == "display.range") {
        double const clamped = std::clamp(*wanted, 10.0, 200.0); // device model §4.2: coerced to the nearest limit
        display_range_db_ = clamped;
        result = clamped == *wanted ? WriteResult{id, Outcome::applied, Value{clamped}, ""}
                                    : WriteResult{id, Outcome::coerced, Value{clamped}, "outside 10-200, clamped"};
      } else if (id == "sweep_time") {
        double const clamped = std::clamp(*wanted, 0.01, 600.0);
        sweep_time_s_ = clamped;
        sweep_time_auto_ = false;
        result = clamped == *wanted ? WriteResult{id, Outcome::applied, Value{clamped}, ""}
                                    : WriteResult{id, Outcome::coerced, Value{clamped}, "outside 0.01-600 s, clamped"};
      } else if (id == "tone.level" || id == "generator.level") {
        if (id == "tone.level") {
          tone_dbm_ = *wanted;
        } else {
          generator_dbm_ = *wanted;
        }
        result = {id, Outcome::applied, value, ""};
      } else if (id == "tone.frequency") {
        tone_hz_ = *wanted;
        result = {id, Outcome::applied, value, ""};
      } else if (id == "generator.frequency") {
        generator_hz_ = *wanted;
        result = {id, Outcome::applied, value, ""};
      } else if (id == "iq.center") {
        iq_center_hz_ = *wanted;
        result = {id, Outcome::applied, value, ""};
      } else {
        result.message = "not writable";
      }
    } else if (info.type == Type::integer) {
      auto wanted = as_integer(value);
      if (!wanted) {
        result.message = "not an integer";
      } else if (id == "sweep.points") {
        std::int64_t const clamped = std::clamp<std::int64_t>(*wanted, 11, 10001); // device model §4.2
        points_ = clamped;
        result = clamped == *wanted ? WriteResult{id, Outcome::applied, Value{clamped}, ""}
                                    : WriteResult{id, Outcome::coerced, Value{clamped}, "outside 11-10001, clamped"};
      } else if (id == "iq.overflow_every") {
        std::int64_t const clamped = std::clamp<std::int64_t>(*wanted, 0, 1000);
        iq_overflow_every_ = clamped;
        result = clamped == *wanted ? WriteResult{id, Outcome::applied, Value{clamped}, ""}
                                    : WriteResult{id, Outcome::coerced, Value{clamped}, "outside 0-1000, clamped"};
      } else {
        result.message = "not writable";
      }
    } else if (info.type == Type::boolean) {
      auto wanted = as_bool(value);
      if (!wanted) {
        result.message = "not a boolean";
      } else if (id == "rbw.auto") {
        rbw_auto_ = *wanted;
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else if (id == "sweep_time.auto") {
        sweep_time_auto_ = *wanted;
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else if (id == "trace[2].enabled") {
        trace2_ = *wanted;
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else if (id == "continuous") {
        continuous_ = *wanted;
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else if (id == "generator.output") {
        generator_output_ = *wanted;
        result = {id, Outcome::applied, Value{*wanted}, ""};
      } else {
        result.message = "not writable"; // a boolean the write does not handle is never reported applied
      }
    } else if (info.type == Type::choice && (id == "detector" || id == "trace[1].mode" || id == "unit.power")) {
      auto wanted = as_choice(value); // mode is the other choice, handled above
      std::vector<std::string> const allowed =
          id == "detector"       ? std::vector<std::string>{"peak", "sample", "rms"}
          : id == "trace[1].mode" ? std::vector<std::string>{"clear_write", "max_hold", "average"}
                                  : std::vector<std::string>{"dBm", "dBµV", "dBmV", "V", "W"};
      if (!wanted || std::find(allowed.begin(), allowed.end(), *wanted) == allowed.end()) {
        result.message = "not one of the choices";
      } else {
        if (id == "detector") {
          detector_ = *wanted;
        } else if (id == "trace[1].mode") {
          trace_mode_ = *wanted;
        } else {
          // The reference-level number converts with the unit, as the FSH does (sim.md), so the axis stays on the trace.
          ref_level_ = from_dbm(to_dbm(unit_, ref_level_), *wanted);
          unit_ = *wanted;
        }
        result = {id, Outcome::applied, Value{*wanted}, ""};
      }
    } else {
      result.message = "not writable";
    }
    report.results.push_back(std::move(result));
  }

  if (window_coerced && !window_rejected) {
    start_hz_ = window_start; // the collapsed window lands as one window; the entries above only reported it
    stop_hz_ = window_stop;
  }
  recompute_derived(); // the auto values follow the applied changes
  bool shapes_changed = false;
  bool schema_changed = false;
  bool mode_changed = false;
  for (auto const &[id, old_value] : touched) {
    Value new_value = value_of(id);
    if (!value_equals(new_value, old_value)) {
      IdInfo const info = inspect(id, mode_);
      shapes_changed = shapes_changed || info.shapes;
      schema_changed = schema_changed || id == "mode" || id == "trace[2].enabled" || id == "unit.power";
      mode_changed = mode_changed || id == "mode";
      report.changed.emplace_back(id, std::move(new_value));
    }
  }
  if (mode_changed) {
    armed_once_ = false; // an arm belongs to the mode that armed it; it does not carry across a mode change (sim.md)
  }
  // A write that actually changes a shapes_data value aborts a pending sweep (the simulator can); one that changes no
  // shaping value is deaf to it and waits the sweep out, keeping its frame for the next acquire (sim.md, §4.2).
  if (shapes_changed) {
    if (pending_.running) {
      pending_.running = false;
      clear_busy(progress);
    }
  } else if (auto const error = wait_for_pending_sweep(progress); error) {
    return std::unexpected(*error);
  }

  if (shapes_changed) {
    ++settings_sequence_; // the plugin's counter moves with every shaping change (§6.1)
    power_history_.clear();
    max_hold_dbm_.clear();
    held_sequence_ = 0;
    iq_blocks_ = 0;
    iq_time_s_ = 0; // the iq stream restarts and x starts again at 0 (§6.3)
  }
  report.schema_changed = schema_changed;
  report.settings_sequence = settings_sequence_;
  return report;
}

Result<Values> SimDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  (void)arguments; // no sim action takes arguments
  if (auto const error = wait_for_pending_sweep(progress); error) {
    return std::unexpected(*error);
  }
  if (action == "single_sweep") {
    if (mode_ != Mode::analyzer) { // an analyzer action; it is absent from the other modes' schemas (sim.md)
      return std::unexpected(Error{Code::unsupported, "sim: single_sweep belongs to the analyzer", action});
    }
    armed_once_ = true; // acquire delivers the armed sweep (§4.5)
    return Values{};
  }
  if (action == "self_test") {
    double const total_s = 5.0 / options_.speed;
    auto const start = clock_.now();
    for (int tenth = 1; tenth <= 10; ++tenth) {
      auto const tick = start + seconds_duration(total_s * static_cast<double>(tenth) / 10.0);
      if (StopReason const stop = wait_until(tick, progress); stop != StopReason::none) {
        return std::unexpected(Error{Code::cancelled, "sim: the self test was cancelled", action});
      }
      progress.report(static_cast<double>(tenth) / 10.0, "self test");
    }
    return Values{{Id{"result"}, Value{std::string{"pass"}}}};
  }
  return std::unexpected(Error{Code::unsupported, "sim: unknown action", action});
}

} // namespace

std::string_view SimDriver::name() const { return "sim"; }

std::vector<Found> SimDriver::discover(DiscoveryContext const &context) {
  bool in_use = false;
  for (auto const &address : context.open) {
    if (auto const parsed = parse_address(address); parsed && parsed->plugin == "sim" && parsed->locator == "analyzer") {
      in_use = true;
    }
  }
  return {Found{"sim:analyzer", "Simulated analyzer", "sim-1", in_use}};
}

Result<std::unique_ptr<Device>> SimDriver::open(std::string_view address, Host &, Progress &) {
  auto parsed = parse_address(address);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  if (parsed->locator != "analyzer") {
    return std::unexpected(Error{Code::invalid_argument, "sim: unknown device " + parsed->locator, ""});
  }
  SimOptions options;
  for (auto const &[key, value] : parsed->options) { // an unknown option is a typo, not something to open a device with
    if (key != "speed" && key != "seed" && key != "disconnect_after" && key != "fail_open") {
      return std::unexpected(Error{Code::invalid_argument, "sim: unknown option " + key, ""});
    }
    (void)value;
  }
  auto find = [&](std::string_view key) -> std::optional<std::string_view> {
    auto const it = parsed->options.find(std::string{key});
    return it == parsed->options.end() ? std::nullopt : std::optional<std::string_view>{it->second};
  };
  if (auto const value = find("speed")) {
    auto parsed_value = parse_double(*value);
    if (!parsed_value || *parsed_value <= 0) {
      return std::unexpected(Error{Code::invalid_argument, "sim: speed must be a positive number", ""});
    }
    options.speed = *parsed_value;
  }
  if (auto const value = find("seed")) {
    auto parsed_value = parse_count(*value);
    if (!parsed_value) {
      return std::unexpected(Error{Code::invalid_argument, "sim: seed must be a number", ""});
    }
    options.seed = *parsed_value;
  }
  if (auto const value = find("disconnect_after")) {
    auto parsed_value = parse_count(*value);
    if (!parsed_value) {
      return std::unexpected(Error{Code::invalid_argument, "sim: disconnect_after must be a number", ""});
    }
    options.disconnect_after = *parsed_value;
  }
  if (auto const value = find("fail_open")) {
    if (*value == "1") {
      options.fail_open = true;
    } else if (*value != "0") {
      return std::unexpected(Error{Code::invalid_argument, "sim: fail_open must be 0 or 1", ""});
    }
  }
  return make_sim_analyzer(clock_, options);
}

std::unique_ptr<Device> make_sim_analyzer(Clock const &clock, SimOptions const &options) {
  return std::make_unique<SimDevice>(clock, options);
}
} // namespace rfbench::plugins::sim
