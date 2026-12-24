// The RX stream of the soapy plugin and its buffers: the settings it starts with, setup and teardown, the read's buffer list,
// the stale-sample mark and the cs16 conversion.

#include "soapy_internal.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// The native RX full scale of the plutosdr module's CS16 stream (SoapyPlutoSDR getNativeStreamFormat,
// PlutoSDR_Streaming.cpp:26-35); the plugin's CS16 path converts the module's int16 I/Q pairs by this. LimeSDR keeps
// CF32, so no other full scale is needed.
constexpr float cs16_full_scale = 2048.0F;

} // namespace

// The rate and the bandwidth the current window derives, written before the stream runs: the acquisition is their
// moment — SoapyLMS7 needs the sample rate configured before activateStream — and the open writes neither. The LO is
// not written: the window was placed around the LO the device holds. The rate and the bandwidth are shared: every
// channel of the stream runs at the one derivation's values.
Result<void> SoapyDevice::apply_stream_settings() {
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  std::vector<std::size_t> const channels = stream_channels();
  bool const transmitting = generator != nullptr && generator->is_on();
  if(transmitting) {
    generator->pause(); // the rate is shared with the output; a failure below switches it off
  }
  for(std::size_t const channel_index : channels) {
    forget_stream_buffer();
    if(auto const set = sdr->set_sample_rate(soapysdr_rx, channel_index, derived.rate); !set.has_value()) {
      return std::unexpected(set.error());
    }
    if(!bandwidth_range.empty()) {
      if(auto const set = set_receive_bandwidth(channel_index, derived.bandwidth); !set.has_value()) {
        return std::unexpected(set.error());
      }
    }
  }
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channels.front());
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channels.front());
  if(auto const set = write_gfir_passband(); !set.has_value()) {
    return set;
  }
  return transmitting ? generator->resume(sample_rate) : Result<void>{};
}

// Sets up the RX stream on the channels it runs on and activates it when asked; a rebuild while idle does not activate,
// so an idle device stays idle.
Result<void> SoapyDevice::setup_and_activate(bool activate) {
  std::map<std::string, std::string> args{{"skipCal", "true"}};
  stream_buffer = wanted_buffer();
  if(stream_buffer != 0) {
    args.emplace("bufflen", std::to_string(stream_buffer));
  }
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
  stream_sequence = 0; // the iq run restarts on the next stream
  stale_before_ns = 0; // which has its own clock
  return {};
}

// The read's buffer list: one entry per stream channel — the CS16 buffer on the module's int16 path, the second
// channel's float buffer when the stream runs on both, and no second entry otherwise.
std::array<void *, 2> SoapyDevice::read_buffers(std::size_t offset) {
  void *const first = cs16 ? static_cast<void *>(cs16_buffer.data() + (2 * offset)) : static_cast<void *>(read_buffer.data() + offset);
  void *second = nullptr;
  if(mimo) {
    second = cs16 ? static_cast<void *>(cs16_buffer2.data() + (2 * offset)) : static_cast<void *>(read_buffer2.data() + offset);
  }
  return {first, second};
}

void SoapyDevice::mark_stale() {
  long long const now_ns = sdr->stream_time_ns(stream);
  stale_before_ns = now_ns > 0 ? now_ns + settle_ns : 0; // a driver without a stream time drops nothing
}

// The module's CS16 path memcpy's raw int16 I/Q pairs; they become full-scale complex floats, so the frames and the FFT
// see the same buffers as on a CF32 stream.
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
