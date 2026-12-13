// The settings of the three modes and the packets they build: the copies the device cannot report (librevna.md §2b,
// §2c) and the status flags the device does report (§2e).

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

// What a fresh GUI held (recorded 2026-12-12, librevna.md §2b); the copies start at these.
constexpr double vna_stop_hz = 6e9;
constexpr std::int64_t vna_points = 501;
constexpr double vna_stimulus_dbm = -40;
constexpr double sa_start_hz = 950e6;
constexpr double sa_stop_hz = 1050e6;
constexpr double sa_rbw_hz = 10e3;
constexpr double gen_level_dbm = -40;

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
  settings.at(static_cast<std::size_t>(Mode::gen)) =
      ModeSettings{.frequency_hz = 1e9, .level_dbm = gen_level_dbm, .port = 1, .output = false};
}

std::uint16_t LibreVnaDevice::stages_word() const {
  // The GUI's mapping (GUI librevnadriver.cpp:504, :517): the stage count minus one in bits 0-2, then each port's stage;
  // a port that is not excited takes the position after the last excited one.
  bool const full = active().sparameters == "full";
  auto const stages = static_cast<std::uint16_t>(full ? 1 : 0);
  auto const port2_stage = static_cast<std::uint16_t>(1); // port 2 is the second excited port in full, absent in forward
  auto const idle_stage = static_cast<std::uint16_t>(full ? 2 : 1); // ports 3 and 4 are never excited
  auto const word = static_cast<unsigned>(stages) | (static_cast<unsigned>(port2_stage) << port2_stage_shift) |
                    (static_cast<unsigned>(idle_stage) << port3_stage_shift) | (static_cast<unsigned>(idle_stage) << port4_stage_shift);
  return static_cast<std::uint16_t>(word);
}

Packet LibreVnaDevice::sweep_packet() const {
  ModeSettings const &held = active();
  if (mode == Mode::vna) {
    SweepSettings settings;
    settings.f_start = static_cast<std::uint64_t>(std::llround(held.start_hz));
    settings.f_stop = static_cast<std::uint64_t>(std::llround(held.stop_hz));
    settings.points = static_cast<std::uint16_t>(held.points);
    settings.if_bandwidth = static_cast<std::uint32_t>(std::llround(held.if_bandwidth_hz));
    // One stimulus level: the firmware's zero-span rule needs start and stop equal (FW VNA.cpp:217).
    settings.cdbm_excitation_start = static_cast<std::int16_t>(std::llround(held.stimulus_dbm * 100));
    settings.cdbm_excitation_stop = settings.cdbm_excitation_start;
    settings.suppress_peaks = true;
    settings.fixed_power = true;
    settings.stages_word = stages_word();
    return Packet{.type = PacketType::SweepSettings, .payload = build_sweep_settings(settings)};
  }
  SpectrumAnalyzerSettings settings;
  settings.f_start = static_cast<std::uint64_t>(std::llround(held.start_hz));
  settings.f_stop = static_cast<std::uint64_t>(std::llround(held.stop_hz));
  settings.rbw = static_cast<std::uint32_t>(std::llround(held.rbw_hz));
  settings.points = static_cast<std::uint16_t>(analyzer_points);
  settings.window = static_cast<std::uint8_t>(option_by_id(dft_windows, held.dft_window)->code);
  settings.detector = static_cast<std::uint8_t>(option_by_id(detectors, held.detector)->code);
  settings.apply_receiver_correction = true; // the device applies its stored table (librevna.md §2e)
  settings.tracking_generator = held.output;
  settings.tracking_generator_port = static_cast<std::uint8_t>(held.port - 1);
  settings.tracking_generator_offset = static_cast<std::int64_t>(std::llround(held.tracking_offset_hz));
  settings.tracking_power = static_cast<std::int16_t>(std::llround(held.tracking_level_dbm * 100));
  return Packet{.type = PacketType::SpectrumAnalyzerSettings, .payload = build_spectrum_analyzer_settings(settings)};
}

Packet LibreVnaDevice::generator_packet() const {
  ModeSettings const &held = settings.at(static_cast<std::size_t>(Mode::gen));
  GeneratorSettings settings;
  settings.frequency = static_cast<std::uint64_t>(std::llround(held.frequency_hz));
  settings.cdbm_level = static_cast<std::int16_t>(std::llround(held.level_dbm * 100));
  settings.active_port = held.output ? static_cast<std::uint8_t>(held.port) : 0; // 0 is off
  settings.apply_amplitude_correction = true; // the device adds its source correction (librevna.md §2e)
  return Packet{.type = PacketType::Generator, .payload = build_generator(settings)};
}

void LibreVnaDevice::apply_status(DeviceStatus const &status, device::Sink *sink) {
  // The flags the GUI maps from the status bits (GUI librevnadriver.cpp:305): source or LO1 not locked is the PLL one.
  auto const unlocked = !status.source_locked || !status.lo_locked;
  Values changes;
  if (unlocked != pll_unlocked) {
    pll_unlocked = unlocked;
    changes.emplace_back("status.pll_unlocked", unlocked);
  }
  if (status.unlevel != level_error) {
    level_error = status.unlevel;
    changes.emplace_back("status.level_error", level_error);
  }
  if (status.adc_overload != adc_overload) {
    adc_overload = status.adc_overload;
    changes.emplace_back("status.adc_overload", adc_overload);
  }
  if (!changes.empty() && sink != nullptr) {
    sink->changed(std::move(changes), settings_sequence);
  }
}

} // namespace rfbench::plugins::librevna