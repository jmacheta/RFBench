#include "siglent_internal.hpp"

#include <array>
#include <format>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

// NOLINTBEGIN(modernize-use-designated-initializers, readability-magic-numbers) tables of the manual: a row is a line of it
constexpr std::array<Token, 6> units{{{"DBMV", "dBmV", "dBmV", "dBmV"},
                                      {"DBUV", "dBµV", "dBµV", "dBµV"},
                                      {"DBUA", "dBµA", "dBµA", "dBµA"},
                                      {"DBM", "dBm", "dBm", "dBm"},
                                      {"V", "V", "V", "V"},
                                      {"W", "W", "W", "W"}}};
constexpr std::array<Token, 6> trace_modes{{{"WRIT", "clear_write", "Clear/write", "clear_write"},
                                            {"MAXH", "max_hold", "Max hold", "max_hold"},
                                            {"MINH", "min_hold", "Min hold", "min_hold"},
                                            {"AVER", "average", "Average", "average"},
                                            {"VIEW", "view", "View", "view"},
                                            {"BLAN", trace_off, "Off", ""}}};
constexpr std::array<Token, 6> detectors{{{"POS", "peak", "Peak", "peak"},
                                          {"NEG", "neg_peak", "Min peak", "neg_peak"},
                                          {"SAMP", "sample", "Sample", "sample"},
                                          {"NORM", "normal", "Normal", "normal"},
                                          {"AVER", "average", "Average", "average_voltage"},
                                          {"QUAS", "quasi_peak", "Quasi-peak", "quasi_peak"}}};
constexpr std::array<Token, 3> average_types{{{"LOGP", "log", "Log power", ""}, {"POW", "power", "Power", ""}, {"VOLT", "voltage", "Voltage", ""}}};
constexpr std::array<Token, 2> filters{{{"GAUSS", "gauss", "Gauss", ""}, {"EMI", "emi", "EMI (6 dB)", ""}}};
constexpr std::array<Token, 2> impedances{{{"OHM50", "50", "50 Ω", ""}, {"OHM75", "75", "75 Ω", ""}}};
constexpr std::array<Token, 3> sweep_types{{{"AUTO", "auto", "Auto", ""}, {"SWE", "sweep", "Sweep", ""}, {"FFT", "fft", "FFT", ""}}};
constexpr std::array<Token, 2> sweep_rules{{{"NORM", "normal", "Normal", ""}, {"ACCU", "accuracy", "Accurate", ""}}};
constexpr std::array<Token, 3> trigger_sources{
    {{"IMM", "free_run", "Free run", "free_run"}, {"VID", "video", "Video", "video"}, {"EXT", "external", "External", "external"}}};
constexpr std::array<Token, 2> slopes{{{"POS", "rising", "Rising", "rising"}, {"NEG", "falling", "Falling", "falling"}}};
constexpr std::array<Token, 3> demodulations{{{"OFF", "off", "Off", ""}, {"AM", "am", "AM", ""}, {"FM", "fm", "FM", ""}}};

constexpr double lowest_network_hz = 100e3;

std::vector<double> decades() { return {1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6}; }

void add_window(std::vector<Setting> &list, Range frequency) {
  Range const width{.min = 0, .max = frequency.max - frequency.min, .step = 0};
  auto const add = [&list](char const *id, char const *command, char const *label, char const *tag, Range range) {
    list.push_back({.id = id, .command = command, .label = label, .unit = "Hz", .tag = tag, .shapes = true, .range = range});
  };
  add("sweep.center", "FREQ:CENT", "Center", "spectrum.center", frequency);
  add("sweep.span", "FREQ:SPAN", "Span", "spectrum.span", width);
  add("sweep.start", "FREQ:STAR", "Start", "spectrum.start", frequency);
  add("sweep.stop", "FREQ:STOP", "Stop", "spectrum.stop", frequency);
}

