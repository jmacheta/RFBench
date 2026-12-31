#include "librevna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// Bits 6-8 port 2, 9-11 port 3, 12-14 port 4 (FW Protocol.hpp:175).
constexpr unsigned port1_stage_shift = 3;
constexpr unsigned port2_stage_shift = 6;
constexpr unsigned port3_stage_shift = 9;
constexpr unsigned port4_stage_shift = 12;

// What a fresh GUI held; the copies start at these.
constexpr double vna_stop_hz = 6e9;
constexpr std::int64_t vna_points = 501;
constexpr double vna_stimulus_dbm = -40;
constexpr std::int64_t segment_points = 201;
constexpr double sa_start_hz = 950e6;
constexpr double sa_stop_hz = 1050e6;
constexpr std::int64_t sa_average_count = 10;
constexpr double sa_rbw_hz = 10e3; // rbw.auto in zero span, where there is no span to follow

// rbw.auto is the span over this. The device takes 2·span/RBW samples a sweep, six to eight times that with signal ID: a narrow RBW
// over a wide span costs minutes. Below the floor a sweep costs seconds again.
constexpr double rbw_span_ratio = 100;
constexpr double rbw_auto_floor_hz = 100;
constexpr double gen_level_dbm = -40;

// The GUI's limit for the DFT (GUI librevnausbdriver.cpp:33).
constexpr double dft_rbw_limit_hz = 3e3;

constexpr unsigned in_vna = in_mode(Mode::vna);
constexpr unsigned in_sa = in_mode(Mode::sa);
constexpr unsigned in_gen = in_mode(Mode::gen);

constexpr std::array<Option, 2> spacings{{{.id = "linear", .label = "Linear", .tag_value = ""}, {.id = "log", .label = "Log", .tag_value = ""}}};
constexpr std::array<Option, 3> sweep_types{{{.id = "frequency", .label = "Frequency", .tag_value = ""},
                                             {.id = "power", .label = "Power", .tag_value = ""},
                                             {.id = "segments", .label = "Segments", .tag_value = ""}}};
constexpr std::array<std::string_view, 1> window_sweeps{"frequency"};
constexpr std::array<std::string_view, 1> power_sweeps{"power"};
constexpr std::array<std::string_view, 2> whole_sweeps{"frequency", "power"};        // a segment has its own
constexpr std::array<std::string_view, 2> one_level_sweeps{"frequency", "segments"}; // a power sweep walks the level
constexpr std::array<Option, 2> ports{{{.id = "port1", .label = "Port 1", .tag_value = ""}, {.id = "port2", .label = "Port 2", .tag_value = ""}}};
// `full` stays ahead of `reverse`: a calibration takes the first set that measures its ports.
constexpr std::array<Option, 3> sparameter_sets{{{.id = "forward", .label = "S11, S21", .tag_value = "s11,s21"},
                                                 {.id = "full", .label = "S11, S21, S12, S22", .tag_value = "s11,s21,s12,s22"},
                                                 {.id = "reverse", .label = "S12, S22", .tag_value = "s12,s22"}}};

// The units of the packets.
constexpr double level_step_db = 0.01;
constexpr double dwell_step_s = 1e-6;

Range points_range(DeviceInfo const &info) { return {.min = 2, .max = static_cast<double>(info.max_points), .step = 1}; }
Range if_bandwidth_range(DeviceInfo const &info) {
  return {.min = static_cast<double>(info.min_ifbw_hz), .max = static_cast<double>(info.max_ifbw_hz), .step = 1};
}
Range rbw_range(DeviceInfo const &info) {
  return {.min = static_cast<double>(info.min_rbw_hz), .max = static_cast<double>(info.max_rbw_hz), .step = 1};
}
Range frequency_range(DeviceInfo const &info) {
  return {.min = static_cast<double>(info.min_freq_hz), .max = static_cast<double>(info.max_freq_hz), .step = 1};
}
Range offset_range(DeviceInfo const &info) {
  return {.min = -static_cast<double>(info.max_freq_hz), .max = static_cast<double>(info.max_freq_hz), .step = 1};
}
Range level_range(DeviceInfo const &info) { return {.min = info.cdbm_min / 100.0, .max = info.cdbm_max / 100.0, .step = level_step_db}; }
Range dwell_range(DeviceInfo const &info) { return {.min = 0, .max = static_cast<double>(info.max_dwell_time_us) / 1e6, .step = dwell_step_s}; }
Range average_range(DeviceInfo const & /*info*/) { return {.min = 1, .max = static_cast<double>(max_average_count), .step = 1}; }

