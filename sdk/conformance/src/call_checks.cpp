// Checks 2, 3, 4, 7 and 8: what open and close send, what read returns, what write answers, that no call throws, and
// whether the module loads. These are the calls a check makes without streaming.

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
#include "rfbench/device/plugin.hpp"

namespace rfbench::conformance {

namespace {

using device::Access;
using device::Outcome;
using device::Parameter;
using device::Schema;
using device::Type;
using device::Value;
using device::Values;

/**
 * The entry of an id in a list of values.
 *
 * @param values the values read
 * @param id the id to find
 *
 * @return the value of the entry, or nullptr when the list has no entry for the id
 */
Value const *find_value(Values const &values, device::Id const &id) {
  auto const entry = std::ranges::find(values, id, &std::pair<device::Id, Value>::first);
  return entry == values.end() ? nullptr : &entry->second;
}

/**
 * Whether a number lies in one of the parameter's ranges and, when it has allowed values, is one of them.
 *
 * @param parameter the parameter with its ranges and allowed values
 * @param value the number read
 * @param tolerance the tolerance of the fixture
 *
 * @return true when the number is inside the limits
 */
bool inside_limits(Parameter const &parameter, double value, Tolerance const &tolerance) {
  if (!parameter.ranges.empty()) {
    bool const in_range = std::ranges::any_of(parameter.ranges, [&](device::Range const &range) {
      return (value >= range.min || close_enough(value, range.min, tolerance)) &&
             (value <= range.max || close_enough(value, range.max, tolerance));
    });
    if (!in_range) {
      return false;
    }
  }
  if (!parameter.allowed.empty()) {
    return std::ranges::any_of(parameter.allowed, [&](double allowed) { return close_enough(value, allowed, tolerance); });
  }
  return true;
}

/**
 * Checks a value read for a parameter against the parameter's type, choices and limits; the failures go to gtest.
 *
 * @param parameter the parameter the value belongs to
 * @param value the value read
 * @param tolerance the tolerance of the fixture
 */
void check_value(Parameter const &parameter, Value const &value, Tolerance const &tolerance) {
  bool type_ok = false;
  switch (parameter.type) {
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
  if (std::holds_alternative<std::monostate>(value)) {
    return; // no value: the device reports none now (device model §2)
  }
  EXPECT_TRUE(type_ok) << parameter.id << " does not hold a value of its type";
  if (!type_ok) {
    return;
  }
  if (parameter.type == Type::choice) {
    auto const &choice = std::get<std::string>(value);
    bool const known = std::ranges::any_of(parameter.choices, [&](device::Choice const &option) { return option.id == choice; });
    EXPECT_TRUE(known) << parameter.id << " reads the choice " << choice << ", which it does not have";
    return;
  }
  if (auto const number = as_number(value); number.has_value() && (parameter.type == Type::real || parameter.type == Type::integer)) {
    EXPECT_TRUE(inside_limits(parameter, *number, tolerance)) << parameter.id << " reads " << *number << ", outside its range or allowed values";
  }
}

/**
 * The commands a call sent: the entries of the log past the first before.size() entries.
 *
 * @param before the log before the call
 * @param after the log after the call
 *
 * @return the commands the call added, empty when the log did not grow
 */
std::vector<std::string> grown(std::vector<std::string> const &before, std::vector<std::string> const &after) {
  if (after.size() <= before.size()) {
    return {};
  }
  return {after.begin() + static_cast<std::ptrdiff_t>(before.size()), after.end()};
}

/**
 * Expects every command of a call to be a read-only command of the fixture or the cited one.
 *
 * @param fixture the offline device with its read-only commands
 * @param commands the commands the call sent
 * @param cited the command the fixture cites for the rejected write, empty when none
 * @param what the name of the write, for the failure message
 */
void expect_allowed(Fixture const &fixture, std::vector<std::string> const &commands, std::string const &cited, char const *what) {
  for (auto const &command : commands) {
    bool const read_only = std::ranges::any_of(fixture.read_only, [&](ReadOnlyCommand const &entry) { return entry.command == command; });
    EXPECT_TRUE(read_only || command == cited) << what << " sent " << command << ", which is not read-only";
  }
}

/**
 * Writes an out-of-range value: it must be coerced to the nearest limit, or rejected with only allowed commands sent.
 *
 * @param session the session of check 4
 * @param fixture the offline device
 * @param parameter the parameter written
 * @param value the out-of-range value
 */
void check_out_of_range(Session &session, Fixture const &fixture, Parameter const &parameter, Value const &value) {
  auto const before = session.sent();
  auto report = session.write({{parameter.id, value}});
  if (!report.has_value()) {
    ADD_FAILURE() << parameter.id << ": the out-of-range write failed: " << report.error().message;
    return;
  }
  if (report->results.size() != 1) {
    ADD_FAILURE() << parameter.id << ": the out-of-range write has " << report->results.size() << " results";
    return;
  }
  auto const &result = report->results.front();
  if (result.outcome == Outcome::coerced) {
    auto const requested = as_number(value);
    auto const limit = requested.has_value() ? nearest_limit(parameter, *requested) : std::nullopt;
    EXPECT_TRUE(limit.has_value()) << parameter.id << " is coerced, but it has no range or allowed values";
    auto const read_back = as_number(result.value);
    if (limit.has_value() && read_back.has_value()) {
      EXPECT_TRUE(close_enough(*read_back, *limit, session.fixture().tolerance))
          << parameter.id << " is coerced to " << *read_back << ", not to its nearest limit " << *limit;
    }
    return;
  }
  if (result.outcome != Outcome::rejected) {
    ADD_FAILURE() << parameter.id << ": an out-of-range value is applied, the device does not limit it";
    return;
  }
  if (!session.has_log()) {
    return;
  }
  std::string cited;
  for (auto const &entry : fixture.rejected_after_send) {
    if (entry.id == parameter.id) {
      cited = entry.command;
    }
  }
  expect_allowed(fixture, grown(before, session.sent()), cited, parameter.id.c_str());
}

/**
 * Writes a value the device must refuse: the write is rejected and sends no command.
 *
 * @param session the session of check 4
 * @param id the id written
 * @param value the value written
 */
void check_refused(Session &session, device::Id const &id, Value const &value) {
  auto const before = session.sent();
  auto report = session.write({{id, value}});
  if (!report.has_value()) {
    ADD_FAILURE() << id << ": a refused write returned an error instead of a rejected result: " << report.error().message;
    return;
  }
  EXPECT_EQ(report->results.size(), 1U) << id << ": a refused write has no single result";
  if (!report->results.empty()) {
    EXPECT_EQ(report->results.front().outcome, Outcome::rejected) << id << " is not rejected";
  }
  if (session.has_log()) {
    EXPECT_EQ(session.sent(), before) << id << " sent a command for a refused write";
  }
}

} // namespace

bool value_equal(Value const &left, Value const &right, Tolerance const &tolerance) {
  auto const left_number = as_number(left);
  auto const right_number = as_number(right);
  if (left_number.has_value() && right_number.has_value()) {
    return close_enough(*left_number, *right_number, tolerance);
  }
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &held) -> bool {
        using T = std::remove_cvref_t<decltype(held)>;
        auto const &other = std::get<T>(right);
        if constexpr (std::is_same_v<T, std::vector<double>>) {
          return held.size() == other.size() &&
                 std::ranges::equal(held, other, [&](double lhs, double rhs) { return close_enough(lhs, rhs, tolerance); });
        } else if constexpr (std::is_same_v<T, device::Table>) {
          return held.columns == other.columns && held.rows == other.rows;
        } else {
          return held == other;
        }
      },
      left);
}

