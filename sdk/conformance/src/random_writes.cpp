#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"
#include "rfbench/conformance/session.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::conformance {

namespace {

using device::Access;
using device::Outcome;
using device::Parameter;
using device::Schema;
using device::Type;
using device::Value;
using device::Values;

constexpr std::uint64_t default_writes = 150;
constexpr std::chrono::seconds default_time{5}; // over a relay a write takes a fifth of a second
constexpr std::uint64_t writes_per_acquire = 10;
constexpr std::chrono::milliseconds frame_wait{300}; // a setting may make the sweep long, and then there is no frame

std::uint64_t setting(char const *name, std::uint64_t otherwise) {
  char const *const text = std::getenv(name); // NOLINT(concurrency-mt-unsafe): nothing writes the environment
  return text == nullptr ? otherwise : std::stoull(text);
}

class Random {
public:
  explicit Random(std::uint64_t seed) : engine(seed) {}

  std::size_t below(std::size_t bound) {
    RFBENCH_ASSERT(bound > 0);
    return static_cast<std::size_t>(engine() % bound);
  }
  template <class T> T const &pick(std::vector<T> const &from) {
    RFBENCH_ASSERT(!from.empty());
    return from[below(from.size())];
  }

  // Inside the limits, on one, or anywhere.
  double number(Parameter const &parameter) {
    static std::array const anywhere{0.0, -1.0, 1.0, 0.5, 1e18, -1e18, 1e-12, 123456789.0};
    std::size_t const kind = below(4);
    if(kind == 0 || (parameter.ranges.empty() && parameter.allowed.empty())) {
      return anywhere.at(below(anywhere.size()));
    }
    if(!parameter.allowed.empty()) {
      return pick(parameter.allowed);
    }
    auto const &range = pick(parameter.ranges);
    if(kind == 1) {
      return below(2) == 0 ? range.min : range.max;
    }
    constexpr std::size_t steps = 1000;
    return range.min + ((range.max - range.min) * static_cast<double>(below(steps + 1)) / static_cast<double>(steps));
  }

  Value value(Parameter const &parameter) {
    switch(parameter.type) {
    case Type::boolean:
      return below(2) == 0;
    case Type::integer:
      return static_cast<std::int64_t>(number(parameter));
    case Type::real:
      return number(parameter);
    case Type::choice:
      return parameter.choices.empty() || below(8) == 0 ? std::string{"no_such_option"} : pick(parameter.choices).id;
    case Type::text:
      return std::string(below(4), 'x');
    case Type::real_array:
      return std::vector<double>(below(4), number(parameter));
    case Type::integer_array:
      return std::vector<std::int64_t>(below(4), static_cast<std::int64_t>(number(parameter)));
    case Type::bytes:
      return device::Bytes{};
    case Type::table:
      return device::Table{};
    }
    return {};
  }

private:
  std::mt19937_64 engine;
};

/** What the device said it holds, against what it reads. */
class Held {
public:
  explicit Held(Session &session) : session(session) { schema = session.schema(); }

  bool start() {
    auto all = session.read({});
    if(!all.has_value()) {
      ADD_FAILURE() << "read of every value failed: " << all.error().message;
      return false;
    }
    take(*all);
    return true;
  }

  void write(Values const &changes) {
    std::uint64_t const before = session.latest_sequence;
    auto const read_only = read_only_of(changes); // by the schema the write was made against
    auto report = session.write(changes);
    if(!report.has_value()) {
      ADD_FAILURE() << "the write failed: " << report.error().message;
      return;
    }
    EXPECT_TRUE(std::ranges::equal(report->results, changes, {}, &device::WriteResult::id, &Values::value_type::first))
        << "the write has not one result per change";
    check_refusals(*report, read_only);
    if(report->schema_changed) {
      schema = session.schema();
    } else {
      EXPECT_TRUE(session.schema() == schema) << "the schema changed, the report does not say so";
    }
    EXPECT_GE(report->settings_sequence, before) << "the settings sequence went back";
    if(shapes_changed(report->changed)) {
      EXPECT_GT(report->settings_sequence, before) << "a shapes_data value changed, the settings sequence did not rise";
    }
    if(report->schema_changed) { // the runner reads everything again
      held.clear();
      start();
    }
    take(report->changed);
    if(changes.size() == 1 && report->results.size() == 1 && report->results.front().outcome != Outcome::rejected) {
      take({{changes.front().first, report->results.front().value}});
    }
    compare();
    check_results(changes, *report);
  }

  void acquire() {
    auto const result = session.acquire(frame_wait, device::StopReason::idle);
    EXPECT_TRUE(result.has_value() || result.error().code == device::Code::cancelled) << "acquire failed: " << result.error().message;
    for(auto const &[values, sequence] : session.probe.changes) {
      take(values);
    }
    if(session.probe.schema_changes == 0) {
      EXPECT_TRUE(session.schema() == schema) << "the schema changed in acquire without schema_changed";
    }
    schema = session.schema();
    for(auto const &frame : session.probe.frames) {
      check_frame_layout(frame, schema, session.latest_sequence);
    }
  }

