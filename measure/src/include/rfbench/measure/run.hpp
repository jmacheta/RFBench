#ifndef RFBENCH_MEASURE_RUN_HPP
#define RFBENCH_MEASURE_RUN_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/levels.hpp"
#include "rfbench/measure/measurements.hpp"
#include "rfbench/transport/contract.hpp"

// A run over several steps: its profile, the planning of the sweeps, the judging and the result trace. Levels are in dBm.

namespace rfbench::measure {

/** An edge of a span: a frequency, or so many channel widths and not less than `hz`. */
struct Edge {
  double hz = 0;
  std::optional<double> widths = std::nullopt;
};

/** start…stop counted `from` "zero", "carrier" (both sides of it), "channel" or "band" (both outwards from its edges). */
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
  std::optional<double> or_dbm = std::nullopt;  // of a level in dBc: the absolute one counts where it is higher
};

/** A limit counted from zero, in dBm or dBc. */
struct RunLimit {
  Limit limit;
  std::optional<double> or_dbc = std::nullopt;
  std::optional<double> or_dbm = std::nullopt;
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
  std::optional<double> down_db = std::nullopt;  // obw: between the outermost points this far below the peak, not a share of the power
  std::string inside = {};                       // obw: "width", "channel" (about the carrier) or "band" the result must fit in; "": no verdict
  std::optional<Edge> min_width = std::nullopt;  // obw: the narrowest that passes
  bool highest = false;                          // power: the highest point, not the power of the window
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

/** The tables of a profile's form: "steps" and "limits". A key without a column is refused. */
[[nodiscard]] std::span<Field const> run_fields();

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

/**
 * How long a sweep takes on one device: span times the seconds per Hz known at its RBW, never less than the quickest sweep seen. A
 * sweep tells of spans up to ten times its own: most of a narrow one is not spent on its span.
 */
class SweepTimes {
public:
  /** `seconds` from the sweep before, so with the writes and the settling; span 0: zero span. */
  void add(double span, double rbw, double seconds);

  /** Between two known RBWs the logarithm of the seconds per Hz goes linearly over that of the RBW; nullopt: no sweep tells. */
  [[nodiscard]] std::optional<double> seconds(double span, double rbw) const;

  /** Whether a sweep at this RBW or a narrower one tells of `span`. */
  [[nodiscard]] bool reaches(double span, double rbw) const;

  /** A move to another window: what its first sweep took longer than the next. */
  void add_change(double seconds) { change = change ? std::midpoint(*change, seconds) : seconds; }

  /** One window written and read back before the first sweep of a run. */
  void add_plan(double seconds) { plan = plan ? std::midpoint(*plan, seconds) : seconds; }

  /** Seconds of a move, 0 while unknown. */
  [[nodiscard]] double change_seconds() const { return change.value_or(0); }

  /** Seconds before the first sweep, per window; 0 while unknown. */
  [[nodiscard]] double plan_seconds() const { return plan.value_or(0); }

private:
  struct Known {
    double widest = 0; // Hz
    double span = 0;   // Hz, summed
    double seconds = 0;
    std::size_t count = 0;
  };
  std::map<double, Known> known; // by RBW
  std::optional<double> quickest;
  std::optional<double> change;
  std::optional<double> plan;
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
  void add(std::vector<double> const &levels, std::string_view trace_mode)
      RFBENCH_PRE(trace_mode.empty() || trace_mode == "clear_write" || trace_mode == "max_hold" || trace_mode == "average");

  [[nodiscard]] std::vector<double> const &levels() const { return held; }

private:
  std::vector<double> held;
  std::vector<std::size_t> counts; // values each point has had
};

/** Appends the points of `more`. */
void append(Trace &into, Trace const &more);

/** Hz from point to point on average; 0 with less than two. */
[[nodiscard]] double spacing(Trace const &trace);

/** Whether the trace has points to both edges of `part`, give or take its spacing. */
[[nodiscard]] bool reaches(Trace const &trace, Interval part);

/** The points a part of a window answers for: its upper edge is the next part's, unless it is the `last`. */
[[nodiscard]] Trace clip(Trace const &trace, Interval part, bool last) RFBENCH_PRE(trace.x.size() == trace.level.size());

/** One sweep as a run reads it: x of the frame, levels in dBm. */
struct RunSweep {
  Trace trace;
  double rbw = 0;
  double noise_bandwidth = 0; // RBW · ENBW ratio
  bool rbw_assumed = false;   // the frame states no RBW, `rbw` is the point spacing
};

/** The first channel of the frame; nullopt: it holds no level that goes to dBm. */
[[nodiscard]] std::optional<RunSweep> read_sweep(device::Frame const &frame, device::Schema const &schema);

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
  bool gaps = false;                          // a limit holds a point without a level
};

[[nodiscard]] Judged judge_trace(Trace const &trace, JudgeRules const &rules);

/** dBm of the limit at `at_x`; nullopt: it does not judge there, as one in dBc without a reference. */
[[nodiscard]] std::optional<double> level_of(RunLimit const &limit, std::optional<double> reference, double at_x);

