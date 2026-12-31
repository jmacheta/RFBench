#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"
#include "rfbench/conformance/session.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/test_support/latency.hpp"

namespace rfbench::conformance {

namespace {

using device::Access;
using device::Outcome;
using device::Parameter;
using device::Schema;
using device::Type;
using device::Value;
using device::Values;

bool inside_limits(Parameter const &parameter, double value) {
  if(!parameter.ranges.empty()) {
    bool const in_range = std::ranges::any_of(parameter.ranges, [&](device::Range const &range) {
      return (value >= range.min || close_enough(value, range.min)) && (value <= range.max || close_enough(value, range.max));
    });
    if(!in_range) {
      return false;
    }
  }
  if(!parameter.allowed.empty()) {
    return std::ranges::any_of(parameter.allowed, [&](double allowed) { return close_enough(value, allowed); });
  }
  return true;
}

/** What the log gained in a call. */
std::vector<std::string> grown(std::vector<std::string> const &before, std::vector<std::string> const &after) {
  if(after.size() <= before.size()) {
    return {};
  }
  return {after.begin() + static_cast<std::ptrdiff_t>(before.size()), after.end()};
}

void expect_allowed(Fixture const &fixture, std::vector<std::string> const &commands, char const *what) {
  for(auto const &command : commands) {
    EXPECT_TRUE(std::ranges::contains(fixture.read_only, command)) << what << " sent " << command << ", which is not read-only";
  }
}

// A device keeps a smallest span, so a window edge may stop a little short of the end of its range.
bool within_window_slack(Parameter const &parameter, double read_back, double limit) {
  constexpr double slack = 1e-5; // of the range
  return device::is_window_id(parameter.id) &&
         std::ranges::any_of(parameter.ranges, [&](auto const &range) { return std::abs(read_back - limit) <= slack * (range.max - range.min); });
}

/** It must be coerced to the nearest limit, or rejected with only allowed commands sent. */
void check_out_of_range(Session &session, Parameter const &parameter, Value const &value) {
  Fixture const &fixture = session.fixture();
  auto const before = session.sent();
  auto report = session.write({{parameter.id, value}});
  if(!report.has_value()) {
    ADD_FAILURE() << parameter.id << ": the out-of-range write failed: " << report.error().message;
    return;
  }
  if(report->results.size() != 1) {
    ADD_FAILURE() << parameter.id << ": the out-of-range write has " << report->results.size() << " results";
    return;
  }
  auto const &result = report->results.front();
  if(result.outcome == Outcome::coerced) {
    auto const requested = as_number(value);
    auto const limit = requested.has_value() ? nearest_limit(parameter, *requested) : std::nullopt;
    EXPECT_TRUE(limit.has_value()) << parameter.id << " is coerced, but it has no range or allowed values";
    auto const read_back = as_number(result.value);
    if(limit.has_value() && read_back.has_value()) {
      EXPECT_TRUE(close_enough(*read_back, *limit) || within_window_slack(parameter, *read_back, *limit))
          << parameter.id << " is coerced to " << *read_back << ", not to its nearest limit " << *limit;
    }
    return;
  }
  if(result.outcome != Outcome::rejected) {
    ADD_FAILURE() << parameter.id << ": an out-of-range value is applied, the device does not limit it";
    return;
  }
  if(session.has_log()) {
    expect_allowed(fixture, grown(before, session.sent()), parameter.id.c_str());
  }
}

/** The write must be rejected and send no command. */
void check_refused(Session &session, device::Id const &id, Value const &value) {
  auto const before = session.sent();
  auto report = session.write({{id, value}});
  if(!report.has_value()) {
    ADD_FAILURE() << id << ": a refused write returned an error instead of a rejected result: " << report.error().message;
    return;
  }
  EXPECT_EQ(report->results.size(), 1U) << id << ": a refused write has no single result";
  if(!report->results.empty()) {
    EXPECT_EQ(report->results.front().outcome, Outcome::rejected) << id << " is not rejected";
  }
  if(session.has_log()) {
    EXPECT_EQ(session.sent(), before) << id << " sent a command for a refused write";
  }
}

} // namespace

void check_value(Parameter const &parameter, Value const &value) {
  bool type_ok = false;
  switch(parameter.type) {
  case Type::boolean:
    type_ok = std::holds_alternative<bool>(value);
    break;
  case Type::integer:
    type_ok = std::holds_alternative<std::int64_t>(value);
    break;
  case Type::real:
    type_ok = std::holds_alternative<double>(value);
    break;
  case Type::text:
  case Type::choice:
    type_ok = std::holds_alternative<std::string>(value);
    break;
  case Type::real_array:
    type_ok = std::holds_alternative<std::vector<double>>(value);
    break;
  case Type::integer_array:
    type_ok = std::holds_alternative<std::vector<std::int64_t>>(value);
    break;
  case Type::bytes:
    type_ok = std::holds_alternative<device::Bytes>(value);
    break;
  case Type::table:
    type_ok = std::holds_alternative<device::Table>(value);
    break;
  }
  if(std::holds_alternative<std::monostate>(value)) {
    return; // the device reports none
  }
  EXPECT_TRUE(type_ok) << parameter.id << " does not hold a value of its type";
  if(!type_ok) {
    return;
  }
  if(parameter.type == Type::choice) {
    auto const &choice = std::get<std::string>(value);
    bool const known = std::ranges::any_of(parameter.choices, [&](device::Choice const &option) { return option.id == choice; });
    EXPECT_TRUE(known) << parameter.id << " reads the choice " << choice << ", which it does not have";
    return;
  }
  if(auto const number = as_number(value); number.has_value() && (parameter.type == Type::real || parameter.type == Type::integer)) {
    EXPECT_TRUE(inside_limits(parameter, *number)) << parameter.id << " reads " << *number << ", outside its range or allowed values";
  }
}

void check_outcome(Value const &asked, device::WriteResult const &result, Values const &changed) {
  if(std::holds_alternative<std::monostate>(result.value)) {
    return; // a write-only value
  }
  if(result.outcome == Outcome::applied) {
    EXPECT_TRUE(device::took(asked, result.value) || value_equal(asked, result.value)) // the second near zero
        << result.id << " is applied, but holds another value than asked";
    return;
  }
  bool const moved_window = device::is_window_id(result.id) && std::ranges::any_of(changed, [&](auto const &entry) {
                              return entry.first != result.id && device::is_window_id(entry.first);
                            });
  if(result.outcome == Outcome::coerced && !moved_window) {
    // exact: a device's coercion can be finer than took()'s tolerance
    EXPECT_FALSE(device::same_value(asked, result.value)) << result.id << " is coerced, but holds what was asked";
  }
}

bool value_equal(Value const &left, Value const &right) {
  auto const left_number = as_number(left);
  auto const right_number = as_number(right);
  if(left_number.has_value() && right_number.has_value()) {
    return close_enough(*left_number, *right_number);
  }
  if(left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &held) -> bool {
        using T = std::remove_cvref_t<decltype(held)>;
        if constexpr(std::is_same_v<T, std::vector<double>>) {
          auto const &other = std::get<T>(right);
          return held.size() == other.size() && std::ranges::equal(held, other, [&](double lhs, double rhs) { return close_enough(lhs, rhs); });
        } else {
          return device::same_value(left, right);
        }
      },
      left);
}