  Schema schema;

private:
  [[nodiscard]] std::vector<device::Id> read_only_of(Values const &changes) const {
    std::vector<device::Id> found;
    for(auto const &entry : changes) {
      auto const *const parameter = device::find_parameter(schema.parameters, entry.first);
      if(parameter != nullptr && parameter->access == Access::read) {
        found.push_back(entry.first);
      }
    }
    return found;
  }

  static void check_refusals(device::WriteReport const &report, std::vector<device::Id> const &read_only) {
    for(std::size_t index = 0; index < report.results.size(); ++index) {
      auto const &result = report.results[index];
      // an earlier entry that changed the schema may have made it writable
      bool const made_writable = report.schema_changed && index > 0;
      if(std::ranges::contains(read_only, result.id) && !made_writable) {
        EXPECT_EQ(result.outcome, Outcome::rejected) << result.id << " is read-only, and its write is not rejected";
      }
    }
  }

  [[nodiscard]] bool shapes_changed(Values const &changed) const {
    return std::ranges::any_of(changed, [&](auto const &entry) {
      auto const *const parameter = device::find_parameter(schema.parameters, entry.first);
      auto const known = held.find(entry.first);
      return parameter != nullptr && parameter->shapes_data && (known == held.end() || !value_equal(known->second, entry.second));
    });
  }

  void check_results(Values const &changes, device::WriteReport const &report) const {
    for(std::size_t index = 0; index < report.results.size() && index < changes.size(); ++index) {
      check_outcome(changes[index].second, report.results[index], report.changed);
    }
    for(auto const &result : report.results) { // as the device holds it after the whole write
      if(auto const now = held.find(result.id); result.outcome != Outcome::rejected && now != held.end()) {
        EXPECT_TRUE(value_equal(now->second, result.value)) << result.id << ": the result is not what the device holds after the write";
      }
    }
  }

  void take(Values const &values) {
    for(auto const &[id, value] : values) {
      held.insert_or_assign(id, value);
    }
  }

  void compare() {
    auto const all = session.read({});
    if(!all.has_value()) {
      ADD_FAILURE() << "read of every value failed: " << all.error().message;
      return;
    }
    for(auto const &parameter : schema.parameters) {
      if(parameter.access == Access::write) {
        continue;
      }
      Value const *const value = device::find_value(*all, parameter.id);
      if(value == nullptr) {
        ADD_FAILURE() << parameter.id << " is readable, but read of every value returns no entry for it";
        continue;
      }
      if(parameter.tag != "spectrum.start" && parameter.tag != "spectrum.stop") { // center and span may put an edge outside its range
        check_value(parameter, *value);
      }
      auto const known = held.find(parameter.id);
      if(parameter.access == Access::read_write) {
        if(known == held.end() || !value_equal(known->second, *value)) {
          ADD_FAILURE() << parameter.id << " reads " << device::to_json(*value).dump() << ", the last report said "
                        << (known == held.end() ? "nothing" : device::to_json(known->second).dump());
        }
      }
    }
    take(*all);
  }

  Session &session; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): both outlive the check
  std::map<device::Id, Value> held;
};

} // namespace

void check_random_writes(Fixture const &fixture) {
  Session session{fixture, Check::random_writes};
  if(!session.opened()) {
    return;
  }
  std::uint64_t const seed = setting("RFBENCH_RANDOM_SEED", 1);
  Random random{seed};
  Held held{session};
  if(!held.start()) {
    return;
  }
  std::uint64_t const writes = setting("RFBENCH_RANDOM_WRITES", 0);
  auto const end = std::chrono::steady_clock::now() + default_time;
  for(std::uint64_t count = 1; writes > 0 ? count <= writes : count <= default_writes && std::chrono::steady_clock::now() < end; ++count) {
    Values changes;
    for(std::size_t left = 1 + random.below(3); left > 0 && !held.schema.parameters.empty(); --left) {
      auto const &parameter = random.pick(held.schema.parameters);
      if(device::find_value(changes, parameter.id) == nullptr) { // a write names an id once
        changes.emplace_back(parameter.id, random.value(parameter));
      }
    }
    SCOPED_TRACE("seed " + std::to_string(seed) + ", write " + std::to_string(count) + ": " + device::to_json(changes).dump());
    held.write(changes);
    if(count % writes_per_acquire == 0) {
      held.acquire();
    }
    if(::testing::Test::HasFailure()) {
      return; // what follows a broken report says nothing
    }
  }
}

} // namespace rfbench::conformance