constexpr std::array table{
    Setting{.modes = in_vna | in_sa,
            .id = "sweep.points",
            .label = "Points",
            .member = &ModeSettings::points,
            .description = "Points per trace.",
            .tag = "spectrum.points",
            .range = points_range,
            .only_in_sweep_types = whole_sweeps},
    Setting{.modes = in_vna,
            .id = "if_bandwidth",
            .label = "IF bandwidth",
            .member = &ModeSettings::if_bandwidth_hz,
            .description = "The IF bandwidth of a sweep.",
            .unit = "Hz",
            .tag = "vna.if_bandwidth",
            .range = if_bandwidth_range,
            .only_in_sweep_types = whole_sweeps,
            .log_scale = true},
    Setting{.modes = in_vna,
            .id = "sweep.spacing",
            .label = "Spacing",
            .member = &ModeSettings::log_spacing,
            .description = "How the point frequencies run.",
            .group = "sweep",
            .choices = spacings,
            .only_in_sweep_types = window_sweeps},
    Setting{.modes = in_vna,
            .id = "sweep.type",
            .label = "Sweep type",
            .member = &ModeSettings::sweep_type,
            .description = "Against the window, against the stimulus power, or over the segments, each with its own settings.",
            .group = "sweep",
            .choices = sweep_types},
    Setting{.modes = in_vna,
            .id = "sweep.stimulus_frequency",
            .label = "Stimulus frequency",
            .member = &ModeSettings::stimulus_freq_hz,
            .description = "The power sweep's fixed stimulus frequency; inert in a frequency sweep.",
            .unit = "Hz",
            .group = "sweep",
            .range = frequency_range,
            .only_in_sweep_types = power_sweeps},
    Setting{.modes = in_vna,
            .id = "sweep.power_start",
            .label = "Power start",
            .member = &ModeSettings::power_start_dbm,
            .description = "The power sweep's first excitation; inert in a frequency sweep.",
            .unit = "dBm",
            .group = "sweep",
            .range = level_range,
            .only_in_sweep_types = power_sweeps},
    Setting{.modes = in_vna,
            .id = "sweep.power_stop",
            .label = "Power stop",
            .member = &ModeSettings::power_stop_dbm,
            .description = "The power sweep's last excitation; inert in a frequency sweep.",
            .unit = "dBm",
            .group = "sweep",
            .range = level_range,
            .only_in_sweep_types = power_sweeps},
    Setting{.modes = in_vna,
            .id = "sweep.fixed_power",
            .label = "Fixed power",
            .member = &ModeSettings::fixed_power,
            .description = "The attenuator and source power stay across the sweep.",
            .group = "sweep",
            .only_in_sweep_types = one_level_sweeps},
    Setting{.modes = in_vna,
            .id = "sweep.suppress_peaks",
            .label = "Suppress peaks",
            .member = &ModeSettings::suppress_peaks,
            .description = "The device shifts the PLL references and the 2.LO to keep spurs out of the sweep.",
            .group = "sweep"},
    Setting{.modes = in_vna,
            .id = "dwell_time",
            .label = "Dwell time",
            .member = &ModeSettings::dwell_time_s,
            .description = "The settling time the device holds at every point.",
            .unit = "s",
            .group = "sweep",
            .range = dwell_range},
    // rbw stands before rbw.auto: a write of both ends with the switch.
    Setting{.modes = in_sa,
            .id = "rbw",
            .label = "RBW",
            .member = &ModeSettings::rbw_hz,
            .description = "Resolution bandwidth; the device rounds it.",
            .unit = "Hz",
            .tag = "spectrum.rbw",
            .range = rbw_range,
            .log_scale = true},
    Setting{.modes = in_sa,
            .id = "rbw.auto",
            .label = "RBW auto",
            .member = &ModeSettings::rbw_auto,
            .description = "The RBW follows the span: a hundredth of it.",
            .auto_of = "rbw"},
    Setting{.modes = in_sa,
            .id = "detector",
            .label = "Detector",
            .member = &ModeSettings::detector,
            .description = "What each point of the trace holds; the device computes it.",
            .tag = "spectrum.detector",
            .choices = detectors},
    Setting{.modes = in_sa,
            .id = "dft_window",
            .label = "DFT window",
            .member = &ModeSettings::dft_window,
            .description = "The window of the analyzer's DFT.",
            .group = "bandwidth",
            .choices = dft_windows},
    Setting{.modes = in_sa,
            .id = "signal_id",
            .label = "Signal ID",
            .member = &ModeSettings::signal_id,
            .description = "The device samples every point with six to eight LO and prescaler combinations and keeps the smallest.",
            .tag = "spectrum.image_rejection",
            .group = "sweep"},
    Setting{.modes = in_sa,
            .id = "dft_mode",
            .label = "DFT mode",
            .member = &ModeSettings::dft_mode,
            .description = "The device computes the RBW in the FPGA below 3 kHz with the tracking generator off.",
            .group = "bandwidth"},
    Setting{.modes = in_sa,
            .id = "apply_receiver_correction",
            .label = "Receiver correction",
            .member = &ModeSettings::arc,
            .description = "The device multiplies the reported levels by its stored receiver table.",
            .group = "amplitude"},
    Setting{.modes = in_sa,
            .id = "apply_source_correction",
            .label = "Source correction",
            .member = &ModeSettings::asc,
            .description = "The device adds its stored source table to the tracking generator's level.",
            .group = "generator"},
    Setting{.modes = in_sa,
            .id = "trace[2].enabled",
            .label = "Trace 2",
            .member = &ModeSettings::port2_trace,
            .description = "The stream carries the port 2 level of the same results as trace[2].",
            .tag = "spectrum.trace_enabled"},
    Setting{.modes = in_vna,
            .id = "trace[1].mode",
            .label = "Trace mode",
            .member = &ModeSettings::trace_mode,
            .description = "How the plugin holds the traces across sweeps.",
            .tag = "spectrum.trace_mode",
            .choices = trace_modes},
    Setting{.modes = in_sa,
            .id = "trace[1].mode",
            .label = "Trace mode",
            .member = &ModeSettings::trace_mode,
            .description = "How the plugin holds the trace across sweeps.",
            .tag = "spectrum.trace_mode",
            .choices = analyzer_trace_modes},
    Setting{.modes = in_vna,
            .id = "trace[1].average_count",
            .label = "Sweep count",
            .member = &ModeSettings::average_count,
            .description = "Sweeps the plugin averages into one frame; one count for every trace.",
            .tag = "spectrum.average_count",
            .range = average_range},
    Setting{.modes = in_sa,
            .id = "trace[1].average_count",
            .label = "Sweep count",
            .member = &ModeSettings::average_count,
            .description = "The sweeps the average mode averages.",
            .tag = "spectrum.average_count",
            .range = average_range,
            .only_in_trace_mode = "average"},
    Setting{.modes = in_gen,
            .id = "generator.frequency",
            .label = "Frequency",
            .member = &ModeSettings::frequency_hz,
            .description = "The output frequency.",
            .unit = "Hz",
            .tag = "generator.frequency",
            .range = frequency_range},
    Setting{.modes = in_sa,
            .id = "generator.output",
            .label = "Output",
            .member = &ModeSettings::output,
            .description = "The tracking generator is on while an analyzer sweep runs.",
            .tag = "generator.output"},
    Setting{.modes = in_vna,
            .id = "generator.level",
            .label = "Level",
            .member = &ModeSettings::stimulus_dbm,
            .description = "The stimulus level of a sweep, on during a sweep.",
            .unit = "dBm",
            .tag = "generator.level",
            .range = level_range,
            .only_in_sweep_types = window_sweeps},
    Setting{.modes = in_sa,
            .id = "generator.level",
            .label = "Level",
            .member = &ModeSettings::tracking_level_dbm,
            .description = "The tracking generator's output level.",
            .unit = "dBm",
            .tag = "generator.level",
            .range = level_range},
    Setting{.modes = in_gen,
            .id = "generator.level",
            .label = "Level",
            .member = &ModeSettings::level_dbm,
            .description = "The output level.",
            .unit = "dBm",
            .tag = "generator.level",
            .range = level_range},
    Setting{.modes = in_sa,
            .id = "generator.offset",
            .label = "Offset",
            .member = &ModeSettings::tracking_offset_hz,
            .description = "The tracking generator's frequency offset from the sweep.",
            .unit = "Hz",
            .group = "generator",
            .range = offset_range},
    Setting{.modes = in_sa | in_gen,
            .id = "generator.port",
            .label = "Port",
            .member = &ModeSettings::port,
            .description = "The port the output uses.",
            .group = "generator",
            .choices = ports},
    Setting{.modes = in_gen,
            .id = "generator.output",
            .label = "Output",
            .member = &ModeSettings::output,
            .description = "The generator output is on until the next packet or SetIdle.",
            .tag = "generator.output"},
    Setting{.modes = in_vna,
            .id = "s_parameters.select",
            .label = "S-parameters",
            .member = &ModeSettings::sparameters,
            .description = "The S-parameters a sweep measures, which decide which ports transmit.",
            .tag = "vna.parameters",
            .group = "sweep",
            .choices = sparameter_sets},
};

} // namespace

