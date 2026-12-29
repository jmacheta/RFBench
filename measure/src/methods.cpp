// The table of measurements: what each one takes, shows and needs.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr Field number(std::string_view id, std::string_view label, std::string_view unit) { return {.id = id, .label = label, .unit = unit}; }

constexpr Field optional(Field field) {
  field.optional = true;
  return field;
}

constexpr Field with_default(Field field, double value) {
  field.value = value;
  return field;
}

constexpr Field at_least(Field field, double min) {
  field.min = min;
  return field;
}

constexpr Field above(Field field, double limit) {
  field.above = limit;
  return field;
}

constexpr Field placed(Field field, double place) {
  field.default_at = place;
  return field;
}

constexpr Field wide(Field field, double share) {
  field.default_width = share;
  return field;
}

constexpr Field role(Field field, std::string_view name) {
  field.role = name;
  return field;
}

constexpr Field when(Field field, std::string_view other, std::string_view value) {
  field.when_field = other;
  field.when_value = value;
  return field;
}

template <std::size_t N> constexpr Field choice(std::string_view id, std::string_view label, std::array<Option, N> const &options) {
  return {.id = id, .label = label, .kind = FieldKind::choice, .choice = options.front().value, .options = options.data(), .option_count = N};
}

constexpr Field count(std::string_view id, std::string_view label, double min, double max, double value) {
  return {.id = id, .label = label, .kind = FieldKind::integer, .min = min, .max = max, .value = value};
}

struct Rows {
  std::size_t min = 0;
  std::size_t max = 0;
  std::string_view defaults;
};

template <std::size_t N> constexpr Field table(std::string_view id, std::string_view label, std::array<Field, N> const &columns, Rows rows) {
  return {.id = id,
          .label = label,
          .kind = FieldKind::table,
          .columns = columns.data(),
          .column_count = N,
          .min_rows = rows.min,
          .max_rows = rows.max,
          .default_rows = rows.defaults};
}

constexpr std::array<Option, 2> obw_modes{{{.value = "percent", .label = "Percent"}, {.value = "db_down", .label = "dB down"}}};
constexpr std::array<Option, 2> aclr_units{{{.value = "dBc", .label = "dBc"}, {.value = "abs", .label = "Level"}}};
constexpr std::array<Option, 2> noise_sides{{{.value = "both", .label = "Both"}, {.value = "better", .label = "Better"}}};
constexpr std::array<Option, 2> references{{{.value = "channel_power", .label = "Channel power"}, {.value = "peak", .label = "Peak"}}};
constexpr std::array<Option, 3> spur_from{
    {{.value = "zero", .label = "Zero"}, {.value = "carrier", .label = "Carrier"}, {.value = "width", .label = "Channel widths"}}};
constexpr std::array<Option, 3> mask_from{
    {{.value = "carrier", .label = "Carrier"}, {.value = "width", .label = "Channel widths"}, {.value = "zero", .label = "Zero"}}};
constexpr std::array<Option, 3> sides{
    {{.value = "both", .label = "Both"}, {.value = "lower", .label = "Lower"}, {.value = "upper", .label = "Upper"}}};
constexpr std::array<Option, 2> limit_units{{{.value = "abs", .label = "Level"}, {.value = "dBc", .label = "dBc"}}};
constexpr std::array<Option, 2> mask_units{{{.value = "dBc", .label = "dBc"}, {.value = "abs", .label = "Level"}}};

constexpr Field window_start = role(placed(number("start", "Start", "x"), 0.4), "window_start");
constexpr Field window_stop = role(placed(number("stop", "Stop", "x"), 0.6), "window_stop");

constexpr std::array channel_power_fields{window_start, window_stop, optional(number("limit", "Limit", "level"))};

constexpr std::array adjacent_columns{wide(number("offset", "Offset", "x"), 0.2), wide(above(number("bandwidth", "Bandwidth", "x"), 0), 0.2),
                                      optional(number("limit", "Limit", "level")), choice("unit", "Unit", aclr_units)};
