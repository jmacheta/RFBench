#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

WriteResult rejected(Id id, std::string message) {
  return WriteResult{.id = std::move(id), .outcome = Outcome::rejected, .value = {}, .message = std::move(message)};
}

WriteResult read_back_result(Id id, bool as_asked, Value value) {
  return WriteResult{.id = std::move(id), .outcome = as_asked ? Outcome::applied : Outcome::coerced, .value = std::move(value), .message = {}};
}

bool attribute_on(std::string const &text) { return text == "true" || text == "1"; }

} // namespace

WriteResult SoapyDevice::write_receiver_control(Control const &control, Value const &value, WriteState &state) {
  state.settings_moved = true; // the buffered samples are stale
  if(control.base == "gain") {
    return write_gain(control, value);
  }
  if(control.base.starts_with("gain.")) {
    return write_element_gain(control, value);
  }
  if(control.base == "antenna") {
    return write_antenna(control, value);
  }
  if(control.base == "agc.mode") {
    return write_agc_mode(control, value);
  }
  if(control.base == "rf.dc_offset_mode") {
    return write_dc_offset_mode(control, value);
  }
  return control.base.starts_with("rf.dc_offset.") ? write_dc_offset_component(control, value) : write_iq_balance_component(control, value);
}

WriteResult SoapyDevice::write_gain(Control const &control, Value const &value) {
  double const number = as_number(value).value_or(0);
  std::size_t const channel_index = stream_channels()[control.slot];
  if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, std::clamp(number, gain_range.min, gain_range.max)); !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  if(auto const set = profile.cached ? snap_gains(channel_index) : Result<void>{}; !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  read_gains(control.slot);
  double const back = receivers.at(control.slot).gain;
  return read_back_result(control.id, std::abs(back - number) <= value_tolerance_abs, Value{back});
}

double SoapyDevice::gain_step_of(double wanted, SoapyRange const &range) const {
  double const clamped = std::clamp(wanted, range.min, range.max);
  if(!profile.cached) {
    return clamped;
  }
  double const step = range.step > 0 ? range.step : 1; // SoapyRTLSDR cuts the fraction off
  double const nearest = range.min + (std::round((clamped - range.min) / step) * step);
  return nearest > range.max ? nearest - step : nearest;
}

Result<void> SoapyDevice::snap_gains(std::size_t channel_index) {
  for(std::size_t index = 0; index < gain_elements.size(); ++index) {
    double const held = sdr->get_gain(soapysdr_rx, channel_index, gain_elements[index]);
    if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, gain_elements[index], gain_step_of(held, gain_element_ranges[index]));
       !set.has_value()) {
      return set;
    }
  }
  return keep_gain_mode(channel_index);
}

// A gain write ends the automatic gain of the tuner, and the module goes on reading it as on.
Result<void> SoapyDevice::keep_gain_mode(std::size_t channel_index) {
  bool const automatic = profile.cached && has_gain_mode && sdr->get_gain_mode(soapysdr_rx, channel_index);
  return automatic ? sdr->set_gain_mode(soapysdr_rx, channel_index, true) : Result<void>{};
}

WriteResult SoapyDevice::write_switch(Switch &entry, Value const &value) {
  bool const wanted = std::get<bool>(value);
  if(auto const set = sdr->write_device_setting(entry.setting, wanted ? "true" : "false"); !set.has_value()) {
    return rejected(entry.id, set.error().message);
  }
  entry.on = attribute_on(sdr->read_device_setting(entry.setting).value_or(""));
  return read_back_result(entry.id, entry.on == wanted, Value{entry.on});
}

WriteResult SoapyDevice::write_ppm(Value const &value, WriteState &state) {
  double const number = as_number(value).value_or(0);
  if(auto const set = sdr->set_frequency_correction(soapysdr_rx, channel, std::clamp(number, -max_ppm, max_ppm)); !set.has_value()) {
    return rejected("rf.ppm", set.error().message);
  }
  ppm = sdr->get_frequency_correction(soapysdr_rx, channel);
  state.settings_moved = true;
  return read_back_result("rf.ppm", values_equal(ppm, number), Value{ppm});
}

