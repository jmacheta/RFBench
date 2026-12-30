#include "nanovna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

namespace rfbench::plugins::nanovna {

using namespace rfbench::device;

namespace {

constexpr auto slice = milliseconds(50); // the longest wait without a stop check
constexpr auto quiet_time = milliseconds(100);
constexpr int most_drained = 100; // a device that never falls silent
constexpr auto partial_interval = milliseconds(100);
constexpr auto forgotten_after = milliseconds(500); // a pause this long ends the sweep
constexpr double same_value_part = 1e-6;            // a text shell prints and takes decimal numbers
constexpr std::int64_t min_points = 2;

} // namespace

std::unexpected<Error> failure(Code code, std::string_view message, Id const &id) {
  return std::unexpected(Error{.code = code, .message = "nanovna: " + std::string{message}, .id = id});
}

Result<void> Line::send(std::string_view bytes) {
  if(auto const written = stream->write(bytes); !written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  return {};
}

Result<std::string> Line::until(std::string_view delimiter, milliseconds timeout, Progress const &progress) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    if(progress.stop_requested() == StopReason::close) {
      return failure(Code::cancelled, "the call was ended before the reply");
    }
    auto got = stream->read_until(delimiter, slice);
    if(got.has_value()) {
      return std::move(*got);
    }
    if(got.error().status != transport::Status::timeout) {
      return std::unexpected(to_device_error(got.error()));
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return failure(Code::timeout, "no reply within " + std::to_string(timeout.count()) + " ms");
    }
  }
}

void Line::drain() {
  for(int count = 0; count < most_drained; ++count) {
    auto const before = stream->waiting().size();
    if(!stream->read_until("\n", quiet_time).has_value() && stream->waiting().size() == before) {
      break;
    }
  }
  stream->discard_input();
}

namespace {

constexpr std::array<char const *, 5> window_ids{"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points"};
constexpr char const *correction_id = "calibration.active";

/** The dialect of a device; built in place, as neither moves. */
using Dialects = std::variant<Shell, Registers>;

[[nodiscard]] Dialects speaking(std::unique_ptr<transport::Stream> stream, NanoVnaOptions const &options) {
  if(options.dialect == Dialect::shell) {
    return Dialects{std::in_place_type<Shell>, std::move(stream), options};
  }
  return Dialects{std::in_place_type<Registers>, std::move(stream), options};
}

class NanoVna final : public Device {
public:
  NanoVna(std::unique_ptr<transport::Stream> stream, NanoVnaOptions const &options)
      : instrument{speaking(std::move(stream), options)}, product{options.product} {}

  Result<void> open(Host &host, Progress &progress) {
    auto opened = std::visit([&](auto &dialect) { return dialect.open(progress); }, instrument);
    if(!opened.has_value()) {
      return std::unexpected(opened.error());
    }
    identity = std::move(*opened);
    adopt(identity.window);
    host.log(Level::info, "nanovna: opened " + label());
    return {};
  }

