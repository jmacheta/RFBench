#include "tinysa_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <variant>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

std::span<TinySaDevice::Setting const> TinySaDevice::settings() {
  using Device = TinySaDevice;
  static constexpr std::array table{
      Setting{.id = "mode", .command = "", .copy = &Device::mode},
      Setting{.id = "sweep.start", .command = "", .copy = &Device::start_hz},
      Setting{.id = "sweep.stop", .command = "", .copy = &Device::stop_hz},
      Setting{.id = "sweep.points", .command = "", .copy = &Device::points},
      Setting{.id = "rbw", .command = "", .copy = &Device::rbw_hz},
      Setting{.id = "rbw.auto", .command = "", .copy = &Device::rbw_auto, .resets_with_mode = true},
      Setting{.id = "attenuation", .command = "attenuate ", .copy = &Device::attenuation_db, .whole = true, .read_back = read_attenuation},
      Setting{.id = "attenuation.auto", .command = "", .copy = &Device::attenuation_auto, .resets_with_mode = true},
      Setting{
          .id = "sweep_time", .command = "sweeptime ", .copy = &Device::sweep_time_s, .decimals = sweep_time_decimals, .read_back = read_sweep_time},
      Setting{.id = "generator.sweep.time",
              .command = "sweeptime ",
              .copy = &Device::sweep_time_s,
              .decimals = sweep_time_decimals,
              .read_back = read_sweep_time},
      Setting{.id = "ref_level", .command = "trace reflevel ", .copy = &Device::ref_level_dbm, .read_back = read_trace},
      Setting{.id = "preamp", .command = "lna ", .copy = &Device::lna, .resets_with_mode = true},
      Setting{.id = "spur_removal", .command = "spur ", .copy = &Device::spur_removal},
      Setting{.id = "ext_gain", .command = "ext_gain ", .copy = &Device::ext_gain_db, .read_back = read_ext_gain},
      Setting{.id = "lna2", .command = "lna2 ", .copy = &Device::lna2},
      Setting{.id = "agc", .command = "agc ", .copy = &Device::agc, .resets_with_mode = true},
      Setting{.id = "avoid", .command = "avoid ", .copy = &Device::avoid},
      Setting{.id = "ultra", .command = "ultra ", .copy = &Device::ultra},
      Setting{.id = "repeat", .command = "repeat ", .copy = &Device::repeat, .whole = true, .resets_with_mode = true, .read_back = read_sweep_time},
      Setting{.id = "direct", .command = "direct ", .copy = &Device::direct},
      Setting{.id = "direct.start", .command = "direct start ", .copy = &Device::direct_start_hz, .whole = true},
      Setting{.id = "direct.stop", .command = "direct stop ", .copy = &Device::direct_stop_hz, .whole = true},
      Setting{.id = "trace[1].mode", .command = "calc 1 ", .copy = &Device::calc_mode, .read_back = read_calc},
      Setting{.id = "trigger.mode", .command = "trigger ", .copy = &Device::trigger_mode, .resets_with_mode = true},
      Setting{.id = "trigger.level", .command = "trigger ", .copy = &Device::trigger_level_dbm, .resets_with_mode = true},
      Setting{.id = "measurement", .command = "", .copy = &Device::measurement},
      Setting{.id = "measurement.channel_width", .command = "", .copy = &Device::channel_width_hz},
      Setting{.id = "calibration.output", .command = "", .copy = &Device::calibration_output},
      Setting{.id = "continuous", .command = "", .copy = &Device::continuous},
      Setting{.id = "battery", .command = "", .copy = &Device::battery_v},
      Setting{.id = "status", .command = "", .copy = &Device::status},
      Setting{.id = "generator.frequency", .command = "freq ", .copy = &Device::generator_frequency_hz, .whole = true},
      Setting{.id = "generator.level", .command = "level ", .copy = &Device::generator_level_dbm},
      Setting{.id = "generator.output", .command = "", .copy = &Device::generator_output},
      Setting{.id = "generator.modulation", .command = "modulation ", .copy = &Device::modulation, .resets_with_mode = true},
      Setting{.id = "generator.modulation.frequency",
              .command = "modulation freq ",
              .copy = &Device::modulation_hz,
              .whole = true,
              .resets_with_mode = true},
      Setting{.id = "generator.modulation.depth",
              .command = "modulation depth ",
              .copy = &Device::modulation_depth,
              .whole = true,
              .resets_with_mode = true},
      Setting{.id = "generator.modulation.deviation",
              .command = "modulation deviation ",
              .copy = &Device::modulation_deviation_hz,
              .whole = true,
              .resets_with_mode = true},
      Setting{.id = "generator.modulation.period", .command = "", .copy = &Device::burst_period_s, .resets_with_mode = true},
      Setting{.id = "generator.modulation.on_time", .command = "", .copy = &Device::burst_on_time_s, .resets_with_mode = true},
      Setting{
          .id = "generator.modulation.count", .command = "modulation count ", .copy = &Device::burst_count, .whole = true, .resets_with_mode = true},
      Setting{.id = "generator.modulation.ctcss", .command = "", .copy = &Device::ctcss},
      Setting{.id = "generator.level_change", .command = "levelchange ", .copy = &Device::level_change_db, .resets_with_mode = true},
      Setting{.id = "generator.sweep.start", .command = "", .copy = &Device::sweep_start_hz, .resets_with_mode = true},
      Setting{.id = "generator.sweep.stop", .command = "", .copy = &Device::sweep_stop_hz, .resets_with_mode = true},
  };
  return table;
}

