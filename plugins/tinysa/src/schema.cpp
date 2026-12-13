// The schema and the value table of the tinySA plugin (doc/plugins/tinysa.md §2a, §4): the parameters, the action and
// the stream the device reports, and the value of each id.

#include "tinysa_internal.hpp"

#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

// The Gaussian ENBW ratio the device filter is assumed to have; its shape is not documented (§3).
constexpr double enbw_ratio = 1.065;

} // namespace

Value TinySaDevice::value_of(Id const &id) const {
  if (id == "mode") {
    return mode.has_value() ? Value{*mode} : Value{}; // no value until the plugin knows it: the device prints no mode (§2b)
  }
  if (id == "sweep.start") {
    return Value{start_hz};
  }
  if (id == "sweep.stop") {
    return Value{stop_hz};
  }
  if (id == "sweep.center") {
    return Value{(start_hz + stop_hz) / 2};
  }
  if (id == "sweep.span") {
    return Value{stop_hz - start_hz};
  }
  if (id == "sweep.points") {
    return Value{points};
  }
  if (id == "rbw") {
    return Value{rbw_hz};
  }
  if (id == "rbw.auto") {
    return rbw_auto.has_value() ? Value{*rbw_auto} : Value{}; // no value until a write: the device does not report it (§3)
  }
  if (id == "attenuation") {
    return Value{attenuation_db};
  }
  if (id == "attenuation.auto") {
    return attenuation_auto.has_value() ? Value{*attenuation_auto} : Value{}; // no value until a write (§3)
  }
  if (id == "sweep_time") {
    return Value{sweep_time_s};
  }
  if (id == "ref_level") {
    return Value{ref_level_dbm};
  }
  if (id == "display.range") {
    return Value{scale_db_per_div * display_divisions};
  }
  if (id == "preamp") {
    return lna.has_value() ? Value{*lna} : Value{}; // no value until a write: the device does not report it (§3)
  }
  if (id == "spur_removal") {
    return spur_removal.has_value() ? Value{*spur_removal} : Value{}; // no value until a write (§3)
  }
  if (id == "enbw_ratio") {
    return Value{enbw_ratio};
  }
  if (id == "battery") {
    return Value{battery_v};
  }
  if (id == "status") {
    return Value{status};
  }
  if (id == "continuous") {
    return Value{continuous};
  }
  if (id.starts_with("generator.")) {
    return value_of_generator(id);
  }
  return Value{};
}

// The value of one of the three generator ids (tinysa.md §4): the device reports none, so the plugin answers what it wrote.
Value TinySaDevice::value_of_generator(Id const &id) const {
  if (id == "generator.frequency") {
    return generator_frequency_hz.has_value() ? Value{*generator_frequency_hz} : Value{};
  }
  if (id == "generator.level") {
    return generator_level_dbm.has_value() ? Value{*generator_level_dbm} : Value{};
  }
  return Value{generator_output};
}

