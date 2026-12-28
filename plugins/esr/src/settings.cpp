#include "esr_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <span>
#include <system_error>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr double min_frequency_hz = 10;
constexpr double max_attenuation_db = 75;
constexpr double attenuation_step_db = 5;

// NOLINTBEGIN(modernize-use-designated-initializers, readability-magic-numbers) tables of the manual: a row is a line of it
constexpr std::array<Token, 9> analyzer_detectors{{{"APE", "auto_peak", "Auto peak", "peak"},
                                                   {"POS", "peak", "Peak", "peak"},
                                                   {"NEG", "neg_peak", "Min peak", "neg_peak"},
                                                   {"SAMP", "sample", "Sample", "sample"},
                                                   {"RMS", "rms", "RMS", "rms"},
                                                   {"AVER", "average", "Average", "average_voltage"},
                                                   {"QPE", "quasi_peak", "Quasi-peak", "quasi_peak"},
                                                   {"CAV", "cispr_average", "CISPR average", "cispr_average"},
                                                   {"CRMS", "cispr_rms", "CISPR RMS", "cispr_rms"}}};
// In the order of the instrument's readings.
constexpr std::array<Token, 7> scan_detectors{{{"POS", "peak", "Peak", "peak"},
                                               {"NEG", "neg_peak", "Min peak", "neg_peak"},
                                               {"QPE", "quasi_peak", "Quasi-peak", "quasi_peak"},
                                               {"AVER", "average", "Average", "average_voltage"},
                                               {"CAV", "cispr_average", "CISPR average", "cispr_average"},
                                               {"RMS", "rms", "RMS", "rms"},
                                               {"CRMS", "cispr_rms", "CISPR RMS", "cispr_rms"}}};
constexpr std::array<Token, 8> final_detectors{{{"NONE", "off", "Off", ""},
                                                {"QPE", "quasi_peak", "Quasi-peak", "quasi_peak"},
                                                {"CAV", "cispr_average", "CISPR average", "cispr_average"},
                                                {"CRMS", "cispr_rms", "CISPR RMS", "cispr_rms"},
                                                {"POS", "peak", "Peak", "peak"},
                                                {"NEG", "neg_peak", "Min peak", "neg_peak"},
                                                {"AVER", "average", "Average", "average_voltage"},
                                                {"RMS", "rms", "RMS", "rms"}}};
constexpr std::array<Token, 5> trace_modes{{{"WRIT", "clear_write", "Clear/write", "clear_write"},
                                            {"MAXH", "max_hold", "Max hold", "max_hold"},
                                            {"MINH", "min_hold", "Min hold", "min_hold"},
                                            {"AVER", "average", "Average", "average"},
                                            {"VIEW", "view", "View", "vendor:view"}}};