constexpr std::array aclr_fields{
    window_start, window_stop,
    table("adjacent", "Adjacent channels", adjacent_columns,
          {.min = 1, .max = 4, .defaults = R"([{"offset":{"default_width":0.2},"bandwidth":{"default_width":0.2},"unit":{"default":"dBc"}}])"})};

constexpr std::array obw_fields{
    choice("mode", "Mode", obw_modes),
    when(with_default(Field{.id = "percent", .label = "Percent", .unit = "percent", .min = 0, .max = 100}, 99), "mode", "percent"),
    when(with_default(above(number("db_down", "dB down", "db"), 0), 3), "mode", "db_down"), optional(above(number("limit", "Limit", "x"), 0))};

constexpr std::array cnr_fields{window_start, window_stop, wide(number("noise_offset", "Noise offset", "x"), 0.2),
                                wide(above(number("noise_bandwidth", "Noise bandwidth", "x"), 0), 0.2)};

constexpr Field search_window = with_default(at_least(number("window", "Window", "x"), 0), 0);
constexpr std::array harmonics_fields{role(optional(number("fundamental", "Fundamental", "x")), "carrier"), count("count", "Count", 2, 10, 5),
                                      search_window};
constexpr std::array toi_fields{optional(number("tone1", "Tone 1", "x")), optional(number("tone2", "Tone 2", "x")), search_window};
constexpr std::array peak_fields{count("peaks", "Peaks", 1, 100, 10), optional(number("threshold", "Threshold", "level"))};

constexpr std::array offset_columns{above(number("offset", "Offset", "hz"), 0), optional(number("limit", "Limit", "db"))};
constexpr std::array phase_noise_fields{
    role(optional(number("carrier", "Carrier", "x")), "carrier"),
    table("offsets", "Offsets", offset_columns,
          {.min = 0,
           .max = 16,
           .defaults = R"([{"offset":{"default":1000}},{"offset":{"default":10000}},{"offset":{"default":100000}},{"offset":{"default":1000000}}])"}),
    choice("sides", "Sidebands", noise_sides), optional(at_least(number("int_start", "Jitter from", "x"), 0)),
    optional(at_least(number("int_stop", "Jitter to", "x"), 0))};

/** The columns of a Limit. */
template <std::size_t N> constexpr auto limit_columns(std::array<Option, N> const &from, Field start, Field stop, Field level, Field unit) {
  return std::array{start,
                    stop,
                    choice("from", "From", from),
                    choice("side", "Side", sides),
                    level,
                    optional(number("level_stop", "Limit at stop", "level")),
                    unit,
                    optional(above(number("bandwidth", "Bandwidth", "x"), 0))};
}

constexpr auto mask_columns = limit_columns(mask_from, wide(number("start", "Start", "x"), 0.12), wide(number("stop", "Stop", "x"), 0.25),
                                            number("level", "Limit", "level"), choice("unit", "Unit", mask_units));
constexpr std::array sem_fields{
    window_start, window_stop, choice("reference", "Reference", references),
    table("segments", "Segments", mask_columns,
          {.min = 1,
           .max = 16,
           .defaults = R"([{"start":{"default_width":0.12},"stop":{"default_width":0.25},"level":{"default":-30},"from":{"default":"carrier"},)"
                       R"("unit":{"default":"dBc"}},{"start":{"default_width":0.25},"stop":{"default_width":0.45},"level":{"default":-40},)"
                       R"("from":{"default":"carrier"},"unit":{"default":"dBc"}}])"})};

constexpr auto range_limits = limit_columns(spur_from, placed(number("start", "Start", "x"), 0), placed(number("stop", "Stop", "x"), 1),
                                            number("level", "Limit", "level"), choice("unit", "Unit", limit_units));
