#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"

namespace {

using namespace rfbench::device;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();

std::vector<Parameter> parameters() {
  Parameter choice = param("detector", "Detector", Type::choice, "", "spectrum.detector", true);
  choice.choices = {Choice{.id = "peak", .label = "Peak", .tag_value = "peak"}};
  return {param("rbw", "RBW", Type::real, "Hz"),
          param("sweep.points", "Points", Type::integer),
          param("continuous", "Continuous", Type::boolean),
          param("name", "Name", Type::text),
          choice,
          read_only(param("firmware", "Firmware", Type::text), "The firmware.")};
}

TEST(Helpers, AWrittenCenterNeverLeavesAnEmptyWindow) {
  // a written center, on a held window of this span
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the columns of the cases below
  auto const around = [](double center, double span, double low, double high) {
    std::array const entries{std::pair{Id{"sweep.center"}, center}};
    auto const plan = plan_window(entries, 0, span, WindowLimits{.low_hz = low, .high_hz = high});
    return std::pair{plan.start_hz, plan.stop_hz};
  };
  using Window = std::pair<double, double>;
  EXPECT_EQ(around(50, 20, 0, 100), Window(40, 60));
  EXPECT_EQ(around(10, 100, 0, 100), Window(0, 20)) << "a center inside the range is kept, the span narrows";
  EXPECT_EQ(around(95, 20, 0, 100), Window(90, 100));
  EXPECT_EQ(around(1000, 20, 0, 100), Window(80, 100)) << "a center outside keeps the span";
  EXPECT_EQ(around(100, 20, 0, 100), Window(80, 100)) << "nothing fits around the end itself";
  EXPECT_EQ(around(-5, 20, 0, 100), Window(0, 20));
  EXPECT_EQ(around(0, 500, 0, 100), Window(0, 100));
  EXPECT_EQ(around(99995, 955872.7500752482, 1e5, 6e9).first, 1e5) << "no rounding below the range";
  double const low = 298264.0873109584;
  double const high = 4215088655.394648;
  auto const rounded = around(0, high - low, low, high); // here low + half is above high - half
  EXPECT_GE(rounded.first, low);
  EXPECT_NEAR(rounded.first, low, 1e-6);
  EXPECT_EQ(rounded.second, high);
}

TEST(Helpers, LookupsFindByIdAndTagAndAnswerNullWhenAbsent) {
  auto const list = parameters();
  ASSERT_NE(find_parameter(list, "rbw"), nullptr);
  EXPECT_EQ(find_parameter(list, "rbw")->unit, "Hz");
  EXPECT_EQ(find_parameter(list, "rb"), nullptr);
  ASSERT_NE(find_tagged(list, "spectrum.detector"), nullptr);
  EXPECT_EQ(find_tagged(list, "spectrum.detector")->id, "detector");
  EXPECT_EQ(find_tagged(list, ""), nullptr) << "an untagged parameter is not found by the empty tag";
  Values const values{{"rbw", Value{1.0}}};
  ASSERT_NE(find_value(values, "rbw"), nullptr);
  EXPECT_EQ(find_value(values, "rbw"), &values.front().second);
  EXPECT_EQ(find_value(values, "vbw"), nullptr);
}

TEST(Helpers, AsNumberTakesBothNumberTypesAndNothingElse) {
  EXPECT_EQ(as_number(Value{std::int64_t{3}}), 3.0);
  EXPECT_EQ(as_number(Value{2.5}), 2.5);
  EXPECT_TRUE(as_number(Value{nan}).has_value());
  EXPECT_FALSE(as_number(Value{true}).has_value());
  EXPECT_FALSE(as_number(Value{std::string{"3"}}).has_value());
  EXPECT_FALSE(as_number(Value{}).has_value());
}

TEST(Helpers, SameValueComparesContentAndTakesNaNForUnchanged) {
  EXPECT_TRUE(same_value(Value{nan}, Value{nan}));
  EXPECT_TRUE(same_value(Value{std::vector<double>{1.0, nan}}, Value{std::vector<double>{1.0, nan}}));
  EXPECT_FALSE(same_value(Value{std::vector<double>{1.0}}, Value{std::vector<double>{2.0}}));
  EXPECT_FALSE(same_value(Value{std::int64_t{1}}, Value{1.0}));
  EXPECT_TRUE(same_value(Value{}, Value{}));
  Table const table{.columns = {"a"}, .rows = {{Scalar{nan}}}};
  Table other = table;
  EXPECT_TRUE(same_value(Value{table}, Value{other}));
  other.rows[0][0] = Scalar{1.0};
  EXPECT_FALSE(same_value(Value{table}, Value{other}));
  Table whole = table;
  whole.rows[0][0] = Scalar{std::int64_t{1}};
  EXPECT_TRUE(same_value(Value{whole}, Value{other}));
}

TEST(Helpers, TheWindowIsItsFourIds) {
  for(auto const *id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span"}) {
    EXPECT_TRUE(is_window_id(id)) << id;
  }
  EXPECT_FALSE(is_window_id("sweep.points"));
}

TEST(Helpers, TheBuildersSetAccessAndDescription) {
  Parameter const fixed = read_only(param("firmware", "Firmware", Type::text), "The firmware.");
  EXPECT_EQ(fixed.access, Access::read);
  EXPECT_EQ(fixed.description, "The firmware.");
  Parameter const open = described(param("rbw", "RBW", Type::real, "Hz", "spectrum.rbw", true), "The RBW.");
  EXPECT_EQ(open.access, Access::read_write);
  EXPECT_EQ(open.description, "The RBW.");
  EXPECT_TRUE(open.shapes_data);
  EXPECT_EQ(open.tag, "spectrum.rbw");
}

TEST(Helpers, CheckChangeRefusesWhatTheSchemaDoesNotTake) {
  auto const list = parameters();
  auto const why = [&list](char const *id, Value const &value) { return check_change(list, id, value).value_or(""); };
  EXPECT_EQ(why("no.such", Value{true}), "unknown parameter");
  EXPECT_EQ(why("firmware", Value{std::string{"x"}}), "read-only");
  EXPECT_EQ(why("rbw", Value{std::int64_t{5}}), "") << "an integer counts for a real";
  EXPECT_EQ(why("rbw", Value{1e30}), "") << "a range is coerced, not refused";
  EXPECT_EQ(why("rbw", Value{nan}), "a finite number is required");
  EXPECT_EQ(why("rbw", Value{std::numeric_limits<double>::infinity()}), "a finite number is required");
  EXPECT_EQ(why("sweep.points", Value{std::int64_t{5}}), "");
  EXPECT_EQ(why("sweep.points", Value{5.0}), "an integer is required");
  EXPECT_EQ(why("continuous", Value{std::int64_t{1}}), "a boolean is required");
  EXPECT_EQ(why("name", Value{std::string{"a"}}), "");
  EXPECT_EQ(why("name", Value{true}), "a text is required");
  EXPECT_EQ(why("detector", Value{std::string{"peak"}}), "");
  EXPECT_EQ(why("detector", Value{std::string{"rms"}}), "not one of the choices");
}

TEST(Helpers, DefaultsAreClampedAndUnknownOnesLeftOut) {
  auto list = parameters();
  list[0].ranges = {Range{.min = 10, .max = 100, .step = 0}, Range{.min = 1000, .max = 2000, .step = 0}};
  list[1].ranges = {Range{.min = 1, .max = 400, .step = 1}};
  set_defaults(list, {{"rbw", Value{900.0}},
                      {"sweep.points", Value{std::int64_t{1000}}},
                      {"detector", Value{std::string{"rms"}}},
                      {"firmware", Value{std::string{"x"}}},
                      {"no.such", Value{true}}});
  EXPECT_TRUE(same_value(list[0].default_value.value(), Value{1000.0}));
  EXPECT_TRUE(same_value(list[1].default_value.value(), Value{std::int64_t{400}}));
  EXPECT_FALSE(list[4].default_value.has_value()) << "not one of the choices";
  EXPECT_FALSE(list[5].default_value.has_value()) << "read-only";
}

TEST(Helpers, AnExpertMarkKeepsTheDefaultAlreadyGiven) {
  auto list = parameters();
  set_defaults(list, {{"rbw", Value{900.0}}});
  mark_advanced(list, std::to_array<std::string_view>({"rbw", "no.such"}));
  EXPECT_TRUE(list[0].advanced);
  EXPECT_TRUE(list[0].default_value.has_value());
}

TEST(Helpers, ChangedSinceKeepsWhatDiffersAndWhatIsNew) {
  Values const before{{"a", Value{1.0}}, {"b", Value{true}}};
  Values const now{{"a", Value{1.0}}, {"b", Value{false}}, {"c", Value{2.0}}};
  auto const changed = changed_since(before, now);
  ASSERT_EQ(changed.size(), 2U);
  EXPECT_EQ(changed[0].first, "b");
  EXPECT_EQ(changed[1].first, "c");
}

TEST(Helpers, PickAnswersTheAskedValuesAndRefusesAnUnknownId) {
  Values const all{{"a", Value{1.0}}, {"b", Value{true}}};
  EXPECT_EQ(pick(all, {})->size(), 2U);
  std::vector<Id> const some{"b"};
  EXPECT_EQ(pick(all, some)->front().first, "b");
  std::vector<Id> const unknown{"b", "z"};
  auto const refused = pick(all, unknown);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().id, "z");
}

