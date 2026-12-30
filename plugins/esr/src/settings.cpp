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

void add_common(std::vector<Setting> &list) {
  list.push_back({.id = "unit.power",
                  .command = "CALC:UNIT:POW",
                  .label = "Unit",
                  .type = Type::choice,
                  .tag = "spectrum.level_unit",
                  .shapes = true,
                  .tokens = units});
  list.push_back({.id = "input.coupling",
                  .command = "INP:COUP",
                  .label = "Coupling",
                  .type = Type::choice,
                  .group = "input",
                  .shapes = true,
                  .tokens = couplings});
  list.push_back({.id = "input.impedance",
                  .command = "INP:IMP",
                  .label = "Impedance",
                  .type = Type::choice,
                  .group = "input",
                  .shapes = true,
                  .tokens = impedances,
                  .advanced = true});
  list.push_back(
      {.id = "clock.source", .command = "ROSC:SOUR", .label = "Clock source", .type = Type::choice, .group = "setup", .tokens = references});
  list.push_back({.id = "screen.update", .command = "SYST:DISP:UPD", .label = "Update its screen", .type = Type::boolean, .group = "setup"});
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
                      .type = Type::boolean,
                      .tag = "spectrum.trace_enabled",
                      .shapes = true});
    }
    list.push_back({.id = first ? "detector" : std::format("trace[{}].detector", trace),
                    .command = std::format("DET{}", trace),
                    .label = first ? "Detector" : name + " detector",
                    .type = Type::choice,
                    .tag = "spectrum.detector",
                    .shapes = true,
                    .tokens = detectors,
                    .when = when});
    list.push_back({.id = std::format("trace[{}].mode", trace),
                    .command = std::format("DISP:TRAC{}:MODE", trace),
                    .label = first ? "Trace mode" : name + " mode",
                    .type = Type::choice,
                    .tag = "spectrum.trace_mode",
                    .shapes = true,
                    .tokens = trace_modes,
                    .when = when});
  }
  list.push_back({.id = "trace[1].average_count",
                  .command = "SWE:COUN",
                  .label = "Sweep count",
                  .type = Type::integer,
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
      {.id = "receiver.rbw.auto", .command = "BAND:AUTO", .label = "RBW auto", .type = Type::boolean, .group = "receiver", .auto_of = "receiver.rbw"},
      {.id = "receiver.filter", .command = "BAND:TYPE", .label = "Filter", .type = Type::choice, .group = "receiver", .tokens = filters},
      {.id = "receiver.time", .command = "SWE:TIME", .label = "Measurement time", .unit = "s", .group = "receiver", .range = time},
      {.id = "receiver.attenuation", .command = "INP:ATT", .label = "Attenuation", .unit = "dB", .group = "receiver", .range = attenuation},
      {.id = "receiver.attenuation.auto",
       .command = "INP:ATT:AUTO",
       .label = "Attenuation auto",
       .type = Type::boolean,
       .group = "receiver",
       .auto_of = "receiver.attenuation"},
      {.id = "receiver.preamp", .command = "INP:GAIN:STAT", .label = "Preamp", .type = Type::boolean, .group = "receiver"},
      {.id = "receiver.preamp.auto",
       .command = "INP:GAIN:AUTO",
       .label = "Preamp auto",
       .type = Type::boolean,
       .group = "receiver",
       .auto_of = "receiver.preamp"},
      {.id = "receiver.input", .command = "INP:TYPE", .label = "Input", .type = Type::choice, .group = "receiver", .tokens = inputs},
      {.id = "receiver.demodulation", .command = "DEM", .label = "Demodulation", .type = Type::choice, .group = "receiver", .tokens = demodulations},
      {.id = "receiver.volume",
       .command = "SYST:SPE:VOL",
       .label = "Loudspeaker",
       .group = "receiver",
       .range = Range{.min = 0, .max = 1, .step = 0},
       .advanced = true},
      {.id = "scan.method",
       .command = "FREQ:MODE",
       .label = "Scan method",
       .type = Type::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = scan_methods},
      {.id = "scan.steps", .command = "SWE:SPAC", .label = "Steps", .type = Type::choice, .group = "sweep", .shapes = true, .tokens = step_modes},
      {.id = "peaks.method", .command = "CALC:PSE:METH", .label = "Search in", .type = Type::choice, .group = "peaks", .tokens = peak_methods},
      {.id = "peaks.count",
       .command = "CALC:PSE:SUBR",
       .label = "Peaks",
       .type = Type::integer,
       .group = "peaks",
       .range = Range{.min = 1, .max = 500, .step = 1},
       .when = When{.id = "peaks.method", .value = "whole"}},
      {.id = "peaks.subranges",
       .command = "CALC:PSE:SUBR",
       .label = "Subranges",
       .type = Type::integer,
       .group = "peaks",
       .range = Range{.min = 1, .max = 50, .step = 1},
       .when = When{.id = "peaks.method", .value = "subranges"}},
      {.id = "peaks.per_subrange",
       .command = "CALC:PSE:SUBR:PCO",
       .label = "Peaks in each",
       .type = Type::integer,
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
                    .type = Type::choice,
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
       .type = Type::integer,
       .tag = "spectrum.points",
       .shapes = true,
       .range = Range{.min = 101, .max = 32001, .step = 1}},
      {.id = "rbw", .command = "BAND", .label = "RBW", .unit = "Hz", .tag = "spectrum.rbw", .shapes = true},
      {.id = "rbw.auto", .command = "BAND:AUTO", .label = "RBW auto", .type = Type::boolean, .shapes = true, .auto_of = "rbw"},
      {.id = "rbw.filter", .command = "BAND:TYPE", .label = "Filter", .type = Type::choice, .group = "bandwidth", .shapes = true, .tokens = filters},
      {.id = "vbw", .command = "BAND:VID", .label = "VBW", .unit = "Hz", .tag = "spectrum.vbw", .shapes = true},
      {.id = "vbw.auto", .command = "BAND:VID:AUTO", .label = "VBW auto", .type = Type::boolean, .shapes = true, .auto_of = "vbw"},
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
       .type = Type::boolean,
       .shapes = true,
       .auto_of = "attenuation"},
      {.id = "preamp", .command = "INP:GAIN:STAT", .label = "Preamp", .type = Type::boolean, .tag = "spectrum.preamp", .shapes = true},
      {.id = "input.select", .command = "INP:TYPE", .label = "Input", .type = Type::choice, .group = "input", .shapes = true, .tokens = inputs},
      {.id = "input.preselector", .command = "INP:PRES:STAT", .label = "Preselector", .type = Type::boolean, .group = "input", .shapes = true},
      {.id = "sweep_time", .command = "SWE:TIME", .label = "Sweep time", .unit = "s", .tag = "spectrum.sweep_time", .shapes = true},
      {.id = "sweep_time.auto",
       .command = "SWE:TIME:AUTO",
       .label = "Sweep time auto",
       .type = Type::boolean,
       .shapes = true,
       .auto_of = "sweep_time"},
      {.id = "sweep.type",
       .command = "SWE:TYPE",
       .label = "Sweep type",
       .type = Type::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = sweep_types,
       .advanced = true},
      {.id = "trigger.source",
       .command = "TRIG:SOUR",
       .label = "Trigger source",
       .type = Type::choice,
       .tag = "spectrum.trigger",
       .shapes = true,
       .tokens = trigger_sources},
      {.id = "trigger.slope",
       .command = "TRIG:SLOP",
       .label = "Trigger slope",
       .type = Type::choice,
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

std::optional<std::size_t> index_in(std::string_view id, std::string_view name, std::string_view field) {
  if(!id.starts_with(name) || !id.ends_with(field) || id.size() != name.size() + field.size() + 3) {
    return std::nullopt;
  }
  char const digit = id[name.size() + 1];
  return digit >= '1' && digit <= '9' ? std::optional{static_cast<std::size_t>(digit - '0')} : std::nullopt;
}

} // namespace rfbench::plugins::esr
