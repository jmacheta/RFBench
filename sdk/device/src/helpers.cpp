#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <numeric>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

namespace rfbench::device {

namespace {

bool same_real(double left, double right) { return left == right || (std::isnan(left) && std::isnan(right)); }

std::optional<double> number_of(Scalar const &cell) {
  return std::visit([](auto const &held) { return as_number(Value{held}); }, cell);
}

/** A table's cells have no type: 1 is 1.0. */
bool same_scalar(Scalar const &left, Scalar const &right) {
  auto const first = number_of(left);
  auto const second = number_of(right);
  return first.has_value() && second.has_value() ? same_real(*first, *second) : left == right;
}

// What a value of the type must be; nothing when it is.
std::optional<std::string> wrong_type(Parameter const &parameter, Value const &value) {
  auto const require = [](bool ok, char const *reason) { return ok ? std::nullopt : std::optional<std::string>{reason}; };
  switch(parameter.type) {
  case Type::boolean:
    return require(std::holds_alternative<bool>(value), "a boolean is required");
  case Type::integer:
    return require(std::holds_alternative<std::int64_t>(value), "an integer is required");
  case Type::real: {
    auto const number = as_number(value);
    return require(number.has_value() && std::isfinite(number.value()), "a finite number is required");
  }
  case Type::text:
    return require(std::holds_alternative<std::string>(value), "a text is required");
  case Type::choice: {
    auto const *text = std::get_if<std::string>(&value);
    return require(text != nullptr && std::ranges::contains(parameter.choices, *text, &Choice::id), "not one of the choices");
  }
  case Type::real_array:
    return require(std::holds_alternative<std::vector<double>>(value), "a list of numbers is required");
  case Type::integer_array:
    return require(std::holds_alternative<std::vector<std::int64_t>>(value), "a list of integers is required");
  case Type::bytes:
    return require(std::holds_alternative<Bytes>(value), "bytes are required");
  case Type::table:
    return require(std::holds_alternative<Table>(value), "a table is required");
  }
  return "cannot be written";
}

} // namespace

Parameter const *find_parameter(std::span<Parameter const> parameters, std::string_view id) {
  auto const found = std::ranges::find(parameters, id, &Parameter::id);
  return found == parameters.end() ? nullptr : &*found;
}

Parameter const *find_tagged(std::span<Parameter const> parameters, std::string_view tag) {
  if(tag.empty()) {
    return nullptr;
  }
  auto const found = std::ranges::find(parameters, tag, &Parameter::tag);
  return found == parameters.end() ? nullptr : &*found;
}

Value const *find_value(Values const &values, std::string_view id) {
  auto const found = std::ranges::find(values, id, &Values::value_type::first);
  return found == values.end() ? nullptr : &found->second;
}

std::size_t axis_points(Axis const &axis) {
  auto const *const grid = std::get_if<Grid>(&axis.points);
  return grid != nullptr ? grid->count : std::get<std::vector<double>>(axis.points).size();
}

std::size_t frame_points(Frame const &frame) { return axis_points(frame.x) * (frame.y.has_value() ? axis_points(*frame.y) : 1); }

std::optional<double> as_number(Value const &value) {
  if(auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

bool same_value(Value const &left, Value const &right) {
  if(left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &held) -> bool {
        using Alternative = std::remove_cvref_t<decltype(held)>;
        auto const &other = std::get<Alternative>(right);
        if constexpr(std::is_same_v<Alternative, double>) {
          return same_real(held, other);
        } else if constexpr(std::is_same_v<Alternative, std::vector<double>>) {
          return std::ranges::equal(held, other, same_real);
        } else if constexpr(std::is_same_v<Alternative, Table>) {
          return held.columns == other.columns && std::ranges::equal(held.rows, other.rows, [](auto const &first, auto const &second) {
                   return std::ranges::equal(first, second, same_scalar);
                 });
        } else {
          return held == other;
        }
      },
      left);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): before and now, in the order of the name
Values changed_since(Values const &before, Values now) {
  std::erase_if(now, [&](auto const &entry) {
    Value const *const old = find_value(before, entry.first);
    return old != nullptr && same_value(*old, entry.second);
  });
  return now;
}

Result<Values> pick(Values all, std::span<Id const> ids) {
  if(ids.empty()) {
    return all;
  }
  Values picked;
  for(Id const &id : ids) {
    Value const *const value = find_value(all, id);
    if(value == nullptr) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "unknown parameter", .id = id});
    }
    picked.emplace_back(id, *value);
  }
  return picked;
}