// The last three are read by spurious.run alone.
constexpr auto range_columns = [] {
  std::array<Field, range_limits.size() + 3> out{};
  std::ranges::copy(range_limits, out.begin());
  out[range_limits.size()] = optional(number("rbw", "RBW", "hz"));
  out[range_limits.size() + 1] = optional(number("ref_level", "Reference level", "level"));
  out[range_limits.size() + 2] = optional(number("attenuation", "Attenuation", "db"));
  return out;
}();
constexpr std::array spurious_fields{
    role(optional(number("carrier", "Carrier", "x")), "carrier"),
    optional(at_least(number("width", "Channel width", "x"), 0)),
    optional(wide(at_least(number("exclude", "Exclude ±", "x"), 0), 0.05)),
    with_default(at_least(number("margin", "List within", "db"), 0), 6),
    count("peaks", "Count", 1, 100, 10),
    table("ranges", "Ranges", range_columns,
          {.min = 1, .max = 16, .defaults = R"([{"start":{"default_at":0},"stop":{"default_at":1},"level":{"default":-40}}])"})};

constexpr std::array burst_fields{with_default(at_least(number("db", "Threshold", "db"), 0), 3), optional(number("threshold", "Level", "level"))};
constexpr std::array gate_fields{optional(number("gate_start", "Start", "s")), optional(number("gate_stop", "Stop", "s"))};
constexpr std::array cable_fields{window_start, window_stop, optional(above(number("length", "Length", "m"), 0))};
constexpr std::array compression_fields{with_default(above(number("drop", "Gain drop", "db"), 0), 1)};
constexpr std::array noise_figure_fields{
    role(placed(number("start", "Start", "x"), 0.1), "window_start"), role(placed(number("stop", "Stop", "x"), 0.9), "window_stop"),
    with_default(number("gain", "Gain in front", "db"), 0), optional(at_least(number("receiver_nf", "Receiver's own", "db"), 0))};
constexpr std::array filter_fields{with_default(above(number("db_down", "Edges at", "db"), 0), 3)};

// A row of a result before it has a value. "level" and "x" stand for the channel's and the frame's x unit.
Row row(std::string id, std::string label, std::string unit) { return {.id = std::move(id), .label = std::move(label), .unit = std::move(unit)}; }

std::vector<Row> limit_row(std::vector<Row> rows, MeasurementSpec const &spec, std::string_view unit) {
  if(optional_field(spec, "limit").has_value()) {
    rows.push_back(row("limit", "Limit", std::string{unit}));
  }
  return rows;
}

std::vector<Row> channel_power_rows(MeasurementSpec const &spec) { return limit_row({row("density", "Density", "density")}, spec, "level"); }

std::vector<Row> aclr_rows(MeasurementSpec const &spec) {
  std::vector<Row> out{row("channel_power", "Channel power", "level")};
  auto const bands = spec.fields.value("adjacent", nlohmann::json::array()).size();
  for(std::size_t band = 1; band <= bands; ++band) {
    for(auto const *side : {"lower", "upper"}) {
      out.push_back(row(std::format("a{}_{}", band, side), std::format("A{} {}", band, side), "level"));
      out.push_back(row(std::format("a{}_{}_rel", band, side), std::format("A{} {} rel", band, side), "dBc"));
    }
  }
  return out;
}

std::vector<Row> obw_rows(MeasurementSpec const &spec) {
  return limit_row({row("lower", "Lower", "x"), row("upper", "Upper", "x"), row("centre", "Center", "x"), row("offset", "Center offset", "x")}, spec,
                   "x");
}

std::vector<Row> cnr_rows(MeasurementSpec const & /*spec*/) {
  return {row("carrier", "Carrier", "level"), row("noise", "Noise power", "level"), row("density", "Noise density", "density"),
          row("cn0", "C/N0", "dB")};
}

std::vector<Row> harmonics_rows(MeasurementSpec const &spec) {
  std::vector<Row> out{row("f0", "f0", "level")};
  auto const harmonics = static_cast<std::uint32_t>(number_of_field(spec, "count"));
  for(std::uint32_t n = min_harmonics; n <= harmonics; ++n) {
    out.push_back(row(std::format("h{}", n), std::format("H{}", n), "dBc"));
  }
  out.push_back(row("thd_percent", "THD", "%"));
  out.push_back(row("thd_db", "THD", "dB"));
  return out;
}