/** Trace 1 is always delivered: its detector has the plain id. */
void add_traces(std::vector<Setting> &list) {
  for(auto const trace : iota(std::size_t{1}, max_traces + 1)) {
    bool const first = trace == 1;
    std::string const enabled = std::format("trace[{}].enabled", trace);
    std::string const mode = std::format("trace[{}].mode", trace);
    std::optional<When> const when = first ? std::nullopt : std::optional{When{.id = enabled, .value = "true"}};
    std::string const name = std::format("Trace {}", trace);
    if(!first) {
      list.push_back({.id = enabled,
                      .command = std::format("TRAC{}:MODE", trace),
                      .label = name,
                      .type = Type::boolean,
                      .tag = "spectrum.trace_enabled",
                      .shapes = true,
                      .words = {{"WRIT", "BLAN"}}});
    }
    list.push_back({.id = first ? "detector" : std::format("trace[{}].detector", trace),
                    .command = std::format("DET:TRAC{}", trace),
                    .label = first ? "Detector" : name + " detector",
                    .type = Type::choice,
                    .tag = "spectrum.detector",
                    .shapes = true,
                    .tokens = detectors,
                    .when = when});
    list.push_back({.id = mode,
                    .command = std::format("TRAC{}:MODE", trace),
                    .label = first ? "Trace mode" : name + " mode",
                    .type = Type::choice,
                    .tag = "spectrum.trace_mode",
                    .shapes = true,
                    .tokens = trace_modes,
                    .when = when});
    list.push_back({.id = std::format("trace[{}].average_count", trace),
                    .command = std::format("AVER:TRAC{}:COUN", trace),
                    .label = first ? "Sweep count" : name + " sweep count",
                    .type = Type::integer,
                    .tag = "spectrum.average_count",
                    .shapes = true,
                    .range = Range{.min = 1, .max = 999, .step = 1},
                    .when = When{.id = mode, .value = "average"}});
  }
}

std::vector<Setting> analyzer_settings(double max_frequency_hz) {
  std::vector<Setting> list;
  add_window(list, Range{.min = 0, .max = max_frequency_hz, .step = 0});
  list.append_range(std::vector<Setting>{
      {.id = "rbw", .command = "BWID", .label = "RBW", .unit = "Hz", .tag = "spectrum.rbw", .shapes = true, .allowed = decades()},
      {.id = "rbw.auto", .command = "BWID:AUTO", .label = "RBW auto", .type = Type::boolean, .shapes = true, .auto_of = "rbw"},
      {.id = "rbw.filter", .command = "FILT:TYPE", .label = "Filter", .type = Type::choice, .group = "bandwidth", .shapes = true, .tokens = filters},
      {.id = "vbw", .command = "BWID:VID", .label = "VBW", .unit = "Hz", .tag = "spectrum.vbw", .shapes = true, .allowed = decades()},
      {.id = "vbw.auto", .command = "BWID:VID:AUTO", .label = "VBW auto", .type = Type::boolean, .shapes = true, .auto_of = "vbw"},
      {.id = "average.type",
       .command = "AVER:TYPE",
       .label = "Average type",
       .type = Type::choice,
       .group = "bandwidth",
       .shapes = true,
       .tokens = average_types,
       .advanced = true},
      {.id = "unit.power",
       .command = "UNIT:POW",
       .label = "Unit",
       .type = Type::choice,
       .tag = "spectrum.level_unit",
       .shapes = true,
       .tokens = units},
      {.id = "ref_level",
       .command = "DISP:WIND:TRAC:Y:RLEV",
       .label = "Reference level",
       .unit = std::string{level_unit},
       .tag = "spectrum.ref_level",
       .shapes = true},
      {.id = "ref_level.offset",
       .command = "DISP:WIND:TRAC:Y:SCAL:RLEV:OFFS",
       .label = "Level offset",
       .unit = "dB",
       .group = "amplitude",
       .shapes = true,
       .range = Range{.min = -100, .max = 100, .step = 0},
       .advanced = true},
      {.id = "attenuation",
       .command = "POW:ATT",
       .label = "Attenuation",
       .unit = "dB",
       .tag = "spectrum.attenuation",
       .shapes = true,
       .range = Range{.min = 0, .max = 51, .step = 1}},
      {.id = "attenuation.auto",
       .command = "POW:ATT:AUTO",
       .label = "Attenuation auto",
       .type = Type::boolean,
       .shapes = true,
       .auto_of = "attenuation"},
      {.id = "preamp", .command = "POW:GAIN", .label = "Preamp", .type = Type::boolean, .tag = "spectrum.preamp", .shapes = true},
      {.id = "input.impedance",
       .command = "CORR:IMP",
       .label = "Impedance",
       .type = Type::choice,
       .group = "amplitude",
       .shapes = true,
       .tokens = impedances,
       .advanced = true},
      {.id = "corrections",
       .command = "CORR:CSET:ALL",
       .label = "Stored corrections",
       .type = Type::boolean,
       .group = "amplitude",
       .shapes = true,
       .advanced = true},
      {.id = "sweep_time",
       .command = "SWE:TIME",
       .label = "Sweep time",
       .unit = "s",
       .tag = "spectrum.sweep_time",
       .shapes = true,
       .range = Range{.min = 450e-6, .max = 1500, .step = 0}},
      {.id = "sweep_time.auto",
       .command = "SWE:TIME:AUTO",
       .label = "Sweep time auto",
       .type = Type::boolean,
       .shapes = true,
       .auto_of = "sweep_time"},
      {.id = "sweep.type",
       .command = "SWE:MODE",
       .label = "Sweep type",
       .type = Type::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = sweep_types},
      {.id = "sweep.rule",
       .command = "SWE:SPE",
       .label = "Sweep rule",
       .type = Type::choice,
       .group = "sweep",
       .shapes = true,
       .tokens = sweep_rules},
      {.id = "sweep.count",
       .command = "SWE:COUN",
       .label = "Sweeps per measurement",
       .type = Type::integer,
       .group = "sweep",
       .shapes = true,
       .range = Range{.min = 1, .max = 99999, .step = 1}},
      {.id = "quasi_peak.dwell",
       .command = "QPD:DWEL:TIME",
       .label = "Quasi-peak dwell",
       .unit = "s",
       .group = "sweep",
       .shapes = true,
       .range = Range{.min = 0, .max = 10, .step = 0},
       .advanced = true},
      {.id = "trigger.source",
       .command = "TRIG:SOUR",
       .label = "Trigger source",
       .type = Type::choice,
       .tag = "spectrum.trigger",
       .shapes = true,
       .tokens = trigger_sources},
      {.id = "trigger.level",
       .command = "TRIG:VID:LEV",
       .label = "Trigger level",
       .unit = std::string{level_unit},
       .tag = "spectrum.trigger",
       .shapes = true,
       .when = When{.id = "trigger.source", .value = "video"}},
      {.id = "trigger.slope",
       .command = "TRIG:RFB:SLOP",
       .label = "Trigger slope",
       .type = Type::choice,
       .tag = "spectrum.trigger",
       .shapes = true,
       .tokens = slopes,
       .when = When{.id = "trigger.source", .value = "external"}},
      {.id = "generator.output",
       .command = "OUTP",
       .label = "Output",
       .type = Type::boolean,
       .tag = "generator.output",
       .group = "generator",
       .shapes = true},
      {.id = "generator.level",
       .command = "SOUR:POW",
       .label = "Level",
       .unit = "dBm",
       .tag = "generator.level",
       .group = "generator",
       .shapes = true,
       .range = Range{.min = -20, .max = 0, .step = 0}},
      {.id = "generator.level_offset",
       .command = "SOUR:CORR:OFFS",
       .label = "Level offset",
       .unit = "dB",
       .group = "generator",
       .range = Range{.min = -200, .max = 200, .step = 0},
       .advanced = true},
      {.id = "audio.demodulation", .command = "DEM", .label = "Demodulation", .type = Type::choice, .group = "audio", .tokens = demodulations},
      {.id = "audio.earphone", .command = "DEM:EPH", .label = "Earphone", .type = Type::boolean, .group = "audio"},
      {.id = "audio.volume",
       .command = "DEM:VOL",
       .label = "Volume",
       .type = Type::integer,
       .group = "audio",
       .range = Range{.min = 0, .max = 10, .step = 1}},
      {.id = "audio.time",
       .command = "DEM:TIME",
       .label = "Listening time",
       .unit = "s",
       .group = "audio",
       .range = Range{.min = 5e-3, .max = 1000, .step = 0}},
  });
  add_traces(list);
  return list;
}

