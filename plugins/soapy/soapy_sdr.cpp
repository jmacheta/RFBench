// The real Soapy interface over SoapySDR::Device (doc/plugins/soapy.md §2a): the only file of the plugin that includes the
// SoapySDR headers. Receive only — it never sets up a TX stream, never writes, and never passes soapysdr_tx (§2b).

#include <SoapySDR/Constants.h>
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Types.hpp>

#include <atomic>
#include <exception>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "soapy_device.hpp"

namespace rfbench::plugins::soapy {
namespace {

using namespace rfbench::device;

// The plutosdr module holds its libiio context in a file-static that the first make creates and the first destructor
// destroys (PlutoSDR_Settings.cpp:6, 17-28, 63-67), so two plutosdr devices at once would dangle; this counts the open
// plutosdr sessions and make_soapy_sdr refuses a second one (doc/plugins/soapy.md §6a).
std::atomic<int> plutosdr_sessions{0};

SoapyRangeList to_soapy_ranges(SoapySDR::RangeList const &ranges) {
  SoapyRangeList out;
  out.reserve(ranges.size());
  for (SoapySDR::Range const &range : ranges) {
    out.push_back(SoapyRange{range.minimum(), range.maximum(), range.step()});
  }
  return out;
}

// Runs a SoapySDR call that returns nothing and maps a thrown driver exception to a device error, so none escapes (§2a).
template <class Call> device::Result<void> call(Call &&action, char const *what) {
  try {
    action();
    return {};
  } catch (std::exception const &failure) {
    return std::unexpected{device::Error{device::Code::device_error, std::string{"soapy: "} + what + " failed: " + failure.what(), {}}};
  }
}

// One SoapySDR::Device wrapped as the Soapy interface; unmake'd in the destructor, after the stream is closed.
class SoapySdr final : public Soapy {
public:
  SoapySdr(SoapySDR::Device *device, bool plutosdr) : device_(device), plutosdr_(plutosdr) {}
  ~SoapySdr() override {
    if (device_ != nullptr) {
      try {
        SoapySDR::Device::unmake(device_);
      } catch (...) {
        // no exception crosses the plugin boundary; the process ends with the device anyway
      }
      device_ = nullptr;
    }
    if (plutosdr_) {
      --plutosdr_sessions; // the module's single context is free again (§6a)
    }
  }
  SoapySdr(SoapySdr const &) = delete;
  SoapySdr &operator=(SoapySdr const &) = delete;

  std::string driver_key() override { return device_->getDriverKey(); }
  std::string hardware_key() override { return device_->getHardwareKey(); }
  std::map<std::string, std::string> hardware_info() override { return device_->getHardwareInfo(); }
  std::size_t num_channels(int direction) override { return device_->getNumChannels(direction); }