std::vector<Row> toi_rows(MeasurementSpec const & /*spec*/) {
  return {row("tone1", "Tone 1", "level"),        row("tone2", "Tone 2", "level"),        row("im3_lower", "IM3 lower", "level"),
          row("im3_upper", "IM3 upper", "level"), row("toi_lower", "TOI lower", "level"), row("toi_upper", "TOI upper", "level")};
}

std::vector<Row> numbered(std::vector<Row> out, std::string_view id, std::string_view label, std::size_t places) {
  for(std::size_t place = 1; place <= places; ++place) {
    auto one = row(std::format("{}{}", id, place), std::format("{}{}", label, place), "level");
    one.quiet = true;
    out.push_back(std::move(one));
  }
  return out;
}

std::vector<Row> peak_rows(MeasurementSpec const &spec) {
  return numbered({row("threshold", "Threshold", "level")}, "p", "P", static_cast<std::size_t>(number_of_field(spec, "peaks")));
}

std::vector<Row> phase_noise_rows(MeasurementSpec const &spec) {
  std::vector<Row> out;
  bool limited = false;
  std::size_t place = 0;
  for(auto const &[offset, limit] : noise_offsets(spec)) {
    auto one = row(std::format("offset{}", ++place), "L(f)", "dBc/Hz");
    one.x = offset;
    one.x_unit = "Hz";
    one.limit = limit;
    limited = limited || limit.has_value();
    out.push_back(std::move(one));
  }
  if(limited) {
    out.push_back(row("worst", "Worst margin", "dB"));
  }
  for(auto &&one : {row("carrier", "Carrier", "level"), row("jitter_deg", "RMS jitter", "°"), row("jitter_s", "RMS jitter", "s"),
                    row("int_start", "Integrated from", "Hz"), row("int_stop", "Integrated to", "Hz")}) {
    out.push_back(one);
  }
  return out;
}

std::vector<Row> sem_rows(MeasurementSpec const &spec) {
  std::vector<Row> out{row("reference", "Reference", "level")};
  for(std::size_t place = 1; place <= limits_of(spec, "segments").size(); ++place) {
    out.push_back(row(std::format("segment{}", place), std::format("Segment {}", place), "level"));
  }
  return out;
}

std::vector<Row> spurious_rows(MeasurementSpec const &spec) {
  std::vector<Row> out{row("carrier", "Carrier", "level")};
  for(std::size_t place = 1; place <= limits_of(spec, "ranges").size(); ++place) {
    out.push_back(row(std::format("range{}", place), std::format("Range {}", place), "level"));
  }
  out.push_back(row("found", "Found", ""));
  return numbered(std::move(out), "spur", "Spur ", static_cast<std::size_t>(number_of_field(spec, "peaks")));
}

std::vector<Row> burst_rows(MeasurementSpec const & /*spec*/) {
  return {row("threshold", "Threshold", "level"),
          row("off_level", "Off level", "level"),
          row("rise", "Rise", "x"),
          row("fall", "Fall", "x"),
          row("width", "Width", "x"),
          row("period", "Period", "x"),
          row("frequency", "Rep. frequency", "Hz"),
          row("duty_cycle", "Duty cycle", "%")};
}

std::vector<Row> gate_rows(MeasurementSpec const & /*spec*/) { return {row("peak", "Peak", "level"), row("min", "Min", "level")}; }

std::vector<Row> am_rows(MeasurementSpec const & /*spec*/) {
  return {row("frequency", "Modulation frequency", "Hz"), row("vmax", "Vmax", "level"), row("vmin", "Vmin", "level")};
}

std::vector<Row> noise_figure_rows(MeasurementSpec const & /*spec*/) { return {row("density", "Noise", "dBm/Hz")}; }

std::vector<Row> filter_rows(MeasurementSpec const & /*spec*/) {
  return {row("lower", "Lower", "x"), row("upper", "Upper", "x"), row("centre", "Center", "x"), row("quality", "Q", ""),
          row("loss", "Insertion loss", "dB")};
}

