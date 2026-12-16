// The values and the parameter table that read and write interpret (doc/plugins/sim.md): the Value conversions, the
// id table, the log-scale coercion and the window plan of a write.

#include "sim_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

// One row of the sim.md parameter table: the id, its type, whether it shapes data, and in which modes it exists.
struct Spec {
  std::string_view id;
  Type type;
  bool shapes = true;
  bool read_only = false;
  bool analyzer = false;
  bool generator = false;
  bool iq = false;
};

constexpr std::array specs = {
    Spec{.id = "mode", .type = Type::choice, .analyzer = true, .generator = true, .iq = true},
    Spec{.id = "sweep.start", .type = Type::real, .analyzer = true},
    Spec{.id = "sweep.stop", .type = Type::real, .analyzer = true},
    Spec{.id = "sweep.center", .type = Type::real, .analyzer = true},
    Spec{.id = "sweep.span", .type = Type::real, .analyzer = true},
    Spec{.id = "sweep.points", .type = Type::integer, .analyzer = true},
    Spec{.id = "rbw", .type = Type::real, .analyzer = true},
    Spec{.id = "rbw.auto", .type = Type::boolean, .analyzer = true},
    Spec{.id = "detector", .type = Type::choice, .analyzer = true},
    Spec{.id = "trace[1].mode", .type = Type::choice, .analyzer = true},
    Spec{.id = "sweep_time", .type = Type::real, .analyzer = true},
    Spec{.id = "sweep_time.auto", .type = Type::boolean, .analyzer = true},
    Spec{.id = "unit.power", .type = Type::choice, .analyzer = true},
    Spec{.id = "ref_level", .type = Type::real, .shapes = false, .analyzer = true},
    Spec{.id = "display.range", .type = Type::real, .shapes = false, .analyzer = true},
    Spec{.id = "trace[2].enabled", .type = Type::boolean, .analyzer = true},
    Spec{.id = "continuous", .type = Type::boolean, .shapes = false, .analyzer = true},
    Spec{.id = "tone.frequency", .type = Type::real, .shapes = false, .analyzer = true, .generator = true, .iq = true},
    Spec{.id = "tone.level", .type = Type::real, .shapes = false, .analyzer = true, .generator = true, .iq = true},
    Spec{
        .id = "noise_floor", .type = Type::real, .shapes = false, .read_only = true, .analyzer = true,
        .generator = true, .iq = true},
    Spec{.id = "max_input_level", .type = Type::real, .shapes = false, .read_only = true, .analyzer = true},
    Spec{
        .id = "enbw_ratio", .type = Type::real, .shapes = false, .read_only = true, .analyzer = true,
        .generator = true, .iq = true},
    Spec{.id = "generator.frequency", .type = Type::real, .generator = true},
    Spec{.id = "generator.level", .type = Type::real, .generator = true},
    Spec{.id = "generator.output", .type = Type::boolean, .generator = true},
    Spec{.id = "iq.center", .type = Type::real, .iq = true},
    Spec{.id = "iq.sample_rate", .type = Type::real, .iq = true},
    Spec{.id = "iq.overflow_every", .type = Type::integer, .shapes = false, .iq = true},
};

} // namespace

// A real as a finite double; non-finite values are rejected (a device would silently misinterpret them).
std::optional<double> as_real(Value const &value) {
  if (auto const *real = std::get_if<double>(&value); real != nullptr) {
    if (std::isfinite(*real)) {
      return *real;
    }
    return std::nullopt;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

std::optional<std::int64_t> as_integer(Value const &value) {
  if (auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return *integer;
  }
  if (auto const *real = std::get_if<double>(&value);
      real != nullptr && std::isfinite(*real) && std::floor(*real) == *real) { // inf -> int64 is UB
    return static_cast<std::int64_t>(*real);
  }
  return std::nullopt;
}

std::optional<bool> as_bool(Value const &value) {
  if (auto const *boolean = std::get_if<bool>(&value); boolean != nullptr) {
    return *boolean;
  }
  return std::nullopt;
}

std::optional<std::string> as_choice(Value const &value) {
  if (auto const *text = std::get_if<std::string>(&value); text != nullptr) {
    return *text;
  }
  return std::nullopt;
}

// Value equality; the variant's own == needs one for Table, which the SDK does not declare.
bool value_equals(Value const &first, Value const &second) {
  if (first.index() != second.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &value) -> bool {
        using Alternative = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Alternative, Table>) {
          auto const &other = std::get<Table>(second);
          return value.columns == other.columns && value.rows == other.rows;
        } else {
          return value == std::get<Alternative>(second);
        }
      },
      first);
}