  SoapyRangeList frequency_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device_->getFrequencyRange(direction, channel));
  }
  SoapyRangeList sample_rate_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device_->getSampleRateRange(direction, channel));
  }
  SoapyRangeList bandwidth_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device_->getBandwidthRange(direction, channel));
  }
  SoapyRange gain_range(int direction, std::size_t channel) override {
    SoapySDR::Range const range = device_->getGainRange(direction, channel);
    return SoapyRange{range.minimum(), range.maximum(), range.step()};
  }
  SoapyRange gain_range(int direction, std::size_t channel, std::string const &element) override {
    SoapySDR::Range const range = device_->getGainRange(direction, channel, element);
    return SoapyRange{range.minimum(), range.maximum(), range.step()};
  }
  std::vector<std::string> list_gains(int direction, std::size_t channel) override { return device_->listGains(direction, channel); }
  std::vector<std::string> list_antennas(int direction, std::size_t channel) override { return device_->listAntennas(direction, channel); }

  double get_frequency(int direction, std::size_t channel) override { return device_->getFrequency(direction, channel); }
  device::Result<void> set_frequency(int direction, std::size_t channel, double hz) override {
    return call([&] { device_->setFrequency(direction, channel, hz); }, "setFrequency");
  }
  double get_sample_rate(int direction, std::size_t channel) override { return device_->getSampleRate(direction, channel); }
  device::Result<void> set_sample_rate(int direction, std::size_t channel, double hz) override {
    return call([&] { device_->setSampleRate(direction, channel, hz); }, "setSampleRate");
  }
  double get_bandwidth(int direction, std::size_t channel) override { return device_->getBandwidth(direction, channel); }
  device::Result<void> set_bandwidth(int direction, std::size_t channel, double hz) override {
    return call([&] { device_->setBandwidth(direction, channel, hz); }, "setBandwidth");
  }
  double get_gain(int direction, std::size_t channel) override { return device_->getGain(direction, channel); }
  device::Result<void> set_gain(int direction, std::size_t channel, double db) override {
    return call([&] { device_->setGain(direction, channel, db); }, "setGain");
  }
  double get_gain(int direction, std::size_t channel, std::string const &element) override {
    return device_->getGain(direction, channel, element);
  }
  device::Result<void> set_gain(int direction, std::size_t channel, std::string const &element, double db) override {
    return call([&] { device_->setGain(direction, channel, element, db); }, "setGain");
  }
  std::string get_antenna(int direction, std::size_t channel) override { return device_->getAntenna(direction, channel); }
  device::Result<void> set_antenna(int direction, std::size_t channel, std::string const &name) override {
    return call([&] { device_->setAntenna(direction, channel, name); }, "setAntenna");
  }

  // skipCal: SoapyLMS7 otherwise runs a calibration in activateStream, which uses the chip's internal TX loopback (soapy.md §2b).
  device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                      std::map<std::string, std::string> const &kwargs) override {
    try {
      SoapySDR::Kwargs args;
      for (auto const &[key, value] : kwargs) {
        args[key] = value;
      }
      SoapySDR::Stream *stream = device_->setupStream(direction, format, channels, args);
      return static_cast<void *>(stream);
    } catch (std::exception const &failure) {
      return std::unexpected{Error{Code::device_error, std::string{"soapy: setupStream failed: "} + failure.what(), {}}};
    }
  }
  // Both map a thrown driver exception and a negative code, so none escapes the plugin boundary (§2a); the destructor
  // deactivates, and a throw there would end the process.
  device::Result<void> activate_stream(void *stream) override {
    try {
      int const result = device_->activateStream(static_cast<SoapySDR::Stream *>(stream), 0, 0, 0);
      if (result != 0) {
        return std::unexpected{Error{Code::device_error, "soapy: activateStream failed with code " + std::to_string(result), {}}};
      }
      return {};
    } catch (std::exception const &failure) {
      return std::unexpected{Error{Code::device_error, std::string{"soapy: activateStream failed: "} + failure.what(), {}}};
    }
  }
  device::Result<void> deactivate_stream(void *stream) override {
    try {
      int const result = device_->deactivateStream(static_cast<SoapySDR::Stream *>(stream), 0, 0);
      if (result != 0) {
        return std::unexpected{Error{Code::device_error, "soapy: deactivateStream failed with code " + std::to_string(result), {}}};
      }
      return {};
    } catch (std::exception const &failure) {
      return std::unexpected{Error{Code::device_error, std::string{"soapy: deactivateStream failed: "} + failure.what(), {}}};
    }
  }
  StreamRead read_stream(void *stream, void *buffer, std::size_t num_elems, long timeout_us) override {
    void *buffs[1] = {buffer};
    int flags = 0;
    long long time_ns = 0;
    int const result = device_->readStream(static_cast<SoapySDR::Stream *>(stream), buffs, num_elems, flags, time_ns, timeout_us);
    return StreamRead{static_cast<long>(result), flags, time_ns};
  }
  long long stream_time_ns(void *stream) override {
    size_t chan_mask = 0;
    int flags = 0;
    long long time_ns = 0;
    // readStreamStatus reports the stream's own clock; a driver that answers nothing leaves time at 0 (soapy.md §3).
    try {
      device_->readStreamStatus(static_cast<SoapySDR::Stream *>(stream), chan_mask, flags, time_ns, 0);
    } catch (std::exception const &) {
      time_ns = 0; // no exception crosses the plugin boundary; a stream without a clock reads as no time
    }
    return (flags & SOAPY_SDR_HAS_TIME) != 0 ? time_ns : 0;
  }
  void close_stream(void *stream) override {
    // closeStream throws in a driver that lost the stream, and the device destructor calls this; nothing escapes.
    (void)call([&] { device_->closeStream(static_cast<SoapySDR::Stream *>(stream)); }, "closeStream");
  }

private:
  SoapySDR::Device *device_;
  bool plutosdr_;
};

} // namespace

device::Result<std::unique_ptr<Soapy>> make_soapy_sdr(std::string const &driver, std::optional<std::string> const &serial,
                                                      std::optional<std::string> const &uri) {
  bool const pluto = driver == "plutosdr";
  // The module holds one libiio context per process; take the slot atomically before the make so two concurrent plutosdr
  // opens cannot both pass the check and dangle the first context (§6a).
  if (pluto && plutosdr_sessions.fetch_add(1) > 0) {
    --plutosdr_sessions;
    return std::unexpected{Error{Code::busy, "soapy: a plutosdr device is already open; the module holds one libiio context per process", {}}};
  }
  SoapySDR::Kwargs args;
  args["driver"] = driver;
  if (serial.has_value()) {
    args["serial"] = *serial;
  }
  if (uri.has_value()) {
    args["uri"] = *uri;
  }
  SoapySDR::Device *device = nullptr;
  try {
    device = SoapySDR::Device::make(args);
  } catch (std::exception const &failure) {
    if (pluto) {
      --plutosdr_sessions;
    }
    return std::unexpected{Error{Code::device_error, std::string{"soapy: cannot make the device: "} + failure.what(), {}}};
  }
  if (device == nullptr) {
    if (pluto) {
      --plutosdr_sessions;
    }
    return std::unexpected{Error{Code::invalid_argument, "soapy: no device for driver " + driver, {}}};
  }
  return std::make_unique<SoapySdr>(device, pluto);
}

std::vector<std::map<std::string, std::string>> enumerate_soapy(std::string const &driver) {
  std::vector<std::map<std::string, std::string>> out;
  try {
    // Only this driver is enumerated, so no other module's device is opened (doc/plugins/soapy.md §1).
    SoapySDR::KwargsList const list = SoapySDR::Device::enumerate("driver=" + driver);
    for (SoapySDR::Kwargs const &kwargs : list) {
      out.push_back(kwargs);
    }
  } catch (...) {
    // enumeration failed: discovery returns with what it has (nothing from this driver)
  }
  return out;
}

} // namespace rfbench::plugins::soapy