std::vector<Row> compression_rows(MeasurementSpec const & /*spec*/) { return {row("gain", "Gain", "dB"), row("level_out", "Output", "dBm")}; }

std::vector<Row> cable_rows(MeasurementSpec const &spec) {
  std::vector<Row> out{row("start_loss", "Loss at start", "dB"), row("stop_loss", "Loss at stop", "dB")};
  if(optional_field(spec, "length").has_value()) {
    out.push_back(row("per_metre", "Loss per metre", "dB/m"));
  }
  return out;
}

std::optional<std::string> check_window(MeasurementSpec const &spec) {
  if(number_of_field(spec, "start") > number_of_field(spec, "stop")) {
    return "measurement: the channel's start is above its stop";
  }
  return std::nullopt;
}

std::optional<std::string> check_cnr(MeasurementSpec const &spec) {
  if(auto why = check_window(spec); why.has_value()) {
    return why;
  }
  double const centre = ((number_of_field(spec, "start") + number_of_field(spec, "stop")) / 2) + number_of_field(spec, "noise_offset");
  double const half = number_of_field(spec, "noise_bandwidth") / 2;
  if(centre + half > number_of_field(spec, "start") && centre - half < number_of_field(spec, "stop")) {
    return "measurement: the noise band overlaps the carrier";
  }
  return std::nullopt;
}

std::optional<std::string> check_toi(MeasurementSpec const &spec) {
  if(optional_field(spec, "tone1").has_value() != optional_field(spec, "tone2").has_value()) {
    return "measurement: toi needs both tones or none";
  }
  return std::nullopt;
}

std::optional<std::string> check_phase_noise(MeasurementSpec const &spec) {
  auto const stop = optional_field(spec, "int_stop");
  if(stop.has_value() && !(*stop > optional_field(spec, "int_start").value_or(0))) {
    return "measurement: int_stop is not above int_start";
  }
  return std::nullopt;
}

/** `width` is the channel width a limit in widths has, 0: none. */
std::optional<std::string> check_limit_rows(MeasurementSpec const &spec, std::string_view id, double width) {
  std::size_t place = 0;
  for(Limit const &limit : limits_of(spec, id)) {
    std::string const name = std::format("measurement: {} {}: ", id, ++place);
    if(!(limit.stop > limit.start)) {
      return name + "start is not below stop";
    }
    if(limit.from != "zero" && limit.start < 0) {
      return name + "a distance from the carrier is below 0";
    }
    if(limit.from == "zero" && limit.side != "both") {
      return name + "a side needs a distance from the carrier";
    }
    if(limit.from == "width" && !(width > 0)) {
      return name + "channel widths need the channel width";
    }
  }
  return std::nullopt;
}

std::optional<std::string> check_sem(MeasurementSpec const &spec) {
  if(auto why = check_window(spec); why.has_value()) {
    return why;
  }
  return check_limit_rows(spec, "segments", number_of_field(spec, "stop") - number_of_field(spec, "start"));
}

std::optional<std::string> check_spurious(MeasurementSpec const &spec) { return check_limit_rows(spec, "ranges", number_of_field(spec, "width")); }

template <std::size_t N> constexpr Method with_fields(Method method, std::array<Field, N> const &fields) {
  method.fields = fields.data();
  method.field_count = N;
  return method;
}