// The entries of one write that move the sweep window; an inverted window is coerced onto the written edge (sim.md).
bool is_window_id(std::string_view id) {
  return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span";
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
    for (double const value : allowed) {
      double const distance = std::abs(std::log(value) - std::log(wanted));
      if (distance < best_distance) {
        best = value;
        best_distance = distance;
      }
    }
  }
  return best;
}

IdInfo inspect(std::string_view id, Mode mode) {
  for (Spec const &row : specs) {
    if (row.id == id) {
      bool const in_mode =
          (mode == Mode::analyzer && row.analyzer) || (mode == Mode::generator && row.generator) || (mode == Mode::iq && row.iq);
      return IdInfo{.type = row.type, .exists = in_mode, .shapes = row.shapes, .read_only = row.read_only};
    }
  }
  return {};
}

/**
 * The window a write would end with: its window entries applied in request order on the current window; entries the
 * branches reject move nothing. A written edge outside the range is clamped to the nearest limit first (device model
 * §4.2). An edge entry that would invert the window wins and the other edge collapses onto it — the sim's smallest
 * span is 0 (sim.md, device model §4.2).
 *
 * @param changes the requested values, in request order
 * @param current_start the window the device holds now, in Hz
 * @param current_stop the window the device holds now, in Hz
 *
 * @return the window plan: the ends it would have, whether an edge collapsed onto the written one, and whether a
 * negative span rejected every window entry of the write
 */
WindowPlan plan_window(Values const &changes, double current_start, double current_stop) {
  WindowPlan plan{.start = current_start, .stop = current_stop};
  for (auto const &[id, value] : changes) {
    auto const wanted = as_real(value);
    if (id == "sweep.span" && wanted.has_value() && *wanted < 0) {
      plan.rejected = true; // device model §4.2: the write inverts without a written edge entry
      continue;
    }
    if (!is_window_id(id) || !wanted.has_value()) {
      continue;
    }
    if (id == "sweep.start") {
      plan.start = std::clamp(*wanted, 0.0, max_frequency_hz);
    } else if (id == "sweep.stop") {
      plan.stop = std::clamp(*wanted, 0.0, max_frequency_hz);
    } else if (id == "sweep.center") { // the center keeps the current span, clamped to the schema range
      double const width = plan.stop - plan.start;
      plan.start = std::clamp(*wanted - (width / 2), 0.0, max_frequency_hz);
      plan.stop = std::clamp(*wanted + (width / 2), 0.0, max_frequency_hz);
    } else { // the span keeps the current center
      double const middle = (plan.start + plan.stop) / 2;
      plan.start = std::clamp(middle - (*wanted / 2), 0.0, max_frequency_hz);
      plan.stop = std::clamp(middle + (*wanted / 2), 0.0, max_frequency_hz);
    }
    if (plan.start > plan.stop) { // only an edge entry can invert the window; it wins, the other edge moves to it
      if (id == "sweep.start") {
        plan.stop = plan.start;
      } else {
        plan.start = plan.stop;
      }
      plan.coerced = true;
    } else if (id == "sweep.start" || id == "sweep.stop") {
      plan.coerced = false; // a later edge entry that lands as written ends the collapse
    }
  }
  return plan;
}

} // namespace rfbench::plugins::sim
