// The LibreVNA's network analyzer schema and stream.

#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/segments.hpp"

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
#include <tuple>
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
// At an IF bandwidth of 1 kHz.
constexpr double noise_below_stimulus_db = 110;
// A center or span write whose window lands this close to the request applied it.
constexpr double frequency_tolerance_hz = 1e-6;

// A frame reports them as provenance.
struct VnaSettings {
  double start_hz = 1.5e9;
  double stop_hz = 3.5e9;
  std::int64_t points = 501;
  double if_bandwidth_hz = 1e3;
  double level_dbm = -40;
  bool full = false;      // s_parameters.select: full measures S12 and S22 too
  bool segmented = false; // sweep.type
  std::vector<SweepSegment> segments = {{.start_hz = 1e9, .stop_hz = 2.2e9, .points = 51, .if_bandwidth_hz = 10e3, .level_dbm = -10},
                                        {.start_hz = 2.2e9, .stop_hz = 2.7e9, .points = 401, .if_bandwidth_hz = 1e3, .level_dbm = -10},
                                        {.start_hz = 2.7e9, .stop_hz = 4e9, .points = 51, .if_bandwidth_hz = 10e3, .level_dbm = -10}};

  /** An unsegmented sweep is one part. */
  [[nodiscard]] std::vector<SweepSegment> parts() const {
    return segmented ? segments
                     : std::vector{SweepSegment{
                           .start_hz = start_hz, .stop_hz = stop_hz, .points = points, .if_bandwidth_hz = if_bandwidth_hz, .level_dbm = level_dbm}};
  }
};

SegmentLimits const segment_limits{.frequency = {.min = 0, .max = max_frequency_hz, .step = 0},
                                   .points = {.min = vna_min_points, .max = vna_max_points, .step = 1},
                                   .if_bandwidth = {.min = min_if_bandwidth_hz, .max = max_if_bandwidth_hz, .step = 0},
                                   .level = {.min = min_level_dbm, .max = max_level_dbm, .step = 0}};

// Every method runs on the runner's one thread; it answers during a sweep, so it never reports busy.
class SimVna final : public Device {
public:
  SimVna(Clock const &clock, SimOptions const &options)
      : clock(clock), options(options), rng(options.seed), calibration(options.calibrated ? "SOLT" : "None") {}

  Schema schema() override {
    Schema schema;
    schema.device_label = "Simulated network analyzer";
    auto add = [&](Parameter parameter, Range range) { // out of force in a segmented sweep
      parameter.ranges = {range};
      parameter.applies_when = AppliesWhen{.id = "sweep.type", .values = {"frequency"}};
      schema.parameters.push_back(std::move(parameter));
    };
    Range const frequencies{.min = 0, .max = max_frequency_hz, .step = 0};
    add(param("sweep.start", "Start", Type::real, "Hz", "spectrum.start", true), frequencies);
    add(param("sweep.stop", "Stop", Type::real, "Hz", "spectrum.stop", true), frequencies);
    add(param("sweep.center", "Center", Type::real, "Hz", "spectrum.center", true), frequencies);
    add(param("sweep.span", "Span", Type::real, "Hz", "spectrum.span", true), frequencies);
    add(param("sweep.points", "Points", Type::integer, "", "spectrum.points", true), Range{.min = vna_min_points, .max = vna_max_points, .step = 1});
    Parameter bandwidth = param("if_bandwidth", "IF bandwidth", Type::real, "Hz", "vna.if_bandwidth", true);
    bandwidth.log_scale = true;
    add(bandwidth, Range{.min = min_if_bandwidth_hz, .max = max_if_bandwidth_hz, .step = 0});
    add(param("generator.level", "Level", Type::real, "dBm", "generator.level", true), Range{.min = min_level_dbm, .max = max_level_dbm, .step = 0});
    Parameter select = param("s_parameters.select", "S-parameters", Type::choice, "", "vna.parameters", true);
    select.choices = {Choice{.id = "forward", .label = "S11, S21", .tag_value = "s11,s21"},
                      Choice{.id = "full", .label = "S11, S21, S12, S22", .tag_value = "s11,s21,s12,s22"}};
    schema.parameters.push_back(select);
    Parameter type = param("sweep.type", "Sweep type", Type::choice, "", "", true);
    type.choices = {Choice{.id = "frequency", .label = "Frequency", .tag_value = ""}, Choice{.id = "segments", .label = "Segments", .tag_value = ""}};
    type.group = "sweep";
    schema.parameters.push_back(type);
    schema.parameters.push_back(segments_parameter());
    schema.parameters.back().group = "sweep";
    schema.groups.push_back(Group{.id = "sweep", .label = "Sweep", .parent = ""});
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
    VnaSettings const fresh;
    set_defaults(schema.parameters, {{"sweep.start", Value{fresh.start_hz}},
                                     {"sweep.stop", Value{fresh.stop_hz}},
                                     {"sweep.points", Value{fresh.points}},
                                     {"if_bandwidth", Value{fresh.if_bandwidth_hz}},
                                     {"generator.level", Value{fresh.level_dbm}},
                                     {"s_parameters.select", Value{std::string{"forward"}}},
                                     {"sweep.type", Value{std::string{"frequency"}}},
                                     {"sweep.segments", to_table(fresh.segments)},
                                     {"continuous", Value{true}}});
    return schema;
  }