/** Hz: the widest reference bandwidth of the limits that hold `at_x`; nullopt: each is per the RBW of the sweep. */
[[nodiscard]] std::optional<double> bandwidth_at(JudgeRules const &rules, double at_x);

/** One point of a judged trace. */
struct Finding {
  double x = 0;
  double level = 0;
  double limit = 0;
  double margin = 0;

  /** @return true when the level keeps the limit */
  [[nodiscard]] bool passed() const { return margin >= 0; }
};

/** The judged point with the smallest margin. */
[[nodiscard]] std::optional<Finding> worst_of(Judged const &judged);

struct Emissions {
  std::vector<Finding> found;    // the smallest margin first, at most `max_emissions`
  std::optional<Finding> beyond; // the first no longer in the list
};

/**
 * The peaks less than `within` dB under their limit or over it, and whatever else is over it.
 *
 * @param excursion dB a peak stands out by
 */
[[nodiscard]] Emissions emissions_of(Judged const &judged, JudgeRules const &rules, double within, double excursion) RFBENCH_PRE(excursion >= 0);
inline constexpr std::size_t max_emissions = 32;

/** dB the noise (the median margin) is under the limit; nullopt: no point is judged. */
[[nodiscard]] std::optional<double> noise_margin(Judged const &judged);

/** The window that holds `percent` of the trace's power; nullopt: there is none. */
[[nodiscard]] std::optional<Interval> occupied_window(Trace const &trace, double percent) RFBENCH_PRE(percent >= 0 && percent <= 100);

/** The window between the outermost points at least `down_db` under the peak; nullopt: the trace does not fall there on both sides. */
[[nodiscard]] std::optional<Interval> window_below_peak(Trace const &trace, double down_db) RFBENCH_PRE(down_db > 0);

/** dBm in the window; nullopt: it holds no point. */
[[nodiscard]] std::optional<double> window_power(Trace const &trace, Interval window, double noise_bandwidth);

enum class StepState : std::uint8_t { off, waiting, running, measured, failed };

struct RunWindow {
  measure::Interval span;
  measure::Trace trace;                            // as far as it was swept, dBm
  std::vector<std::optional<double>> margins = {}; // per limit of the run
  std::optional<measure::Finding> worst;
  std::optional<measure::Finding> beyond = std::nullopt; // the first not among the emissions
  double rbw = 0;                                        // planned, then of its last sweep
  std::size_t parts = 1;                                 // sweeps it takes to cover the span
};

struct RunStep {
  bool chosen = true;
  StepState state = StepState::waiting;
  std::vector<RunWindow> windows;
  std::size_t sweep = 0;
  std::size_t sweeps = 0;
  bool covered = true;            // the device swept all of every window
  std::optional<double> power;    // dBm, of a power step
  std::optional<double> occupied; // Hz, of an obw step
  std::optional<bool> fits;       // the occupied bandwidth in what `inside` names
  nlohmann::json used = nlohmann::json::object();
  std::vector<std::string> warnings;

  /** Drops what was measured, for a repeat. */
  void reset() {
    state = StepState::waiting;
    sweep = 0;
    power.reset();
    occupied.reset();
    fits.reset();
    covered = true;
    warnings.clear();
    for(RunWindow &window : windows) {
      window.trace = {};
      window.worst.reset();
      window.beyond.reset();
      window.margins.clear();
    }
  }
};

struct RunEmission {
  std::uint32_t id = 0;
  std::size_t step = 0; // the sweep step that found it
  measure::Finding found;
  double prescan_margin = 0; // what a remeasure step selects by
  bool final = false;        // measured again
  std::uint32_t harmonic = 0;
};

/** The verdict of a run: false with any failure, true when every chosen step that judges passed. */
struct RunVerdict {
  std::optional<bool> passed;
  std::size_t judged = 0; // of `total` steps that judge
  std::size_t total = 0;
};

/** The smallest margin of a step and whether it passed; nullopt: not judged, or not yet. */
struct StepVerdict {
  std::optional<Finding> worst;
  std::optional<bool> passed;
};

/** One limit over one window of a sweep step, levels in dBm. */
struct LimitPiece {
  std::size_t step = 0;
  double from = 0;
  double to = 0;
  double y = 0; // at `from`
  double y2 = 0;
  std::optional<double> margin;
  std::optional<LineState> state;
};

/** Hz a step is swept with where the run takes one RBW throughout. */
inline constexpr double single_rbw = 10e3;

/** How an emission is measured again. */
struct Remeasure {
  double rbw = 0;         // Hz
  measure::Interval span; // Hz, a single frequency with zero span
  double width = 0;       // Hz swept, 0 with zero span
};

/** What a run was asked and what it has measured so far. */
struct RunResult {
  Profile profile;
  RunInputs inputs;
  std::vector<RunLimit> limits;
  std::vector<RunStep> steps; // as many as the profile's
  std::vector<RunEmission> emissions;
  bool single = false;    // the steps that allow it are swept with `single_rbw`
  bool zero_span = false; // the device sweeps a span of 0

