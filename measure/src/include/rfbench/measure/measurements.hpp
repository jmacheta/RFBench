#ifndef RFBENCH_MEASURE_MEASUREMENTS_HPP
#define RFBENCH_MEASURE_MEASUREMENTS_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/transport/contract.hpp"

// The measurements of a stream: their settings and results.

namespace rfbench::measure {

// The measurement of one client and stream: a method's id and the values of its fields, as its description names them.
struct MeasurementSpec {
  std::string id;
  nlohmann::json fields = nlohmann::json::object();

  bool operator==(MeasurementSpec const &) const = default;
};

enum class FieldKind : std::uint8_t { number, integer, choice, table, text };

// One choice of a field.
struct Option {
  std::string_view value;
  std::string_view label;
};

// One field of a method's settings, or a column of its table. A number that is absent reads `value`, else 0.
struct Field {
  std::string_view id;
  std::string_view label;
  FieldKind kind = FieldKind::number;
  std::string_view unit = {}; // "x" (the frame's x unit), "hz", "s", "m", "percent", "db", "level" (the channel's) or "" (a count)
  bool optional = false;
  std::optional<double> min = std::nullopt;
  std::optional<double> max = std::nullopt;
  std::optional<double> above = std::nullopt;         // the exclusive minimum
  std::optional<double> value = std::nullopt;         // the default
  std::string_view choice = {};                       // the default of a choice
  std::optional<double> default_at = std::nullopt;    // a place in the span, 0..1: where the UI puts it
  std::optional<double> default_width = std::nullopt; // a share of the span
  std::string_view when_field = {};                   // shown only while that field holds `when_value`
  std::string_view when_value = {};
  std::string_view role = {}; // "window_start", "window_stop" or "carrier"
  std::span<Option const> options = {};
  Field const *columns = nullptr; // a table's
  std::size_t column_count = 0;
  std::size_t min_rows = 0;
  std::size_t max_rows = 0;
  std::string_view default_rows = {}; // JSON: rows of {column: {"default" | "default_at" | "default_width": ...}}
  bool more = false;                  // a column a table shows only on demand
};

// The only limit type of measurements.
struct Limit {
  double start = 0;
  double stop = 0;
  std::string from = "zero"; // what start and stop count from: "zero" (x itself), "carrier" or "width" (in channel widths from the carrier)
  std::string side = "both"; // "both", "lower" or "upper"; not for "zero"
  double level = 0;
  std::optional<double> level_stop = std::nullopt; // sloped, linear in x; nullopt: flat
  std::string unit = "abs";                        // "abs": the channel's unit; "dBc"
  std::optional<double> bandwidth = std::nullopt;  // what the level is per, x unit; nullopt: the trace's RBW

  /** At a distance within start..stop. */
  [[nodiscard]] double level_at(double distance) const;
};

/** The rows of a table field of checked settings. */
[[nodiscard]] std::vector<Limit> limits_of(MeasurementSpec const &spec, std::string_view id);

/** The number of a field, or its description's default; 0 without one. */
[[nodiscard]] double number_of_field(MeasurementSpec const &spec, std::string_view id);

[[nodiscard]] std::optional<double> optional_field(MeasurementSpec const &spec, std::string_view id);

[[nodiscard]] std::string choice_of_field(MeasurementSpec const &spec, std::string_view id);

enum class Bound : std::uint8_t { none, min, max }; // the value is at least, at most

/** How a level stands against a piece of a limit line, best first. */
enum class LineState : std::uint8_t { pass, close, fail };

// One line of a result. A method has the same rows for the same settings; one without a value says why.
struct Row {
  std::string id;
  std::string label;
  std::optional<double> x = std::nullopt;
  std::string x_unit = {};
  std::optional<double> value = std::nullopt;
  std::string unit = {};
  Bound bound = Bound::none;
  std::optional<double> limit = std::nullopt;
  std::optional<double> margin = std::nullopt; // limit - value in dB (x unit for a width); negative fails
  std::optional<bool> passed = std::nullopt;
  std::optional<LineState> state = std::nullopt; // with `passed`: also close to the limit
  std::string reason = {};
  bool partial = false; // not all of it was seen: it can fail, not pass
  bool quiet = false;   // empty without a reason: a place for what is not there
  double hold = 1;      // the margin that ends a failure
};

/** A part of the x axis, both ends included. */
struct Interval {
  double from = 0;
  double to = 0;