  using Device::read;
  Result<Values> read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) override {
    if(ids.empty()) {
      return snapshot();
    }
    Values values;
    for(Id const &id : ids) {
      Value value = value_of(id);
      if(std::holds_alternative<std::monostate>(value)) {
        return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: not a parameter of the VNA", .id = id});
      }
      values.emplace_back(id, std::move(value));
    }
    return values;
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    Values const before = snapshot();
    WriteReport report;
    for(auto const &[id, value] : changes) {
      report.results.push_back(apply(id, value));
    }
    bool shapes_changed = false;
    for(auto const &[id, old_value] : before) {
      Value now = value_of(id);
      if(!same_value(now, old_value)) {
        shapes_changed = shapes_changed || id != "continuous";
        report.schema_changed = report.schema_changed || id == "s_parameters.select"; // the stream's channels follow it
        report.changed.emplace_back(id, std::move(now));
      }
    }
    if(shapes_changed) {
      ++settings_sequence;
      pending.reset(); // the simulator drops the sweep that runs under the old settings
    }
    report.settings_sequence = settings_sequence;
    return report;
  }

  Result<Values> run(Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) override {
    if(action != "single_sweep") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: no such action", .id = action});
    }
    armed = true;
    return Values{};
  }

  Result<void> acquire(Sink &sink) override {
    for(;;) {
      if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
        if(stop == StopReason::close) {
          return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
        }
        return Result<void>{}; // the sweep stays pending for the next acquire
      }
      if(!pending.has_value()) {
        if(!continuous && !armed) {
          return Result<void>{}; // stopped: the runner calls acquire again later
        }
        armed = false;
        double sweep_s = 0;
        for(auto const &part : settings.parts()) {
          sweep_s += static_cast<double>(part.points) / part.if_bandwidth_hz / options.speed;
        }
        pending = Pending{.settings = settings,
                          .sequence = settings_sequence,
                          .end = clock.now() + seconds_duration(std::max(sweep_s, min_sweep_s)),
                          .wall_start = std::chrono::system_clock::now(),
                          .switches = ecal_switches()};
      }
      if(clock.now() < pending->end) {
        std::this_thread::sleep_for(wait_slice);
        continue;
      }
      sink.frame(make_frame(*pending));
      pending.reset();
      if(options.disconnect_after != 0 && ++sweeps_done >= options.disconnect_after) {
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

  static std::vector<Id> channels(bool full) { return full ? std::vector<Id>{"s11", "s21", "s12", "s22"} : std::vector<Id>{"s11", "s21"}; }

  /** monostate for an id the VNA does not have */
  [[nodiscard]] Value value_of(Id const &id) const { return value_in(settings, id); }

  /** monostate for an id the VNA does not have */
  [[nodiscard]] Value value_in(VnaSettings const &from, Id const &id) const {
    if(id == "sweep.start") {
      return from.start_hz;
    }
    if(id == "sweep.stop") {
      return from.stop_hz;
    }
    if(id == "sweep.center") {
      return (from.start_hz + from.stop_hz) / 2;
    }
    if(id == "sweep.span") {
      return from.stop_hz - from.start_hz;
    }
    if(id == "sweep.points") {
      return from.points;
    }
    if(id == "if_bandwidth") {
      return from.if_bandwidth_hz;
    }
    if(id == "generator.level") {
      return from.level_dbm;
    }
    if(id == "s_parameters.select") {
      return std::string{from.full ? "full" : "forward"};
    }
    if(id == "sweep.type") {
      return std::string{from.segmented ? "segments" : "frequency"};
    }
    if(id == "sweep.segments") {
      return to_table(from.segments);
    }
    if(id == "calibration.active") {
      return calibration;
    }
    if(id == "continuous") {
      return continuous;
    }
    return std::monostate{};
  }

  [[nodiscard]] Values snapshot() const {
    Values values;
    for(char const *id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "if_bandwidth", "generator.level",
                          "s_parameters.select", "sweep.type", "sweep.segments", "calibration.active", "continuous"}) {
      values.emplace_back(id, value_of(id));
    }
    return values;
  }

  /** A window edge past the other edge drags it along. */
  WriteResult apply(Id const &id, Value const &value) {
    auto result = [&](Outcome outcome, std::string message = {}) {
      return WriteResult{.id = id, .outcome = outcome, .value = value_of(id), .message = std::move(message)};
    };
    auto clamped = [&](double wanted, double low, double high, double &target) {
      target = std::clamp(wanted, low, high);
      return result(target == wanted ? Outcome::applied : Outcome::coerced);
    };
    if(auto const reason = check_change(schema().parameters, id, value); reason.has_value()) {
      return result(Outcome::rejected, *reason);
    }
    if(id == "continuous") {
      continuous = std::get<bool>(value);
      return result(Outcome::applied);
    }
    if(id == "s_parameters.select") {
      settings.full = std::get<std::string>(value) == "full";
      return result(Outcome::applied);
    }
    if(id == "sweep.type") {
      settings.segmented = std::get<std::string>(value) == "segments";
      return result(Outcome::applied);
    }
    if(id == "sweep.segments") {
      auto segments = segments_from(std::get<Table>(value), segment_limits);
      if(!segments.has_value()) {
        return result(Outcome::rejected, "sim: " + segments.error());
      }
      settings.segments = std::move(segments.value());
      return result(same_value(value, value_of(id)) ? Outcome::applied : Outcome::coerced);
    }
    if(id == "sweep.points") {
      auto const wanted = std::get<std::int64_t>(value);
      settings.points = std::clamp(wanted, vna_min_points, vna_max_points);
      return result(settings.points == wanted ? Outcome::applied : Outcome::coerced);
    }
    double const wanted = as_number(value).value_or(0);
    if(id == "if_bandwidth") {
      return clamped(wanted, min_if_bandwidth_hz, max_if_bandwidth_hz, settings.if_bandwidth_hz);
    }
    if(id == "generator.level") {
      return clamped(wanted, min_level_dbm, max_level_dbm, settings.level_dbm);
    }
    if(id == "sweep.start" || id == "sweep.stop") {
      double &edge = id == "sweep.start" ? settings.start_hz : settings.stop_hz;
      WriteResult written = clamped(wanted, 0, max_frequency_hz, edge);
      settings.start_hz = std::min(settings.start_hz, edge); // the other edge follows the written one past it
      settings.stop_hz = std::max(settings.stop_hz, edge);
      written.value = value_of(id);
      return written;
    }
    if(id == "sweep.center") {
      std::tie(settings.start_hz, settings.stop_hz) = window_around(wanted, settings.stop_hz - settings.start_hz, 0.0, max_frequency_hz);
    } else if(wanted < 0) {
      return result(Outcome::rejected, "sim: a span is not negative");
    } else {
      double const center = (settings.start_hz + settings.stop_hz) / 2;
      settings.start_hz = std::clamp(center - (wanted / 2), 0.0, max_frequency_hz);
      settings.stop_hz = std::clamp(center + (wanted / 2), 0.0, max_frequency_hz);
    }
    WriteResult written = result(Outcome::applied);
    written.outcome = std::abs(as_number(written.value).value_or(0) - wanted) < frequency_tolerance_hz ? Outcome::applied : Outcome::coerced;
    return written;
  }

  /** The noise level follows the IF bandwidth and the stimulus level. */
  Frame make_frame(Pending const &sweep) {
    VnaSettings const &taken = sweep.settings;
    Frame frame;
    frame.stream = "s_parameters";
    frame.settings_sequence = sweep.sequence;
    auto const offset = std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(options.clock_offset_s));
    frame.time_start = sweep.wall_start + offset;
    frame.time = std::chrono::system_clock::now() + offset;
    auto const parts = taken.parts();
    auto const frequencies = segment_frequencies(parts);
    frame.x = Axis{.points = frequencies, .unit = "Hz"};
    if(!taken.segmented) {
      frame.x.points = Grid{.start = taken.start_hz, .stop = taken.stop_hz, .count = static_cast<std::uint32_t>(frequencies.size())};
    }
    for(char const *id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "if_bandwidth", "generator.level",
                          "s_parameters.select", "sweep.type", "sweep.segments", "calibration.active"}) {
      frame.provenance.emplace_back(id, value_in(taken, id));
    }
    frame.uncalibrated = calibration == "None";
    frame.complete = !options.incomplete;
    std::vector<Id> const ids = channels(taken.full);
    std::vector<std::vector<std::complex<float>>> data(ids.size());
    auto next = frequencies.begin();
    for(auto const &part : parts) {
      double const sigma =
          std::pow(10.0, (-noise_below_stimulus_db - (part.level_dbm - min_level_dbm)) / 20.0) * std::sqrt(part.if_bandwidth_hz / 1e3);
      std::normal_distribution<double> noise(0.0, sigma / std::numbers::sqrt2); // the power splits between re and im
      for(double const frequency_hz : std::ranges::subrange(next, next + part.points)) {
        auto const truth =
            options.ecal.empty()
                ? band_pass_s_parameters(frequency_hz)
                : through_error_box(ecal_presents({static_cast<std::size_t>(options.ecal[0] - '0'), static_cast<std::size_t>(options.ecal[1] - '0')},
                                                  sweep.switches, frequency_hz),
                                    frequency_hz);
        for(auto [channel, values] : enumerate(data)) {
          std::complex<double> const measured = truth.at(static_cast<std::size_t>(channel)) + std::complex<double>{noise(rng), noise(rng)};
          values.emplace_back(measured);
        }
      }
      next += part.points;
    }
    for(auto [channel, values] : enumerate(data)) {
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

std::unique_ptr<Device> make_sim_vna(Clock const &clock, SimOptions const &options) { return std::make_unique<SimVna>(clock, options); }

} // namespace rfbench::plugins::sim