std::optional<double> nearest_limit(Parameter const &parameter, double value) {
  std::optional<double> best;
  auto consider = [&](double limit) {
    if(!best.has_value() || std::abs(limit - value) < std::abs(*best - value)) {
      best = limit;
    }
  };
  for(auto const &range : parameter.ranges) {
    consider(range.min);
    consider(range.max);
  }
  for(double const allowed : parameter.allowed) {
    consider(allowed);
  }
  return best;
}

void check_open_close(Fixture const &fixture) {
  if(!fixture.sent) {
    ADD_FAILURE() << "the fixture has no call log; a device without one opts out of this check";
    return;
  }
  {
    Session session{fixture, Check::open_close};
    if(!session.opened()) {
      return;
    }
    session.close();
  }
  expect_allowed(fixture, fixture.sent(), "open or close");
}

void check_read(Fixture const &fixture) {
  Session session{fixture, Check::read};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  auto all = session.read({});
  if(!all.has_value()) {
    ADD_FAILURE() << "read of every value failed: " << all.error().message;
    return;
  }
  std::optional<device::Id> first_readable;
  for(auto const &parameter : schema.parameters) {
    if(parameter.access == Access::write) {
      continue;
    }
    if(!first_readable.has_value()) {
      first_readable = parameter.id;
    }
    Value const *value = device::find_value(*all, parameter.id);
    if(value == nullptr) {
      ADD_FAILURE() << parameter.id << " is readable, but read of every value returns no entry for it";
      continue;
    }
    check_value(parameter, *value);
  }
  if(!first_readable.has_value()) {
    return;
  }
  auto one = session.read({*first_readable});
  if(!one.has_value()) {
    ADD_FAILURE() << "read of " << *first_readable << " failed: " << one.error().message;
    return;
  }
  EXPECT_EQ(one->size(), 1U) << "read of one id returns " << one->size() << " entries";
  if(one->size() == 1) {
    EXPECT_EQ(one->front().first, *first_readable) << "read of one id returns " << one->front().first;
  }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one block per write rule of the device model, sharing one session
void check_write(Fixture const &fixture) {
  Session session{fixture, Check::write};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  for(auto const &safe : fixture.safe_writes) {
    SCOPED_TRACE(safe.doc); // the fixture's reason, shown with a failure
    Parameter const *const parameter = device::find_parameter(schema.parameters, safe.id);
    if(parameter == nullptr) {
      ADD_FAILURE() << "the safe write names " << safe.id << ", which the schema does not have";
      continue;
    }
    auto before_value = session.read({safe.id});
    if(!before_value.has_value() || before_value->empty()) {
      ADD_FAILURE() << "read of " << safe.id << " before its write failed";
      continue;
    }
    Value const *held = device::find_value(*before_value, safe.id);
    if(held != nullptr && value_equal(*held, safe.value)) {
      ADD_FAILURE() << safe.id << ": the safe value is the one the device holds, so the write changes nothing";
      continue;
    }
    std::uint64_t const sequence_before = session.latest_sequence;
    auto report = session.write({{safe.id, safe.value}});
    if(!report.has_value()) {
      ADD_FAILURE() << safe.id << ": the write failed: " << report.error().message;
      continue;
    }
    if(report->results.size() != 1 || report->results.front().id != safe.id) {
      ADD_FAILURE() << safe.id << ": the write does not answer with one result for it";
      continue;
    }
    auto const &result = report->results.front();
    EXPECT_NE(result.outcome, Outcome::rejected) << safe.id << " is rejected: " << result.message;
    check_outcome(safe.value, result, report->changed);
    Value const *const changed = device::find_value(report->changed, safe.id);
    if(changed == nullptr) {
      ADD_FAILURE() << safe.id << " is not in changed";
    } else {
      EXPECT_TRUE(value_equal(*changed, result.value)) << safe.id << ": changed differs from the read-back";
    }
    bool shapes_changed = false;
    for(auto const &entry : report->changed) {
      Parameter const *const owner = device::find_parameter(schema.parameters, entry.first);
      shapes_changed = shapes_changed || (owner != nullptr && owner->shapes_data);
    }
    if(shapes_changed) {
      EXPECT_GT(report->settings_sequence, sequence_before) << safe.id << " changed a shapes_data value, the settings sequence did not rise";
    } else {
      EXPECT_EQ(report->settings_sequence, sequence_before) << safe.id << " changed no shapes_data value, the settings sequence moved";
    }
    if(auto const &out_of_range = safe.out_of_range; out_of_range.has_value()) {
      check_out_of_range(session, *parameter, out_of_range.value());
    }
    if(parameter->type == Type::choice) {
      check_refused(session, safe.id, Value{std::string{"no_such_option"}});
    }
  }
  check_refused(session, "no.such.parameter", Value{true});
}

void check_errors(Fixture const &fixture) {
  Session session{fixture, Check::errors};
  if(!session.opened()) {
    return;
  }
  session.schema();
  [[maybe_unused]] auto const all = session.read({});
  [[maybe_unused]] auto const written = session.write({{"no.such.parameter", Value{true}}});
  auto unknown = session.run("no.such.action", {});
  EXPECT_FALSE(unknown.has_value()) << "an unknown action runs";
}

void check_module_abi(Fixture const &fixture) {
  auto module = device::PluginLibrary::load(fixture.module);
  if(!module.has_value()) {
    ADD_FAILURE() << "the module does not load: " << module.error().message;
    return;
  }
  EXPECT_EQ(std::string{(*module)->driver().name()}, fixture.name) << "the driver names itself differently";
  device::DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() - std::chrono::seconds{1};
  auto const started = std::chrono::steady_clock::now();
  try {
    (void)(*module)->driver().discover(context);
  } catch(std::exception const &error) {
    ADD_FAILURE() << "discover threw: " << error.what();
  } catch(...) {
    ADD_FAILURE() << "discover threw an exception that is not a std::exception";
  }
  auto const elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_LE(elapsed, test_support::latency(std::chrono::milliseconds{100}))
      << "discover with a passed deadline took " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms";
}

} // namespace rfbench::conformance