std::vector<Setting> network_settings(double max_frequency_hz) {
  std::vector<Setting> list;
  add_window(list, Range{.min = lowest_network_hz, .max = max_frequency_hz, .step = 0});
  list.append_range(std::vector<Setting>{
      {.id = "sweep.points",
       .command = "SWE:POIN",
       .label = "Points",
       .type = Type::integer,
       .tag = "spectrum.points",
       .shapes = true,
       .range = Range{.min = 101, .max = 751, .step = 1}},
      {.id = "if_bandwidth",
       .command = "BWID",
       .label = "IF bandwidth",
       .unit = "Hz",
       .tag = "vna.if_bandwidth",
       .group = "bandwidth",
       .shapes = true,
       .read_only = true},
      {.id = "average.enabled", .command = "AVER:STAT", .label = "Average", .type = Type::boolean, .group = "bandwidth", .shapes = true},
      {.id = "average.count",
       .command = "AVER:COUN",
       .label = "Average count",
       .type = Type::integer,
       .group = "bandwidth",
       .shapes = true,
       .range = Range{.min = 1, .max = 999, .step = 1},
       .when = When{.id = "average.enabled", .value = "true"}},
      {.id = "calibration.active",
       .command = "CORR:COLL:METH:TYPE",
       .label = "Calibration",
       .type = Type::text,
       .tag = "vna.calibration",
       .group = "calibration",
       .shapes = true,
       .read_only = true},
  });
  return list;
}

// NOLINTEND(modernize-use-designated-initializers, readability-magic-numbers)

} // namespace

std::vector<Setting> settings_of(std::string_view mode, double max_frequency_hz) {
  return mode == network_mode ? network_settings(max_frequency_hz) : analyzer_settings(max_frequency_hz);
}

} // namespace rfbench::plugins::siglent