std::span<Setting const> setting_table() { return table; }

SegmentLimits segment_limits(DeviceInfo const &info) {
  return {.frequency = frequency_range(info), .points = points_range(info), .if_bandwidth = if_bandwidth_range(info), .level = level_range(info)};
}

Setting const *setting_of(std::string_view id, Mode mode) {
  for(Setting const &setting : table) {
    if(setting.id == id && (setting.modes & in_mode(mode)) != 0) {
      return &setting;
    }
  }
  return nullptr;
}

Value held_value(Setting const &setting, ModeSettings const &held) {
  return std::visit(
      [&](auto const member) -> Value {
        auto const &slot = held.*member;
        if constexpr(std::is_same_v<std::remove_cvref_t<decltype(slot)>, bool>) {
          if(!setting.choices.empty()) {
            return std::string{setting.choices[slot ? 1 : 0].id};
          }
        } else if constexpr(std::is_same_v<std::remove_cvref_t<decltype(slot)>, std::int64_t>) {
          if(!setting.choices.empty()) {
            return std::string{setting.choices[static_cast<std::size_t>(slot - 1)].id};
          }
        }
        if constexpr(std::is_enum_v<std::remove_cvref_t<decltype(slot)>>) {
          auto const place = static_cast<std::size_t>(slot);
          RFBENCH_ASSERT(place < setting.choices.size());
          return std::string{setting.choices[place].id};
        } else {
          return slot;
        }
      },
      setting.member);
}

