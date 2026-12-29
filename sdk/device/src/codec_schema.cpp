#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

constexpr std::string_view enum_name(Access access) {
  switch(access) {
  case Access::read:
    return "read";
  case Access::read_write:
    return "read_write";
  case Access::write:
    return "write";
  }
  return "read_write"; // unreachable: every Access is listed
}

Result<Access> access_from_name(std::string_view name) {
  for(auto access : {Access::read, Access::read_write, Access::write}) {
    if(enum_name(access) == name) {
      return access;
    }
  }
  return std::unexpected(invalid("an unknown parameter access: " + std::string(name)));
}

constexpr std::string_view enum_name(StreamKind kind) {
  switch(kind) {
  case StreamKind::trace:
    return "trace";
  case StreamKind::iq:
    return "iq";
  case StreamKind::reading:
    return "reading";
  }
  return "trace"; // unreachable: every StreamKind is listed
}

Result<StreamKind> stream_kind_from_name(std::string_view name) {
  for(auto kind : {StreamKind::trace, StreamKind::iq, StreamKind::reading}) {
    if(enum_name(kind) == name) {
      return kind;
    }
  }
  return std::unexpected(invalid("an unknown stream kind: " + std::string(name)));
}

Result<Range> range_from_json(nlohmann::json const &json) {
  Range range;
  auto const min = field_double(json, "min");
  if(!min.has_value()) {
    return std::unexpected(min.error());
  }
  auto const max = field_double(json, "max");
  if(!max.has_value()) {
    return std::unexpected(max.error());
  }
  auto const step = field_double(json, "step");
  if(!step.has_value()) {
    return std::unexpected(step.error());
  }
  range.min = *min;
  range.max = *max;
  range.step = *step;
  return range;
}

Result<Choice> choice_from_json(nlohmann::json const &json) {
  Choice choice;
  auto id = field_string(json, "id");
  if(!id.has_value()) {
    return std::unexpected(id.error());
  }
  auto label = field_string(json, "label");
  if(!label.has_value()) {
    return std::unexpected(label.error());
  }
  auto tag_value = field_string(json, "tag_value");
  if(!tag_value.has_value()) {
    return std::unexpected(tag_value.error());
  }
  choice.id = std::move(*id);
  choice.label = std::move(*label);
  choice.tag_value = std::move(*tag_value);
  return choice;
}

Result<std::vector<Choice>> choices_from_json(nlohmann::json const &json) {
  return field_array_of<Choice>(nlohmann::json{{"options", json}}, "options", choice_from_json);
}

nlohmann::json choices_to_json(std::vector<Choice> const &choices) {
  nlohmann::json out = nlohmann::json::array();
  for(auto const &choice : choices) {
    out.push_back(nlohmann::json{{"id", choice.id}, {"label", choice.label}, {"tag_value", choice.tag_value}});
  }
  return out;
}

Result<Type> field_type(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  if(*found == nullptr) {
    return Type::real;
  }
  if(!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the type, found " + std::string((*found)->type_name())));
  }
  return type_from_name((*found)->get<std::string>());
}

Result<Access> field_access(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  if(*found == nullptr) {
    return Access::read_write;
  }
  if(!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the access, found " + std::string((*found)->type_name())));
  }
  return access_from_name((*found)->get<std::string>());
}

Result<StreamKind> field_stream_kind(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  if(*found == nullptr) {
    return StreamKind::trace;
  }
  if(!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the stream kind, found " + std::string((*found)->type_name())));
  }
  return stream_kind_from_name((*found)->get<std::string>());
}