Result<void> ended_by(StopReason stop) {
  if(stop == StopReason::close) {
    return std::unexpected(Error{.code = Code::cancelled, .message = "acquire was ended by close", .id = ""});
  }
  return {};
}

namespace {

bool ending(Progress const &progress) {
  auto const stop = progress.stop_requested();
  return stop == StopReason::close || stop == StopReason::cancel;
}

constexpr auto reply_slice = std::chrono::milliseconds(50); // the longest wait without a stop check

} // namespace

Result<std::string> read_reply(transport::Stream &stream, std::string_view delimiter, std::chrono::milliseconds timeout, Progress const &progress) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    if(ending(progress)) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "the call was ended before the reply", .id = ""});
    }
    auto got = stream.read_until(delimiter, reply_slice);
    if(got.has_value()) {
      return std::move(*got);
    }
    if(got.error().status != transport::Status::timeout) {
      return std::unexpected(to_device_error(got.error()));
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(Error{.code = Code::timeout, .message = "no reply within " + std::to_string(timeout.count()) + " ms", .id = ""});
    }
  }
}

void drain(transport::Stream &stream, std::string_view delimiter, Silence silence, Progress const &progress) {
  auto const deadline = std::chrono::steady_clock::now() + silence.longest;
  while(!ending(progress) && std::chrono::steady_clock::now() < deadline) {
    auto const before = stream.waiting().size();
    if(!stream.read_until(delimiter, silence.quiet).has_value() && stream.waiting().size() == before) {
      break;
    }
  }
  stream.discard_input();
}

Value clamped(Value const &value, Parameter const &parameter) {
  auto const number = as_number(value);
  if(!number.has_value() || parameter.ranges.empty()) {
    return value;
  }
  double nearest = *number;
  double distance = std::numeric_limits<double>::infinity();
  for(Range const &range : parameter.ranges) {
    double const inside = std::clamp(*number, range.min, range.max);
    if(std::abs(inside - *number) < distance) {
      distance = std::abs(inside - *number);
      nearest = inside;
    }
  }
  return parameter.type == Type::integer ? Value{static_cast<std::int64_t>(nearest)} : Value{nearest};
}

bool is_window_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span"; }

namespace {

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a window and the range it goes into, named at every call
std::pair<double, double> window_around(double center, double span, double const low, double const high) {
  RFBENCH_ASSERT(span >= 0 && low <= high);
  double half = std::min(span, high - low) / 2;
  if(center <= low || center >= high) {
    // no std::clamp: low + half can round above high - half
    center = center <= low ? low + half : high - half;
  } else {
    half = std::min({half, center - low, high - center});
  }
  std::pair<double, double> const window{std::max(low, center - half), std::min(high, center + half)};
  RFBENCH_ASSERT(low <= window.first && window.first <= window.second && window.second <= high);
  return window;
}

// The edges an entry asks for, before the limits.
std::pair<double, double> asked_window(std::string_view id, double wanted, WindowPlan const &from, WindowLimits const &limits) {
  if(id == "sweep.start") {
    return {wanted, from.stop_hz};
  }
  if(id == "sweep.stop") {
    return {from.start_hz, wanted};
  }
  if(id == "sweep.center") {
    return window_around(wanted, from.stop_hz - from.start_hz, limits.low_hz, limits.high_hz);
  }
  double const center = (from.start_hz + from.stop_hz) / 2;
  return {center - (wanted / 2), center + (wanted / 2)};
}

// Away from the start, or from the stop when that was written; true when the window had to grow.
bool widen(WindowPlan &plan, WindowLimits const &limits, bool keep_stop) {
  double const least = std::min(limits.least_span_hz, limits.high_hz - limits.low_hz);
  if(plan.stop_hz - plan.start_hz >= least) {
    return false;
  }
  if(keep_stop) {
    plan.start_hz = std::max(limits.low_hz, plan.stop_hz - least);
    plan.stop_hz = std::max(plan.stop_hz, plan.start_hz + least);
  } else {
    plan.stop_hz = std::min(limits.high_hz, plan.start_hz + least);
    plan.start_hz = std::min(plan.start_hz, plan.stop_hz - least);
  }
  return true;
}

} // namespace