void hold_value(Setting const &setting, ModeSettings &held, Value const &value, DeviceInfo const &info) {
  auto const clamped = [&](double number) {
    RFBENCH_ASSERT(setting.range != nullptr);
    Range const range = setting.range(info);
    RFBENCH_ASSERT(range.step > 0 && range.step <= 1);
    // The step is the packet's unit, 1/n of the parameter's.
    double const per_unit = std::round(1 / range.step);
    return std::clamp(std::round(number * per_unit) / per_unit, range.min, range.max);
  };
  // The write's check let only the listed choices through.
  auto const chosen = [&] {
    auto const found = std::ranges::find(setting.choices, std::get<std::string>(value), &Option::id);
    RFBENCH_ASSERT(found != setting.choices.end());
    return static_cast<std::size_t>(found - setting.choices.begin());
  };
  std::visit(
      [&](auto const member) {
        auto &slot = held.*member;
        using Slot = std::remove_cvref_t<decltype(slot)>;
        if constexpr(std::is_enum_v<Slot>) {
          slot = static_cast<Slot>(chosen());
        } else if constexpr(std::is_same_v<Slot, bool>) {
          slot = setting.choices.empty() ? std::get<bool>(value) : chosen() == 1;
        } else if constexpr(std::is_same_v<Slot, double>) {
          slot = clamped(as_number(value).value_or(0.0));
        } else if(setting.choices.empty()) {
          slot = static_cast<Slot>(clamped(static_cast<double>(std::llround(as_number(value).value_or(0.0)))));
        } else {
          slot = static_cast<Slot>(chosen() + 1);
        }
      },
      setting.member);
}

