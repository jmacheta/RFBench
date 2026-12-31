#ifndef RFBENCH_DEVICE_HELPERS_HPP
#define RFBENCH_DEVICE_HELPERS_HPP

#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

// Lookups, value conversions, parameter builders and the check of a written value, for plugins and the core.

namespace rfbench::device {

/**
 * Finds a parameter by its id.
 *
 * @param parameters a schema's parameters, or an action's arguments or results
 * @param id the id
 *
 * @return the parameter, or nullptr
 */
[[nodiscard]] Parameter const *find_parameter(std::span<Parameter const> parameters, std::string_view id);

/**
 * Finds the first parameter that carries a semantic tag.
 *
 * @param parameters the parameters to search
 * @param tag the tag; "" finds nothing
 *
 * @return the parameter, or nullptr
 */
[[nodiscard]] Parameter const *find_tagged(std::span<Parameter const> parameters, std::string_view tag);

[[nodiscard]] std::size_t axis_points(Axis const &axis);

/** The values of each channel of a frame: the points of x, times those of y. */
[[nodiscard]] std::size_t frame_points(Frame const &frame);

// 0 dBm is 223.6 mV at 50 Ω: dBµV = dBm + 106.99, dBmV = dBm + 46.99, V and W linear.

/** A level in one of the power units (dBm, dBµV, dBmV, V, W) as dBm. */
[[nodiscard]] inline double to_dbm(std::string_view unit, double value) {
  if(unit == "dBµV") {
    return value - 106.99;
  }
  if(unit == "dBmV") {
    return value - 46.99;
  }
  if(unit == "V") {
    return 20.0 * std::log10(value) + 13.01;
  }
  if(unit == "W") {
    return 10.0 * std::log10(value) + 30.0;
  }
  return value; // dBm
}

/** A level in dBm in one of the power units. */
[[nodiscard]] inline double from_dbm(double dbm, std::string_view unit) {
  if(unit == "dBµV") {
    return dbm + 106.99;
  }
  if(unit == "dBmV") {
    return dbm + 46.99;
  }
  if(unit == "V") {
    return std::pow(10.0, (dbm - 13.01) / 20.0);
  }
  if(unit == "W") {
    return std::pow(10.0, (dbm - 30.0) / 10.0);
  }
  return dbm;
}

/** A Progress that shows nothing and asks for close once `end` has passed. */
class SilentProgress final : public Progress {
public:
  explicit SilentProgress(std::chrono::steady_clock::time_point end = std::chrono::steady_clock::time_point::max()) : end(end) {}
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return std::chrono::steady_clock::now() >= end ? StopReason::close : StopReason::none; }

private:
  std::chrono::steady_clock::time_point end;
};

/** "rx[2]." of a setting of a further receiver, "" of the first one's. */
[[nodiscard]] constexpr std::string_view receiver_prefix(std::string_view id) {
  return id.starts_with("rx[") ? id.substr(0, id.find('.') + 1) : std::string_view{};
}

/**
 * Finds the value of an id.
 *
 * @param values the values
 * @param id the id
 *
 * @return the value inside `values`, or nullptr
 */
[[nodiscard]] Value const *find_value(Values const &values, std::string_view id);

/**
 * The number a value holds; NaN and the infinities are numbers here.
 *
 * @param value the value
 *
 * @return the double or the int64 as a double, or nothing for the other alternatives
 */
[[nodiscard]] std::optional<double> as_number(Value const &value);

/**
 * Tells whether a value did not change: the same alternative with the same content, NaN equal to NaN.
 *
 * @param left the first value
 * @param right the second value
 *
 * @return true when they are the same
 */
[[nodiscard]] bool same_value(Value const &left, Value const &right);

/**
 * The values that are not as they were: changed, or not there before.
 *
 * @param before the values held before
 * @param now the values held now
 *
 * @return the entries of `now`, in its order
 */
[[nodiscard]] Values changed_since(Values const &before, Values now);

/**
 * What a read answers from all the values of a device.
 *
 * @param all every value
 * @param ids the ids asked for; empty: all
 *
 * @return the values of `ids` in their order, or Code::invalid_argument for an id `all` does not hold
 */
[[nodiscard]] Result<Values> pick(Values all, std::span<Id const> ids);

/**
 * What an acquire returns when it is asked to stop.
 *
 * @param stop why
 *
 * @return Code::cancelled on a close, else nothing
 */
