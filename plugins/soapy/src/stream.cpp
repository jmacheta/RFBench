#include "soapy_internal.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// The plutosdr module's native RX full scale (SoapyPlutoSDR getNativeStreamFormat).
constexpr float cs16_full_scale = 2048.0F;

} // namespace

// Written here because SoapyLMS7 needs the rate configured before activateStream and the open writes nothing. The LO is not
// written: the window was placed around the one the device holds.
Result<void> SoapyDevice::apply_stream_settings() {
  auto const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(!derived.has_value()) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.error(), .id = ""}};
  }
  std::vector<std::size_t> const channels = stream_channels();
  bool const transmitting = generator != nullptr && generator->is_on();
  if(transmitting) {
    generator->pause(); // the rate is shared with the output; a failure below switches it off
  }
  for(std::size_t const channel_index : channels) {
    forget_stream_buffer();
    if(auto const set = sdr->set_sample_rate(soapysdr_rx, channel_index, derived->rate); !set.has_value()) {
      return std::unexpected(set.error());
    }
    if(!bandwidth_range.empty()) {
      if(auto const set = set_receive_bandwidth(channel_index, derived->bandwidth); !set.has_value()) {
        return std::unexpected(set.error());
      }
    }
  }
  if(profile.cached && !held_settings_sent) {
    if(auto const sent = send_held_settings(derived->lo); !sent.has_value()) {
      return sent;
    }
  }
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channels.front());
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channels.front());
  if(auto const set = write_gfir_passband(); !set.has_value()) {
    return set;
  }
  return transmitting ? generator->resume(sample_rate) : Result<void>{};
}

// Such a module reads gains and a frequency the device was never given.
Result<void> SoapyDevice::send_held_settings(double lo_hz) {
  if(auto const set = tune_receiver(channel, lo_hz); !set.has_value()) {
    return set;
  }
  bool const automatic = has_gain_mode && sdr->get_gain_mode(soapysdr_rx, channel);
  if(has_gain_mode) {
    if(auto const set = sdr->set_gain_mode(soapysdr_rx, channel, automatic); !set.has_value()) {
      return set;
    }
  }
  if(!automatic) {
    if(auto const set = snap_gains(channel); !set.has_value()) {
      return set;
    }
  }
  frequency = sdr->get_frequency(soapysdr_rx, channel);
  read_gains(0);
  held_settings_sent = true;
  return {};
}

Result<void> SoapyDevice::setup_and_activate(bool activate) {
  std::map<std::string, std::string> args{{"skipCal", "true"}};
  stream_buffer = wanted_buffer();
  if(stream_buffer != 0) {
    args.emplace("bufflen", std::to_string(stream_buffer));
  }
  if(driver == "rtlsdr") {
    args.emplace("bufflen", std::to_string(2 * rtlsdr_transfer)); // in bytes, two a sample
    args.emplace("buffers", std::to_string(rtlsdr_transfers));
  }
  stale_samples = 0;
  block_fill = 0;
  auto const handle = sdr->setup_stream(soapysdr_rx, stream_format, stream_channels(), args);
  if(!handle.has_value()) {
    return std::unexpected(handle.error());
  }
  stream = *handle;
  if(!activate) {
    return {};
  }
  auto const activated = sdr->activate_stream(stream);
  if(!activated.has_value()) {
    sdr->close_stream(stream);
    stream = nullptr;
    return std::unexpected(activated.error());
  }
  stream_active = true;
  host_origin.reset();
  return {};
}

Result<void> SoapyDevice::teardown_stream() {
  if(stream == nullptr) {
    return {};
  }
  if(stream_active) {
    if(auto const deactivated = sdr->deactivate_stream(stream); !deactivated.has_value()) {
      return std::unexpected(deactivated.error());
    }
    stream_active = false;
  }
  sdr->close_stream(stream);
  stream = nullptr;
  stream_sequence = 0;
  stale_before_ns = 0; // the next stream has its own clock
  return {};
}

std::array<void *, 2> SoapyDevice::read_buffers(std::size_t offset) {
  void *const first = cs16 ? static_cast<void *>(cs16_buffer.data() + (2 * offset)) : static_cast<void *>(read_buffer.data() + offset);
  void *second = nullptr;
  if(mimo) {
    second = cs16 ? static_cast<void *>(cs16_buffer2.data() + (2 * offset)) : static_cast<void *>(read_buffer2.data() + offset);
  }
  return {first, second};
}

void SoapyDevice::mark_stale() {
  if(!stream_active) {
    return; // nothing is queued, and the next run starts anew
  }
  // Without a new settings sequence the run goes on, over a hole.
  gap_pending = true;
  iq_time_s += sample_rate > 0 ? static_cast<double>(block_fill) / sample_rate : 0;
  block_fill = 0;
  stale_samples = 0;
  stale_before_ns = 0;
  if(auto const now_ns = sdr->stream_time_ns(stream); now_ns.has_value()) {
    double const in_flight_s = sample_rate > 0 ? static_cast<double>(profile.in_flight) / sample_rate : 0;
    stale_before_ns = *now_ns + settle_ns + std::llround(in_flight_s * 1e9);
    return;
  }
  drain_queue();
  stale_samples = profile.in_flight + queued_samples();
}

std::size_t SoapyDevice::queued_samples() const {
  if(driver_key != "PlutoSDR" || stream_buffer == stale_buffer) {
    return 0;
  }
  // Without a length of ours, the module's own: 1/60 s, up to the next power of two.
  constexpr double module_buffers_per_second = 60;
  std::size_t const length = stream_buffer != 0 ? stream_buffer : std::bit_ceil(static_cast<std::size_t>(sample_rate / module_buffers_per_second));
  return plutosdr_stale_buffers * length;
}

// What arrived while the device was tuned. An error shows again at the next read.
void SoapyDevice::drain_queue() {
  for(std::size_t drained = 0; drained < profile.queue;) {
    std::array const buffs = read_buffers();
    StreamRead const read = sdr->read_stream(stream, buffs.data(), block_size(), 0);
    if(read.result <= 0) {
      return;
    }
    drained += static_cast<std::size_t>(read.result);
  }
}

void SoapyDevice::convert_cs16(std::size_t count) {
  auto const convert = [count](std::vector<std::int16_t> const &raw, std::vector<std::complex<float>> &out) {
    for(std::size_t const sample : iota(std::size_t{0}, count)) {
      out[sample] =
          std::complex<float>(static_cast<float>(raw[2 * sample]) / cs16_full_scale, static_cast<float>(raw[(2 * sample) + 1]) / cs16_full_scale);
    }
  };
  convert(cs16_buffer, read_buffer);
  if(mimo) {
    convert(cs16_buffer2, read_buffer2);
  }
}

} // namespace rfbench::plugins::soapy