TEST(Helpers, OnlyACloseEndsAnAcquireWithAnError) {
  EXPECT_TRUE(ended_by(StopReason::pause).has_value());
  EXPECT_TRUE(ended_by(StopReason::idle).has_value());
  EXPECT_EQ(ended_by(StopReason::close).error().code, Code::cancelled);
}

TEST(Helpers, ClampedMovesANumberIntoTheNearestRangeAndLeavesTheRest) {
  Parameter points = param("points", "Points", Type::integer);
  points.ranges = {Range{.min = 1, .max = 10, .step = 1}, Range{.min = 100, .max = 200, .step = 1}};
  EXPECT_TRUE(same_value(clamped(Value{std::int64_t{80}}, points), Value{std::int64_t{100}}));
  EXPECT_TRUE(same_value(clamped(Value{true}, points), Value{true}));
  EXPECT_TRUE(same_value(clamped(Value{5.0}, param("free", "Free", Type::real)), Value{5.0}));
}

TEST(Helpers, OnlyTheGroupsAParameterNamesAreAddedInTheGivenOrder) {
  Schema schema;
  schema.parameters = {param("a", "A", Type::real), param("b", "B", Type::real)};
  schema.parameters[0].group = "second";
  schema.parameters[1].group = "first";
  add_used_groups(schema, std::array{Group{.id = "first", .label = "1", .parent = ""}, Group{.id = "unused", .label = "-", .parent = ""},
                                     Group{.id = "second", .label = "2", .parent = ""}});
  ASSERT_EQ(schema.groups.size(), 2U);
  EXPECT_EQ(schema.groups[0].id, "first");
  EXPECT_EQ(schema.groups[1].id, "second");
  EXPECT_EQ(single_sweep_action("x").tag, "spectrum.single_sweep");
}