std::optional<double> nearest_limit(Parameter const &parameter, double value) {
  std::optional<double> best;
  auto consider = [&](double limit) {
    if (!best.has_value() || std::abs(limit - value) < std::abs(*best - value)) {
      best = limit;
    }
  };
  for (auto const &range : parameter.ranges) {
    consider(range.min);
    consider(range.max);
  }
  for (double const allowed : parameter.allowed) {
    consider(allowed);
  }
  return best;
}

void check_open_close(Fixture const &fixture) {
  if (!fixture.sent) {
    ADD_FAILURE() << "the fixture has no call log; a device without one opts out of this check";
    return;
  }
  {
    Session session{fixture, Check::open_close};
    if (!session.opened()) {
      return;
    }
    session.close();
  }
  for (auto const &command : fixture.sent()) {
    bool const read_only = std::ranges::any_of(fixture.read_only, [&](ReadOnlyCommand const &entry) { return entry.command == command; });
    EXPECT_TRUE(read_only) << "open or close sent " << command << ", which changes the device";
  }
}

void check_read(Fixture const &fixture) {
  Session session{fixture, Check::read};
  if (!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  auto all = session.read({});
  if (!all.has_value()) {
    ADD_FAILURE() << "read of every value failed: " << all.error().message;
    return;
  }
  std::optional<device::Id> first_readable;
  for (auto const &parameter : schema.parameters) {
    if (parameter.access == Access::write) {
      continue;
    }
    if (!first_readable.has_value()) {
      first_readable = parameter.id;
    }
    Value const *value = find_value(*all, parameter.id);
    if (value == nullptr) {
      ADD_FAILURE() << parameter.id << " is readable, but read of every value returns no entry for it";
      continue;
    }
    check_value(parameter, *value, fixture.tolerance);
  }
  if (!first_readable.has_value()) {
    return;
  }
  auto one = session.read({*first_readable});
  if (!one.has_value()) {
    ADD_FAILURE() << "read of " << *first_readable << " failed: " << one.error().message;
    return;
  }
  EXPECT_EQ(one->size(), 1U) << "read of one id returns " << one->size() << " entries";
  if (one->size() == 1) {
    EXPECT_EQ(one->front().first, *first_readable) << "read of one id returns " << one->front().first;
  }
}

void check_write(Fixture const &fixture) { // NOLINT(readability-function-cognitive-complexity): one block per write rule of device model §4.2 and §6.1, sharing one session
  Session session{fixture, Check::write};
  if (!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  for (auto const &safe : fixture.safe_writes) {
    auto const parameter = std::ranges::find(schema.parameters, safe.id, &Parameter::id);
    if (parameter == schema.parameters.end()) {
      ADD_FAILURE() << "the safe write names " << safe.id << ", which the schema does not have";
      continue;
    }
    auto before_value = session.read({safe.id});
    if (!before_value.has_value() || before_value->empty()) {
      ADD_FAILURE() << "read of " << safe.id << " before its write failed";
      continue;
    }
    Value const *held = find_value(*before_value, safe.id);
    if (held != nullptr && value_equal(*held, safe.value, fixture.tolerance)) {
      ADD_FAILURE() << safe.id << ": the safe value is the one the device holds, so the write changes nothing";
      continue;
    }
    std::uint64_t const sequence_before = session.latest_sequence;
    auto report = session.write({{safe.id, safe.value}});
    if (!report.has_value()) {
      ADD_FAILURE() << safe.id << ": the write failed: " << report.error().message;
      continue;
    }
    if (report->results.size() != 1 || report->results.front().id != safe.id) {
      ADD_FAILURE() << safe.id << ": the write does not answer with one result for it";
      continue;
    }
    auto const &result = report->results.front();
    EXPECT_NE(result.outcome, Outcome::rejected) << safe.id << " is rejected: " << result.message;
    auto const changed = std::ranges::find(report->changed, safe.id, &std::pair<device::Id, Value>::first);
    if (changed == report->changed.end()) {
      ADD_FAILURE() << safe.id << " is not in changed";
    } else {
      EXPECT_TRUE(value_equal(changed->second, result.value, fixture.tolerance)) << safe.id << ": changed differs from the read-back";
    }
    bool shapes_changed = false;
    for (auto const &entry : report->changed) {
      auto const owner = std::ranges::find(schema.parameters, entry.first, &Parameter::id);
      shapes_changed = shapes_changed || (owner != schema.parameters.end() && owner->shapes_data);
    }
    if (shapes_changed) {
      EXPECT_GT(report->settings_sequence, sequence_before) << safe.id << " changed a shapes_data value, the settings sequence did not rise";
    } else {
      EXPECT_EQ(report->settings_sequence, sequence_before) << safe.id << " changed no shapes_data value, the settings sequence moved";
    }
    session.latest_sequence = report->settings_sequence;
    if (auto const &out_of_range = safe.out_of_range; out_of_range.has_value()) {
      check_out_of_range(session, fixture, *parameter, out_of_range.value());
    }
    if (parameter->type == Type::choice) {
      check_refused(session, safe.id, Value{std::string{"no_such_option"}});
    }
  }
  check_refused(session, "no.such.parameter", Value{true});
}

void check_errors(Fixture const &fixture) {
  Session session{fixture, Check::errors};
  if (!session.opened()) {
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
  if (!module.has_value()) {
    ADD_FAILURE() << "the module does not load: " << module.error().message;
    return;
  }
  EXPECT_EQ(std::string{(*module)->driver().name()}, fixture.name) << "the driver names itself differently";
  device::DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() - std::chrono::seconds{1};
  auto const started = std::chrono::steady_clock::now();
  try {
    (void)(*module)->driver().discover(context);
  } catch (std::exception const &error) {
    ADD_FAILURE() << "discover threw: " << error.what();
  } catch (...) {
    ADD_FAILURE() << "discover threw an exception that is not a std::exception";
  }
  auto const elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_LE(elapsed, std::chrono::milliseconds{100})
      << "discover with a passed deadline took " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms";
}

} // namespace rfbench::conformance