Result<Parameter> parameter_from_json(nlohmann::json const &json) {
  Parameter parameter;
  auto id = field_string(json, "id");
  if(!id.has_value()) {
    return std::unexpected(id.error());
  }
  auto label = field_string(json, "label");
  if(!label.has_value()) {
    return std::unexpected(label.error());
  }
  auto description = field_string(json, "description");
  if(!description.has_value()) {
    return std::unexpected(description.error());
  }
  auto const type = field_type(json, "type");
  if(!type.has_value()) {
    return std::unexpected(type.error());
  }
  auto const access = field_access(json, "access");
  if(!access.has_value()) {
    return std::unexpected(access.error());
  }
  auto unit = field_string(json, "unit");
  if(!unit.has_value()) {
    return std::unexpected(unit.error());
  }
  auto ranges = field_array_of<Range>(json, "ranges", range_from_json);
  if(!ranges.has_value()) {
    return std::unexpected(ranges.error());
  }
  auto allowed = field_array_of<double>(json, "allowed", [](nlohmann::json const &item) { return double_from_json(item, "an allowed value"); });
  if(!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  auto choices = field_array_of<Choice>(json, "choices", choice_from_json);
  if(!choices.has_value()) {
    return std::unexpected(choices.error());
  }
  auto columns = field_array_of<std::string>(json, "columns", [](nlohmann::json const &item) { return string_element(item, "a column id"); });
  if(!columns.has_value()) {
    return std::unexpected(columns.error());
  }
  auto column_labels =
      field_array_of<std::string>(json, "column_labels", [](nlohmann::json const &item) { return string_element(item, "a column's label"); });
  if(!column_labels.has_value()) {
    return std::unexpected(column_labels.error());
  }
  auto column_units =
      field_array_of<std::string>(json, "column_units", [](nlohmann::json const &item) { return string_element(item, "a column's unit"); });
  if(!column_units.has_value()) {
    return std::unexpected(column_units.error());
  }
  auto column_choices = field_array_of<std::vector<Choice>>(json, "column_choices", choices_from_json);
  if(!column_choices.has_value()) {
    return std::unexpected(column_choices.error());
  }
  auto const may_be_empty = field_bool(json, "may_be_empty");
  if(!may_be_empty.has_value()) {
    return std::unexpected(may_be_empty.error());
  }
  auto const shapes_data = field_bool(json, "shapes_data");
  if(!shapes_data.has_value()) {
    return std::unexpected(shapes_data.error());
  }
  auto tag = field_string(json, "tag");
  if(!tag.has_value()) {
    return std::unexpected(tag.error());
  }
  auto group = field_string(json, "group");
  if(!group.has_value()) {
    return std::unexpected(group.error());
  }
  auto auto_of = field_string(json, "auto_of");
  if(!auto_of.has_value()) {
    return std::unexpected(auto_of.error());
  }
  auto const log_scale = field_bool(json, "log_scale");
  if(!log_scale.has_value()) {
    return std::unexpected(log_scale.error());
  }
  auto const applies_when = field(json, "applies_when");
  if(!applies_when.has_value()) {
    return std::unexpected(applies_when.error());
  }
  if(*applies_when != nullptr) {
    auto other = field_string(**applies_when, "id");
    if(!other.has_value()) {
      return std::unexpected(other.error());
    }
    auto values = field_array_of<std::string>(**applies_when, "values",
                                              [](nlohmann::json const &item) { return string_element(item, "a value of applies_when"); });
    if(!values.has_value()) {
      return std::unexpected(values.error());
    }
    parameter.applies_when = AppliesWhen{.id = std::move(*other), .values = std::move(*values)};
  }
  auto const advanced = field_bool(json, "advanced");
  if(!advanced.has_value()) {
    return std::unexpected(advanced.error());
  }
  parameter.advanced = *advanced;
  auto const default_value = field(json, "default_value");
  if(!default_value.has_value()) {
    return std::unexpected(default_value.error());
  }
  if(*default_value != nullptr) {
    auto value = value_from_json(**default_value, *type);
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    parameter.default_value = std::move(*value);
  }
  parameter.id = std::move(*id);
  parameter.label = std::move(*label);
  parameter.description = std::move(*description);
  parameter.type = *type;
  parameter.access = *access;
  parameter.unit = std::move(*unit);
  parameter.ranges = std::move(*ranges);
  parameter.allowed = std::move(*allowed);
  parameter.choices = std::move(*choices);
  parameter.columns = std::move(*columns);
  parameter.column_labels = std::move(*column_labels);
  parameter.column_units = std::move(*column_units);
  parameter.column_choices = std::move(*column_choices);
  parameter.may_be_empty = *may_be_empty;
  parameter.shapes_data = *shapes_data;
  parameter.tag = std::move(*tag);
  parameter.group = std::move(*group);
  parameter.auto_of = std::move(*auto_of);
  parameter.log_scale = *log_scale;
  return parameter;
}

Result<Action> action_from_json(nlohmann::json const &json) {
  Action action;
  auto id = field_string(json, "id");
  if(!id.has_value()) {
    return std::unexpected(id.error());
  }
  auto label = field_string(json, "label");
  if(!label.has_value()) {
    return std::unexpected(label.error());
  }
  auto description = field_string(json, "description");
  if(!description.has_value()) {
    return std::unexpected(description.error());
  }
  auto arguments = field_array_of<Parameter>(json, "arguments", parameter_from_json);
  if(!arguments.has_value()) {
    return std::unexpected(arguments.error());
  }
  auto results = field_array_of<Parameter>(json, "results", parameter_from_json);
  if(!results.has_value()) {
    return std::unexpected(results.error());
  }
  auto prompt = field_string(json, "prompt");
  if(!prompt.has_value()) {
    return std::unexpected(prompt.error());
  }
  auto const long_running = field_bool(json, "long_running");
  if(!long_running.has_value()) {
    return std::unexpected(long_running.error());
  }
  auto const cancellable = field_bool(json, "cancellable");
  if(!cancellable.has_value()) {
    return std::unexpected(cancellable.error());
  }
  auto tag = field_string(json, "tag");
  if(!tag.has_value()) {
    return std::unexpected(tag.error());
  }
  auto group = field_string(json, "group");
  if(!group.has_value()) {
    return std::unexpected(group.error());
  }
  action.id = std::move(*id);
  action.label = std::move(*label);
  action.description = std::move(*description);
  action.arguments = std::move(*arguments);
  action.results = std::move(*results);
  action.prompt = std::move(*prompt);
  action.long_running = *long_running;
  action.cancellable = *cancellable;
  action.tag = std::move(*tag);
  action.group = std::move(*group);
  return action;
}

Result<Stream> stream_from_json(nlohmann::json const &json) {
  Stream stream;
  auto id = field_string(json, "id");
  if(!id.has_value()) {
    return std::unexpected(id.error());
  }
  auto label = field_string(json, "label");
  if(!label.has_value()) {
    return std::unexpected(label.error());
  }
  auto const kind = field_stream_kind(json, "kind");
  if(!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  auto channels = field_array_of<Id>(json, "channels", [](nlohmann::json const &item) { return string_element(item, "a channel id"); });
  if(!channels.has_value()) {
    return std::unexpected(channels.error());
  }
  auto group = field_string(json, "group");
  if(!group.has_value()) {
    return std::unexpected(group.error());
  }
  stream.id = std::move(*id);
  stream.label = std::move(*label);
  stream.kind = *kind;
  stream.channels = std::move(*channels);
  stream.group = std::move(*group);
  auto source = field_string(json, "source");
  if(!source.has_value()) {
    return std::unexpected(source.error());
  }
  stream.source = std::move(*source);
  auto y_unit = field_string(json, "y_unit");
  if(!y_unit.has_value()) {
    return std::unexpected(y_unit.error());
  }
  stream.y_unit = std::move(*y_unit);
  if(json.contains("channel_labels")) {
    auto labels =
        field_array_of<std::string>(json, "channel_labels", [](nlohmann::json const &item) { return string_element(item, "a channel label"); });
    if(!labels.has_value()) {
      return std::unexpected(labels.error());
    }
    stream.channel_labels = std::move(*labels);
  }
  return stream;
}

Result<Group> group_from_json(nlohmann::json const &json) {
  Group group;
  auto id = field_string(json, "id");
  if(!id.has_value()) {
    return std::unexpected(id.error());
  }
  auto label = field_string(json, "label");
  if(!label.has_value()) {
    return std::unexpected(label.error());
  }
  auto parent = field_string(json, "parent");
  if(!parent.has_value()) {
    return std::unexpected(parent.error());
  }
  group.id = std::move(*id);
  group.label = std::move(*label);
  group.parent = std::move(*parent);
  return group;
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
  Schema schema;
  auto device_label = field_string(json, "device_label");
  if(!device_label.has_value()) {
    return std::unexpected(device_label.error());
  }
  auto groups = field_array_of<Group>(json, "groups", group_from_json);
  if(!groups.has_value()) {
    return std::unexpected(groups.error());
  }
  auto parameters = field_array_of<Parameter>(json, "parameters", parameter_from_json);
  if(!parameters.has_value()) {
    return std::unexpected(parameters.error());
  }
  auto actions = field_array_of<Action>(json, "actions", action_from_json);
  if(!actions.has_value()) {
    return std::unexpected(actions.error());
  }
  auto streams = field_array_of<Stream>(json, "streams", stream_from_json);
  if(!streams.has_value()) {
    return std::unexpected(streams.error());
  }
  schema.device_label = std::move(*device_label);
  schema.groups = std::move(*groups);
  schema.parameters = std::move(*parameters);
  schema.actions = std::move(*actions);
  schema.streams = std::move(*streams);
  return schema;
}

} // namespace rfbench::device