WindowPlan plan_window(std::span<std::pair<Id, double> const> entries, double start_hz, double stop_hz, WindowLimits const &limits) {
  auto const [low, high, least, step] = limits;
  auto const held = [&](double hertz) {
    double const inside = std::clamp(hertz, low, high);
    return step > 0 ? std::clamp(std::round(inside / step) * step, low, high) : inside;
  };
  WindowPlan plan{.start_hz = start_hz, .stop_hz = stop_hz};
  for(auto const &[id, wanted] : entries) {
    if(!is_window_id(id)) {
      continue;
    }
    plan.written = true;
    if(id == "sweep.span" && wanted < 0) {
      plan.rejected = true;
      continue;
    }
    auto const [asked_start, asked_stop] = asked_window(id, wanted, plan, limits);
    bool const clamped = asked_start < low || asked_stop > high || asked_start > high || asked_stop < low;
    double start = held(asked_start);
    double stop = held(asked_stop);
    if(start > stop) {
      (id == "sweep.start" ? stop : start) = id == "sweep.start" ? start : stop; // the written edge wins
      plan.collapsed = true;
    } else if((id == "sweep.start" || id == "sweep.stop") && !clamped) {
      plan.collapsed = false;
    }
    plan.start_hz = start;
    plan.stop_hz = stop;
    plan.collapsed = widen(plan, limits, id == "sweep.stop") || plan.collapsed;
  }
  widen(plan, limits, false);
  return plan;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id/label and unit/tag are literals at every call
Parameter param(std::string_view id, std::string_view label, Type type, std::string unit, std::string tag, bool shapes_data) {
  Parameter parameter;
  parameter.id = std::string{id};
  parameter.label = std::string{label};
  parameter.type = type;
  parameter.unit = std::move(unit);
  parameter.tag = std::move(tag);
  parameter.shapes_data = shapes_data;
  return parameter;
}

Parameter read_only(Parameter parameter, std::string description) {
  parameter.access = Access::read;
  parameter.description = std::move(description);
  return parameter;
}

Parameter described(Parameter parameter, std::string description) {
  parameter.description = std::move(description);
  return parameter;
}

void mark_advanced(std::span<Parameter> parameters, std::span<std::string_view const> ids) {
  for(Parameter &parameter : parameters) {
    if(std::ranges::contains(ids, std::string_view{parameter.id})) {
      parameter.advanced = true;
    }
  }
}

void set_defaults(std::span<Parameter> parameters, Values const &defaults) {
  for(Parameter &parameter : parameters) {
    Value const *const found = find_value(defaults, parameter.id);
    if(found == nullptr) {
      continue;
    }
    Value value = clamped(*found, parameter);
    if(!check_change(std::array{parameter}, parameter.id, value).has_value()) {
      parameter.default_value = std::move(value);
    }
  }
}

Action single_sweep_action(std::string description) {
  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = std::move(description);
  single.tag = "spectrum.single_sweep";
  return single;
}

void add_used_groups(Schema &schema, std::span<Group const> groups) {
  std::ranges::copy_if(groups, std::back_inserter(schema.groups),
                       [&](Group const &group) { return std::ranges::contains(schema.parameters, group.id, &Parameter::group); });
}

Values preset_values(Schema const &schema) {
  auto const goes_automatic = [&](Parameter const &parameter) {
    return std::ranges::any_of(schema.parameters, [&](Parameter const &other) {
      return other.auto_of == parameter.id && other.default_value.has_value() && same_value(*other.default_value, Value{true});
    });
  };
  Values outputs;
  Values values;
  Values switches;
  for(Parameter const &parameter : schema.parameters) {
    if(!parameter.default_value.has_value() || parameter.access != Access::read_write || goes_automatic(parameter)) {
      continue;
    }
    Values &rest = parameter.auto_of.empty() ? values : switches;
    (parameter.tag == "generator.output" ? outputs : rest).emplace_back(parameter.id, *parameter.default_value);
  }
  outputs.append_range(std::move(values));
  outputs.append_range(std::move(switches));
  return outputs;
}

bool took(Value const &wanted, Value const &now) {
  constexpr double relative = 1e-6;
  auto const left = as_number(wanted);
  auto const right = as_number(now);
  return left.has_value() && right.has_value() ? std::abs(*left - *right) <= relative * std::max(std::abs(*left), std::abs(*right))
                                               : same_value(wanted, now);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the write and what the device holds after it
void settle_results(Values const &changes, Values const &now, std::span<WriteResult> results) {
  for(std::size_t index = 0; index < results.size(); ++index) {
    WriteResult &result = results[index];
    Value const *const held = find_value(now, result.id);
    if(result.outcome == Outcome::rejected || held == nullptr || std::holds_alternative<std::monostate>(*held)) {
      continue;
    }
    Value const &wanted = std::holds_alternative<std::monostate>(result.value) ? changes[index].second : result.value;
    if(!took(wanted, *held)) {
      result.outcome = Outcome::coerced;
    }
    result.value = *held;
  }
}

int write_rank(Parameter const *parameter, Id const &id, Value const &value) {
  if(id == "generator.output" || id == "calibration.output") { // the calibration output is an output too
    bool const *const flag = std::get_if<bool>(&value);
    auto const *const word = std::get_if<std::string>(&value);
    bool const off = flag != nullptr ? !*flag : word != nullptr && *word == "off";
    return off ? output_off_rank : output_on_rank;
  }
  if(id == "mode") {
    return mode_rank;
  }
  if(id == "unit.power" || id.ends_with("rbw.filter") || id.ends_with(".auto") || (parameter != nullptr && !parameter->auto_of.empty())) {
    return basis_rank;
  }
  return parameter != nullptr && parameter->applies_when.has_value() ? value_rank + 1 : value_rank;
}

std::vector<std::size_t> write_order(std::span<Parameter const> parameters, Values const &changes,
                                     std::function<int(Parameter const *parameter, Id const &id, Value const &value)> const &rank) {
  std::vector<std::size_t> order(changes.size());
  std::ranges::iota(order, std::size_t{0});
  std::ranges::stable_sort(order, {}, [&](std::size_t index) {
    auto const &[id, value] = changes[index];
    return rank(find_parameter(parameters, id), id, value);
  });
  return order;
}

std::optional<std::string> check_change(std::span<Parameter const> parameters, std::string_view id, Value const &value) {
  Parameter const *const parameter = find_parameter(parameters, id);
  if(parameter == nullptr) {
    return "unknown parameter";
  }
  if(parameter->access == Access::read) {
    return "read-only";
  }
  return wrong_type(*parameter, value);
}

std::filesystem::path user_data_directory(std::string_view name) {
  char const *const xdg = std::getenv("XDG_DATA_HOME"); // NOLINT(concurrency-mt-unsafe): nothing writes the environment while the server runs
  std::filesystem::path base;
  if(xdg != nullptr && *xdg != '\0') {
    base = xdg;
  }
#ifdef _WIN32
  else if(wchar_t const *const local = _wgetenv(L"LOCALAPPDATA"); local != nullptr) {
    base = local;
  }
#else
  else if(char const *const home = std::getenv("HOME"); home != nullptr) { // NOLINT(concurrency-mt-unsafe): as above
    base = std::filesystem::path{home} / ".local" / "share";
  }
#endif
  auto const directory = base / "rfbench" / name;
  std::error_code ignored;
  std::filesystem::create_directories(directory, ignored);
  return directory;
}

std::filesystem::path record_path(std::string_view value, Host const &host) {
  return value.empty() ? host.data_directory() / "session.jsonl" : std::filesystem::path{value};
}

Result<std::unique_ptr<transport::Stream>> recorded(std::unique_ptr<transport::Stream> stream, std::optional<std::filesystem::path> const &file) {
  if(!file.has_value()) {
    return stream;
  }
  auto recording = transport::record(std::move(stream), *file);
  if(!recording.has_value()) {
    return std::unexpected(to_device_error(recording.error()));
  }
  return *std::move(recording);
}

} // namespace rfbench::device