WriteResult SoapyDevice::write_element_gain(Control const &control, Value const &value) {
  double const number = as_number(value).value_or(0);
  std::string const &element = gain_id_to_name.at(control.base);
  SoapyRange const &bounds = gain_element_ranges[static_cast<std::size_t>(std::ranges::find(gain_elements, element) - gain_elements.begin())];
  std::size_t const channel_index = stream_channels()[control.slot];
  if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, element, gain_step_of(number, bounds)); !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  if(auto const kept = keep_gain_mode(channel_index); !kept.has_value()) {
    return rejected(control.id, kept.error().message);
  }
  read_gains(control.slot);
  double const back = receivers.at(control.slot).element_gains[element];
  return read_back_result(control.id, std::abs(back - number) <= value_tolerance_abs, Value{back});
}

// The read-back decides, not the request.
WriteResult SoapyDevice::write_antenna(Control const &control, Value const &value) {
  auto const &wanted = std::get<std::string>(value);
  std::size_t const channel_index = stream_channels()[control.slot];
  if(auto const set = sdr->set_antenna(soapysdr_rx, channel_index, antenna_id_to_name.at(wanted)); !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  receivers.at(control.slot).antenna = sdr->get_antenna(soapysdr_rx, channel_index);
  Value const now = value_of(control.id);
  return read_back_result(control.id, same_value(now, Value{wanted}), now);
}

void SoapyDevice::remember_receive_setting(Id const &id, Value const &value) {
  if(id == "rf.gfir") {
    wanted_gfir = std::get<bool>(value);
    return;
  }
  bool const second = id.starts_with(second_receiver_prefix);
  Id const base = second ? id.substr(second_receiver_prefix.size()) : id;
  bool const per_channel = base == "gain" || base.starts_with("gain.") || base == "antenna" || base == "agc.mode" ||
                           base.starts_with("rf.dc_offset") || base.starts_with("rf.iq_balance.");
  if(!per_channel) {
    return;
  }
  Values &settings = receive_settings[stream_channels()[second ? 1 : 0]];
  std::erase_if(settings, [&](auto const &entry) { return entry.first == base; });
  settings.emplace_back(base, value); // in the order last written: an element's gain stays after the overall one
}

// Returns what did not take, empty when all did.
std::string SoapyDevice::replay_receive_settings() {
  std::string failed;
  auto const note = [&failed](Id const &id, WriteResult const &result) {
    if(result.outcome == Outcome::rejected) {
      failed += (failed.empty() ? "" : "; ") + id + ": " + result.message;
    }
  };
  for(auto const &[entry_index, channel_index] : enumerate(stream_channels())) {
    for(auto const &[base, value] : Values{receive_settings[channel_index]}) {
      Id const id = (entry_index == 0 ? "" : std::string{second_receiver_prefix}) + base;
      if(find_parameter(built_schema.parameters, id) == nullptr) {
        continue; // this channel has no such element
      }
      WriteState state;
      auto applied = apply_change(0, id, value, state);
      note(id, applied.has_value() ? *applied : rejected(id, applied.error().message));
    }
  }
  if(wanted_gfir.has_value() && has_gfir) {
    WriteResult result = rejected("rf.gfir", {});
    apply_gfir(*wanted_gfir, result);
    note("rf.gfir", result);
  }
  read_settings();
  return failed;
}

// The stream is rebuilt here, so the entries after it in the same write reach the new receiver.
Result<WriteResult> SoapyDevice::write_receiver(Value const &value, WriteState &state) {
  auto const &wanted = std::get<std::string>(value);
  bool const both = wanted == "both";
  std::size_t const new_channel = both ? 0 : static_cast<std::size_t>(parse_int(wanted.substr(2)).value_or(1) - 1);
  WriteResult result = read_back_result("receiver", true, value);
  if(both == mimo && new_channel == channel) {
    return result;
  }
  if(generator != nullptr && generator->is_on()) {
    // both receivers together hold a lower rate, and the waveform must fit it
    bool const held = std::exchange(mimo, both);
    auto const derived = derive_window(center_hz, span_hz, rbw_target_hz);
    mimo = held;
    if(derived.has_value()) {
      if(auto const why = generator->refusal(derived->rate); why.has_value()) {
        return rejected("receiver", "the output is on: " + *why);
      }
    }
  }
  if(auto const switched = switch_stream(new_channel, both); !switched.has_value()) {
    return std::unexpected(switched.error());
  }
  state.receiver_changed = true;
  state.settings_moved = true;
  if(std::string const failed = replay_receive_settings(); !failed.empty()) {
    result.message = "not restored: " + failed;
  }
  return result;
}

// The device write follows the derivation, in apply_receive_chain.
WriteResult SoapyDevice::write_oversampling(std::size_t index, Value const &value, WriteState &state) {
  auto const ratio = std::get<std::int64_t>(value);
  if(std::ranges::find(oversampling_ratios, ratio) == oversampling_ratios.end()) {
    return rejected("rf.oversampling", "not one of the oversampling ratios");
  }
  state.oversampling_entries.emplace_back(index, ratio);
  state.settings_moved = true;
  return read_back_result("rf.oversampling", true, {});
}

// The device write follows the derivation, in apply_receive_chain.
WriteResult SoapyDevice::write_gfir(std::size_t index, Value const &value, WriteState &state) {
  state.gfir_entries.emplace_back(index, std::get<bool>(value));
  state.settings_moved = true;
  return read_back_result("rf.gfir", true, {});
}

// An ad9361-phy attribute; nothing when the read back fails.
Result<std::optional<std::string>> SoapyDevice::write_attribute(std::string const &attribute, std::string const &text) {
  if(auto const written = sdr->iio_device_attr_write("ad9361-phy", attribute, text); !written.has_value()) {
    return std::unexpected(written.error());
  }
  return sdr->iio_device_attr_read("ad9361-phy", attribute);
}

// The Pluto has two tracking attributes: one switch writes both and reads the first.
WriteResult SoapyDevice::write_dc_offset_mode(Control const &control, Value const &value) {
  bool const wanted = std::get<bool>(value);
  if(has_dc_offset_mode) {
    std::size_t const channel_index = stream_channels()[control.slot];
    if(auto const set = sdr->set_dc_offset_mode(soapysdr_rx, channel_index, wanted); !set.has_value()) {
      return rejected(control.id, set.error().message);
    }
    receivers.at(control.slot).dc_offset_mode_auto = sdr->get_dc_offset_mode(soapysdr_rx, channel_index);
  } else {
    char const *const text = wanted ? "true" : "false";
    auto const back = write_attribute("bb_dc_offset_tracking_en", text);
    if(!back.has_value()) {
      return rejected(control.id, back.error().message);
    }
    // NOLINTNEXTLINE(bugprone-unused-return-value): the first attribute carries the read-back; the second follows it
    (void)sdr->iio_device_attr_write("ad9361-phy", "rf_dc_offset_tracking_en", text);
    bb_dc_offset_tracking = back->has_value() && attribute_on(**back);
  }
  bool const now = has_dc_offset_mode ? receivers.at(control.slot).dc_offset_mode_auto : bb_dc_offset_tracking;
  return read_back_result(control.id, now == wanted, Value{now});
}

WriteResult SoapyDevice::write_dc_offset_component(Control const &control, Value const &value) {
  double const number = as_number(value).value_or(0);
  bool const real_part = control.base.ends_with("re");
  std::size_t const channel_index = stream_channels()[control.slot];
  std::complex<double> &held = receivers.at(control.slot).dc_offset;
  std::complex<double> wanted = held; // the held value moves only with the device's read-back
  real_part ? wanted.real(number) : wanted.imag(number);
  if(auto const set = sdr->set_dc_offset(soapysdr_rx, channel_index, wanted); !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  held = sdr->get_dc_offset(soapysdr_rx, channel_index);
  double const component = real_part ? held.real() : held.imag();
  return read_back_result(control.id, values_equal(component, number), Value{component});
}

WriteResult SoapyDevice::write_iq_balance_component(Control const &control, Value const &value) {
  double const number = as_number(value).value_or(0);
  bool const real_part = control.base.ends_with("re");
  std::size_t const channel_index = stream_channels()[control.slot];
  std::complex<double> &held = receivers.at(control.slot).iq_balance;
  std::complex<double> wanted = held; // the held value moves only with the device's read-back
  real_part ? wanted.real(number) : wanted.imag(number);
  if(auto const set = sdr->set_iq_balance(soapysdr_rx, channel_index, wanted); !set.has_value()) {
    return rejected(control.id, set.error().message);
  }
  held = sdr->get_iq_balance(soapysdr_rx, channel_index);
  double const component = real_part ? held.real() : held.imag();
  return read_back_result(control.id, values_equal(component, number), Value{component});
}

// quadrature_tracking_en
WriteResult SoapyDevice::write_iq_tracking(Value const &value, WriteState &state) {
  Id const id = "rf.iq_tracking";
  bool const wanted = std::get<bool>(value);
  auto const back = write_attribute("quadrature_tracking_en", wanted ? "true" : "false");
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  iq_tracking = back->has_value() ? std::optional<bool>{attribute_on(**back)} : std::nullopt;
  state.settings_moved = true;
  return read_back_result(id, iq_tracking == wanted, value_of(id));
}

// Over ip: libiio's gain_control_mode has all four choices, over usb the module has two.
WriteResult SoapyDevice::write_agc_mode(Control const &control, Value const &value) {
  auto const &wanted = std::get<std::string>(value);
  std::size_t const channel_index = stream_channels()[control.slot];
  if(agc_libiio) {
    if(auto const written = sdr->iio_channel_attr_write("ad9361-phy", phy_channel(channel_index), "gain_control_mode", wanted);
       !written.has_value()) {
      return rejected(control.id, written.error().message);
    }
    receivers.at(control.slot).agc_mode = sdr->iio_channel_attr_read("ad9361-phy", phy_channel(channel_index), "gain_control_mode").value_or(wanted);
  } else {
    if(auto const set = sdr->set_gain_mode(soapysdr_rx, channel_index, wanted != "manual"); !set.has_value()) {
      return rejected(control.id, set.error().message);
    }
    receivers.at(control.slot).gain_mode_auto = sdr->get_gain_mode(soapysdr_rx, channel_index);
  }
  Value const now = value_of(control.id);
  return read_back_result(control.id, same_value(now, Value{wanted}), now);
}

// libiio's xo_correction, held at run time only: nothing goes to the device's flash or EEPROM.
WriteResult SoapyDevice::write_freq_correction(Value const &value, WriteState &state) {
  Id const id = "rf.freq_correction";
  double const number = as_number(value).value_or(0);
  auto const back = write_attribute("xo_correction", std::to_string(number));
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  freq_correction_value = back->has_value() ? parse_number(**back).value_or(number) : number;
  state.settings_moved = true;
  return read_back_result(id, values_equal(freq_correction_value, number), Value{freq_correction_value});
}

WriteResult SoapyDevice::write_clock_source(Value const &value) {
  auto const &wanted = std::get<std::string>(value);
  if(auto const set = sdr->set_clock_source(wanted); !set.has_value()) {
    return rejected("clock.source", set.error().message);
  }
  clock_source = sdr->get_clock_source();
  return read_back_result("clock.source", clock_source == wanted, Value{clock_source});
}

// The device clamps a negative rate to 0 and reads 0 while the source is internal.
WriteResult SoapyDevice::write_clock_reference_rate(Value const &value) {
  double const number = as_number(value).value_or(0);
  if(auto const set = sdr->set_reference_clock_rate(number); !set.has_value()) {
    return rejected("clock.reference_rate", set.error().message);
  }
  reference_clock_rate_hz = sdr->get_reference_clock_rate();
  return read_back_result("clock.reference_rate", values_equal(reference_clock_rate_hz, number), Value{reference_clock_rate_hz});
}

void SoapyDevice::apply_receive_chain(WriteState &state, std::vector<WriteResult> &results) {
  // SoapyLMS7 re-applies both directions' rates on an oversampling write, restarting the streams under the generator.
  bool const transmitting = !state.oversampling_entries.empty() && generator != nullptr && generator->is_on();
  if(transmitting) {
    generator->pause();
  }
  for(auto const &[index, ratio] : state.oversampling_entries) {
    WriteResult &result = results[index];
    if(auto const written = sdr->write_device_setting("OVERSAMPLING", std::to_string(ratio)); !written.has_value()) {
      // The Lime module keeps a ratio it could not apply, and then every rate write fails: the previous one goes back.
      // NOLINTNEXTLINE(bugprone-unused-return-value): the entry is rejected either way
      (void)sdr->write_device_setting("OVERSAMPLING", std::to_string(oversampling));
      result.outcome = Outcome::rejected;
      result.message = written.error().message;
      continue;
    }
    auto const back = sdr->read_device_setting("OVERSAMPLING");
    auto const read_back = back.has_value() ? parse_int(*back) : std::nullopt;
    if(!read_back.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = "the device does not read the setting back";
      continue;
    }
    oversampling = *read_back;
    result.outcome = *read_back == ratio ? Outcome::applied : Outcome::coerced;
    result.value = Value{*read_back};
    state.settings_moved = true;
  }
  // SoapyLMS7 writes the transmitter's last rate after the receiver's, which moves the receiver's when the two differ.
  if(!state.oversampling_entries.empty() && generator != nullptr) {
    for(std::size_t const channel_index : stream_channels()) {
      (void)sdr->set_sample_rate(soapysdr_rx, channel_index, sample_rate); // NOLINT(bugprone-unused-return-value): the read-back says what holds
    }
    sample_rate = sdr->get_sample_rate(soapysdr_rx, stream_channels().front());
  }
  if(transmitting) {
    (void)generator->resume(sample_rate); // NOLINT(bugprone-unused-return-value): a failure switches the output off and shows in generator.fault
  }
  for(auto const &[index, requested] : state.gfir_entries) {
    apply_gfir(requested, results[index]);
    state.settings_moved = state.settings_moved || results[index].outcome != Outcome::rejected;
  }
}

void SoapyDevice::apply_gfir(bool requested, WriteResult &result) {
  char const *const key = requested ? "ENABLE_GFIR_LPF" : "DISABLE_GFIR_LPF";
  std::vector<std::size_t> const channels = stream_channels();
  Result<void> written{};
  for(std::size_t const channel_index : channels) {
    written = sdr->write_setting(soapysdr_rx, channel_index, key, requested ? std::to_string(bandwidth) : "0");
    if(!written.has_value()) {
      break;
    }
  }
  if(!written.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = written.error().message;
    return;
  }
  auto const reads_on = [this](std::size_t channel_index) {
    auto const back = sdr->read_setting(soapysdr_rx, channel_index, "ENABLE_GFIR_LPF");
    return back.has_value() && parse_number(*back).value_or(-1) >= 0;
  };
  gfir_on = reads_on(channels.front());
  bool const channels_agree = std::ranges::all_of(channels, [&](std::size_t channel_index) { return reads_on(channel_index) == gfir_on; });
  result.outcome = channels_agree && gfir_on == requested ? Outcome::applied : Outcome::coerced;
  result.value = Value{gfir_on};
}

} // namespace rfbench::plugins::soapy
