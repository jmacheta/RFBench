#include "esr_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

Choice choice_of(Token const &token) {
  return Choice{.id = std::string{token.id}, .label = std::string{token.label}, .tag_value = std::string{token.tag_value}};
}

Parameter info(std::string_view id, std::string_view label) {
  Parameter parameter = param(id, label, Type::text);
  parameter.access = Access::read;
  parameter.group = "setup";
  return parameter;
}

Action action(std::string_view id, std::string_view label, std::string_view description, std::string_view tag, std::string_view group = {}) {
  Action made;
  made.id = id;
  made.label = label;
  made.description = description;
  made.tag = tag;
  made.group = group;
  return made;
}

} // namespace

Parameter EsrDevice::parameter_of(Setting const &setting) const {
  constexpr std::array types = {Type::real, Type::integer, Type::boolean, Type::choice};
  Parameter parameter = param(setting.id, setting.label, types.at(static_cast<std::size_t>(setting.form)),
                              setting.unit == level_unit ? unit() : setting.unit, setting.tag, setting.shapes);
  parameter.group = setting.group;
  parameter.allowed = setting.allowed;
  parameter.auto_of = setting.auto_of;
  parameter.advanced = setting.advanced;
  if(setting.range.has_value()) {
    parameter.ranges = {*setting.range};
  }
  std::string const now = held_text(setting.id);
  for(auto const &token : setting.tokens) {
    bool const lacking = token.id == "time_domain" && now != token.id && !installed.contains("K53");
    if(!lacking) {
      parameter.choices.push_back(choice_of(token));
    }
  }
  if(setting.form == Form::choice && !std::ranges::contains(parameter.choices, now, &Choice::id)) {
    std::string const symbol = setting.tag == "spectrum.level_unit" ? unit() : scpi_of({}, now);
    parameter.choices.push_back(Choice{.id = now, .label = symbol, .tag_value = setting.tag == "spectrum.level_unit" ? symbol : ""});
  }
  return parameter;
}

Schema EsrDevice::schema() {
  Schema schema;
  schema.device_label = std::format("R&S {} {}", identity.model, identity.serial);
  Parameter modes = param("mode", "Mode", Type::choice, "", "device.mode", true);
  modes.choices = {{.id = std::string{receiver_mode}, .label = "Receiver", .tag_value = ""},
                   {.id = std::string{analyzer_mode}, .label = "Spectrum analyzer", .tag_value = ""}};
  schema.parameters.push_back(std::move(modes));
  if(receiving()) {
    schema.groups = {{.id = "receiver", .label = "Receiver", .parent = ""},
                     {.id = "peaks", .label = "Peaks", .parent = ""},
                     {.id = "sweep", .label = "Sweep", .parent = ""}};
  } else {
    schema.groups = {{.id = "bandwidth", .label = "Bandwidth", .parent = ""},
                     {.id = "amplitude", .label = "Amplitude", .parent = ""},
                     {.id = "sweep", .label = "Sweep", .parent = ""}};
  }
  schema.groups.push_back({.id = "input", .label = "Input", .parent = ""});
  schema.groups.push_back({.id = "setup", .label = "Setup", .parent = ""});
  for(auto const &setting : tables.at(mode)) {
    if(setting.answers == true && in_force(setting)) {
      schema.parameters.push_back(parameter_of(setting));
    }
  }
  if(receiving()) {
    add_receiver(schema);
    add_peaks(schema);
  }
  schema.parameters.push_back(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous"));
  schema.parameters.push_back(info("info.model", "Model"));
  schema.parameters.push_back(info("info.serial", "Serial number"));
  schema.parameters.push_back(info("info.firmware", "Firmware"));
  schema.parameters.push_back(info("options", "Options"));
  schema.actions.push_back(action("single_sweep", receiving() ? "Single scan" : "Single sweep",
                                  "Starts one measurement; its frame comes from acquire.", "spectrum.single_sweep"));
  schema.actions.push_back(action("preset", "Preset", "*RST: the instrument's own default setup, in the receiver mode.", "device.preset"));
  Stream measured;
  measured.id = receiving() ? "scan" : "spectrum";
  measured.label = receiving() ? "Scan" : "Spectrum";
  for(auto const trace : shown_traces()) {
    measured.channels.push_back(std::format("trace[{}]", trace));
  }
  schema.streams.insert(schema.streams.begin(), std::move(measured));
  return schema;
}

void EsrDevice::add_receiver(Schema &schema) const {
  Stream readings;
  readings.id = "level";
  readings.label = "Receiver";
  readings.kind = StreamKind::reading;
  for(auto const &[index, held_detector] : enumerate(levels)) {
    Parameter detector =
        param(std::format("level[{}].detector", index + 1), std::format("Detector {}", index + 1), Type::choice, "", "receiver.detector");
    detector.group = "receiver";
    if(index > 0) {
      detector.choices.push_back(Choice{.id = "off", .label = "Off", .tag_value = ""});
    }
    for(auto const &token : receiver_detectors()) {
      detector.choices.push_back(choice_of(token));
    }
    if(!std::ranges::contains(detector.choices, held_detector, &Choice::id)) {
      detector.choices.push_back(Choice{.id = held_detector, .label = held_detector, .tag_value = ""});
    }
    if(held_detector != "off") {
      readings.channels.push_back(std::format("level[{}]", index + 1));
      readings.channel_labels.push_back(std::ranges::find(detector.choices, held_detector, &Choice::id)->label);
    }
    schema.parameters.push_back(std::move(detector));
  }
  schema.streams.push_back(std::move(readings));
  Parameter table = scan_ranges_parameter(scan_limits());
  table.group = "sweep";
  schema.parameters.push_back(std::move(table));
}

void EsrDevice::add_peaks(Schema &schema) const {
  Parameter list = described(param("scan.peaks", "Peak list", Type::table, "", "receiver.peaks"), "The frequencies a final measurement takes.");
  list.columns = {"frequency", "trace", "level"};
  list.column_labels = {"Frequency", "Trace", "Level"};
  list.column_units = {"Hz", "", unit()};
  list.group = "peaks";
  schema.parameters.push_back(std::move(list));
  Parameter final = read_only(param("scan.final", "Final results", Type::table, "", "receiver.peaks"), "The last final measurement.");
  final.columns = {"frequency", "trace", "detector", "level"};
  final.column_labels = {"Frequency", "Trace", "Detector", "Level"};
  final.column_units = {"Hz", "", "", unit()};
  final.group = "peaks";
  schema.parameters.push_back(std::move(final));
  schema.actions.push_back(action("peak_search", "Search peaks", "Fills the peak list from the last scan.", "", "peaks"));
  Action measure =
      action("final_measurement", "Final measurement", "Measures every frequency of the peak list with the final detectors.", "", "peaks");
  measure.long_running = true;
  measure.cancellable = true;
  schema.actions.push_back(std::move(measure));
}

Table EsrDevice::list_table(std::vector<Peak> const &list, bool final) {
  Table table;
  table.columns =
      final ? std::vector<std::string>{"frequency", "trace", "detector", "level"} : std::vector<std::string>{"frequency", "trace", "level"};
  for(auto const &peak : list) {
    if(final) {
      auto const token = std::ranges::find(receiver_detectors(), peak.detector, &Token::id);
      table.rows.push_back(
          {peak.frequency_hz, peak.trace, token == receiver_detectors().end() ? peak.detector : std::string{token->label}, peak.level});
    } else {
      table.rows.push_back({peak.frequency_hz, peak.trace, peak.level});
    }
  }
  return table;
}

} // namespace rfbench::plugins::esr