TEST(Helpers, APresetWritesOutputsFirstAndLeavesWhatAnAutoSwitchSets) {
  Schema schema;
  Parameter automatic = param("rbw.auto", "RBW auto", Type::boolean);
  automatic.auto_of = "rbw";
  Parameter manual = param("vbw.auto", "VBW auto", Type::boolean);
  manual.auto_of = "vbw";
  schema.parameters = {automatic,
                       manual,
                       param("rbw", "RBW", Type::real, "Hz"),
                       param("vbw", "VBW", Type::real, "Hz"),
                       param("span", "Span", Type::real, "Hz"),
                       param("output", "Output", Type::boolean, "", "generator.output")};
  set_defaults(schema.parameters,
               {{"rbw.auto", Value{true}}, {"vbw.auto", Value{false}}, {"rbw", Value{1.0}}, {"vbw", Value{2.0}}, {"output", Value{false}}});
  Values const wanted{{"output", Value{false}}, {"vbw", Value{2.0}}, {"rbw.auto", Value{true}}, {"vbw.auto", Value{false}}};
  EXPECT_TRUE(std::ranges::equal(preset_values(schema), wanted, [](auto const &one, auto const &other) {
    return one.first == other.first && same_value(one.second, other.second);
  }));
}

TEST(Helpers, CodeAndOutcomeNamesAreTheProtocolSpelling) {
  for(Code const code : {Code::invalid_argument, Code::unsupported, Code::busy, Code::timeout, Code::cancelled, Code::device_error,
                         Code::disconnected, Code::io_error}) {
    EXPECT_EQ(code_from_name(enum_name(code)), code);
  }
  EXPECT_FALSE(code_from_name("no_such_device").has_value());
  EXPECT_FALSE(code_from_name("").has_value());
  EXPECT_EQ(outcome_name(Outcome::applied), "applied");
  EXPECT_EQ(outcome_name(Outcome::coerced), "coerced");
  EXPECT_EQ(outcome_name(Outcome::rejected), "rejected");
  EXPECT_EQ(outcome_from_name("coerced"), Outcome::coerced);
  EXPECT_FALSE(outcome_from_name("lost").has_value());
}