  /** Hz of the step's conditions; nullopt: as the device has it. */
  [[nodiscard]] std::optional<double> asked_rbw(std::size_t step) const;

  /** An RMS sweep wider than `single_rbw` whose limits all count in a bandwidth that wide or wider. */
  [[nodiscard]] bool takes_single_rbw(std::size_t step) const;

  /** Whether the step is swept with `single_rbw`. */
  [[nodiscard]] bool sweeps_single(std::size_t step) const { return single && takes_single_rbw(step); }

  /** What is written to the device; the limits still count in `asked_rbw`. */
  [[nodiscard]] std::optional<double> written_rbw(std::size_t step) const {
    return sweeps_single(step) ? std::optional{single_rbw} : asked_rbw(step);
  }

  /** For the remeasure step @p step; @p emission is one of `emissions`. */
  [[nodiscard]] Remeasure remeasure_of(std::size_t step, RunEmission const &emission) const;

  /** The dBm the limits in dBc count from. */
  [[nodiscard]] std::optional<double> reference() const;

  /** dB under a limit from which an emission is listed and measured again. */
  [[nodiscard]] double within() const;

  /** Whether the step gives a verdict. */
  [[nodiscard]] bool judges(std::size_t step) const;

  /** A remeasure step's verdict is over the final levels. */
  [[nodiscard]] StepVerdict step_verdict(std::size_t step) const;

  [[nodiscard]] RunVerdict verdict() const;

  [[nodiscard]] std::vector<LimitPiece> limit_pieces() const;

  /** The profile's limit that counts from a carrier level no chosen power step gives before the sweeps. */
  [[nodiscard]] std::optional<std::size_t> limit_without_reference() const;
};

/** The emissions a remeasure step has still to measure. */
[[nodiscard]] std::vector<std::uint32_t> to_remeasure(RunResult const &run, std::size_t step);

/** Seconds the whole step takes; nullopt: nothing is known yet. A remeasure step counts the emissions found so far. */
[[nodiscard]] std::optional<double> step_seconds(RunResult const &run, std::size_t step, SweepTimes const &times);

/** The highest point of the trace within `half` of `at_x`; `at_x` where there is none. */
[[nodiscard]] double peak_near(Trace const &trace, double at_x, double half);

/** The smaller of two margins per limit. */
void take_smallest(std::vector<std::optional<double>> &into, std::vector<std::optional<double>> const &more);

/** The parts of a window so far: their points, the worst finding and each limit's smallest margin. */
struct Joined {
  Trace trace;
  std::optional<Finding> worst;
  std::vector<std::optional<double>> margins;

  /** These and one more part. */
  [[nodiscard]] Joined with(Trace const &own, Judged const &judged) const;
};

/** Whether the noise is so close under the limit that it decides. */
[[nodiscard]] bool noise_near_limit(Judged const &judged);

/** How the sweep around an emission was taken. */
struct FinalRead {
  bool zero_span = false;
  std::string detector = {};                     // of the sweep, a tag value
  std::optional<double> on_above = std::nullopt; // zero span: dB from the maximum of the part that counts
};

/** An emission measured again; nullopt: the sweep holds no level, or no limit is there. */
struct FinalLevel {
  std::optional<Finding> found;
  std::vector<std::string> warnings;
};

[[nodiscard]] FinalLevel final_level(Trace const &trace, JudgeRules const &rules, double at_x, FinalRead const &read)
    RFBENCH_PRE(trace.x.size() == trace.level.size());

/** dBm of the highest point; nullopt: there is none. */
[[nodiscard]] std::optional<double> highest_level(Trace const &trace);

/** Whether the occupied bandwidth fits what the step's `inside` names and `min_width`; nullopt: it asks neither. */
[[nodiscard]] std::optional<bool> fits_inside(ProfileStep const &step, Interval occupied, RunInputs const &inputs)
    RFBENCH_PRE((step.inside != "width" && step.inside != "channel") || inputs.width.has_value())
        RFBENCH_PRE(step.inside != "channel" || inputs.carrier.has_value())
            RFBENCH_PRE(step.inside != "band" || (inputs.band_start.has_value() && inputs.band_stop.has_value()));

struct Occupied {
  std::optional<Interval> window; // nullopt: there is none
  std::optional<bool> fits;       // nullopt: it asks for nothing, or the trace has points without a value
  bool holed = false;             // points without a value
};

/** The occupied bandwidth as the step takes it, and whether it fits. */
[[nodiscard]] Occupied judge_occupied(ProfileStep const &step, Trace const &trace, RunInputs const &inputs);

inline constexpr std::size_t max_result_points = 32768;

/** The traces of all windows as one, x ascending, NaN between parts that do not touch, at most `max_result_points`; where they overlap the
    earlier one stays. */
[[nodiscard]] Trace result_trace(std::vector<Trace const *> const &traces)
    RFBENCH_PRE(std::ranges::all_of(traces, [](Trace const *one) { return one != nullptr && one->x.size() == one->level.size(); }));

} // namespace rfbench::measure

#endif