constexpr std::array methods{
    with_fields({.id = "channel_power",
                 .label = "Channel power",
                 .headline = "Channel power",
                 .group = "measure",
                 .data = "spectrum",
                 .power_50ohm = true,
                 .noise_bandwidth = true,
                 .reads = reads_window,
                 .rows = channel_power_rows,
                 .check = check_window,
                 .run = run_channel_power},
                channel_power_fields),
    with_fields({.id = "aclr",
                 .label = "ACLR",
                 .headline = "ACLR",
                 .group = "measure",
                 .data = "spectrum",
                 .power_50ohm = true,
                 .noise_bandwidth = true,
                 .reads = reads_aclr,
                 .rows = aclr_rows,
                 .check = check_window,
                 .run = run_aclr},
                aclr_fields),
    with_fields({.id = "obw", .label = "OBW", .headline = "OBW", .group = "measure", .data = "spectrum", .rows = obw_rows, .run = run_obw},
                obw_fields),
    with_fields({.id = "cnr",
                 .label = "CNR",
                 .headline = "C/N",
                 .group = "measure",
                 .data = "spectrum",
                 .power_50ohm = true,
                 .noise_bandwidth = true,
                 .reads = reads_cnr,
                 .rows = cnr_rows,
                 .check = check_cnr,
                 .run = run_cnr},
                cnr_fields),
    with_fields({.id = "harmonics",
                 .label = "Harmonics",
                 .headline = "Harmonics",
                 .group = "measure",
                 .data = "spectrum",
                 .average = true,
                 .skips_gaps = true,
                 .rows = harmonics_rows,
                 .run = run_harmonics},
                harmonics_fields),
    with_fields({.id = "toi",
                 .label = "TOI",
                 .headline = "TOI",
                 .group = "measure",
                 .data = "spectrum",
                 .average = true,
                 .power_50ohm = true,
                 .skips_gaps = true,
                 .rows = toi_rows,
                 .check = check_toi,
                 .run = run_toi},
                toi_fields),
    with_fields({.id = "peak_table",
                 .label = "Peak table",
                 .headline = "Peaks",
                 .group = "measure",
                 .data = "spectrum",
                 .average = true,
                 .skips_gaps = true,
                 .rows = peak_rows,
                 .run = run_peak_table},
                peak_fields),
    with_fields({.id = "phase_noise",
                 .label = "Phase noise",
                 .headline = "Phase noise",
                 .group = "measure",
                 .data = "spectrum",
                 .rows = phase_noise_rows,
                 .check = check_phase_noise,
                 .run = run_phase_noise},
                phase_noise_fields),
    with_fields({.id = "noise_figure",
                 .label = "Noise figure",
                 .headline = "Noise figure",
                 .group = "measure",
                 .data = "spectrum",
                 .noise_bandwidth = true,
                 .reads = reads_window,
                 .rows = noise_figure_rows,
                 .check = check_window,
                 .run = run_noise_figure},
                noise_figure_fields),
    with_fields({.id = "sem",
                 .label = "Emission mask",
                 .headline = "Mask margin",
                 .group = "standards",
                 .data = "spectrum",
                 .power_50ohm = true,
                 .rows = sem_rows,
                 .check = check_sem,
                 .run = run_sem},
                sem_fields),
    with_fields({.id = "spurious",
                 .label = "Spurious",
                 .headline = "Spur margin",
                 .group = "standards",
                 .data = "spectrum",
                 .skips_gaps = true,
                 .rows = spurious_rows,
                 .check = check_spurious,
                 .run = run_spurious},
                spurious_fields),
    with_fields({.id = "filter",
                 .label = "Filter",
                 .headline = "Filter",
                 .group = "measure",
                 .data = "sparam",
                 .channels = true,
                 .rows = filter_rows,
                 .run = run_filter},
                filter_fields),
    with_fields({.id = "compression",
                 .label = "Compression",
                 .headline = "Compression",
                 .group = "measure",
                 .data = "sparam_power",
                 .channels = true,
                 .rows = compression_rows,
                 .run = run_compression},
                compression_fields),
    with_fields({.id = "cable_loss",
                 .label = "Cable loss",
                 .headline = "Cable loss",
                 .group = "measure",
                 .data = "sparam",
                 .channels = true,
                 .rows = cable_rows,
                 .check = check_window,
                 .run = run_cable_loss},
                cable_fields),
    with_fields({.id = "burst", .label = "Burst", .headline = "Burst", .group = "measure", .data = "zero_span", .rows = burst_rows, .run = run_burst},
                burst_fields),
    with_fields({.id = "gate",
                 .label = "Gate",
                 .headline = "Gate",
                 .group = "measure",
                 .data = "zero_span",
                 .power_50ohm = true,
                 .reads = reads_gate,
                 .rows = gate_rows,
                 .run = run_gate},
                gate_fields),
    Method{.id = "am", .label = "AM depth", .headline = "AM depth", .group = "measure", .data = "zero_span", .rows = am_rows, .run = run_am},
};