Values TinySaDevice::provenance_now() const {
  Values out;
  for (Parameter const &parameter : current_schema.parameters) {
    if (parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

Schema TinySaDevice::build_schema() const {
  ModelInfo const model = info();
  Schema schema;
  schema.device_label = device_label;

  auto real = [&](Id id, std::string label, std::string description, std::string unit, std::string tag, bool shapes) {
    Parameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.description = std::move(description);
    parameter.type = Type::real;
    parameter.unit = std::move(unit);
    parameter.tag = std::move(tag);
    parameter.shapes_data = shapes;
    return parameter;
  };

  Parameter mode; // the two modes exclude each other; a change changes the schema (device model §5)
  mode.id = "mode";
  mode.label = "Mode";
  mode.description = "the analyzer measures on the low input; the generator outputs on the low output.";
  mode.type = Type::choice;
  mode.shapes_data = true;
  mode.tag = "device.mode";
  mode.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                  Choice{.id = "generator", .label = "Signal generator", .tag_value = ""}};
  schema.parameters.push_back(std::move(mode));

  auto generator_frequency = real("generator.frequency", "Frequency", "the generator's output frequency.", "Hz",
                                  "generator.frequency", true);
  generator_frequency.ranges = {Range{.min = generator_min_hz, .max = model.generator_f_max_hz, .step = 0}};
  auto generator_level = real("generator.level", "Level", "the generator's output level.", "dBm", "generator.level", true);
  generator_level.ranges = {Range{.min = model.generator_level_min_dbm, .max = model.generator_level_max_dbm, .step = 0}};
  Parameter generator_output;
  generator_output.id = "generator.output";
  generator_output.label = "Output";
  generator_output.description = "the generator's RF output; the device prints no state, so the plugin answers what it wrote.";
  generator_output.type = Type::boolean;
  generator_output.shapes_data = true;
  generator_output.tag = "generator.output";
  schema.parameters.insert(schema.parameters.end(),
                           {std::move(generator_frequency), std::move(generator_level), std::move(generator_output)});

  auto start = real("sweep.start", "Start", "the low edge of the sweep window.", "Hz", "spectrum.start", true);
  start.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto stop = real("sweep.stop", "Stop", "the high edge of the sweep window.", "Hz", "spectrum.stop", true);
  stop.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto center =
      real("sweep.center", "Center", "the middle of the window; a write moves start and stop.", "Hz", "spectrum.center", true);
  center.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto span =
      real("sweep.span", "Span", "the width of the window; a write moves start and stop.", "Hz", "spectrum.span", true);
  span.ranges = {Range{.min = 0, .max = model.f_max_hz - model.f_min_hz, .step = 0}};
  schema.parameters.insert(schema.parameters.end(), {std::move(start), std::move(stop), std::move(center), std::move(span)});

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per scan; every scan sends it to the device.";
  points.type = Type::integer;
  points.ranges = {Range{.min = 2, .max = static_cast<double>(model.max_points), .step = 1}};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  schema.parameters.push_back(std::move(points));

  auto rbw =
      real("rbw", "RBW", "the resolution bandwidth; the device rounds other values to this ladder.", "Hz", "spectrum.rbw", true);
  for (double const khz : model.rbw_allowed_khz) {
    rbw.allowed.push_back(khz * 1e3);
  }
  Parameter rbw_auto;
  rbw_auto.id = "rbw.auto";
  rbw_auto.label = "RBW auto";
  rbw_auto.description = "the device picks the RBW from the span.";
  rbw_auto.type = Type::boolean;
  rbw_auto.shapes_data = true;
  rbw_auto.auto_of = "rbw";
  schema.parameters.push_back(std::move(rbw));
  schema.parameters.push_back(std::move(rbw_auto));

  auto attenuation = real("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = 1}};
  Parameter atten_auto;
  atten_auto.id = "attenuation.auto";
  atten_auto.label = "Attenuation auto";
  atten_auto.description = "the device picks the attenuation.";
  atten_auto.type = Type::boolean;
  atten_auto.shapes_data = true;
  atten_auto.auto_of = "attenuation";
  schema.parameters.push_back(std::move(attenuation));
  schema.parameters.push_back(std::move(atten_auto));

  auto sweep_time = real("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0}};
  schema.parameters.push_back(std::move(sweep_time));

  Parameter preamp;
  preamp.id = "preamp";
  preamp.label = "Preamp";
  preamp.description = "the low-noise amplifier at the input; the device does not report its state.";
  preamp.type = Type::boolean;
  preamp.shapes_data = true;
  preamp.tag = "spectrum.preamp";
  schema.parameters.push_back(std::move(preamp));

  Parameter spur;
  spur.id = "spur_removal";
  spur.label = "Spur removal";
  spur.description = "spurious signals are removed off, on or by the device; the device does not report its state.";
  spur.type = Type::choice;
  spur.shapes_data = true;
  spur.choices = {Choice{.id = "off", .label = "Off", .tag_value = ""},
                  Choice{.id = "on", .label = "On", .tag_value = ""},
                  Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  schema.parameters.push_back(std::move(spur));

  auto ref_level = real("ref_level", "Reference level", "the top of the display's level axis.", "dBm", "spectrum.ref_level",
                        false);
  schema.parameters.push_back(std::move(ref_level));
  auto display_range =
      real("display.range", "Display range", "the level span from the reference level down.", "dB", "spectrum.display_range",
           false);
  display_range.ranges = {Range{.min = min_display_range_db, .max = max_display_range_db, .step = 0}};
  schema.parameters.push_back(std::move(display_range));

  auto enbw = real(
      "enbw_ratio", "ENBW ratio", "equivalent noise bandwidth divided by RBW; the Gaussian 1.065 is assumed.", "", "spectrum.enbw_ratio", false);
  enbw.access = Access::read;
  enbw.allowed = {enbw_ratio};
  schema.parameters.push_back(std::move(enbw));

  auto battery = real("battery", "Battery", "the battery voltage.", "V", "", false);
  battery.access = Access::read;
  schema.parameters.push_back(std::move(battery));

  Parameter status;
  status.id = "status";
  status.label = "Status";
  status.description = "the device's status line.";
  status.type = Type::text;
  status.access = Access::read;
  schema.parameters.push_back(std::move(status));

  Parameter continuous;
  continuous.id = "continuous";
  continuous.label = "Continuous";
  continuous.description = "scans run while watched; off: acquire scans only when armed.";
  continuous.type = Type::boolean;
  continuous.tag = "spectrum.continuous";
  schema.parameters.push_back(std::move(continuous));

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one scan; its frame arrives from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));

  return schema;
}

// The readable ids in schema order; read({}) answers all of them (§4.2).
std::vector<Id> readable_ids(Schema const &schema) {
  std::vector<Id> ids;
  for (Parameter const &parameter : schema.parameters) {
    if (parameter.access != Access::write) {
      ids.push_back(parameter.id);
    }
  }
  return ids;
}

const Parameter *find_parameter(Schema const &schema, Id const &id) {
  const auto entry = std::ranges::find(schema.parameters, id, &Parameter::id);
  return entry == schema.parameters.end() ? nullptr : &*entry;
}

} // namespace rfbench::plugins::tinysa