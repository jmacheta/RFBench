#ifndef RFBENCH_MEASURE_RUN_HPP
#define RFBENCH_MEASURE_RUN_HPP

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/measurements.hpp"

// A run over several steps: its profile, the planning of the sweeps, the judging and the result trace. Levels are in dBm.

namespace rfbench::measure {

/** An edge of a span: a frequency, or so many channel widths and not less than `hz`. */
struct Edge {
  double hz = 0;
  std::optional<double> widths = std::nullopt;
};

/** start…stop counted `from` "zero", "carrier" (both sides of it) or "band" (outwards from it). */
struct Span {
  std::string from = "zero";
  Edge start = {};
  Edge stop = {};
};

/** A limit of a profile; `limit` holds level, level_stop and unit ("abs" dBm, "dBc"). */
struct ProfileLimit {
  Span span = {};
  Limit limit = {};
  std::optional<Edge> bandwidth = std::nullopt; // what the level is per; nullopt: the RBW the step asks
  std::optional<double> or_dbc = std::nullopt;  // the level against the carrier counts where it is higher
};

/** A limit counted from zero, in dBm or dBc. */
struct RunLimit {
  Limit limit;
  std::optional<double> or_dbc = std::nullopt;
};

enum class StepAction : std::uint8_t { power, sweep, remeasure, obw };

/** What a step asks of the device; nullopt or "": as the device has it. */
struct Conditions {
  std::optional<Edge> rbw = std::nullopt;
  std::optional<double> vbw_ratio = std::nullopt; // VBW over RBW
  std::optional<double> sweep_time = std::nullopt;
  std::optional<double> attenuation = std::nullopt;
  std::optional<double> ref_level = std::nullopt; // dBm
  std::string detector = {};                      // a detector's tag value
  std::string trace_mode = {};                    // clear_write, max_hold or average over `sweeps`
  std::size_t sweeps = 1;
  bool zero_span = false;
};

/** What a step leaves out: `beyond` on both sides of the "carrier", or the "band" and this much beyond it. */
struct Exclusion {
  std::string from;
  Edge beyond = {};
};

struct ProfileStep {
  std::string id = {};
  std::string name = {};
  StepAction action = StepAction::sweep;
  Span span = {};
  double within = 6;                             // remeasure: dB below the limit from which an emission is measured again
  std::optional<double> on_above = std::nullopt; // remeasure: dB from the maximum of the part of a zero span that counts
  double percent = 99;                           // obw: of the power
  std::string inside = {};                       // obw: "width", "channel" (about the carrier) or "band" the result must fit in; "": no verdict
  std::optional<Exclusion> exclude = std::nullopt;
  Conditions conditions = {};
};

/** The values an input of a profile may take. */
struct InputRange {
  std::string id;
  std::optional<double> min = std::nullopt;
  std::optional<double> max = std::nullopt;
  std::optional<double> above = std::nullopt; // exclusive bounds
  std::optional<double> below = std::nullopt;
};

struct Profile {
  std::string title; // standard, version and test
  std::vector<ProfileLimit> limits;
  std::vector<ProfileStep> steps;
  std::vector<InputRange> inputs = {};
};

struct RunInputs {
  std::optional<double> carrier = std::nullopt;
  std::optional<double> width = std::nullopt; // of the channel
  std::optional<double> band_start = std::nullopt;
  std::optional<double> band_stop = std::nullopt;
};

/**
 * @param profile the profile as a client sends it
 * @param inputs {id: value}, for the conditions that are {"input": id}
 *
 * @return the profile, or a refusal that names the step or limit and the field
 */
[[nodiscard]] std::expected<Profile, std::string> parse_profile(nlohmann::json const &profile, nlohmann::json const &inputs);

/**
 * @param profile the parsed profile
 * @param inputs {id: number}
 *
 * @return the inputs, or a refusal when one the profile counts from is missing
 */
[[nodiscard]] std::expected<RunInputs, std::string> parse_inputs(Profile const &profile, nlohmann::json const &inputs);

/**
 * @param span a step's or a limit's span
 * @param inputs what it counts from
 *
 * @return its windows in Hz, ascending, those that touch merged, none below 0 Hz
 */
[[nodiscard]] std::vector<Interval> windows_of_span(Span const &span, RunInputs const &inputs);

/** The windows of a step's span without what it excludes. */
[[nodiscard]] std::vector<Interval> windows_of_step(ProfileStep const &step, RunInputs const &inputs);

/** The inputs with the profile's default of each one left out. */
[[nodiscard]] nlohmann::json inputs_with_defaults(nlohmann::json const &profile, nlohmann::json inputs);

/** Hz */
[[nodiscard]] double edge_hz(Edge const &edge, RunInputs const &inputs);

/** The limits of a profile as limits from zero, a sloped one mirrored below the carrier or the band. */
[[nodiscard]] std::vector<RunLimit> resolve_limits(Profile const &profile, RunInputs const &inputs);

/** The step's name, or its kind or range where it has none. */
[[nodiscard]] std::string step_name(ProfileStep const &step, std::vector<Interval> const &windows);

/** The sweeps one window takes so that the points are no farther apart than half the RBW. */
struct SweepSplit {
  std::optional<double> points = std::nullopt; // to set; nullopt: as they are
  std::size_t parts = 1;
  bool too_wide = false; // more than max_parts would be needed: one sweep, points farther apart
};
inline constexpr std::size_t max_parts = 1000;

/**
 * @param span Hz of the window
 * @param rbw Hz
 * @param have the points the device is set to
 * @param points the device's points parameter; nullptr: it has none
 */
[[nodiscard]] SweepSplit split_sweep(double span, double rbw, double have, device::Parameter const *points);

/** A unit the levels of a stream come in, against dBm. */
class LevelUnit {
public:
  /** nullopt: the unit is no power or voltage, e.g. a field strength or full scale. */
  [[nodiscard]] static std::optional<LevelUnit> of(std::string_view unit);