ModeSettings &LibreVnaDevice::active() { return settings.at(static_cast<std::size_t>(mode)); }

ModeSettings const &LibreVnaDevice::active() const { return settings.at(static_cast<std::size_t>(mode)); }

ModeSettings start_settings(Mode mode) {
  switch(mode) {
  case Mode::vna: // forward by default, so nothing is excited on the port 2 antenna.
    return {.start_hz = 1e6,
            .stop_hz = vna_stop_hz,
            .average_count = 1,
            .points = vna_points,
            .if_bandwidth_hz = 1e3,
            .stimulus_dbm = vna_stimulus_dbm,
            .sparameters = SParameterSet::forward,
            .segments = {{.start_hz = 1e6, .stop_hz = 1e9, .points = segment_points, .if_bandwidth_hz = 1e3, .level_dbm = vna_stimulus_dbm},
                         {.start_hz = 1e9, .stop_hz = vna_stop_hz, .points = segment_points, .if_bandwidth_hz = 1e3, .level_dbm = vna_stimulus_dbm}}};
  case Mode::sa:
    return {.start_hz = sa_start_hz,
            .stop_hz = sa_stop_hz,
            .average_count = sa_average_count,
            .points = analyzer_points,
            .rbw_hz = sa_rbw_hz,
            .tracking_level_dbm = -20};
  case Mode::gen:
    return {.frequency_hz = 1e9, .level_dbm = gen_level_dbm};
  }
  return {};
}

void LibreVnaDevice::couple() {
  auto const low = static_cast<double>(info.min_freq_hz);
  auto const high = static_cast<double>(info.max_freq_hz);
  ModeSettings &analyzer = settings.at(static_cast<std::size_t>(Mode::sa));
  if(analyzer.rbw_auto) {
    double const span = analyzer.stop_hz - analyzer.start_hz;
    double const wanted = span > 0 ? std::max(span / rbw_span_ratio, rbw_auto_floor_hz) : sa_rbw_hz;
    analyzer.rbw_hz = std::clamp(std::round(wanted), static_cast<double>(info.min_rbw_hz), static_cast<double>(info.max_rbw_hz));
  }
  // Outside the range the firmware leaves the tracking generator on its last frequency (FW SpectrumAnalyzer.cpp, StartNextSample).
  analyzer.tracking_offset_hz = std::clamp(analyzer.tracking_offset_hz, low - analyzer.start_hz, high - analyzer.stop_hz);
  // The firmware multiplies from point to point (FW VNA.cpp, getPointFrequency): a log sweep from 0 Hz has no frequencies.
  ModeSettings &network = settings.at(static_cast<std::size_t>(Mode::vna));
  if(network.log_spacing && network.sweeps(SweepType::frequency)) {
    network.start_hz = std::max(network.start_hz, 1.0);
    network.stop_hz = std::max(network.stop_hz, network.start_hz);
  }
}