Field const *field_of(std::span<Field const> fields, std::string_view id) {
  auto const found = std::ranges::find(fields, id, &Field::id);
  return found == fields.end() ? nullptr : std::to_address(found);
}

std::string range_refusal(Field const &field) {
  if(field.min.has_value() && field.max.has_value()) {
    return std::format("is not within {:g}-{:g}", *field.min, *field.max);
  }
  if(field.above.has_value()) {
    return std::format("is not above {:g}", *field.above);
  }
  return std::format("is not a number of at least {:g}", field.min.value_or(0));
}

/** `value` is nullptr when absent: the default, which is an option. */
std::optional<std::string> check_choice(Field const &field, nlohmann::json const *value) {
  if(value == nullptr) {
    return std::nullopt;
  }
  std::string const chosen = value->is_string() ? value->get<std::string>() : std::string{};
  std::span<Option const> const options{field.options, field.option_count};
  if(std::ranges::find(options, chosen, &Option::value) != options.end()) {
    return std::nullopt;
  }
  std::string names = "is not ";
  for(Option const &option : options) {
    if(&option != options.data()) {
      names += " or ";
    }
    names += option.value;
  }
  return names;
}

/** Why a value is refused; `value` is nullptr when absent. Not for a table. */
std::optional<std::string> check_value(Field const &field, nlohmann::json const *value) {
  bool const absent = value == nullptr || (value->is_null() && field.optional);
  if(absent && field.optional) {
    return std::nullopt;
  }
  if(field.kind == FieldKind::choice) {
    return check_choice(field, value);
  }
  bool const integer = field.kind == FieldKind::integer;
  if(!absent && !(integer ? value->is_number_integer() : value->is_number())) {
    if(integer && field.min.has_value()) {
      return range_refusal(field);
    }
    return integer ? "is not an integer" : "is not a number";
  }
  double const number = absent ? field.value.value_or(0) : value->get<double>();
  if(!std::isfinite(number)) {
    return "is not a number";
  }
  if((field.min.has_value() && number < *field.min) || (field.max.has_value() && number > *field.max) ||
     (field.above.has_value() && !(number > *field.above))) {
    return range_refusal(field);
  }
  return std::nullopt;
}

std::optional<std::string> check_table(Field const &field, nlohmann::json const *rows) {
  std::span<Field const> const columns{field.columns, field.column_count};
  std::string const name{field.id};
  if(rows != nullptr && !rows->is_array()) {
    return name + " is not an array";
  }
  std::size_t const count = rows == nullptr ? 0 : rows->size();
  if(count < field.min_rows || count > field.max_rows) {
    return std::format("{} needs {} to {} rows", name, field.min_rows, field.max_rows);
  }
  for(std::size_t place = 0; place < count; ++place) {
    nlohmann::json const &entry = (*rows)[place];
    std::string const where = std::format("{} {}: ", name, place + 1);
    if(!entry.is_object()) {
      return where + "is not an object";
    }
    for(auto const &[key, value] : entry.items()) {
      if(field_of(columns, key) == nullptr) {
        return std::string{where}.append("unknown field ").append(key);
      }
    }
    for(Field const &column : columns) {
      auto const found = entry.find(column.id);
      if(found == entry.end() && !column.optional && column.kind != FieldKind::choice && !column.value.has_value()) {
        return where + std::string{column.id} + " is missing";
      }
      if(auto const why = check_value(column, found == entry.end() ? nullptr : &*found); why.has_value()) {
        return where + std::string{column.id} + " " + *why;
      }
    }
  }
  return std::nullopt;
}

std::string refusal_of_id() {
  std::string out = "measurement is not ";
  for(std::size_t index = 0; index < methods.size(); ++index) {
    if(index > 0) {
      out += index + 1 == methods.size() ? " or " : ", ";
    }
    out += methods[index].id;
  }
  return out;
}

} // namespace