[[nodiscard]] Result<void> ended_by(StopReason stop);

/**
 * Waits for one reply in short reads, so that a close or cancel ends the wait.
 *
 * @param stream the stream
 * @param delimiter what ends the reply
 * @param timeout the longest wait
 * @param progress asked for a stop before each read
 *
 * @return the reply with its delimiter; Code::cancelled, Code::timeout or the transport's error
 */
[[nodiscard]] Result<std::string> read_reply(transport::Stream &stream, std::string_view delimiter, std::chrono::milliseconds timeout,
                                             Progress const &progress) RFBENCH_PRE(!delimiter.empty());

/** When a drain ends: after `quiet` without input, at the latest after `longest`. */
struct Silence {
  std::chrono::milliseconds quiet;
  std::chrono::milliseconds longest; // a device may never fall silent
};

/** Drops input until it falls silent, or a close or cancel. */
void drain(transport::Stream &stream, std::string_view delimiter, Silence silence, Progress const &progress) RFBENCH_PRE(!delimiter.empty());

/**
 * A number moved to the nearest one the parameter's ranges hold, of the parameter's type.
 *
 * @param value the value
 * @param parameter the parameter
 *
 * @return the value itself where it is no number or the parameter has no ranges
 */
[[nodiscard]] Value clamped(Value const &value, Parameter const &parameter);

/**
 * Tells whether an id is one of the sweep window: sweep.start, .stop, .center or .span.
 *
 * @param id the id
 *
 * @return true for the four
 */
[[nodiscard]] bool is_window_id(std::string_view id);

/**
 * The sweep window a written center gives inside a device's frequency range. A center inside the range is kept, and a
 * span that does not fit around it narrows on both sides; a center at or beyond an end of the range keeps the span and
 * moves to the nearest place that holds it, so that a mistyped center never leaves an empty window.
 *
 * @param center the written center
 * @param span the span held now, 0 or more
 * @param low the lower end of the range
 * @param high the upper end of the range
 *
 * @return the start and the stop, both inside the range
 */
[[nodiscard]] std::pair<double, double> window_around(double center, double span, double const low, double const high)
    RFBENCH_PRE(span >= 0 && low <= high) RFBENCH_POST(window : low <= window.first && window.first <= window.second && window.second <= high);

/** The window after the entries of a write. */
struct WindowPlan {
  double start_hz = 0;
  double stop_hz = 0;
  bool written = false;   // an entry was one of the window
  bool collapsed = false; // the window inverted or was widened, and no later edge entry restored it
  bool rejected = false;  // a negative span leaves no edge to keep
};

struct WindowLimits {
  double low_hz = 0;
  double high_hz = 0;
  double least_span_hz = 0;
  double step_hz = 0; // the edges are multiples of it; 0: any
};

/**
 * Plans the window of a write: the window entries act in request order on the window held. A written edge pushes the
 * other one past it, a center keeps the span as window_around does, a span keeps the center.
 *
 * @param entries the entries of the write that passed the check; ids that are not of the window are skipped
 * @param start_hz the start held now
 * @param stop_hz the stop held now
 * @param limits what the device can hold
 *
 * @return the plan
 */
[[nodiscard]] WindowPlan plan_window(std::span<std::pair<Id, double> const> entries, double start_hz, double stop_hz, WindowLimits const &limits)
    RFBENCH_PRE(start_hz <= stop_hz && limits.low_hz <= limits.high_hz) RFBENCH_POST(plan : plan.start_hz <= plan.stop_hz);

/**
 * Builds a read-write parameter; the fields not named here keep their defaults.
 *
 * @param id the id
 * @param label the UI label
 * @param type the value form
 * @param unit the SI symbol
 * @param tag the semantic tag
 * @param shapes_data whether a change alters measured data
 *
 * @return the parameter
 */
[[nodiscard]] Parameter param(std::string_view id, std::string_view label, Type type, std::string unit = {}, std::string tag = {},
                              bool shapes_data = false);

/**
 * Makes a parameter read-only and describes it.
 *
 * @param parameter the parameter
 * @param description its description
 *
 * @return the parameter
 */
[[nodiscard]] Parameter read_only(Parameter parameter, std::string description);

/**
 * Describes a parameter.
 *
 * @param parameter the parameter
 * @param description its description
 *
 * @return the parameter
 */
[[nodiscard]] Parameter described(Parameter parameter, std::string description);

