#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

Result<Range> range_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Range range;
  fields.read("min", range.min);
  fields.read("max", range.max);
  fields.read("step", range.step);
  return fields.finish(std::move(range));
}

Result<Choice> choice_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Choice choice;
  fields.read("id", choice.id);
  fields.read("label", choice.label);
  fields.read("tag_value", choice.tag_value);
  return fields.finish(std::move(choice));
}

Result<std::vector<Choice>> choices_from_json(nlohmann::json const &json) {
  nlohmann::json const wrapped{{"options", json}};
  FieldReader fields{wrapped};
  std::vector<Choice> options;
  fields.read_all("options", options, choice_from_json);
  return fields.finish(std::move(options));
}

nlohmann::json choices_to_json(std::vector<Choice> const &choices) {
  nlohmann::json out = nlohmann::json::array();
  for(auto const &choice : choices) {
    out.push_back(nlohmann::json{{"id", choice.id}, {"label", choice.label}, {"tag_value", choice.tag_value}});
  }
  return out;
}

Result<AppliesWhen> applies_when_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  AppliesWhen condition;
  fields.read("id", condition.id);
  fields.read_all("values", condition.values, [](nlohmann::json const &item) { return string_element(item, "a value of applies_when"); });
  return fields.finish(std::move(condition));
}

Result<Parameter> parameter_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Parameter parameter;
  fields.read("id", parameter.id);
  fields.read("label", parameter.label);
  fields.read("description", parameter.description);
  fields.read_enum(
      "type", parameter.type,
      {Type::boolean, Type::integer, Type::real, Type::text, Type::choice, Type::real_array, Type::integer_array, Type::bytes, Type::table});
  fields.read_enum("access", parameter.access, {Access::read, Access::read_write, Access::write});
  fields.read("unit", parameter.unit);
  fields.read_all("ranges", parameter.ranges, range_from_json);
  fields.read_all("allowed", parameter.allowed, [](nlohmann::json const &item) { return double_from_json(item, "an allowed value"); });
  fields.read_all("choices", parameter.choices, choice_from_json);
  fields.read_all("columns", parameter.columns, [](nlohmann::json const &item) { return string_element(item, "a column id"); });
  fields.read_all("column_labels", parameter.column_labels, [](nlohmann::json const &item) { return string_element(item, "a column's label"); });
  fields.read_all("column_units", parameter.column_units, [](nlohmann::json const &item) { return string_element(item, "a column's unit"); });
  fields.read_all("column_choices", parameter.column_choices, choices_from_json);
  fields.read("may_be_empty", parameter.may_be_empty);
  fields.read("shapes_data", parameter.shapes_data);
  fields.read("tag", parameter.tag);
  fields.read("group", parameter.group);
  fields.read("auto_of", parameter.auto_of);
  fields.read("log_scale", parameter.log_scale);
  if(auto const *const condition = fields.optional("applies_when"); condition != nullptr) {
    fields.take(applies_when_from_json(*condition), parameter.applies_when);
  }
  fields.read("advanced", parameter.advanced);
  if(auto const *const value = fields.optional("default_value"); value != nullptr) {
    fields.take(value_from_json(*value, parameter.type), parameter.default_value);
  }
  return fields.finish(std::move(parameter));
}

Result<Action> action_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Action action;
  fields.read("id", action.id);
  fields.read("label", action.label);
  fields.read("description", action.description);
  fields.read_all("arguments", action.arguments, parameter_from_json);
  fields.read_all("results", action.results, parameter_from_json);
  fields.read("prompt", action.prompt);
  fields.read("long_running", action.long_running);
  fields.read("cancellable", action.cancellable);
  fields.read("tag", action.tag);
  fields.read("group", action.group);
  return fields.finish(std::move(action));
}

Result<Stream> stream_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Stream stream;
  fields.read("id", stream.id);
  fields.read("label", stream.label);
  fields.read_enum("kind", stream.kind, {StreamKind::trace, StreamKind::iq, StreamKind::reading});
  fields.read_all("channels", stream.channels, [](nlohmann::json const &item) { return string_element(item, "a channel id"); });
  fields.read("group", stream.group);
  fields.read("source", stream.source);
  fields.read("y_unit", stream.y_unit);
  fields.read_all("channel_labels", stream.channel_labels, [](nlohmann::json const &item) { return string_element(item, "a channel label"); });
  return fields.finish(std::move(stream));
}

Result<Group> group_from_json(nlohmann::json const &json) {
  FieldReader fields{json};
  Group group;
  fields.read("id", group.id);
  fields.read("label", group.label);
  fields.read("parent", group.parent);
  return fields.finish(std::move(group));
}

