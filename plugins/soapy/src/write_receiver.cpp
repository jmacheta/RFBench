// The receiver half of a write of the soapy plugin: the gains, the antenna, the channel set, the corrections, the AGC, the
// clock and the receive-chain settings. Every entry has passed the schema's check before it gets here.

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

// What one control reads back: the first channel's value, and whether every other channel reads the same.
template <typename T> struct ReadBack {
  T value;
  bool agree = true;
};

// Sets one control on every channel of the stream, reads it back from the first and compares the rest with it. The
// first refused set ends it with the device's error.
template <typename Set, typename Get>
auto set_on_channels(std::span<std::size_t const> channels, Set const &set, Get const &get)
    -> Result<ReadBack<std::invoke_result_t<Get const &, std::size_t>>> {
  for(std::size_t const channel_index : channels) {
    if(auto const done = set(channel_index); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  ReadBack<std::invoke_result_t<Get const &, std::size_t>> back{.value = get(channels.front())};
  for(std::size_t const channel_index : channels.subspan(1)) {
    auto const other = get(channel_index);
    if constexpr(std::is_same_v<std::remove_const_t<decltype(other)>, double>) {
      back.agree = back.agree && values_equal(other, back.value);
    } else {
      back.agree = back.agree && other == back.value;
    }
  }
  return back;
}

WriteResult rejected(Id id, std::string message) {
  return WriteResult{.id = std::move(id), .outcome = Outcome::rejected, .value = {}, .message = std::move(message)};
}

WriteResult read_back_result(Id id, bool as_asked, Value value) {
  return WriteResult{.id = std::move(id), .outcome = as_asked ? Outcome::applied : Outcome::coerced, .value = std::move(value), .message = {}};
}

bool attribute_on(std::string const &text) { return text == "true" || text == "1"; }

} // namespace

// The overall gain, clamped into the device's range.
WriteResult SoapyDevice::write_gain(Value const &value, WriteState &state) {
  double const number = as_number(value).value_or(0);
  auto const back = set_on_channels(
      stream_channels(),
      [&](std::size_t channel_index) { return sdr->set_gain(soapysdr_rx, channel_index, std::clamp(number, gain_range.min, gain_range.max)); },
      [&](std::size_t channel_index) { return sdr->get_gain(soapysdr_rx, channel_index); });
  if(!back.has_value()) {
    return rejected("gain", back.error().message);
  }
  gain = back->value;
  state.settings_moved = true;
  return read_back_result("gain", back->agree && std::abs(gain - number) <= value_tolerance_abs, Value{gain});
}

// One gain element: its id maps to the device's element name, the request is clamped into the element's range.
WriteResult SoapyDevice::write_element_gain(Id const &id, Value const &value, WriteState &state) {
  double const number = as_number(value).value_or(0);
  std::string const &element = gain_id_to_name.at(id);
  SoapyRange const &bounds = gain_element_ranges[static_cast<std::size_t>(std::ranges::find(gain_elements, element) - gain_elements.begin())];
  auto const back = set_on_channels(
      stream_channels(),
      [&](std::size_t channel_index) { return sdr->set_gain(soapysdr_rx, channel_index, element, std::clamp(number, bounds.min, bounds.max)); },
      [&](std::size_t channel_index) { return sdr->get_gain(soapysdr_rx, channel_index, element); });
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  element_gains[element] = back->value;
  state.settings_moved = true;
  return read_back_result(id, back->agree && std::abs(back->value - number) <= value_tolerance_abs, Value{back->value});
}

// The antenna: the choice id maps to the device's antenna name; the read-back decides, not the request alone.
WriteResult SoapyDevice::write_antenna(Value const &value, WriteState &state) {
  auto const &wanted = std::get<std::string>(value);
  auto const back = set_on_channels(
      stream_channels(), [&](std::size_t channel_index) { return sdr->set_antenna(soapysdr_rx, channel_index, antenna_id_to_name.at(wanted)); },
      [&](std::size_t channel_index) { return sdr->get_antenna(soapysdr_rx, channel_index); });
  if(!back.has_value()) {
    return rejected("antenna", back.error().message);
  }
  antenna = back->value;
  state.settings_moved = true;
  Value const now = value_of("antenna");
  return read_back_result("antenna", back->agree && same_value(now, Value{wanted}), now);
}

// The settings a user writes on the receiver that each channel holds for itself; rf.mimo writes them again.
void SoapyDevice::remember_receive_setting(Id const &id, Value const &value) {
  bool const per_channel = id == "gain" || id.starts_with("gain.") || id == "antenna" || id == "agc.mode" || id == "rf.gfir" ||
                           id.starts_with("rf.dc_offset") || id.starts_with("rf.iq_balance.");
  if(!per_channel) {
    return;
  }
  std::erase_if(receive_settings, [&](auto const &entry) { return entry.first == id; });
  receive_settings.emplace_back(id, value); // in the order last written: an element's gain stays after the overall one
}

// Writes the remembered receive settings to every channel of the stream. Returns what did not take, empty when all did.
std::string SoapyDevice::replay_receive_settings() {
  std::string failed;
  for(auto const &[id, value] : Values{receive_settings}) {
    if(find_parameter(built_schema.parameters, id) == nullptr) {
      continue; // the channel the stream starts on has no such element
    }
    WriteState state;
    WriteResult result = rejected(id, {});
    if(id == "rf.gfir") {
      apply_gfir(std::get<bool>(value), result);
    } else if(auto applied = apply_change(0, id, value, state); applied.has_value()) {
      result = std::move(*applied);
    }
    if(result.outcome == Outcome::rejected) {
      failed += (failed.empty() ? "" : "; ") + id + ": " + result.message;
    }
  }
  read_settings();
  return failed;
}

// The write of rf.mimo: the toggle rebuilds the stream on both channels or back to the one, like a channel write; a
// write of the value the stream already runs reads back applied and rebuilds nothing.
Result<WriteResult> SoapyDevice::write_mimo(Value const &value, WriteState &state) {
  bool const both = std::get<bool>(value);
  WriteResult result = read_back_result("rf.mimo", true, Value{both});
  if(both == mimo) {
    return result;
  }
  if(auto const switched = switch_stream(channel, both); !switched.has_value()) {
    return std::unexpected(switched.error());
  }
  state.mimo_changed = true;
  if(both) {
    if(std::string const failed = replay_receive_settings(); !failed.empty()) {
      result.message = "not set on both channels: " + failed;
    }
    state.settings_moved = true;
  }
  return result;
}

// The write of the channel: clamped into the device's channels, and the stream is rebuilt here, so the entries after it
// in the same write reach the new channel (in order). While rf.mimo is on the stream runs on both channels and the
// write is rejected: the channel is ignored.
Result<WriteResult> SoapyDevice::write_channel(Value const &value, WriteState &state) {
  if(mimo) {
    return rejected("channel", "the stream runs on both channels while rf.mimo is on");
  }
  auto const wanted = std::get<std::int64_t>(value);
  std::int64_t const clamped = std::clamp<std::int64_t>(wanted, 0, static_cast<std::int64_t>(num_channels) - 1);
  state.new_channel = static_cast<std::size_t>(clamped);
  if(state.new_channel != channel) {
    if(auto const switched = switch_stream(state.new_channel, false); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
    state.channel_changed = true;
  }
  return read_back_result("channel", clamped == wanted, Value{clamped});
}

// The write of rf.oversampling: one of the allowed ratios; the device write follows the derivation and
// apply_receive_chain fills the result.
WriteResult SoapyDevice::write_oversampling(std::size_t index, Value const &value, WriteState &state) {
  auto const ratio = std::get<std::int64_t>(value);
  if(std::ranges::find(oversampling_ratios, ratio) == oversampling_ratios.end()) {
    return rejected("rf.oversampling", "not one of the oversampling ratios");
  }
  state.oversampling_entries.emplace_back(index, ratio);
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result("rf.oversampling", true, {});
}

// The write of rf.gfir: on or off; the device write follows the derivation and apply_receive_chain fills the result.
WriteResult SoapyDevice::write_gfir(std::size_t index, Value const &value, WriteState &state) {
  state.gfir_entries.emplace_back(index, std::get<bool>(value));
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result("rf.gfir", true, {});
}

// Writes one ad9361-phy device attribute and reads it back; nothing when the read fails.
Result<std::optional<std::string>> SoapyDevice::write_attribute(std::string const &attribute, std::string const &text) {
  if(auto const written = sdr->iio_device_attr_write("ad9361-phy", attribute, text); !written.has_value()) {
    return std::unexpected(written.error());
  }
  return sdr->iio_device_attr_read("ad9361-phy", attribute);
}

// The write of rf.dc_offset_mode: the Lime's through SoapySDR, the Pluto's through the libiio tracking attributes — one
// switch writes both and reads the first.
WriteResult SoapyDevice::write_dc_offset_mode(Value const &value, WriteState &state) {
  Id const id = "rf.dc_offset_mode";
  bool const wanted = std::get<bool>(value);
  bool agree = true;
  if(has_dc_offset_mode) {
    auto const back = set_on_channels(
        stream_channels(), [&](std::size_t channel_index) { return sdr->set_dc_offset_mode(soapysdr_rx, channel_index, wanted); },
        [&](std::size_t channel_index) { return sdr->get_dc_offset_mode(soapysdr_rx, channel_index); });
    if(!back.has_value()) {
      return rejected(id, back.error().message);
    }
    dc_offset_mode_auto = back->value;
    agree = back->agree;
  } else {
    char const *const text = wanted ? "true" : "false";
    auto const back = write_attribute("bb_dc_offset_tracking_en", text);
    if(!back.has_value()) {
      return rejected(id, back.error().message);
    }
    // NOLINTNEXTLINE(bugprone-unused-return-value): the first attribute carries the read-back; the second follows it
    (void)sdr->iio_device_attr_write("ad9361-phy", "rf_dc_offset_tracking_en", text);
    bb_dc_offset_tracking = back->has_value() && attribute_on(**back);
  }
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  bool const now = has_dc_offset_mode ? dc_offset_mode_auto : bb_dc_offset_tracking;
  return read_back_result(id, agree && now == wanted, Value{now});
}

// The write of one manual DC offset component (rf.dc_offset.re/.im): the complex value is set and read back.
WriteResult SoapyDevice::write_dc_offset_component(Id const &id, Value const &value, WriteState &state) {
  double const number = as_number(value).value_or(0);
  bool const real_part = id == "rf.dc_offset.re";
  std::complex<double> wanted = dc_offset; // the held value moves only with the device's read-back
  real_part ? wanted.real(number) : wanted.imag(number);
  auto const back = set_on_channels(
      stream_channels(), [&](std::size_t channel_index) { return sdr->set_dc_offset(soapysdr_rx, channel_index, wanted); },
      [&](std::size_t channel_index) { return sdr->get_dc_offset(soapysdr_rx, channel_index); });
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  dc_offset = back->value;
  double const component = real_part ? dc_offset.real() : dc_offset.imag();
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result(id, back->agree && values_equal(component, number), Value{component});
}

// The write of one IQ balance component (rf.iq_balance.re/.im): the complex value is set and read back.
WriteResult SoapyDevice::write_iq_balance_component(Id const &id, Value const &value, WriteState &state) {
  double const number = as_number(value).value_or(0);
  bool const real_part = id == "rf.iq_balance.re";
  std::complex<double> wanted = iq_balance; // the held value moves only with the device's read-back
  real_part ? wanted.real(number) : wanted.imag(number);
  auto const back = set_on_channels(
      stream_channels(), [&](std::size_t channel_index) { return sdr->set_iq_balance(soapysdr_rx, channel_index, wanted); },
      [&](std::size_t channel_index) { return sdr->get_iq_balance(soapysdr_rx, channel_index); });
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  iq_balance = back->value;
  double const component = real_part ? iq_balance.real() : iq_balance.imag();
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result(id, back->agree && values_equal(component, number), Value{component});
}

// The write of rf.iq_tracking: the libiio quadrature_tracking_en attribute.
WriteResult SoapyDevice::write_iq_tracking(Value const &value, WriteState &state) {
  Id const id = "rf.iq_tracking";
  bool const wanted = std::get<bool>(value);
  auto const back = write_attribute("quadrature_tracking_en", wanted ? "true" : "false");
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  iq_tracking = back->has_value() ? std::optional<bool>{attribute_on(**back)} : std::nullopt;
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result(id, iq_tracking == wanted, value_of(id));
}

// The write of agc.mode: over ip: the libiio gain_control_mode attribute carries all four choices, over usb the
// module's gain mode its two.
WriteResult SoapyDevice::write_agc_mode(Value const &value, WriteState &state) {
  Id const id = "agc.mode";
  auto const &wanted = std::get<std::string>(value);
  bool agree = true;
  if(agc_libiio) {
    if(auto const written = sdr->iio_channel_attr_write("ad9361-phy", "voltage0", "gain_control_mode", wanted); !written.has_value()) {
      return rejected(id, written.error().message);
    }
    agc_mode = sdr->iio_channel_attr_read("ad9361-phy", "voltage0", "gain_control_mode").value_or(wanted);
  } else {
    auto const back = set_on_channels(
        stream_channels(), [&](std::size_t channel_index) { return sdr->set_gain_mode(soapysdr_rx, channel_index, wanted == "slow_attack"); },
        [&](std::size_t channel_index) { return sdr->get_gain_mode(soapysdr_rx, channel_index); });
    if(!back.has_value()) {
      return rejected(id, back.error().message);
    }
    gain_mode_auto = back->value;
    agree = back->agree;
  }
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  Value const now = value_of(id);
  return read_back_result(id, agree && same_value(now, Value{wanted}), now);
}

// The write of rf.freq_correction: the libiio xo_correction attribute, written to the driver at run time only and read
// back; nothing is stored in the device's flash or EEPROM.
WriteResult SoapyDevice::write_freq_correction(Value const &value, WriteState &state) {
  Id const id = "rf.freq_correction";
  double const number = as_number(value).value_or(0);
  auto const back = write_attribute("xo_correction", std::to_string(number));
  if(!back.has_value()) {
    return rejected(id, back.error().message);
  }
  freq_correction_value = back->has_value() ? parse_number(**back).value_or(number) : number;
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return read_back_result(id, values_equal(freq_correction_value, number), Value{freq_correction_value});
}

// The write of clock.source: one of the device's clock sources, set and read back.
WriteResult SoapyDevice::write_clock_source(Value const &value) {
  auto const &wanted = std::get<std::string>(value);
  if(auto const set = sdr->set_clock_source(wanted); !set.has_value()) {
    return rejected("clock.source", set.error().message);
  }
  clock_source = sdr->get_clock_source();
  return read_back_result("clock.source", clock_source == wanted, Value{clock_source});
}

// The write of clock.reference_rate: the device clamps a negative rate to 0 and reads 0 while the source is internal;
// the read-back decides applied or coerced.
WriteResult SoapyDevice::write_clock_reference_rate(Value const &value) {
  double const number = as_number(value).value_or(0);
  if(auto const set = sdr->set_reference_clock_rate(number); !set.has_value()) {
    return rejected("clock.reference_rate", set.error().message);
  }
  reference_clock_rate_hz = sdr->get_reference_clock_rate();
  return read_back_result("clock.reference_rate", values_equal(reference_clock_rate_hz, number), Value{reference_clock_rate_hz});
}

// The receive-chain writes that follow the derivation: the oversampling ratio and the GFIR LPF, each written and read
// back; the read-back decides applied or coerced and stamps the stale samples.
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

// The GFIR LPF on every channel of the stream, read back from each.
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