std::uint16_t LibreVnaDevice::stages_word() const {
  // GUI librevnadriver.cpp:504, :517: the stage count minus one in bits 0-2, then each port's stage; an idle port takes the position
  // after the last excited one.
  bool const full = active().sparameters == SParameterSet::full;
  bool const reverse = active().sparameters == SParameterSet::reverse;
  auto const stages = static_cast<std::uint16_t>(full ? 1 : 0);
  auto const port1_stage = static_cast<std::uint16_t>(reverse ? 1 : 0);
  auto const port2_stage = static_cast<std::uint16_t>(reverse ? 0 : 1); // the second excited port in full, idle in forward
  auto const idle_stage = static_cast<std::uint16_t>(full ? 2 : 1);     // ports 3 and 4 are never excited
  auto const word = static_cast<unsigned>(stages) | (static_cast<unsigned>(port1_stage) << port1_stage_shift) |
                    (static_cast<unsigned>(port2_stage) << port2_stage_shift) | (static_cast<unsigned>(idle_stage) << port3_stage_shift) |
                    (static_cast<unsigned>(idle_stage) << port4_stage_shift);
  return static_cast<std::uint16_t>(word);
}

Packet LibreVnaDevice::sweep_packet(std::size_t segment) const {
  RFBENCH_ASSERT(mode != Mode::gen && (segment == 0 || segment < active().segments.size()));
  ModeSettings const &held = active();
  if(mode == Mode::vna) {
    // The stimulus frequency of a power sweep is both edges, the power endpoints the excitation (GUI vna.cpp:2037).
    bool const power = held.sweeps(SweepType::power);
    SweepSegment part{.start_hz = power ? held.stimulus_freq_hz : held.start_hz,
                      .stop_hz = power ? held.stimulus_freq_hz : held.stop_hz,
                      .points = held.points,
                      .if_bandwidth_hz = held.if_bandwidth_hz,
                      .level_dbm = power ? held.power_start_dbm : held.stimulus_dbm};
    if(held.sweeps(SweepType::segments)) {
      part = held.segments.at(segment);
      part.start_hz = first_frequency(held.segments, segment);
    }
    SweepSettings settings;
    settings.f_start = static_cast<std::uint64_t>(std::llround(part.start_hz));
    settings.f_stop = static_cast<std::uint64_t>(std::llround(part.stop_hz));
    // The firmware's zero-span rule needs start and stop equal (FW VNA.cpp:217).
    settings.cdbm_excitation_start = static_cast<std::int16_t>(std::llround(part.level_dbm * 100));
    settings.cdbm_excitation_stop = power ? static_cast<std::int16_t>(std::llround(held.power_stop_dbm * 100)) : settings.cdbm_excitation_start;
    settings.points = static_cast<std::uint16_t>(part.points);
    settings.if_bandwidth = static_cast<std::uint32_t>(std::llround(part.if_bandwidth_hz));
    // the standby bit stays 0: the firmware's standby flow did not work on the bench
    settings.log_sweep = held.log_spacing && !held.sweeps(SweepType::segments);
    // The GUI derives the bit from unequal excitation levels too (GUI librevnadriver.cpp:513); at its defaults both give the same.
    settings.fixed_power = held.fixed_power && settings.cdbm_excitation_start == settings.cdbm_excitation_stop;
    settings.suppress_peaks = held.suppress_peaks;
    // The firmware clamps the dwell time by the previous settings (FW VNA.cpp:159), so it is clamped here.
    settings.dwell_time_us = static_cast<std::uint16_t>(std::llround(std::min(held.dwell_time_s * 1e6, static_cast<double>(info.max_dwell_time_us))));
    settings.stages_word = stages_word();
    return Packet{.type = PacketType::SweepSettings, .payload = build_sweep_settings(settings)};
  }
  SpectrumAnalyzerSettings settings;
  settings.f_start = static_cast<std::uint64_t>(std::llround(held.start_hz));
  settings.f_stop = static_cast<std::uint64_t>(std::llround(held.stop_hz));
  settings.rbw = static_cast<std::uint32_t>(std::llround(held.rbw_hz));
  settings.points = static_cast<std::uint16_t>(held.points);
  settings.window = static_cast<std::uint8_t>(dft_windows.at(static_cast<std::size_t>(held.dft_window)).code);
  settings.detector = static_cast<std::uint8_t>(detectors.at(static_cast<std::size_t>(held.detector)).code);
  settings.signal_id = held.signal_id;
  // As the GUI derives it (GUI librevnadriver.cpp:568). The firmware's DFT counts its points from the spacing in whole Hz and sends
  // no result with one of 0 (FW SpectrumAnalyzer.cpp, SA::Setup); 2 Hz a point keeps it above with an RBW of 13 Hz or more.
  settings.use_dft =
      held.dft_mode && !held.output && held.rbw_hz <= dft_rbw_limit_hz && held.stop_hz - held.start_hz >= 2 * static_cast<double>(held.points);
  settings.apply_receiver_correction = held.arc;
  settings.apply_source_correction = held.asc;
  settings.tracking_generator = held.output;
  settings.tracking_generator_port = static_cast<std::uint8_t>(held.port - 1);
  settings.tracking_generator_offset = static_cast<std::int64_t>(std::llround(held.tracking_offset_hz));
  settings.tracking_power = static_cast<std::int16_t>(std::llround(held.tracking_level_dbm * 100));
  return Packet{.type = PacketType::SpectrumAnalyzerSettings, .payload = build_spectrum_analyzer_settings(settings)};
}