std::span<Method const> measurement_methods() { return methods; }

Method const *method_of(std::string_view id) {
  std::span<Method const> const all{methods};
  auto const found = std::ranges::find(all, id, &Method::id);
  return found == all.end() ? nullptr : std::to_address(found);
}

double Limit::level_at(double distance) const {
  if(!level_stop.has_value()) {
    return level;
  }
  return std::lerp(level, *level_stop, std::clamp((distance - start) / (stop - start), 0.0, 1.0));
}

std::optional<double> optional_field(MeasurementSpec const &spec, std::string_view id) {
  auto const found = spec.fields.find(id);
  return found != spec.fields.end() && found->is_number() ? std::optional{found->get<double>()} : std::nullopt;
}

double number_of_field(MeasurementSpec const &spec, std::string_view id) {
  if(auto const given = optional_field(spec, id); given.has_value()) {
    return *given;
  }
  Method const *const method = method_of(spec.id);
  Field const *const field = method == nullptr ? nullptr : field_of(method->described(), id);
  return field == nullptr ? 0 : field->value.value_or(0);
}

std::string choice_of_field(MeasurementSpec const &spec, std::string_view id) {
  auto const found = spec.fields.find(id);
  if(found != spec.fields.end() && found->is_string()) {
    return found->get<std::string>();
  }
  Method const *const method = method_of(spec.id);
  Field const *const field = method == nullptr ? nullptr : field_of(method->described(), id);
  return field == nullptr ? std::string{} : std::string{field->choice};
}

std::vector<Limit> limits_of(MeasurementSpec const &spec, std::string_view id) {
  std::vector<Limit> out;
  Method const *const method = method_of(spec.id);
  Field const *const table = method == nullptr ? nullptr : field_of(method->described(), id);
  auto const rows = spec.fields.find(id);
  if(table == nullptr || rows == spec.fields.end() || !rows->is_array()) {
    return out;
  }
  Field const *const from = field_of({table->columns, table->column_count}, "from");
  Field const *const unit = field_of({table->columns, table->column_count}, "unit");
  for(auto const &entry : *rows) {
    Limit limit{.start = entry.value("start", 0.0),
                .stop = entry.value("stop", 0.0),
                .from = entry.value("from", std::string{from == nullptr ? "zero" : from->choice}),
                .side = entry.value("side", std::string{"both"}),
                .level = entry.value("level", 0.0),
                .unit = entry.value("unit", std::string{unit == nullptr ? "abs" : unit->choice})};
    if(auto const found = entry.find("level_stop"); found != entry.end() && found->is_number()) {
      limit.level_stop = found->get<double>();
    }
    if(auto const found = entry.find("bandwidth"); found != entry.end() && found->is_number()) {
      limit.bandwidth = found->get<double>();
    }
    out.push_back(std::move(limit));
  }
  return out;
}

std::optional<std::string> check_measurement(MeasurementSpec const &spec) {
  Method const *const method = method_of(spec.id);
  if(method == nullptr) {
    return refusal_of_id();
  }
  if(!spec.fields.is_object()) {
    return "measurement: fields is not an object";
  }
  for(auto const &[key, value] : spec.fields.items()) {
    if(field_of(method->described(), key) == nullptr) {
      return "measurement: unknown field " + key;
    }
  }
  for(Field const &field : method->described()) {
    auto const found = spec.fields.find(field.id);
    nlohmann::json const *const value = found == spec.fields.end() ? nullptr : &*found;
    // A table no row is needed of may be left out; the others are checked as they would be read.
    if(field.kind == FieldKind::table) {
      if(auto const why = check_table(field, value); why.has_value()) {
        return "measurement: " + *why;
      }
    } else if(auto const why = check_value(field, value); why.has_value()) {
      return "measurement: " + std::string{field.id} + " " + *why;
    }
  }
  return method->check == nullptr ? std::nullopt : method->check(spec);
}

} // namespace rfbench::measure