// One expert setting of a schema and, where the plugin knows it, the value it holds while nothing is set up.
struct Advanced {
  std::string_view id;
  std::optional<Value> default_value = {};
};

/**
 * Marks the expert settings of a schema; an id the parameters do not hold is left out.
 *
 * @param parameters the parameters to mark
 * @param settings the expert settings
 */
void mark_advanced(std::span<Parameter> parameters, std::span<Advanced const> settings);

/**
 * Gives parameters the value a preset sets. A number is clamped into the parameter's ranges; an id the parameters do not hold
 * and a choice they do not have are left out.
 *
 * @param parameters the parameters
 * @param defaults the values
 */
void set_defaults(std::span<Parameter> parameters, Values const &defaults);

/**
 * What a preset writes: the outputs first, then the values, then the "auto" switches. A value whose switch goes on is left out,
 * because writing it would switch the automatic off.
 *
 * @param schema the schema of the current mode
 *
 * @return the changes, for one write
 */
[[nodiscard]] Values preset_values(Schema const &schema);

/**
 * @param wanted what was written
 * @param now what the device holds
 *
 * @return whether it took the value; a reply can have seven digits
 */
[[nodiscard]] bool took(Value const &wanted, Value const &now);

/**
 * Makes the results of a write say what the device holds after all of it: a later entry may have changed an earlier one.
 * A result that was applied is coerced when the value is another one than it had, or than was asked.
 *
 * @param changes of the write
 * @param now the values held after it
 * @param results one for each change, in the same order; the rejected ones are left alone
 */
void settle_results(Values const &changes, Values const &now, std::span<WriteResult> results);

// Where an entry of a write stands, the lower the earlier; a plugin puts its own between them.
constexpr int output_off_rank = 0;
constexpr int mode_rank = 1;
constexpr int basis_rank = 2;  // what other values are read with: the unit, the filter, the automatics
constexpr int value_rank = 10; // one more for each setting that makes this one available
constexpr int output_on_rank = 100;

/** The rank of one entry of a write; the parameter is null for an id the schema does not have. */
[[nodiscard]] int write_rank(Parameter const *parameter, Id const &id, Value const &value);

/**
 * The order in which the changes of a write are sent: an output off first, an output on last, behind its level.
 *
 * @param parameters of the schema
 * @param changes of the write
 * @param rank of one change
 *
 * @return the indices of the changes; equal ranks keep their order
 */
[[nodiscard]] std::vector<std::size_t>
write_order(std::span<Parameter const> parameters, Values const &changes,
            std::function<int(Parameter const *parameter, Id const &id, Value const &value)> const &rank = write_rank);

/**
 * Checks one entry of a write against the schema: the id, the access, the type, a finite number and a known choice.
 * Ranges are not checked: an out-of-range number is coerced, not refused.
 *
 * @param parameters the parameters of the current schema
 * @param id the id written
 * @param value the value written
 *
 * @return why the entry is rejected ("unknown parameter", "read-only", ...), or nothing when it passes
 */
[[nodiscard]] std::optional<std::string> check_change(std::span<Parameter const> parameters, std::string_view id, Value const &value);

/** The `single_sweep` action of a swept device, with its label and tag. */
[[nodiscard]] Action single_sweep_action(std::string description);

/**
 * Appends the groups that a parameter of the schema names, in the order given.
 *
 * @param schema the schema
 * @param groups the groups a parameter may name
 */
void add_used_groups(Schema &schema, std::span<Group const> groups);

/**
 * The writable per-user directory $XDG_DATA_HOME/rfbench/<name> (~/.local/share/rfbench/<name>, on Windows
 * %LOCALAPPDATA%\rfbench\<name>), created when missing.
 *
 * @param name the subdirectory
 *
 * @return the directory
 */
[[nodiscard]] std::filesystem::path user_data_directory(std::string_view name);

/** The file of the address option `record=<value>`; an empty value is session.jsonl in the data directory. */
[[nodiscard]] std::filesystem::path record_path(std::string_view value, Host const &host);

/**
 * Records a stream when a file is given.
 *
 * @param stream the stream
 * @param file the recording, or nothing
 *
 * @return the recording stream, or `stream` itself; the error of the transport when the file does not open
 */
[[nodiscard]] Result<std::unique_ptr<transport::Stream>> recorded(std::unique_ptr<transport::Stream> stream,
                                                                  std::optional<std::filesystem::path> const &file);

} // namespace rfbench::device

#endif