  Schema schema() override {
    Schema schema;
    schema.device_label = label();
    Range const frequencies = identity.frequencies;
    auto const add = [&](char const *id, char const *name, char const *tag, Range range) {
      schema.parameters.push_back(param(id, name, Type::real, "Hz", tag, true));
      schema.parameters.back().ranges = {range};
    };
    add("sweep.start", "Start", "spectrum.start", frequencies);
    add("sweep.stop", "Stop", "spectrum.stop", frequencies);
    add("sweep.center", "Center", "spectrum.center", Range{.min = frequencies.min, .max = frequencies.max, .step = 0});
    add("sweep.span", "Span", "spectrum.span", Range{.min = 0, .max = frequencies.max - frequencies.min, .step = 1});
    Parameter points = param("sweep.points", "Points", Type::integer, "", "spectrum.points", true);
    points.ranges = {Range{.min = min_points, .max = static_cast<double>(identity.max_points), .step = 1}};
    schema.parameters.push_back(points);
    schema.parameters.append_range(parameters());
    Parameter correction = read_only(param(correction_id, "Calibration", Type::text, "", "vna.calibration", true), "The active error correction.");
    correction.group = "calibration";
    schema.parameters.push_back(correction);
    schema.parameters.push_back(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous"));
    schema.actions.push_back(single_sweep_action("Arms one sweep; its frame comes from acquire."));
    add_used_groups(
        schema, std::array{Group{.id = "bandwidth", .label = "Bandwidth", .parent = ""}, Group{.id = "generator", .label = "Generator", .parent = ""},
                           Group{.id = "calibration", .label = "Calibration", .parent = ""}, Group{.id = "status", .label = "Status", .parent = ""}});
    Stream stream;
    stream.id = "s_parameters";
    stream.label = "S-parameters";
    stream.channels = {"s11", "s21"};
    schema.streams.push_back(stream);
    set_defaults(schema.parameters, {{"sweep.start", Value{frequencies.min}},
                                     {"sweep.stop", Value{frequencies.max}},
                                     {"sweep.points", Value{default_points}},
                                     {"continuous", Value{true}}});
    return schema;
  }

  using Device::read;
  Result<Values> read(std::span<Id const> ids, Progress &progress) override {
    Values const before = snapshot();
    auto values = read_fresh(ids, progress);
    std::ignore = changes_since(before);
    return values;
  }

  Result<WriteReport> write(Values const &changes, Progress &progress) override {
    Values const before = snapshot();
    auto report = apply_all(changes, progress);
    // Also after a failure: what the device took until then is in force.
    Values changed = changes_since(before);
    if(report.has_value()) {
      report->changed = std::move(changed);
      report->settings_sequence = settings_sequence;
    }
    return report;
  }

  Result<Values> read_fresh(std::span<Id const> ids, Progress &progress) {
    Values const known = snapshot();
    std::vector<Id> wanted{ids.begin(), ids.end()};
    if(wanted.empty()) {
      std::ranges::transform(known, std::back_inserter(wanted), &std::pair<Id, Value>::first);
    }
    Values values;
    for(Id const &id : wanted) {
      if(find_value(known, id) == nullptr) {
        return failure(Code::invalid_argument, "unknown parameter " + id, id);
      }
      if(auto const fresh = std::visit([&](auto &dialect) { return dialect.refresh(id, progress); }, instrument); !fresh.has_value()) {
        return std::unexpected(fresh.error());
      }
      values.emplace_back(id, value_of(id));
    }
    return values;
  }

  // The window entries are planned together, on the window a stored setup among the others has brought.
  Result<WriteReport> apply_all(Values const &changes, Progress &progress) {
    auto const parameters = schema().parameters;
    std::vector<std::optional<std::string>> refused;
    std::vector<std::pair<Id, double>> edges;
    for(auto const &[id, value] : changes) {
      refused.push_back(check_change(parameters, id, value));
      if(refused.back().has_value()) {
        continue;
      }
      if(is_window_id(id)) {
        edges.emplace_back(id, as_number(value).value_or(0));
      } else if(auto const taken = apply(id, value, progress); !taken.has_value()) {
        return std::unexpected(taken.error());
      }
    }
    auto const plan = planned(edges);
    hold(plan.rejected ? planned({}) : plan); // a refused span leaves the edges, the points may still ask for room
    WriteReport report;
    for(std::size_t index = 0; index < changes.size(); ++index) {
      auto const &[id, value] = changes[index];
      auto reason = refused[index];
      if(!reason.has_value() && plan.rejected && is_window_id(id)) {
        reason = "nanovna: a span is not negative";
      }
      Outcome outcome = Outcome::rejected;
      if(!reason.has_value()) {
        outcome = holds(value, value_of(id)) && !(plan.collapsed && is_window_id(id)) ? Outcome::applied : Outcome::coerced;
      }
      report.results.push_back(WriteResult{.id = id, .outcome = outcome, .value = value_of(id), .message = reason.value_or("")});
    }
    return report;
  }

  Result<Values> run(Id const &action, Values const & /*arguments*/, Progress & /*progress*/) override {
    if(action == "single_sweep") {
      armed = true;
      return Values{};
    }
    return failure(Code::invalid_argument, "no such action", action);
  }

  Result<void> acquire(Sink &sink) override {
    if(std::chrono::steady_clock::now() - left > forgotten_after) {
      pending.reset();
      std::visit([](auto &dialect) { dialect.interrupted(); }, instrument);
    }
    auto const ended = acquire_run(sink);
    left = std::chrono::steady_clock::now();
    return ended;
  }

private:
  [[nodiscard]] std::vector<Parameter> const &parameters() const {
    return std::visit([](auto const &dialect) -> auto const & { return dialect.parameters(); }, instrument);
  }
  [[nodiscard]] Values const &values() const {
    return std::visit([](auto const &dialect) -> auto const & { return dialect.values(); }, instrument);
  }
  [[nodiscard]] bool corrected() const {
    return std::visit([](auto const &dialect) { return dialect.corrected(); }, instrument);
  }

  [[nodiscard]] std::string label() const { return product + " (firmware " + identity.firmware + ")"; }

  [[nodiscard]] Value value_of(Id const &id) const {
    if(id == "sweep.start") {
      return window.start_hz;
    }
    if(id == "sweep.stop") {
      return window.stop_hz;
    }
    if(id == "sweep.center") {
      return std::midpoint(window.start_hz, window.stop_hz);
    }
    if(id == "sweep.span") {
      return window.stop_hz - window.start_hz;
    }
    if(id == "sweep.points") {
      return window.points;
    }
    if(id == correction_id) {
      return std::string{corrected() ? "Device" : "None"};
    }
    if(id == "continuous") {
      return continuous;
    }
    auto const *const held = find_value(values(), id);
    return held == nullptr ? Value{} : *held;
  }

  /** The span is at least a hertz a step: a shorter one repeats frequencies. */
  [[nodiscard]] WindowPlan planned(std::span<std::pair<Id, double> const> entries) const {
    auto const [low, high, step] = identity.frequencies;
    auto const least = static_cast<double>(window.points - 1);
    return plan_window(entries, window.start_hz, window.stop_hz,
                       WindowLimits{.low_hz = low, .high_hz = high, .least_span_hz = least, .step_hz = step});
  }

  void hold(WindowPlan const &plan) {
    window.start_hz = plan.start_hz;
    window.stop_hz = plan.stop_hz;
  }

  /** Where to begin, and what a stored setup brought. */
  void adopt(Window const &brought) {
    window = brought;
    hold(planned({}));
  }

  /** Every parameter, in schema order. */
  [[nodiscard]] Values snapshot() const {
    Values values;
    auto const add = [&](Id const &id) { values.emplace_back(id, value_of(id)); };
    std::ranges::for_each(window_ids, add);
    std::ranges::for_each(parameters(), add, &Parameter::id);
    add(correction_id);
    add("continuous");
    return values;
  }

  [[nodiscard]] bool shapes_data(Id const &id) const {
    auto const *const own = find_parameter(parameters(), id);
    return own != nullptr ? own->shapes_data : id != "continuous";
  }

  /** Data under other settings than before gets another settings sequence. */
  Values changes_since(Values const &before) {
    Values changed = changed_since(before, snapshot());
    if(std::ranges::any_of(changed, [&](auto const &entry) { return shapes_data(entry.first); })) {
      ++settings_sequence;
      pending.reset();
    }
    return changed;
  }

  /** One entry that is not of the window. */
  Result<void> apply(Id const &id, Value const &value, Progress &progress) {
    if(id == "continuous") {
      continuous = std::get<bool>(value);
    } else if(id == "sweep.points") {
      window.points = std::clamp(std::get<std::int64_t>(value), min_points, identity.max_points);
    } else {
      auto const *const own = find_parameter(parameters(), id);
      RFBENCH_ASSERT(own != nullptr);
      std::optional<Window> brought;
      auto const sent = std::visit([&](auto &dialect) { return dialect.set(id, clamped(value, *own), brought, progress); }, instrument);
      if(brought.has_value()) {
        adopt(*brought); // also when a later query failed
      }
      return sent;
    }
    return {};
  }

  static bool holds(Value const &wanted, Value const &held) {
    auto const left_number = as_number(wanted);
    auto const right_number = as_number(held);
    if(left_number.has_value() && right_number.has_value()) {
      return std::abs(*left_number - *right_number) <= same_value_part * std::max(std::abs(*left_number), std::abs(*right_number));
    }
    return same_value(wanted, held);
  }

  Result<void> acquire_run(Sink &sink) {
    auto shown = std::chrono::steady_clock::now();
    for(;;) {
      StopReason const stop = sink.stop_requested();
      if(stop == StopReason::close) {
        return failure(Code::cancelled, "acquire was ended by close");
      }
      if(stop != StopReason::none) {
        return {};
      }
      if(!pending.has_value()) {
        if(!continuous && !armed) {
          return {}; // the runner calls acquire again later
        }
        armed = false;
        pending = Sweep{.window = window, .settings_sequence = settings_sequence, .begun = std::chrono::system_clock::now()};
      }
      if(auto const advanced = std::visit([&](auto &dialect) { return dialect.advance(*pending, sink); }, instrument); !advanced.has_value()) {
        pending.reset();
        return advanced;
      }
      bool const whole = std::cmp_equal(pending->s11.size(), pending->window.points);
      if(whole || std::chrono::steady_clock::now() - shown >= partial_interval) {
        shown = std::chrono::steady_clock::now();
        if(!pending->s11.empty()) {
          sink.frame(make_frame(*pending, whole));
        }
      }
      if(whole) {
        pending.reset();
      }
    }
  }

  [[nodiscard]] Frame make_frame(Sweep const &sweep, bool whole) const {
    auto const count = static_cast<std::size_t>(sweep.window.points);
    RFBENCH_ASSERT(sweep.s11.size() == sweep.s21.size() && sweep.s11.size() <= count);
    Frame frame;
    frame.stream = "s_parameters";
    frame.settings_sequence = sweep.settings_sequence;
    frame.time_start = sweep.begun;
    frame.time = std::chrono::system_clock::now();
    frame.x = Axis{.points = Grid{.start = sweep.window.start_hz,
                                  .stop = std::visit([&](auto const &dialect) { return dialect.last_frequency(sweep.window); }, instrument),
                                  .count = static_cast<std::uint32_t>(sweep.window.points)},
                   .unit = "Hz"};
    for(auto &[id, value] : snapshot()) { // a change of a setting ends the sweep, so these are the sweep's
      if(shapes_data(id)) {
        frame.provenance.emplace_back(id, std::move(value));
      }
    }
    frame.uncalibrated = !corrected();
    frame.complete = whole;
    if(!whole) {
      frame.swept = static_cast<std::uint32_t>(sweep.s11.size());
    }
    for(auto const &[id, measured] : {std::pair{"s11", &sweep.s11}, std::pair{"s21", &sweep.s21}}) {
      auto data = *measured;
      data.resize(count, {std::numeric_limits<float>::quiet_NaN(), 0});
      frame.channels.push_back(Channel{.id = id, .unit = "", .data = std::move(data)});
    }
    return frame;
  }

  Dialects instrument;
  Identity identity;
  std::string product;
  Window window;
  bool continuous = true;
  bool armed = false;
  std::uint64_t settings_sequence = 1;
  std::optional<Sweep> pending;
  std::chrono::steady_clock::time_point left; // when acquire last returned
};

} // namespace

Result<std::unique_ptr<Device>> open_nanovna(std::unique_ptr<transport::Stream> stream, NanoVnaOptions const &options, Host &host,
                                             Progress &progress) {
  if(host.log_level() == Level::trace) { // outside a recording, which holds the bytes of the device alone
    stream = transport::traced(std::move(stream), [&host](std::string text) { host.log(Level::trace, std::move(text)); });
  }
  auto device = std::make_unique<NanoVna>(std::move(stream), options);
  if(auto const opened = device->open(host, progress); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  return device;
}

} // namespace rfbench::plugins::nanovna
