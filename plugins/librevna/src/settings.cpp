// The settings of the three modes and the packets they build: the copies the device cannot report and the status flags
// the device does report.

#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// The stages word layout: bits 6-8 port 2, 9-11 port 3, 12-14 port 4 (FW Protocol.hpp:175).
constexpr unsigned port2_stage_shift = 6;
constexpr unsigned port3_stage_shift = 9;
constexpr unsigned port4_stage_shift = 12;

// What a fresh GUI held (recorded 2026-12-12); the copies start at these.
constexpr double vna_stop_hz = 6e9;
constexpr std::int64_t vna_points = 501;
constexpr double vna_stimulus_dbm = -40;
constexpr double sa_start_hz = 950e6;
constexpr double sa_stop_hz = 1050e6;
constexpr double sa_rbw_hz = 10e3; // rbw.auto in zero span, where there is no span to follow

// rbw.auto: the span over this. The device takes 2·span/RBW samples a sweep (at least one a point, six to eight times
// that with signal ID), so a narrow RBW over a wide span costs minutes. Below the floor a sweep costs seconds again.
constexpr double rbw_span_ratio = 100;
constexpr double rbw_auto_floor_hz = 100;
constexpr double gen_level_dbm = -40;

// The GUI's DFT RBW limit (GUI librevnausbdriver.cpp:33): the DFT bit goes out at RBW at most 3 kHz.
constexpr double dft_rbw_limit_hz = 3e3;

} // namespace

ModeSettings &LibreVnaDevice::active() { return settings.at(static_cast<std::size_t>(mode)); }

ModeSettings const &LibreVnaDevice::active() const { return settings.at(static_cast<std::size_t>(mode)); }

void LibreVnaDevice::apply_defaults() {
  // s_parameters.select forward is the plugin's choice, so the default excites nothing on the port 2 antenna.
  settings.at(static_cast<std::size_t>(Mode::vna)) = ModeSettings{.start_hz = 1e6,
                                                                  .stop_hz = vna_stop_hz,
                                                                  .average_count = 1,
                                                                  .points = vna_points,
                                                                  .if_bandwidth_hz = 1e3,
                                                                  .stimulus_dbm = vna_stimulus_dbm,
                                                                  .sparameters = "forward"};
  settings.at(static_cast<std::size_t>(Mode::sa)) = ModeSettings{.start_hz = sa_start_hz,
                                                                 .stop_hz = sa_stop_hz,
                                                                 .average_count = 1,
                                                                 .points = analyzer_points,
                                                                 .rbw_hz = sa_rbw_hz,
                                                                 .detector = "peak",
                                                                 .dft_window = "kaiser",
                                                                 .trace_mode = "clear_write",
                                                                 .tracking_level_dbm = -20,
                                                                 .tracking_offset_hz = 0,
                                                                 .port = 1,
                                                                 .output = false};
  settings.at(static_cast<std::size_t>(Mode::gen)) = ModeSettings{.frequency_hz = 1e9, .level_dbm = gen_level_dbm, .port = 1, .output = false};
}

void LibreVnaDevice::couple_rbw() {
  ModeSettings &held = settings.at(static_cast<std::size_t>(Mode::sa));
  if(!held.rbw_auto) {
    return;
  }
  double const span = held.stop_hz - held.start_hz;
  double const wanted = span > 0 ? std::max(span / rbw_span_ratio, rbw_auto_floor_hz) : sa_rbw_hz;
  held.rbw_hz = std::clamp(std::round(wanted), static_cast<double>(info.min_rbw_hz), static_cast<double>(info.max_rbw_hz));
}

std::uint16_t LibreVnaDevice::stages_word() const {
  // The GUI's mapping (GUI librevnadriver.cpp:504, :517): the stage count minus one in bits 0-2, then each port's stage;
  // a port that is not excited takes the position after the last excited one.
  bool const full = active().sparameters == "full";
  auto const stages = static_cast<std::uint16_t>(full ? 1 : 0);
  auto const port2_stage = static_cast<std::uint16_t>(1);           // port 2 is the second excited port in full, absent in forward
  auto const idle_stage = static_cast<std::uint16_t>(full ? 2 : 1); // ports 3 and 4 are never excited
  auto const word = static_cast<unsigned>(stages) | (static_cast<unsigned>(port2_stage) << port2_stage_shift) |
                    (static_cast<unsigned>(idle_stage) << port3_stage_shift) | (static_cast<unsigned>(idle_stage) << port4_stage_shift);
  return static_cast<std::uint16_t>(word);
}