TinySaDevice::Setting const *TinySaDevice::find_setting(std::string_view id) {
  auto const table = settings();
  auto const found = std::ranges::find(table, id, &Setting::id);
  return found == table.end() ? nullptr : &*found;
}

void TinySaDevice::keep(Copy const &copy, Value const &sent) {
  std::visit(
      [&](auto member) {
        auto &held = this->*member;
        using Held = std::remove_reference_t<decltype(held)>;
        if constexpr(std::is_same_v<Held, std::int64_t> || std::is_same_v<Held, std::optional<std::int64_t>>) {
          held = std::llround(std::get<double>(sent));
        } else if constexpr(requires { held.reset(); }) {
          held = std::get<typename Held::value_type>(sent);
        } else {
          held = std::get<Held>(sent);
        }
      },
      copy);
}

void TinySaDevice::forget_reset_settings() {
  generator_output = false; // a change of the mode ends the emission
  for(Setting const &setting : settings()) {
    if(!setting.resets_with_mode) {
      continue;
    }
    std::visit(
        [&](auto member) {
          if constexpr(requires { (this->*member).reset(); }) {
            (this->*member).reset();
          }
        },
        setting.copy);
  }
}

Value TinySaDevice::value_of(Id const &id) const {
  if(Setting const *const setting = find_setting(id); setting != nullptr) {
    return std::visit(
        [&](auto member) {
          auto const &held = this->*member;
          if constexpr(requires { held.has_value(); }) {
            return held.has_value() ? Value{*held} : Value{};
          } else {
            return Value{held};
          }
        },
        setting->copy);
  }
  // What no copy holds: calculated from them, or of the model.
  if(id == "sweep.center") {
    return Value{(start_hz + stop_hz) / 2};
  }
  if(id == "sweep.span") {
    return Value{stop_hz - start_hz};
  }
  if(id == "display.range") {
    return Value{scale_db_per_div * display_divisions};
  }
  if(id == "enbw_ratio") {
    return Value{enbw_ratio};
  }
  if(id == "max_input_level") {
    return Value{info().max_input_dbm};
  }
  if(id.starts_with("measurement.") && measuring() && channel_power_dbm.has_value()) {
    auto const [lower, main, upper] = *channel_power_dbm;
    if(id == "measurement.lower_power") {
      return Value{lower};
    }
    return Value{id == "measurement.channel_power" ? main : upper};
  }
  if(id == "generator.sweep.span" && sweep_start_hz.has_value() && sweep_stop_hz.has_value()) {
    return Value{*sweep_stop_hz - *sweep_start_hz};
  }
  return Value{};
}

} // namespace rfbench::plugins::tinysa