Packet LibreVnaDevice::reference_packet() const {
  constexpr std::uint32_t output_10_mhz = 10000000U;
  constexpr std::uint32_t output_100_mhz = 100000000U;
  ReferenceSettings settings;
  if(reference_output == "100") {
    settings.output_freq_hz = output_100_mhz;
  } else if(reference_output == "10") {
    settings.output_freq_hz = output_10_mhz;
  }
  // Internal sets both bits to 0.
  settings.automatic_switch = clock_source == "auto";
  settings.use_external_ref = clock_source == "external";
  return Packet{.type = PacketType::Reference, .payload = build_reference(settings)};
}

Packet LibreVnaDevice::generator_packet() const {
  ModeSettings const &held = settings.at(static_cast<std::size_t>(Mode::gen));
  GeneratorSettings settings;
  settings.frequency = static_cast<std::uint64_t>(std::llround(held.frequency_hz));
  settings.cdbm_level = static_cast<std::int16_t>(std::llround(held.level_dbm * 100));
  settings.active_port = held.output ? static_cast<std::uint8_t>(held.port) : 0; // 0 is off
  return Packet{.type = PacketType::Generator, .payload = build_generator(settings)};
}

void LibreVnaDevice::apply_status(DeviceStatus const &status) {
  // The temperatures update with every status packet and carry no changed event.
  temp_source_c = static_cast<double>(status.temp_source);
  temp_lo_c = static_cast<double>(status.temp_lo);
  temp_cpu_c = static_cast<double>(status.temp_mcu);
  // GUI librevnadriver.cpp:305.
  flags.pll_unlocked = !status.source_locked || !status.lo_locked;
  flags.level_error = status.unlevel;
  flags.adc_overload = status.adc_overload;
  overload_seen = overload_seen || status.adc_overload;
}

} // namespace rfbench::plugins::librevna