Packet LibreVnaDevice::sweep_packet() const {
  ModeSettings const &held = active();
  if(mode == Mode::vna) {
    SweepSettings settings;
    if(held.power_sweep) {
      // The power sweep: the stimulus frequency is both edges, the power endpoints the excitation (GUI vna.cpp:2037).
      settings.f_start = static_cast<std::uint64_t>(std::llround(held.stimulus_freq_hz));
      settings.f_stop = settings.f_start;
      settings.cdbm_excitation_start = static_cast<std::int16_t>(std::llround(held.power_start_dbm * 100));
      settings.cdbm_excitation_stop = static_cast<std::int16_t>(std::llround(held.power_stop_dbm * 100));
    } else {
      settings.f_start = static_cast<std::uint64_t>(std::llround(held.start_hz));
      settings.f_stop = static_cast<std::uint64_t>(std::llround(held.stop_hz));
      // One stimulus level: the firmware's zero-span rule needs start and stop equal (FW VNA.cpp:217).
      settings.cdbm_excitation_start = static_cast<std::int16_t>(std::llround(held.stimulus_dbm * 100));
      settings.cdbm_excitation_stop = settings.cdbm_excitation_start;
    }
    settings.points = static_cast<std::uint16_t>(held.points);
    settings.if_bandwidth = static_cast<std::uint32_t>(std::llround(held.if_bandwidth_hz));
    settings.log_sweep = held.log_spacing; // the standby bit stays 0: the bench rejected the firmware's standby flow
    // The GUI derives the fixed power bit as its adjust setting or unequal excitation levels (GUI
    // librevnadriver.cpp:513); the plugin derives it as the parameter and the two levels' equality, the same bit at the
    // GUI's defaults.
    settings.fixed_power = held.fixed_power && settings.cdbm_excitation_start == settings.cdbm_excitation_stop;
    settings.suppress_peaks = held.suppress_peaks;
    // The firmware's own dwell clamp runs on the previous settings (FW VNA.cpp:159), so the plugin clamps the packet's
    // to the device's limit.
    settings.dwell_time_us = static_cast<std::uint16_t>(std::llround(std::min(held.dwell_time_s * 1e6, static_cast<double>(info.max_dwell_time_us))));
    settings.stages_word = stages_word();
    return Packet{.type = PacketType::SweepSettings, .payload = build_sweep_settings(settings)};
  }
  SpectrumAnalyzerSettings settings;
  settings.f_start = static_cast<std::uint64_t>(std::llround(held.start_hz));
  settings.f_stop = static_cast<std::uint64_t>(std::llround(held.stop_hz));
  settings.rbw = static_cast<std::uint32_t>(std::llround(held.rbw_hz));
  settings.points = static_cast<std::uint16_t>(held.points);
  settings.window = static_cast<std::uint8_t>(option_by_id(dft_windows, held.dft_window)->code);
  settings.detector = static_cast<std::uint8_t>(option_by_id(detectors, held.detector)->code);
  settings.signal_id = held.signal_id;
  // The GUI computes the DFT bit as its setting with the tracking generator off, a non-zero span and the RBW at most
  // the limit (GUI librevnadriver.cpp:568); the plugin derives it the same way from the copies.
  settings.use_dft = held.dft_mode && !held.output && held.rbw_hz <= dft_rbw_limit_hz && held.start_hz != held.stop_hz;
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
  // Internal sets both bits to 0, external forces the external input, auto sets the automatic switch.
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
  settings.apply_amplitude_correction = true;                                    // the device adds its source correction
  return Packet{.type = PacketType::Generator, .payload = build_generator(settings)};
}

void LibreVnaDevice::apply_status(DeviceStatus const &status, device::Sink *sink) {
  // The three temperatures update with every status packet and carry no changed event.
  temp_source_c = static_cast<double>(status.temp_source);
  temp_lo_c = static_cast<double>(status.temp_lo);
  temp_cpu_c = static_cast<double>(status.temp_mcu);
  // The flags the GUI maps from the status bits (GUI librevnadriver.cpp:305): source or LO1 not locked is the PLL one.
  auto const unlocked = !status.source_locked || !status.lo_locked;
  Values changes;
  if(unlocked != pll_unlocked) {
    pll_unlocked = unlocked;
    changes.emplace_back("status.pll_unlocked", unlocked);
  }
  if(status.unlevel != level_error) {
    level_error = status.unlevel;
    changes.emplace_back("status.level_error", level_error);
  }
  if(status.adc_overload != adc_overload) {
    adc_overload = status.adc_overload;
    changes.emplace_back("status.adc_overload", adc_overload);
  }
  if(!changes.empty() && sink != nullptr) {
    sink->changed(std::move(changes), settings_sequence);
  }
}

} // namespace rfbench::plugins::librevna