  [[nodiscard]] double dbm(double value) const;
  [[nodiscard]] double value(double dbm) const;

private:
  LevelUnit(std::string_view unit, double offset) : unit(unit), offset(offset) {}
  std::string unit;
  double offset; // dB from the unit's dB scale to dBm
};

/** The carrier's harmonic `frequency` sits on, within `tolerance`; 0: none. */
[[nodiscard]] std::uint32_t harmonic_of(double frequency, double carrier, double tolerance);

/** A swept window: x ascending, levels in dBm, NaN where there is none. */
struct Trace {
  std::vector<double> x;
  std::vector<double> level;
};

/** The sweeps of one window combined: the last, the maximum or the mean power. */
class Hold {
public:
  /** `levels` as many as before; another count starts over. */
  void add(std::vector<double> const &levels, std::string_view trace_mode);

  [[nodiscard]] std::vector<double> const &levels() const { return held; }

private:
  std::vector<double> held;
  std::size_t count = 0;
};

/** What a trace is judged with. */
struct JudgeRules {
  std::vector<RunLimit> limits;
  std::optional<double> reference; // dBm, of the limits in dBc; nullopt: they judge nothing
  double asked_rbw = 0;            // of the limits without a bandwidth; 0: per the RBW of the sweep
  double rbw = 0;
  double noise_bandwidth = 0; // RBW · ENBW ratio
};

/** Per point of a trace: the level in the bandwidth of the limit with the smallest margin; NaN where no limit holds it. */
struct Judged {
  std::vector<double> x;
  std::vector<double> level;
  std::vector<double> limit;
  std::vector<double> margin;                 // limit - level, dB; negative fails
  std::vector<std::optional<double>> margins; // per limit of the rules: its smallest
  bool wide = false;                          // the RBW is wider than a limit's reference bandwidth
};

[[nodiscard]] Judged judge_trace(Trace const &trace, JudgeRules const &rules);

/** The smallest of the limits that hold `at_x`; nullopt: none. */
[[nodiscard]] std::optional<double> limit_at(JudgeRules const &rules, double at_x);

/** Hz: the widest reference bandwidth of the limits that hold `at_x`; nullopt: each is per the RBW of the sweep. */
[[nodiscard]] std::optional<double> bandwidth_at(JudgeRules const &rules, double at_x);

/** One point of a judged trace. */
struct Finding {
  double x = 0;
  double level = 0;
  double limit = 0;
  double margin = 0;
};

/** The judged point with the smallest margin. */
[[nodiscard]] std::optional<Finding> worst_of(Judged const &judged);

/**
 * The peaks less than `within` dB under their limit or over it, the smallest margin first, at most `max_emissions`; the worst
 * point too where no peak stands for it.
 *
 * @param excursion dB a peak stands out by
 */
[[nodiscard]] std::vector<Finding> emissions_of(Judged const &judged, JudgeRules const &rules, double within, double excursion);
inline constexpr std::size_t max_emissions = 32;

/** dB the noise (the median margin) is under the limit; nullopt: no point is judged. */
[[nodiscard]] std::optional<double> noise_margin(Judged const &judged);

/** The window that holds `percent` of the trace's power; nullopt: there is none. */
[[nodiscard]] std::optional<Interval> occupied_window(Trace const &trace, double percent);

/** dBm in the window; nullopt: it holds no point. */
[[nodiscard]] std::optional<double> window_power(Trace const &trace, Interval window, double noise_bandwidth);

/** Points of the result trace, x ascending, NaN between parts that do not touch. */
struct ResultTrace {
  std::vector<double> x;
  std::vector<double> level;
};
inline constexpr std::size_t max_result_points = 32768;

/** The traces of all windows as one, at most `max_result_points`; where they overlap the earlier one stays. */
[[nodiscard]] ResultTrace result_trace(std::vector<Trace const *> const &traces);

} // namespace rfbench::measure

#endif
