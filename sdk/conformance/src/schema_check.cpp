#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/conformance/session.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::conformance {

namespace {

using device::Parameter;
using device::Schema;
using device::Type;

// The unit is "*" when it varies, "" when the id has none.
struct IdRow {
  std::string_view id;
  std::string_view unit;
};

// Indices are written [n], except the fixed trace[1]. shapes_data: 1 yes, 0 no, -1 set by the fixture.
struct TagRow {
  std::string_view tag;
  std::vector<IdRow> ids;
  int shapes;
};

std::vector<TagRow> const &tag_table() {
  static std::vector<TagRow> const table{
      {"iq.center", {{"iq.center", "Hz"}, {"rf.frequency", "Hz"}}, 1},
      {"iq.sample_rate", {{"iq.sample_rate", "Hz"}, {"rf.sample_rate", "Hz"}}, 1},
      {"iq.gain", {{"gain", "*"}, {"rx[n].gain", "*"}}, 1},
      {"iq.gain_element", {{"gain.*", "*"}, {"rx[n].gain.*", "*"}}, 1},
      {"iq.agc", {{"agc.mode", ""}, {"rx[n].agc.mode", ""}}, 1},
      {"iq.receiver", {{"receiver", ""}}, 1},
      {"iq.antenna", {{"antenna", ""}, {"rx[n].antenna", ""}}, 1},
      {"spectrum.start", {{"sweep.start", "Hz"}}, 1},
      {"spectrum.stop", {{"sweep.stop", "Hz"}}, 1},
      {"spectrum.center", {{"sweep.center", "Hz"}}, 1},
      {"spectrum.span", {{"sweep.span", "Hz"}}, 1},
      {"spectrum.points", {{"sweep.points", ""}}, 1},
      {"spectrum.rbw", {{"rbw", "Hz"}}, 1},
      {"spectrum.vbw", {{"vbw", "Hz"}}, 1},
      {"spectrum.window", {{"trace.window", ""}}, 1},
      {"spectrum.enbw_ratio", {{"enbw_ratio", ""}}, 1},
      {"spectrum.image_rejection", {{"signal_id", ""}}, 1},
      {"spectrum.detector", {{"detector", ""}, {"trace[n].detector", ""}}, 1},
      {"spectrum.trace_mode", {{"trace[1].mode", ""}, {"trace[n].mode", ""}}, 1},
      {"spectrum.average_count", {{"trace[1].average_count", ""}, {"trace[n].average_count", ""}}, 1},
      {"spectrum.trace_enabled", {{"trace[n].enabled", ""}}, 1},
      {"spectrum.sweep_time", {{"sweep_time", "s"}}, 1},
      {"spectrum.level_unit", {{"unit.power", ""}}, 1},
      {"spectrum.ref_level", {{"ref_level", "*"}}, -1},
      {"spectrum.display_range", {{"display.range", "dB"}}, 0},
      {"spectrum.attenuation", {{"attenuation", "dB"}}, 1},
      {"spectrum.preamp", {{"preamp", ""}}, 1},
      {"spectrum.continuous", {{"continuous", ""}}, 0},
      {"spectrum.single_sweep", {{"single_sweep", ""}}, 0},
      {"device.preset", {{"preset", ""}}, 0},
      {"spectrum.trigger",
       {{"trigger.mode", ""}, {"trigger.source", ""}, {"trigger.level", "*"}, {"trigger.slope", ""}, {"trigger.position", "%"}},
       1},
      {"correction.transducer",
       {{"correction.transducer[n].state", ""}, {"correction.transducer[n].select", ""}, {"correction.transducer[n].unit", ""}},
       1},
      {"device.position",
       {{"position.latitude", "°"}, {"position.longitude", "°"}, {"position.altitude", "m"}, {"position.fix", ""}, {"position.satellites", ""}},
       0},
      {"device.max_input_level", {{"max_input_level", "dBm"}}, 0},
      {"device.fault",
       {{"status.pll_unlocked", ""},
        {"status.level_error", ""},
        {"status.adc_overload", ""},
        {"status.receiver_fault", ""},
        {"status.over_temperature", ""},
        {"status.battery_over_temperature", ""},
        {"status.battery_error", ""},
        {"status.adc_overrange", ""},
        {"status.ref_osc_unlock", ""},
        {"status.low_supply", ""},
        {"status.data_lost", ""}},
       0},
      {"receiver.frequency", {{"receiver.frequency", "Hz"}}, 0},
      {"receiver.detector", {{"level[n].detector", ""}}, 0},
      {"receiver.scan", {{"scan.ranges", ""}}, 1},
      {"receiver.peaks", {{"scan.peaks", ""}, {"scan.final", ""}}, 0},
      {"device.mode", {{"mode", ""}}, 1},
      {"generator.frequency", {{"generator.frequency", "Hz"}}, 1},
      {"generator.level", {{"generator.level", "dBm"}}, 1},
      {"generator.output", {{"generator.output", ""}}, 1},
      {"generator.tracking", {{"generator.tracking", ""}}, 1},
      {"vna.if_bandwidth", {{"if_bandwidth", "Hz"}}, 1},
      {"vna.segments", {{"sweep.segments", ""}}, 1},
      {"vna.parameters", {{"s_parameters.select", ""}}, 1},
      {"vna.calibration", {{"calibration.active", ""}}, 1},
      {"ecal.port_standard", {{"port[n].standard", ""}}, 0},
      {"ecal.stable", {{"temperature.stable", ""}}, 0},
      {"ecal.temperature", {{"temperature", "°C"}}, 0},
      {"ecal.coefficient_set", {{"coefficients.set", ""}}, 0},
      {"ecal.coefficients",
       {{"coefficients.p1_open", ""},
        {"coefficients.p1_short", ""},
        {"coefficients.p1_load", ""},
        {"coefficients.p2_open", ""},
        {"coefficients.p2_short", ""},
        {"coefficients.p2_load", ""},
        {"coefficients.p3_open", ""},
        {"coefficients.p3_short", ""},
        {"coefficients.p3_load", ""},
        {"coefficients.p4_open", ""},
        {"coefficients.p4_short", ""},
        {"coefficients.p4_load", ""},
        {"coefficients.p12_through", ""},
        {"coefficients.p13_through", ""},
        {"coefficients.p14_through", ""},
        {"coefficients.p23_through", ""},
        {"coefficients.p24_through", ""},
        {"coefficients.p34_through", ""}},
       0},
  };
  return table;
}

/** So that trace[2].mode matches trace[n].mode. trace[1] stays: the device model fixes that channel's ids. */
std::string normalized(std::string_view id) {
  std::string out;
  while(!id.empty()) {
    auto const open = id.find('[');
    if(open == std::string_view::npos) {
      out += id;
      break;
    }
    auto const close = id.find(']', open);
    out += id.substr(0, open);
    bool const fixed_channel = out.ends_with("trace") && id.substr(open, 3) == "[1]";
    out += fixed_channel ? "[1]" : "[n]";
    if(close == std::string_view::npos) {
      break;
    }
    id.remove_prefix(close + 1);
  }
  return out;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one check per field and type rule of the device model, read top to bottom
void check_fields_fit_type(Parameter const &parameter) {
  bool const numeric = parameter.type == Type::integer || parameter.type == Type::real;
  if(!numeric) {
    EXPECT_TRUE(parameter.ranges.empty()) << parameter.id << ": ranges on a non-numeric parameter";
    EXPECT_TRUE(parameter.allowed.empty()) << parameter.id << ": allowed values on a non-numeric parameter";
  }
  for(auto const &range : parameter.ranges) {
    EXPECT_LE(range.min, range.max) << parameter.id << ": a range with min above max";
    EXPECT_GE(range.step, 0) << parameter.id << ": a range with a negative step";
  }
  if(parameter.type == Type::choice) {
    EXPECT_FALSE(parameter.choices.empty()) << parameter.id << ": a choice parameter without choices";
    std::set<std::string> ids;
    for(auto const &choice : parameter.choices) {
      ids.insert(choice.id);
    }
    EXPECT_EQ(ids.size(), parameter.choices.size()) << parameter.id << ": two choices share an id";
  } else {
    EXPECT_TRUE(parameter.choices.empty()) << parameter.id << ": choices on a non-choice parameter";
  }
  if(parameter.default_value.has_value()) {
    EXPECT_FALSE(device::check_change(std::array{parameter}, parameter.id, *parameter.default_value).has_value())
        << parameter.id << ": a default value it does not take";
  }
  if(parameter.type != Type::table) {
    EXPECT_TRUE(parameter.columns.empty()) << parameter.id << ": columns on a non-table parameter";
    EXPECT_FALSE(parameter.may_be_empty) << parameter.id << ": an empty table of a non-table parameter";
  }
  EXPECT_TRUE(parameter.column_choices.empty() || parameter.column_choices.size() == parameter.columns.size())
      << parameter.id << ": not one list of options per column";
  for(auto const *const list : {&parameter.column_labels, &parameter.column_units}) {
    EXPECT_TRUE(list->empty() || list->size() == parameter.columns.size()) << parameter.id << ": not one label and one unit per column";
  }
}

/** It names another choice or boolean parameter and values that one can hold. */
void check_applies_when(Parameter const &parameter, std::vector<Parameter> const &all) {
  if(!parameter.applies_when.has_value()) {
    return;
  }
  auto const &condition = *parameter.applies_when;
  Parameter const *const other = device::find_parameter(all, condition.id);
  if(other == nullptr || other == &parameter) {
    ADD_FAILURE() << parameter.id << ": applies_when names no other parameter: " << condition.id;
    return;
  }
  EXPECT_FALSE(condition.values.empty()) << parameter.id << ": applies_when without values";
  for(auto const &value : condition.values) {
    bool const known =
        other->type == Type::boolean ? value == "true" || value == "false" : std::ranges::contains(other->choices, value, &device::Choice::id);
    EXPECT_TRUE(known) << parameter.id << ": applies_when value " << value << " is not one " << other->id << " can hold";
  }
}

/** The switch that sets a parameter automatically. */
void check_auto_of(Parameter const &parameter, std::vector<Parameter> const &all) {
  if(parameter.auto_of.empty()) {
    return;
  }
  Parameter const *const other = device::find_parameter(all, parameter.auto_of);
  EXPECT_TRUE(other != nullptr && other != &parameter) << parameter.id << ": auto_of names no other parameter: " << parameter.auto_of;
  EXPECT_EQ(parameter.type, Type::boolean) << parameter.id << ": auto_of on a parameter that is no boolean";
}

// "gain.*" stands for every id that begins with "gain.".
bool names(std::string_view row_id, std::string_view id) {
  return row_id.ends_with('*') ? id.starts_with(row_id.substr(0, row_id.size() - 1)) : id == row_id;
}

// A writable number whose id says "gain", the generator's apart.
bool sets_gain(Parameter const &parameter) {
  return (parameter.type == Type::integer || parameter.type == Type::real) && parameter.access != device::Access::read &&
         parameter.id.contains("gain") && !parameter.id.starts_with("generator.");
}

// The core finds an SDR's settings by these tags.
void check_one_per_receiver(Schema const &schema) {
  std::set<std::pair<std::string_view, std::string>> taken;
  for(auto const &parameter : schema.parameters) {
    if(std::ranges::contains(std::array{"iq.gain", "iq.agc", "iq.receiver", "iq.antenna"}, parameter.tag)) {
      EXPECT_TRUE(taken.emplace(device::receiver_prefix(parameter.id), parameter.tag).second)
          << parameter.id << ": a second parameter tagged " << parameter.tag << " of one receiver";
    }
  }
}

void check_iq_settings(Schema const &schema) {
  check_one_per_receiver(schema);
  for(auto const &parameter : schema.parameters) {
    if(sets_gain(parameter)) {
      EXPECT_TRUE(parameter.tag == "iq.gain" || parameter.tag == "iq.gain_element")
          << parameter.id << " sets a gain and is tagged neither iq.gain nor iq.gain_element";
    }
    if(parameter.tag == "iq.agc") {
      EXPECT_TRUE(std::ranges::contains(parameter.choices, std::string{"manual"}, &device::Choice::tag_value))
          << parameter.id << ": no choice with tag_value manual";
    }
  }
}

/** Nothing when the device did not enter the mode, which is a failure. */
std::optional<Schema> schema_in_mode(Fixture const &fixture, std::string const &mode) {
  Session session{fixture, Check::schema, mode};
  if(!session.opened()) {
    return std::nullopt;
  }
  if(!fixture.open_mode) {
    auto const report = session.write({{"mode", device::Value{mode}}});
    if(!report.has_value() || report->results.empty() || report->results.front().outcome == device::Outcome::rejected) {
      ADD_FAILURE() << "the fixture " << fixture.label << " cannot enter the mode " << mode;
      return std::nullopt;
    }
  }
  return session.schema();
}

void check_golden_schemas(Fixture const &fixture, Schema const &schema) {
  if(fixture.golden.empty()) {
    return;
  }
  Parameter const *const mode = device::find_parameter(schema.parameters, "mode");
  if(mode == nullptr) {
    expect_golden(fixture.golden + ".json", device::to_json(schema));
    return;
  }
  for(auto const &choice : mode->choices) {
    if(std::ranges::contains(fixture.unreachable_modes, choice.id)) {
      continue;
    }
    if(auto const entered = schema_in_mode(fixture, choice.id); entered.has_value()) {
      expect_golden(fixture.golden + "_" + choice.id + ".json", device::to_json(*entered));
    }
  }
}

/** From the choice the device reports for unit.power, else the fixture's level unit. */
std::optional<std::string> level_unit(Session &session, Schema const &schema) {
  Parameter const *const parameter = device::find_parameter(schema.parameters, "unit.power");
  std::string const &stated = session.fixture().level_unit;
  std::optional<std::string> fixed = stated.empty() ? std::nullopt : std::optional{stated};
  if(parameter == nullptr) {
    return fixed;
  }
  auto values = session.read({"unit.power"});
  if(!values.has_value() || values->empty() || !std::holds_alternative<std::string>(values->front().second)) {
    return fixed; // a replay holds no read of unit.power
  }
  auto const &current = std::get<std::string>(values->front().second);
  auto const choice = std::ranges::find(parameter->choices, current, &device::Choice::id);
  if(choice == parameter->choices.end()) {
    return std::nullopt;
  }
  return choice->tag_value;
}

template <class Range> void expect_unique(Range const &range, char const *what) {
  std::set<std::string> ids;
  for(auto const &item : range) {
    EXPECT_TRUE(ids.insert(item.id).second) << what << " id " << item.id << " is not unique";
  }
}

template <class Range> void expect_known_groups(Range const &range, Schema const &schema) {
  for(auto const &item : range) {
    EXPECT_TRUE(item.group.empty() || std::ranges::contains(schema.groups, item.group, &device::Group::id))
        << item.id << " names no group " << item.group;
  }
}

void check_action_fields(Schema const &schema) {
  for(auto const &action : schema.actions) {
    for(auto const *const fields : {&action.arguments, &action.results}) {
      expect_unique(*fields, "argument or result");
      std::ranges::for_each(*fields, check_fields_fit_type);
    }
  }
}

void check_streams(Schema const &schema) {
  for(auto const &stream : schema.streams) {
    EXPECT_FALSE(stream.channels.empty()) << stream.id << ": a stream without channels";
    EXPECT_EQ(std::set<device::Id>(stream.channels.begin(), stream.channels.end()).size(), stream.channels.size())
        << stream.id << ": two channels share an id";
    EXPECT_TRUE(stream.channel_labels.empty() || stream.channel_labels.size() == stream.channels.size())
        << stream.id << ": not one label per channel";
    EXPECT_TRUE(stream.source.empty()) << stream.id << ": a source, which only the server sets";
  }
}

void check_groups(Schema const &schema) {
  for(auto const &group : schema.groups) {
    EXPECT_TRUE(group.parent.empty() || std::ranges::contains(schema.groups, group.parent, &device::Group::id))
        << "group " << group.id << " has no parent " << group.parent;
  }
  expect_known_groups(schema.parameters, schema);
  expect_known_groups(schema.actions, schema);
  expect_known_groups(schema.streams, schema);
}

/** The row of a tag, or null and a failure for a tag the device model does not define. */
TagRow const *tag_row(std::string const &tag, std::string const &id) {
  auto const &table = tag_table();
  auto const row = std::ranges::find(table, tag, &TagRow::tag);
  if(row == table.end()) {
    ADD_FAILURE() << id << " carries tag " << tag << ", which the device model does not define";
    return nullptr;
  }
  return &*row;
}

void check_ref_unit(Parameter const &parameter, std::optional<std::string> const &unit) {
  EXPECT_TRUE(unit.has_value()) << "no level unit: the schema has no unit.power and the fixture states no level_unit";
  if(unit.has_value()) {
    EXPECT_EQ(parameter.unit, *unit) << parameter.id << " has the wrong unit";
  }
}

void check_shapes_data(Parameter const &parameter, TagRow const &row, Fixture const &fixture) {
  auto const override = std::ranges::find(fixture.shapes_data_deviations, parameter.id, &ShapesOverride::id);
  bool expected = row.shapes == 1;
  if(override != fixture.shapes_data_deviations.end()) {
    expected = override->shapes_data;
  } else if(row.shapes == -1) {
    ADD_FAILURE() << parameter.id << ": its shapes_data depends on the device; the fixture must state it";
    return;
  }
  EXPECT_EQ(parameter.shapes_data, expected) << parameter.id << " has the wrong shapes_data for " << parameter.tag;
}

void check_parameter_tags(Session &session, Schema const &schema) {
  std::optional<std::optional<std::string>> ref_unit; // the inner one is empty when there is no unit
  for(auto const &parameter : schema.parameters) {
    if(parameter.tag.empty()) {
      continue;
    }
    TagRow const *const row = tag_row(parameter.tag, parameter.id);
    if(row == nullptr) {
      continue;
    }
    auto const id = normalized(parameter.id);
    auto const entry = std::ranges::find_if(row->ids, [&](IdRow const &one) { return names(one.id, id); });
    if(entry == row->ids.end()) {
      ADD_FAILURE() << parameter.id << " carries tag " << parameter.tag << " but its id is not one the tag table names";
      continue;
    }
    if(parameter.tag == "spectrum.ref_level") {
      if(!ref_unit.has_value()) {
        ref_unit = level_unit(session, schema);
      }
      check_ref_unit(parameter, *ref_unit);
    } else if(entry->unit != "*") {
      EXPECT_EQ(parameter.unit, entry->unit) << parameter.id << " has the wrong unit for " << parameter.tag;
    }
    check_shapes_data(parameter, *row, session.fixture());
  }
}

void check_action_tags(Schema const &schema) {
  for(auto const &action : schema.actions) {
    if(action.tag.empty()) {
      continue;
    }
    if(TagRow const *const row = tag_row(action.tag, action.id); row != nullptr) {
      bool const named = std::ranges::any_of(row->ids, [&](IdRow const &entry) { return entry.id == action.id; });
      EXPECT_TRUE(named) << action.id << " carries tag " << action.tag << " but its id is not one the tag table names";
    }
  }
}

} // namespace

void check_schema(Fixture const &fixture) {
  Session session{fixture, Check::schema};
  if(!session.opened()) {
    return;
  }
  auto const sent_before = session.sent();
  Schema const schema = session.schema();
  if(session.has_log()) {
    EXPECT_EQ(session.sent(), sent_before) << "schema() sends a command";
  }

  for(auto const &parameter : schema.parameters) {
    check_fields_fit_type(parameter);
    check_applies_when(parameter, schema.parameters);
    check_auto_of(parameter, schema.parameters);
  }
  expect_unique(schema.parameters, "parameter");
  expect_unique(schema.groups, "group");
  expect_unique(schema.actions, "action");
  expect_unique(schema.streams, "stream");
  check_groups(schema);
  check_action_fields(schema);
  check_streams(schema);
  if(std::ranges::any_of(schema.streams, [](auto const &stream) { return stream.kind == device::StreamKind::iq; })) {
    for(auto const *tag : {"iq.center", "iq.sample_rate"}) {
      EXPECT_TRUE(device::find_tagged(schema.parameters, tag) != nullptr) << "a schema with an iq stream has no parameter tagged " << tag;
    }
    check_iq_settings(schema);
  }
  check_parameter_tags(session, schema);
  check_action_tags(schema);
  session.close(); // a device may allow one instance per process, and each mode opens its own
  check_golden_schemas(fixture, schema);
}

} // namespace rfbench::conformance
