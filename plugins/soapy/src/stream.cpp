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
    rx.forget_buffer();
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
  ReceiveStream::Setup setup;
  setup.channels = stream_channels();
  setup.args.emplace("skipCal", "true");
  setup.buffer = wanted_buffer();
  setup.module_queues = driver_key == "PlutoSDR";
  if(setup.buffer != 0) {
    setup.args.emplace("bufflen", std::to_string(setup.buffer));
  }
  if(driver == "rtlsdr") {
    setup.args.emplace("bufflen", std::to_string(2 * rtlsdr_transfer)); // in bytes, two a sample
    setup.args.emplace("buffers", std::to_string(rtlsdr_transfers));
  }
  if(auto const opened = rx.open(setup); !opened.has_value() || !activate) {
    return opened;
  }
  auto activated = rx.activate();
  if(!activated.has_value()) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): it is not active, so the close cannot fail
    (void)rx.close();
  }
  return activated;
}

Result<void> SoapyDevice::teardown_stream() {
  if(!rx.is_open()) {
    return {};
  }
  if(auto const closed = rx.close(); !closed.has_value()) {
    return closed;
  }
  stream_sequence = 0;
  return {};
}

} // namespace rfbench::plugins::soapy