std::pair<double, double> edges(WindowPlan const &plan) { return {plan.start_hz, plan.stop_hz}; }

WindowPlan planned(std::vector<std::pair<Id, double>> const &entries, WindowLimits limits = {.low_hz = 100, .high_hz = 1000, .step_hz = 1}) {
  return plan_window(entries, 200, 300, limits);
}

TEST(Helpers, AWrittenEdgePushesTheOtherAndALaterEdgeRestoresIt) {
  auto const pushed = planned({{"sweep.start", 400.4}});
  EXPECT_EQ(edges(pushed), std::pair(400.0, 400.0));
  EXPECT_TRUE(pushed.collapsed);
  auto const restored = planned({{"sweep.start", 400}, {"sweep.stop", 500}});
  EXPECT_EQ(edges(restored), std::pair(400.0, 500.0));
  EXPECT_FALSE(restored.collapsed);
  EXPECT_TRUE(planned({{"sweep.stop", 150}, {"sweep.start", 50}}).collapsed) << "a clamped edge does not restore";
}

TEST(Helpers, ACenterKeepsTheSpanAndASpanTheCenter) {
  EXPECT_EQ(edges(planned({{"sweep.center", 500}})), std::pair(450.0, 550.0));
  EXPECT_EQ(edges(planned({{"sweep.span", 20}})), std::pair(240.0, 260.0));
  auto const refused = planned({{"sweep.span", -1}});
  EXPECT_TRUE(refused.rejected);
  EXPECT_EQ(edges(refused), std::pair(200.0, 300.0));
  EXPECT_FALSE(planned({{"sweep.points", 5}}).written);
}

TEST(Helpers, ASpanBelowTheLeastIsWidenedAwayFromTheWrittenEdge) {
  WindowLimits const limits{.low_hz = 100, .high_hz = 1000, .least_span_hz = 10};
  auto const at_start = planned({{"sweep.start", 300}}, limits);
  EXPECT_EQ(edges(at_start), std::pair(300.0, 310.0));
  EXPECT_TRUE(at_start.collapsed);
  EXPECT_EQ(edges(planned({{"sweep.stop", 200}}, limits)), std::pair(190.0, 200.0));
  EXPECT_EQ(edges(planned({{"sweep.start", 1000}}, limits)), std::pair(990.0, 1000.0));
  EXPECT_EQ(edges(planned({{"sweep.stop", 100}}, limits)), std::pair(100.0, 110.0));
  EXPECT_EQ(edges(planned({{"sweep.span", 0}}, limits)), std::pair(250.0, 260.0));
}

// A device that never falls silent, or never answers.
class EndlessStream final : public rfbench::transport::Stream {
public:
  explicit EndlessStream(bool speaks) : speaking{speaks} {}
  rfbench::transport::Result<void> write(std::string_view /*data*/) override { return {}; }
  rfbench::transport::Result<std::string> read_until(std::string_view /*delimiter*/, std::chrono::milliseconds /*timeout*/) override {
    if(speaking) {
      return std::string{"on\n"};
    }
    return std::unexpected(rfbench::transport::Error{.status = rfbench::transport::Status::timeout, .message = "nothing"});
  }
  void discard_input() override {}

private:
  bool speaking;
};

class Stopping final : public Progress {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return stop; }
  StopReason stop = StopReason::none;
};

TEST(Helpers, DrainingAndWaitingForAReplyEnd) {
  using std::chrono::milliseconds;
  Stopping progress;
  EndlessStream chatty{true};
  drain(chatty, "\n", {.quiet = milliseconds(5), .longest = milliseconds(30)}, progress);
  EndlessStream deaf{false};
  EXPECT_EQ(read_reply(deaf, "\n", milliseconds(10), progress).error().code, Code::timeout);
  EXPECT_EQ(read_reply(chatty, "\n", milliseconds(10), progress).value_or(""), "on\n");
  progress.stop = StopReason::cancel;
  EXPECT_EQ(read_reply(deaf, "\n", milliseconds(10000), progress).error().code, Code::cancelled);
}

} // namespace