constexpr std::array<Token, 9> units{{{"DBUV", "dBµV", "dBµV", "dBµV"},
                                      {"DBM", "dBm", "dBm", "dBm"},
                                      {"DBMV", "dBmV", "dBmV", "dBmV"},
                                      {"DBUA", "dBµA", "dBµA", "dBµA"},
                                      {"DBPW", "dBpW", "dBpW", "dBpW"},
                                      {"DBPT", "dBpT", "dBpT", "dBpT"},
                                      {"V", "V", "V", "V"},
                                      {"A", "A", "A", "A"},
                                      {"W", "W", "W", "W"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 7> other_units{{{"DBUV_M", "dBµV/m"}, // of a transducer or a bandwidth
                                                                                    {"DBUA_M", "dBµA/m"},
                                                                                    {"DBUV_MHZ", "dBµV/MHz"},
                                                                                    {"DBMV_MHZ", "dBmV/MHz"},
                                                                                    {"DBUA_MHZ", "dBµA/MHz"},
                                                                                    {"DBPW_MHZ", "dBpW/MHz"},
                                                                                    {"DBPT_MHZ", "dBpT/MHz"}}};
constexpr std::array<Token, 2> inputs{{{"INPUT1", "1", "Input 1", ""}, {"INPUT2", "2", "Input 2", ""}}};
constexpr std::array<Token, 2> couplings{{{"AC", "ac", "AC", ""}, {"DC", "dc", "DC", ""}}};
constexpr std::array<Token, 2> impedances{{{"50", "50", "50 Ω", ""}, {"75", "75", "75 Ω", ""}}};
constexpr std::array<Token, 3> references{
    {{"INT", "internal", "Internal", "internal"}, {"EXT", "external", "External", "external"}, {"EAUT", "auto", "External if present", ""}}};
constexpr std::array<Token, 5> filters{{{"NORM", "normal", "Gauss", ""},
                                        {"PULS", "cispr", "CISPR (6 dB)", ""},
                                        {"CFIL", "channel", "Channel", ""},
                                        {"RRC", "rrc", "RRC", ""},
                                        {"P5", "5_pole", "5 pole", ""}}};
constexpr std::array<Token, 2> scan_methods{{{"SCAN", "stepped", "Stepped", ""}, {"TDOM", "time_domain", "Time domain", ""}}};
constexpr std::array<Token, 2> step_modes{{{"LIN", "linear", "As in the ranges", ""}, {"AUTO", "auto", "From the RBW", ""}}};
constexpr std::array<Token, 2> peak_methods{{{"PEAK", "whole", "Whole scan", ""}, {"SUBR", "subranges", "Subranges", ""}}};
constexpr std::array<Token, 3> demodulations{{{"OFF", "off", "Off", ""}, {"AM", "am", "AM", ""}, {"FM", "fm", "FM", ""}}};
constexpr std::array<Token, 3> sweep_types{{{"AUTO", "auto", "Auto", ""}, {"SWE", "sweep", "Sweep", ""}, {"FFT", "fft", "FFT", ""}}};
constexpr std::array<Token, 4> trigger_sources{{{"IMM", "free_run", "Free run", "free_run"},
                                                {"EXT", "external", "External", "external"},
                                                {"VID", "video", "Video", "video"},
                                                {"IFP", "if_power", "IF power", "vendor:if_power"}}};
constexpr std::array<Token, 2> slopes{{{"POS", "rising", "Rising", "rising"}, {"NEG", "falling", "Falling", "falling"}}};

/** A long form is its short form and more letters. */
Token const *token_of(std::span<Token const> tokens, std::string_view reply) {
  Token const *found = nullptr;
  for(auto const &token : tokens) {
    if(!reply.starts_with(token.scpi)) {
      continue;
    }
    auto const rest = reply.substr(token.scpi.size());
    if(rest.empty()) {
      return &token;
    }
    bool const longer_word = std::ranges::all_of(rest, [](unsigned char letter) { return std::isalpha(letter) != 0; });
    if(longer_word && (found == nullptr || found->scpi.size() < token.scpi.size())) {
      found = &token;
    }
  }
  return found;
}

std::string changed_case(std::string_view text, int (*convert)(int)) {
  std::string out;
  std::ranges::transform(text, std::back_inserter(out), [convert](unsigned char letter) { return static_cast<char>(convert(letter)); });
  return out;
}

void add_common(std::vector<Setting> &list) {
  list.push_back({.id = "unit.power",
                  .command = "CALC:UNIT:POW",
                  .label = "Unit",
                  .form = Form::choice,
                  .tag = "spectrum.level_unit",
                  .shapes = true,
                  .tokens = units});
  list.push_back({.id = "input.coupling",
                  .command = "INP:COUP",
                  .label = "Coupling",
                  .form = Form::choice,
                  .group = "input",
                  .shapes = true,
                  .tokens = couplings});
  list.push_back({.id = "input.impedance",
                  .command = "INP:IMP",
                  .label = "Impedance",
                  .form = Form::choice,
                  .group = "input",
                  .shapes = true,
                  .tokens = impedances,
                  .advanced = true});
  list.push_back(
      {.id = "clock.source", .command = "ROSC:SOUR", .label = "Clock source", .form = Form::choice, .group = "setup", .tokens = references});
  list.push_back({.id = "screen.update", .command = "SYST:DISP:UPD", .label = "Update its screen", .form = Form::flag, .group = "setup"});
  list.push_back({.id = "display.range",
                  .command = "DISP:TRAC:Y",
                  .label = "Display range",
                  .unit = "dB",
                  .tag = "spectrum.display_range",
                  .range = Range{.min = 10, .max = 200, .step = 10}});
}

/** Trace 1 is always on: its detector has the plain id. */
void add_traces(std::vector<Setting> &list, std::span<Token const> detectors) {
  for(auto const trace : iota(std::size_t{1}, max_traces + 1)) {
    bool const first = trace == 1;
    std::optional<When> const when = first ? std::nullopt : std::optional{When{.id = std::format("trace[{}].enabled", trace), .value = "true"}};
    std::string const name = std::format("Trace {}", trace);
    if(!first) {
      list.push_back({.id = when->id,
                      .command = std::format("DISP:TRAC{}", trace),
                      .label = name,
                      .form = Form::flag,
                      .tag = "spectrum.trace_enabled",
                      .shapes = true});
    }
    list.push_back({.id = first ? "detector" : std::format("trace[{}].detector", trace),
                    .command = std::format("DET{}", trace),
                    .label = first ? "Detector" : name + " detector",
                    .form = Form::choice,
                    .tag = "spectrum.detector",
                    .shapes = true,
                    .tokens = detectors,
                    .when = when});
    list.push_back({.id = std::format("trace[{}].mode", trace),
                    .command = std::format("DISP:TRAC{}:MODE", trace),
                    .label = first ? "Trace mode" : name + " mode",
                    .form = Form::choice,
                    .tag = "spectrum.trace_mode",
                    .shapes = true,
                    .tokens = trace_modes,
                    .when = when});
  }
  list.push_back({.id = "trace[1].average_count",
                  .command = "SWE:COUN",
                  .label = "Sweep count",
                  .form = Form::integer,
                  .tag = "spectrum.average_count",
                  .shapes = true,
                  .range = Range{.min = 0, .max = 32767, .step = 1}});
}

std::vector<Setting> receiver_settings(double max_frequency_hz) {
  Range const frequency{.min = min_frequency_hz, .max = max_frequency_hz, .step = 0};
  Range const time{.min = 1e-5, .max = 100, .step = 0};
  Range const attenuation{.min = 0, .max = max_attenuation_db, .step = attenuation_step_db};
  std::vector<Setting> list = {
      {.id = "receiver.frequency",
       .command = "FREQ:CENT",
       .label = "Frequency",
       .unit = "Hz",
       .tag = "receiver.frequency",
       .group = "receiver",
       .range = frequency},
      {.id = "receiver.rbw", .command = "BAND", .label = "RBW", .unit = "Hz", .group = "receiver"},
      {.id = "receiver.rbw.auto", .command = "BAND:AUTO", .label = "RBW auto", .form = Form::flag, .group = "receiver", .auto_of = "receiver.rbw"},
      {.id = "receiver.filter", .command = "BAND:TYPE", .label = "Filter", .form = Form::choice, .group = "receiver", .tokens = filters},
      {.id = "receiver.time", .command = "SWE:TIME", .label = "Measurement time", .unit = "s", .group = "receiver", .range = time},
      {.id = "receiver.attenuation", .command = "INP:ATT", .label = "Attenuation", .unit = "dB", .group = "receiver", .range = attenuation},
      {.id = "receiver.attenuation.auto",
       .command = "INP:ATT:AUTO",
       .label = "Attenuation auto",
       .form = Form::flag,
       .group = "receiver",
       .auto_of = "receiver.attenuation"},
      {.id = "receiver.preamp", .command = "INP:GAIN:STAT", .label = "Preamp", .form = Form::flag, .group = "receiver"},
      {.id = "receiver.preamp.auto",
       .command = "INP:GAIN:AUTO",
       .label = "Preamp auto",
       .form = Form::flag,
       .group = "receiver",
       .auto_of = "receiver.preamp"},
      {.id = "receiver.input", .command = "INP:TYPE", .label = "Input", .form = Form::choice, .group = "receiver", .tokens = inputs},
      {.id = "receiver.demodulation", .command = "DEM", .label = "Demodulation", .form = Form::choice, .group = "receiver", .tokens = demodulations},
      {.id = "receiver.volume",
       .command = "SYST:SPE:VOL",
       .label = "Loudspeaker",
       .group = "receiver",
       .range = Range{.min = 0, .max = 1, .step = 0},
       .advanced = true},
      {.id = "scan.method",
       .command = "FREQ:MODE",
       .label = "Scan method",
       .form = Form::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = scan_methods},
      {.id = "scan.steps", .command = "SWE:SPAC", .label = "Steps", .form = Form::choice, .group = "sweep", .shapes = true, .tokens = step_modes},
      {.id = "peaks.method", .command = "CALC:PSE:METH", .label = "Search in", .form = Form::choice, .group = "peaks", .tokens = peak_methods},
      {.id = "peaks.count",
       .command = "CALC:PSE:SUBR",
       .label = "Peaks",
       .form = Form::integer,
       .group = "peaks",
       .range = Range{.min = 1, .max = 500, .step = 1},
       .when = When{.id = "peaks.method", .value = "whole"}},
      {.id = "peaks.subranges",
       .command = "CALC:PSE:SUBR",
       .label = "Subranges",
       .form = Form::integer,
       .group = "peaks",
       .range = Range{.min = 1, .max = 50, .step = 1},
       .when = When{.id = "peaks.method", .value = "subranges"}},
      {.id = "peaks.per_subrange",
       .command = "CALC:PSE:SUBR:PCO",
       .label = "Peaks in each",
       .form = Form::integer,
       .group = "peaks",
       .range = Range{.min = 1, .max = 500, .step = 1},
       .when = When{.id = "peaks.method", .value = "subranges"}},
      {.id = "peaks.excursion",
       .command = "CALC:MARK:PEXC",
       .label = "Peak excursion",
       .unit = "dB",
       .group = "peaks",
       .range = Range{.min = 0, .max = 80, .step = 0},
       .advanced = true},
      {.id = "peaks.margin",
       .command = "CALC:PSE:MARG",
       .label = "Margin to its limit line",
       .unit = "dB",
       .group = "peaks",
       .range = Range{.min = -200, .max = 200, .step = 0},
       .advanced = true},
      {.id = "final.time", .command = "FME:TIME", .label = "Final time", .unit = "s", .group = "peaks", .range = time},
  };
  add_common(list);
  list.push_back({.id = "ref_level",
                  .command = "DISP:TRAC:Y:BOTT",
                  .label = "Reference level",
                  .unit = std::string{level_unit},
                  .tag = "spectrum.ref_level",
                  .from_bottom = true});
  add_traces(list, scan_detectors);
  for(auto const trace : iota(std::size_t{1}, max_traces + 1)) {
    list.push_back({.id = std::format("final[{}].detector", trace),
                    .command = std::format("DET{}:FME", trace),
                    .label = std::format("Final detector {}", trace),
                    .form = Form::choice,
                    .group = "peaks",
                    .tokens = final_detectors,
                    .when = trace == 1 ? std::nullopt : std::optional{When{.id = std::format("trace[{}].enabled", trace), .value = "true"}}});
  }
  return list;
}

std::vector<Setting> analyzer_settings(double max_frequency_hz) {
  Range const frequency{.min = 0, .max = max_frequency_hz, .step = 0};
  std::vector<Setting> list = {
      {.id = "sweep.center", .command = "FREQ:CENT", .label = "Center", .unit = "Hz", .tag = "spectrum.center", .shapes = true, .range = frequency},
      {.id = "sweep.span", .command = "FREQ:SPAN", .label = "Span", .unit = "Hz", .tag = "spectrum.span", .shapes = true, .range = frequency},
      {.id = "sweep.start", .command = "FREQ:STAR", .label = "Start", .unit = "Hz", .tag = "spectrum.start", .shapes = true, .range = frequency},
      {.id = "sweep.stop", .command = "FREQ:STOP", .label = "Stop", .unit = "Hz", .tag = "spectrum.stop", .shapes = true, .range = frequency},
      {.id = "sweep.points",
       .command = "SWE:POIN",
       .label = "Points",
       .form = Form::integer,
       .tag = "spectrum.points",
       .shapes = true,
       .range = Range{.min = 101, .max = 32001, .step = 1}},
      {.id = "rbw", .command = "BAND", .label = "RBW", .unit = "Hz", .tag = "spectrum.rbw", .shapes = true},
      {.id = "rbw.auto", .command = "BAND:AUTO", .label = "RBW auto", .form = Form::flag, .shapes = true, .auto_of = "rbw"},
      {.id = "rbw.filter", .command = "BAND:TYPE", .label = "Filter", .form = Form::choice, .group = "bandwidth", .shapes = true, .tokens = filters},
      {.id = "vbw", .command = "BAND:VID", .label = "VBW", .unit = "Hz", .tag = "spectrum.vbw", .shapes = true},
      {.id = "vbw.auto", .command = "BAND:VID:AUTO", .label = "VBW auto", .form = Form::flag, .shapes = true, .auto_of = "vbw"},
      {.id = "ref_level",
       .command = "DISP:TRAC:Y:RLEV",
       .label = "Reference level",
       .unit = std::string{level_unit},
       .tag = "spectrum.ref_level",
       .shapes = true},
      {.id = "ref_level.offset",
       .command = "DISP:TRAC:Y:RLEV:OFFS",
       .label = "Level offset",
       .unit = "dB",
       .group = "amplitude",
       .shapes = true,
       .range = Range{.min = -200, .max = 200, .step = 0},
       .advanced = true},
      {.id = "attenuation",
       .command = "INP:ATT",
       .label = "Attenuation",
       .unit = "dB",
       .tag = "spectrum.attenuation",
       .shapes = true,
       .range = Range{.min = 0, .max = max_attenuation_db, .step = attenuation_step_db}},
      {.id = "attenuation.auto",
       .command = "INP:ATT:AUTO",
       .label = "Attenuation auto",
       .form = Form::flag,
       .shapes = true,
       .auto_of = "attenuation"},
      {.id = "preamp", .command = "INP:GAIN:STAT", .label = "Preamp", .form = Form::flag, .tag = "spectrum.preamp", .shapes = true},
      {.id = "input.select", .command = "INP:TYPE", .label = "Input", .form = Form::choice, .group = "input", .shapes = true, .tokens = inputs},
      {.id = "input.preselector", .command = "INP:PRES:STAT", .label = "Preselector", .form = Form::flag, .group = "input", .shapes = true},
      {.id = "sweep_time", .command = "SWE:TIME", .label = "Sweep time", .unit = "s", .tag = "spectrum.sweep_time", .shapes = true},
      {.id = "sweep_time.auto", .command = "SWE:TIME:AUTO", .label = "Sweep time auto", .form = Form::flag, .shapes = true, .auto_of = "sweep_time"},
      {.id = "sweep.type",
       .command = "SWE:TYPE",
       .label = "Sweep type",
       .form = Form::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = sweep_types,
       .advanced = true},
      {.id = "trigger.source",
       .command = "TRIG:SOUR",
       .label = "Trigger source",
       .form = Form::choice,
       .tag = "spectrum.trigger",
       .shapes = true,
       .tokens = trigger_sources},
      {.id = "trigger.slope",
       .command = "TRIG:SLOP",
       .label = "Trigger slope",
       .form = Form::choice,
       .tag = "spectrum.trigger",
       .shapes = true,
       .tokens = slopes},
      {.id = "trigger.level",
       .command = "TRIG:LEV:VID",
       .label = "Trigger level",
       .unit = "%",
       .tag = "spectrum.trigger",
       .shapes = true,
       .range = Range{.min = 0, .max = 100, .step = 0},
       .when = When{.id = "trigger.source", .value = "video"}},
      {.id = "trigger.level",
       .command = "TRIG:LEV",
       .label = "Trigger level",
       .unit = "V",
       .tag = "spectrum.trigger",
       .shapes = true,
       .when = When{.id = "trigger.source", .value = "external"}},
      {.id = "trigger.level",
       .command = "TRIG:LEV:IFP",
       .label = "Trigger level",
       .unit = "dBm",
       .tag = "spectrum.trigger",
       .shapes = true,
       .when = When{.id = "trigger.source", .value = "if_power"}},
  };
  add_common(list);
  add_traces(list, analyzer_detectors);
  return list;
}

// NOLINTEND(modernize-use-designated-initializers, readability-magic-numbers)

} // namespace

std::vector<Setting> settings_of(std::string_view mode, double max_frequency_hz) {
  return mode == receiver_mode ? receiver_settings(max_frequency_hz) : analyzer_settings(max_frequency_hz);
}

std::span<Token const> receiver_detectors() { return scan_detectors; }

std::optional<std::string_view> unit_symbol(std::string_view scpi) {
  auto const found = std::ranges::find(std::span{other_units}, scpi, &std::pair<std::string_view, std::string_view>::first);
  return found == std::span{other_units}.end() ? std::nullopt : std::optional{found->second};
}

std::string id_of(std::span<Token const> tokens, std::string_view reply) {
  std::string const upper = changed_case(trim(reply), std::toupper);
  Token const *const token = token_of(tokens, upper);
  return token != nullptr ? std::string{token->id} : changed_case(upper, std::tolower);
}

std::string scpi_of(std::span<Token const> tokens, std::string_view id) {
  auto const token = std::ranges::find(tokens, id, &Token::id);
  return token != tokens.end() ? std::string{token->scpi} : changed_case(id, std::toupper);
}

Result<Value> value_of(Setting const &setting, std::string_view reply) {
  reply = trim(reply);
  auto const number = parse_number(reply);
  switch(setting.form) {
  case Form::flag:
    if(reply == "ON" || reply == "OFF") {
      return Value{reply == "ON"};
    }
    if(number == 0.0 || number == 1.0) {
      return Value{number == 1.0};
    }
    break;
  case Form::choice:
    if(!reply.empty()) {
      return Value{id_of(setting.tokens, number.has_value() ? text_of(*number) : std::string{reply})};
    }
    break;
  case Form::integer:
    if(number.has_value() && std::abs(*number) < 1e15) { // NOLINT(readability-magic-numbers) whole numbers of a double
      return Value{static_cast<std::int64_t>(std::llround(*number))};
    }
    break;
  case Form::number:
    if(number.has_value()) {
      return Value{*number};
    }
    break;
  }
  return fail(Code::device_error, std::format("it answers '{}' to {}?", reply, setting.command), setting.id);
}

std::string argument_of(Setting const &setting, Value const &value) {
  if(auto const *const flag = std::get_if<bool>(&value); flag != nullptr) {
    return *flag ? "ON" : "OFF";
  }
  if(auto const *const text = std::get_if<std::string>(&value); text != nullptr) {
    return scpi_of(setting.tokens, *text);
  }
  double number = as_number(value).value_or(0);
  if(setting.range.has_value()) {
    number = std::clamp(number, setting.range->min, setting.range->max);
  }
  return text_of(setting.form == Form::integer ? std::round(number) : number);
}

std::string_view trim(std::string_view text) {
  constexpr std::string_view blanks = " \t\r\n";
  auto const first = text.find_first_not_of(blanks);
  return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  for(auto const part : std::views::split(text, separator)) {
    parts.push_back(trim(std::string_view{part.begin(), part.end()}));
  }
  return parts;
}

/** Without a leading '+'; NaN and the infinities are no numbers here. */
std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  if(text.starts_with('+')) {
    text.remove_prefix(1);
  }
  double number = 0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  if(error != std::errc{} || end != text.data() + text.size() || !std::isfinite(number)) {
    return std::nullopt;
  }
  return number;
}

std::string text_of(double number) { return std::format("{}", number); }

std::optional<std::size_t> index_in(std::string_view id, std::string_view name, std::string_view field) {
  if(!id.starts_with(name) || !id.ends_with(field) || id.size() != name.size() + field.size() + 3) {
    return std::nullopt;
  }
  char const digit = id[name.size() + 1];
  return digit >= '1' && digit <= '9' ? std::optional{static_cast<std::size_t>(digit - '0')} : std::nullopt;
}

} // namespace rfbench::plugins::esr