nlohmann::json parameter_to_json(Parameter const &parameter) {
  nlohmann::json ranges = nlohmann::json::array();
  for(auto const &range : parameter.ranges) {
    ranges.push_back(nlohmann::json{{"min", range.min}, {"max", range.max}, {"step", range.step}});
  }
  nlohmann::json out{
      {"id", parameter.id},
      {"label", parameter.label},
      {"description", parameter.description},
      {"type", std::string(enum_name(parameter.type))},
      {"access", std::string(enum_name(parameter.access))},
      {"unit", parameter.unit},
      {"ranges", std::move(ranges)},
      {"allowed", parameter.allowed},
      {"choices", choices_to_json(parameter.choices)},
      {"columns", parameter.columns},
      {"shapes_data", parameter.shapes_data},
      {"tag", parameter.tag},
      {"group", parameter.group},
      {"auto_of", parameter.auto_of},
      {"log_scale", parameter.log_scale},
  };
  if(parameter.applies_when.has_value()) {
    out["applies_when"] = nlohmann::json{{"id", parameter.applies_when->id}, {"values", parameter.applies_when->values}};
  }
  if(!parameter.column_labels.empty()) {
    out["column_labels"] = parameter.column_labels;
  }
  if(!parameter.column_units.empty()) {
    out["column_units"] = parameter.column_units;
  }
  if(!parameter.column_choices.empty()) {
    out["column_choices"] = nlohmann::json::array();
    for(auto const &options : parameter.column_choices) {
      out["column_choices"].push_back(choices_to_json(options));
    }
  }
  if(parameter.may_be_empty) {
    out["may_be_empty"] = true;
  }
  if(parameter.advanced) {
    out["advanced"] = true;
  }
  if(parameter.default_value.has_value()) {
    out["default_value"] = to_json(*parameter.default_value);
  }
  return out;
}

} // namespace

nlohmann::json to_json(Schema const &schema) {
  nlohmann::json groups = nlohmann::json::array();
  for(auto const &group : schema.groups) {
    groups.push_back(nlohmann::json{{"id", group.id}, {"label", group.label}, {"parent", group.parent}});
  }
  nlohmann::json parameters = nlohmann::json::array();
  for(auto const &parameter : schema.parameters) {
    parameters.push_back(parameter_to_json(parameter));
  }
  nlohmann::json actions = nlohmann::json::array();
  for(auto const &action : schema.actions) {
    nlohmann::json arguments = nlohmann::json::array();
    for(auto const &argument : action.arguments) {
      arguments.push_back(parameter_to_json(argument));
    }
    nlohmann::json results = nlohmann::json::array();
    for(auto const &result : action.results) {
      results.push_back(parameter_to_json(result));
    }
    actions.push_back(nlohmann::json{
        {"id", action.id},
        {"label", action.label},
        {"description", action.description},
        {"arguments", std::move(arguments)},
        {"results", std::move(results)},
        {"prompt", action.prompt},
        {"long_running", action.long_running},
        {"cancellable", action.cancellable},
        {"tag", action.tag},
        {"group", action.group},
    });
  }
  nlohmann::json streams = nlohmann::json::array();
  for(auto const &stream : schema.streams) {
    streams.push_back(nlohmann::json{{"id", stream.id},
                                     {"label", stream.label},
                                     {"kind", std::string(enum_name(stream.kind))},
                                     {"channels", stream.channels},
                                     {"group", stream.group}});
    if(!stream.source.empty()) {
      streams.back()["source"] = stream.source;
    }
    if(!stream.y_unit.empty()) {
      streams.back()["y_unit"] = stream.y_unit;
    }
    if(!stream.channel_labels.empty()) {
      streams.back()["channel_labels"] = stream.channel_labels;
    }
  }
  return nlohmann::json{
      {"device_label", schema.device_label}, {"groups", std::move(groups)},   {"parameters", std::move(parameters)},
      {"actions", std::move(actions)},       {"streams", std::move(streams)},
  };
}

Result<Schema> schema_from_json(nlohmann::json const &json) {
  if(!json.is_object()) {
    return std::unexpected(invalid("a schema is a JSON object, found " + std::string(json.type_name())));
  }
  FieldReader fields{json};
  Schema schema;
  fields.read("device_label", schema.device_label);
  fields.read_all("groups", schema.groups, group_from_json);
  fields.read_all("parameters", schema.parameters, parameter_from_json);
  fields.read_all("actions", schema.actions, action_from_json);
  fields.read_all("streams", schema.streams, stream_from_json);
  return fields.finish(std::move(schema));
}

} // namespace rfbench::device