  [[nodiscard]] bool contains(double x) const { return x >= from && x <= to; }
  [[nodiscard]] double width() const { return to - from; }
};

inline constexpr double line_close_db = 6; // less margin than that is close

/**
 * @param margin limit - level of the piece; nullopt: nothing is judged there
 * @param within a margin below it is close; 0: the unit is no dB, there is no close
 * @param before the state on the frame before: a better one is taken only 1 dB inside its threshold
 */
[[nodiscard]] std::optional<LineState> line_state(std::optional<double> margin, double within, std::optional<LineState> before = std::nullopt);

[[nodiscard]] std::string_view line_state_name(LineState state);

// A piece of a limit line.
struct LimitSegment {
  double from = 0;
  double to = 0;
  double y = 0; // in the channel's unit, at `from`
  double y2 = 0;
  std::optional<double> margin = std::nullopt; // the worst of the piece
  std::optional<LineState> state = std::nullopt;
};

struct Mark {
  double x = 0;
  double y = 0;
  std::string label = {};
};

// What the UI draws over the trace.
struct Art {
  std::vector<Interval> bands = {};
  std::vector<double> lines = {};  // x
  std::vector<double> levels = {}; // y
  std::vector<LimitSegment> limits = {};
  std::vector<Mark> marks = {};
};

struct Point {
  double x = 0;
  double y = 0;
};

// One measurement's result on one frame.
struct MeasurementResult {
  std::string id = {};
  std::string label = {};
  std::optional<double> value = std::nullopt; // the headline; nullopt: see reason
  std::string unit = {};
  Bound bound = Bound::none;
  std::optional<bool> passed = std::nullopt; // nullopt: no limit, or not decided
  std::string reason = {};                   // why there is no value
  std::vector<std::string> warnings = {};
  bool unsuited_detector = false; // a noise density wants another detector
  std::vector<Row> rows = {};
  Art art = {};
  std::vector<Point> curve = {}; // phase_noise: L(f), x the offset, y in dBc/Hz
};

struct MeasurementInput;

// A measurement: what a client needs to draw its form, and how it is computed.
struct Method {
  std::string_view id;
  std::string_view label;
  std::string_view headline; // the result's label
  std::string_view group;    // "measure" or "standards"
  std::string_view data;     // "spectrum", "zero_span", "sparam" or "sparam_power"
  bool average = false;      // it wants an averaged trace
  std::span<Field const> fields = {};
  // What it needs of the frame.
  bool channels = false;    // reads the frame's S-parameters itself; else the first channel as power with the RBW
  bool power_50ohm = false; // a power in 50 ohm
  bool skips_gaps = false;  // points without a value are passed over
  bool noise_bandwidth = false;
  std::vector<Interval> (*reads)(MeasurementSpec const &spec, MeasurementInput const &input) = nullptr; // that must be whole; nullptr: the frame
  std::vector<Row> (*rows)(MeasurementSpec const &spec) = nullptr;
  std::optional<std::string> (*check)(MeasurementSpec const &spec) = nullptr; // rules across fields
  void (*run)(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) = nullptr;
};

/** Every measurement, in the order a UI lists them. */
[[nodiscard]] std::span<Method const> measurement_methods();

/** Returns why it is refused. */
[[nodiscard]] std::optional<std::string> check_measurement(MeasurementSpec const &spec);

/** One step of a response: what the generator gave and what the receiver read. */
struct ResponseReading {
  double x = 0;   // Hz or dBm
  double in = 0;  // dBm
  double out = 0; // in the unit of the output levels
};

/** @return `out - in` */
[[nodiscard]] double response_gain(ResponseReading const &reading);

/**
 * The gain of a step above that of the reference at the same `x`, the reference interpolated between its steps.
 *
 * @param reference steps ascending by `x`
 * @return dB, or nothing outside the reference
 */
[[nodiscard]] std::optional<double> gain_against(std::span<ResponseReading const> reference, ResponseReading const &reading);

// Where the gain has fallen.
struct Compression {
  double gain_db = 0; // for small signals
  double in = 0;      // dBm
  double out = 0;     // in the unit of the output levels
};

/**
 * The input level from which on the gain stays below the small-signal gain by `drop_db`, interpolated between two points.
 *
 * @param points (input, output) levels in dB, ascending by input
 * @param drop_db how far the gain falls
 *
 * @return the point, or nothing when the gain does not fall that far or the points are too few
 */
[[nodiscard]] std::optional<Compression> compression_point(std::span<std::pair<double, double> const> points, double drop_db)
    RFBENCH_PRE(drop_db > 0);

} // namespace rfbench::measure

#endif
