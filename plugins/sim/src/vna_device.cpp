// The simulated network analyzer `sim:vna`: the LibreVNA's network analyzer schema and its `s_parameters` stream,
// measuring the band-pass filter of vna_model.cpp with noise that follows the IF bandwidth and the stimulus level.

#include "sim_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

constexpr std::int64_t vna_min_points = 2;
constexpr std::int64_t vna_max_points = 4501;
constexpr double min_if_bandwidth_hz = 10;
constexpr double max_if_bandwidth_hz = 50e3;
constexpr double min_level_dbm = -40;
constexpr double max_level_dbm = 0;
// The receiver's noise in dB below the stimulus at an IF bandwidth of 1 kHz.
constexpr double noise_below_stimulus_db = 110;
// A center or span write whose window lands this close to the request applied it.
constexpr double frequency_tolerance_hz = 1e-6;

// The settings a sweep is taken under; a frame reports them as provenance.
struct VnaSettings {
  double start_hz = 1.5e9;
  double stop_hz = 3.5e9;
  std::int64_t points = 501;
  double if_bandwidth_hz = 1e3;
  double level_dbm = -40;
  bool full = false; // s_parameters.select: full measures S12 and S22 too
};

/**
 * One parameter of the schema.
 *
 * @return the parameter, read-write and tagged
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) id/label and unit/tag are literals at every call
Parameter param(std::string id, std::string label, Type type, std::string unit, std::string tag, bool shapes_data) {
  Parameter parameter;
  parameter.id = std::move(id);
  parameter.label = std::move(label);
  parameter.type = type;
  parameter.unit = std::move(unit);
  parameter.tag = std::move(tag);
  parameter.shapes_data = shapes_data;
  return parameter;
}

// The simulated network analyzer. Every method runs on the runner's one thread; it answers during a sweep, as the
// LibreVNA-GUI does, so it never reports busy.
class SimVna final : public Device {
public:
  SimVna(Clock const &clock, SimOptions const &options)
    : clock(clock), options(options), rng(options.seed), calibration(options.calibrated ? "SOLT" : "None") {}

  Schema schema() override {
    Schema schema;
    schema.device_label = "Simulated network analyzer";
    auto add = [&](Parameter parameter, Range range) {
      parameter.ranges = {range};
      schema.parameters.push_back(std::move(parameter));
    };
    Range const frequencies{.min = 0, .max = max_frequency_hz, .step = 0};
    add(param("sweep.start", "Start", Type::real, "Hz", "spectrum.start", true), frequencies);
    add(param("sweep.stop", "Stop", Type::real, "Hz", "spectrum.stop", true), frequencies);
    add(param("sweep.center", "Center", Type::real, "Hz", "spectrum.center", true), frequencies);
    add(param("sweep.span", "Span", Type::real, "Hz", "spectrum.span", true), frequencies);
    add(param("sweep.points", "Points", Type::integer, "", "spectrum.points", true),
        Range{.min = vna_min_points, .max = vna_max_points, .step = 1});
    Parameter bandwidth = param("if_bandwidth", "IF bandwidth", Type::real, "Hz", "vna.if_bandwidth", true);
    bandwidth.log_scale = true;
    add(bandwidth, Range{.min = min_if_bandwidth_hz, .max = max_if_bandwidth_hz, .step = 0});
    add(param("generator.level", "Level", Type::real, "dBm", "generator.level", true),
        Range{.min = min_level_dbm, .max = max_level_dbm, .step = 0});
    Parameter select = param("s_parameters.select", "S-parameters", Type::choice, "", "vna.parameters", true);
    select.choices = {Choice{.id = "forward", .label = "S11, S21", .tag_value = "s11,s21"},
                      Choice{.id = "full", .label = "S11, S21, S12, S22", .tag_value = "s11,s21,s12,s22"}};
    schema.parameters.push_back(select);
    Parameter calibrated = param("calibration.active", "Calibration", Type::text, "", "vna.calibration", true);
    calibrated.access = Access::read;
    schema.parameters.push_back(calibrated);
    schema.parameters.push_back(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous", false));
    Action single;
    single.id = "single_sweep";
    single.label = "Single sweep";
    single.description = "Arms one sweep; its frame comes from acquire.";
    single.tag = "spectrum.single_sweep";
    schema.actions.push_back(single);
    Stream stream;
    stream.id = "s_parameters";
    stream.label = "S-parameters";
    stream.channels = channels(settings.full);
    schema.streams.push_back(stream);
    return schema;
  }

  using Device::read;
  Result<Values> read(std::span<const Id> ids, [[maybe_unused]] Progress &progress) override {
    if (ids.empty()) {
      return snapshot();
    }
    Values values;
    for (Id const &id : ids) {
      Value value = value_of(id);
      if (std::holds_alternative<std::monostate>(value)) {
        return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: not a parameter of the VNA", .id = id});
      }
      values.emplace_back(id, std::move(value));
    }
    return values;
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    Values const before = snapshot();
    WriteReport report;
    for (auto const &[id, value] : changes) {
      report.results.push_back(apply(id, value));
    }
    bool shapes_changed = false;
    for (auto const &[id, old_value] : before) {
      Value now = value_of(id);
      if (!value_equals(now, old_value)) {
        shapes_changed = shapes_changed || id != "continuous";
        report.schema_changed = report.schema_changed || id == "s_parameters.select"; // the stream's channels follow it
        report.changed.emplace_back(id, std::move(now));
      }
    }
    if (shapes_changed) {
      ++settings_sequence;
      pending.reset(); // the simulator drops the sweep that runs under the old settings
    }
    report.settings_sequence = settings_sequence;
    return report;
  }

  Result<Values> run(Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) override {
    if (action != "single_sweep") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: no such action", .id = action});
    }
    armed = true;
    return Values{};
  }

  Result<void> acquire(Sink &sink) override {
    for (;;) {
      if (StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
        if (stop == StopReason::close) {
          return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
        }
        return Result<void>{}; // the sweep stays pending for the next acquire
      }
      if (!pending.has_value()) {
        if (!continuous && !armed) {
          return Result<void>{}; // stopped: the runner calls acquire again later
        }
        armed = false;
        double const sweep_s = static_cast<double>(settings.points) / settings.if_bandwidth_hz / options.speed;
        pending = Pending{.settings = settings,
                          .sequence = settings_sequence,
                          .end = clock.now() + seconds_duration(std::max(sweep_s, min_sweep_s)),
                          .wall_start = std::chrono::system_clock::now(),
                          .switches = ecal_switches()};
      }
      if (clock.now() < pending->end) {
        std::this_thread::sleep_for(wait_slice);
        continue;
      }
      sink.frame(make_frame(*pending));
      pending.reset();
      if (options.disconnect_after != 0 && ++sweeps_done >= options.disconnect_after) {
        return std::unexpected(Error{.code = Code::disconnected, .message = "sim: the VNA is gone", .id = ""});
      }
    }
  }

private:
  struct Pending {
    VnaSettings settings;
    std::uint64_t sequence = 0;
    SteadyTime end;
    std::chrono::system_clock::time_point wall_start;
    std::array<std::string, ecal_port_count> switches; // the module as the sweep started: a sweep sees what was there then
  };

  /**
   * The channel ids of the stream.
   *
   * @param full whether all four S-parameters are measured
   *
   * @return s11, s21 and, when full, s12, s22
   */
  static std::vector<Id> channels(bool full) {
    return full ? std::vector<Id>{"s11", "s21", "s12", "s22"} : std::vector<Id>{"s11", "s21"};
  }

  /**
   * The value of a parameter as the settings have it now.
   *
   * @param id the parameter
   *
   * @return its value, monostate for an id the VNA does not have
   */
  [[nodiscard]] Value value_of(Id const &id) const { return value_in(settings, id); }

  /**
   * The value of a parameter under the given settings.
   *
   * @param from the settings
   * @param id the parameter
   *
   * @return its value, monostate for an id the VNA does not have
   */
  [[nodiscard]] Value value_in(VnaSettings const &from, Id const &id) const {
    if (id == "sweep.start") {
      return from.start_hz;
    }
    if (id == "sweep.stop") {
      return from.stop_hz;
    }
    if (id == "sweep.center") {
      return (from.start_hz + from.stop_hz) / 2;
    }
    if (id == "sweep.span") {
      return from.stop_hz - from.start_hz;
    }
    if (id == "sweep.points") {
      return from.points;
    }
    if (id == "if_bandwidth") {
      return from.if_bandwidth_hz;
    }
    if (id == "generator.level") {
      return from.level_dbm;
    }
    if (id == "s_parameters.select") {
      return std::string{from.full ? "full" : "forward"};
    }
    if (id == "calibration.active") {
      return calibration;
    }
    if (id == "continuous") {
      return continuous;
    }
    return std::monostate{};
  }

  /** Every readable value, in schema order. */
  [[nodiscard]] Values snapshot() const {
    Values values;
    for (char const *id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "if_bandwidth",
                           "generator.level", "s_parameters.select", "calibration.active", "continuous"}) {
      values.emplace_back(id, value_of(id));
    }
    return values;
  }

  /**
   * Applies one change: numbers outside their range are coerced to the nearest limit, a window edge past the other
   * edge drags it along.
   *
   * @param id the parameter
   * @param value the requested value
   *
   * @return what the device did, with the value it holds afterwards
   */
  WriteResult apply(Id const &id, Value const &value) {
    auto result = [&](Outcome outcome, std::string message = {}) {
      return WriteResult{.id = id, .outcome = outcome, .value = value_of(id), .message = std::move(message)};
    };
    auto clamped = [&](double wanted, double low, double high, double &target) {
      target = std::clamp(wanted, low, high);
      return result(target == wanted ? Outcome::applied : Outcome::coerced);
    };
    if (id == "continuous" || id == "s_parameters.select") {
      auto const flag = as_bool(value);
      if (id == "continuous" && flag.has_value()) {
        continuous = flag.value();
        return result(Outcome::applied);
      }
      auto const choice = as_choice(value);
      if (id == "s_parameters.select" && choice.has_value() && (choice.value() == "forward" || choice.value() == "full")) {
        settings.full = choice.value() == "full";
        return result(Outcome::applied);
      }
      return result(Outcome::rejected, "sim: not a value of this parameter");
    }
    if (id == "sweep.points") {
      auto const wanted = as_integer(value);
      if (!wanted.has_value()) {
        return result(Outcome::rejected, "sim: not an integer");
      }
      settings.points = std::clamp(wanted.value(), vna_min_points, vna_max_points);
      return result(settings.points == wanted.value() ? Outcome::applied : Outcome::coerced);
    }
    auto const number = as_real(value);
    if (std::holds_alternative<std::monostate>(value_of(id)) || id == "calibration.active") {
      return result(Outcome::rejected, "sim: not a writable parameter of the VNA");
    }
    if (!number.has_value()) {
      return result(Outcome::rejected, "sim: not a finite number");
    }
    double const wanted = number.value();
    if (id == "if_bandwidth") {
      return clamped(wanted, min_if_bandwidth_hz, max_if_bandwidth_hz, settings.if_bandwidth_hz);
    }
    if (id == "generator.level") {
      return clamped(wanted, min_level_dbm, max_level_dbm, settings.level_dbm);
    }
    if (id == "sweep.start" || id == "sweep.stop") {
      double &edge = id == "sweep.start" ? settings.start_hz : settings.stop_hz;
      WriteResult written = clamped(wanted, 0, max_frequency_hz, edge);
      settings.start_hz = std::min(settings.start_hz, edge); // the other edge follows the written one past it
      settings.stop_hz = std::max(settings.stop_hz, edge);
      written.value = value_of(id);
      return written;
    }
    double const center = id == "sweep.center" ? wanted : (settings.start_hz + settings.stop_hz) / 2;
    double const span = id == "sweep.span" ? wanted : settings.stop_hz - settings.start_hz;
    if (span < 0) {
      return result(Outcome::rejected, "sim: a span is not negative");
    }
    settings.start_hz = std::clamp(center - (span / 2), 0.0, max_frequency_hz);
    settings.stop_hz = std::clamp(center + (span / 2), 0.0, max_frequency_hz);
    WriteResult written = result(Outcome::applied);
    written.outcome = std::abs(real_of(written.value) - wanted) < frequency_tolerance_hz ? Outcome::applied : Outcome::coerced;
    return written;
  }

  /** The number a real value holds; 0 for anything else. */
  static double real_of(Value const &value) { return as_real(value).value_or(0); }

  /**
   * Builds the frame of a finished sweep: the filter's S-parameters plus complex Gaussian noise whose level follows the
   * IF bandwidth and the stimulus level.
   *
   * @param sweep the sweep with the settings it was taken under
   *
   * @return the frame of the `s_parameters` stream
   */
  Frame make_frame(Pending const &sweep) {
    VnaSettings const &taken = sweep.settings;
    Frame frame;
    frame.stream = "s_parameters";
    frame.settings_sequence = sweep.sequence;
    auto const offset = std::chrono::duration_cast<std::chrono::system_clock::duration>(
        std::chrono::duration<double>(options.clock_offset_s));
    frame.time_start = sweep.wall_start + offset;
    frame.time = std::chrono::system_clock::now() + offset;
    auto const count = static_cast<std::uint32_t>(taken.points);
    frame.x = Axis{.points = Grid{.start = taken.start_hz, .stop = taken.stop_hz, .count = count}, .unit = "Hz"};
    for (char const *id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "if_bandwidth",
                           "generator.level", "s_parameters.select", "calibration.active"}) {
      frame.provenance.emplace_back(id, value_in(taken, id));
    }
    frame.uncalibrated = calibration == "None";
    frame.complete = !options.incomplete;
    double const sigma =
        std::pow(10.0, (-noise_below_stimulus_db - (taken.level_dbm - min_level_dbm)) / 20.0) * std::sqrt(taken.if_bandwidth_hz / 1e3);
    std::normal_distribution<double> noise(0.0, sigma / std::numbers::sqrt2); // the power splits between re and im
    std::vector<Id> const ids = channels(taken.full);
    std::vector<std::vector<std::complex<float>>> data(ids.size(), std::vector<std::complex<float>>(count));
    for (auto point : iota(std::uint32_t{0}, count)) {
      double const frequency_hz =
          count == 1 ? taken.start_hz
                     : taken.start_hz + ((taken.stop_hz - taken.start_hz) * point / static_cast<double>(count - 1));
      auto const truth =
          options.ecal.empty()
              ? band_pass_s_parameters(frequency_hz)
              : through_error_box(ecal_presents({static_cast<std::size_t>(options.ecal[0] - '0'),
                                                 static_cast<std::size_t>(options.ecal[1] - '0')},
                                                sweep.switches, frequency_hz),
                                  frequency_hz);
      for (auto [channel, values] : enumerate(data)) {
        std::complex<double> const measured = truth.at(static_cast<std::size_t>(channel)) + std::complex<double>{noise(rng), noise(rng)};
        values[point] = std::complex<float>{measured};
      }
    }
    for (auto [channel, values] : enumerate(data)) {
      frame.channels.push_back(Channel{.id = ids.at(static_cast<std::size_t>(channel)), .unit = "", .data = std::move(values)});
    }
    return frame;
  }

  Clock const &clock; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members) the driver's clock outlives the device
  SimOptions options;
  std::mt19937_64 rng;
  std::string calibration; // the calibration.active text; "None" makes every frame uncalibrated
  VnaSettings settings;
  bool continuous = true;
  bool armed = false;
  std::uint64_t settings_sequence = 1;
  std::optional<Pending> pending;
  std::uint64_t sweeps_done = 0;
};

} // namespace

std::unique_ptr<Device> make_sim_vna(Clock const &clock, SimOptions const &options) {
  return std::make_unique<SimVna>(clock, options);
}

} // namespace rfbench::plugins::sim
