// The real Soapy interface over SoapySDR::Device: the only file of the plugin that includes the SoapySDR headers.
// It passes the direction through; only the generator asks for transmit.

#include <SoapySDR/Constants.h>
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Types.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/plugins/soapy/soapy_device.hpp"

#include "iio_access.hpp"

namespace rfbench::plugins::soapy {
namespace {

using namespace rfbench::device;

constexpr double lime_dead_hz = 1200e6;

// The plutosdr module holds its libiio context in a file-static that the first make creates and the first destructor
// destroys (PlutoSDR_Settings.cpp:6, 17-28, 63-67), so two plutosdr devices at once would dangle; this counts the open
// plutosdr sessions and make_soapy_sdr refuses a second one.
std::atomic<int> &plutosdr_sessions() {
  static std::atomic<int> sessions{0};
  return sessions;
}

SoapyRangeList to_soapy_ranges(SoapySDR::RangeList const &ranges) {
  SoapyRangeList out;
  out.reserve(ranges.size());
  for(SoapySDR::Range const &range : ranges) {
    out.push_back(SoapyRange{.min = range.minimum(), .max = range.maximum(), .step = range.step()});
  }
  return out;
}

// Runs a SoapySDR call that returns nothing and maps a thrown driver exception to a device error, so none escapes.
template <class Call> device::Result<void> call(Call &&action, char const *what) {
  try {
    std::forward<Call>(action)();
    return {};
  } catch(std::exception const &failure) {
    return std::unexpected{
        device::Error{.code = device::Code::device_error, .message = std::string{"soapy: "} + what + " failed: " + failure.what(), .id = ""}};
  }
}

// Runs a SoapySDR call that returns a value and answers `fallback` when the driver throws, so no exception escapes.
template <class Value, class Call> Value guarded(Call &&action, Value fallback) {
  try {
    return std::forward<Call>(action)();
  } catch(std::exception const &) {
    return fallback;
  }
}

// SoapyPlutoSDR keeps what it found in a static vector without a lock: two enumerations at once corrupt the heap.
std::mutex &enumeration_mutex() {
  static std::mutex mutex;
  return mutex;
}

// One SoapySDR::Device wrapped as the Soapy interface; unmake'd in the destructor, after the stream is closed.
class SoapySdr final : public Soapy {
public:
  SoapySdr(SoapySDR::Device *device, std::string const &driver, std::optional<std::string> const &uri)
      : device(device), plutosdr(driver == "plutosdr"), lime(driver == "lime") {
    // The libiio rows exist over the Ethernet transport only: a second context on a USB device resets the module's
    // pipes when it is created, so the plugin's own context is opened for `ip:` uris only. A failed open leaves the
    // libiio attributes absent, not the device unusable.
    if(plutosdr && uri.has_value() && uri->starts_with("ip:")) {
      iio = IioAccess::open(*uri);
    }
  }
  ~SoapySdr() override {
    if(device != nullptr) {
      try {
        SoapySDR::Device::unmake(device);
      } catch(...) { // NOLINT(bugprone-empty-catch): no exception crosses the plugin boundary; the device is gone anyway
      }
      device = nullptr;
    }
    if(plutosdr) {
      --plutosdr_sessions(); // the module's single context is free again
    }
  }
  SoapySdr(SoapySdr const &) = delete;
  SoapySdr &operator=(SoapySdr const &) = delete;
  SoapySdr(SoapySdr &&) = delete;
  SoapySdr &operator=(SoapySdr &&) = delete;

  std::string driver_key() override { return device->getDriverKey(); }
  std::string hardware_key() override { return device->getHardwareKey(); }
  std::map<std::string, std::string> hardware_info() override { return device->getHardwareInfo(); }
  std::size_t num_channels(int direction) override { return device->getNumChannels(direction); }

  SoapyRangeList frequency_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device->getFrequencyRange(direction, channel));
  }
  SoapyRangeList sample_rate_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device->getSampleRateRange(direction, channel));
  }
  SoapyRangeList bandwidth_range(int direction, std::size_t channel) override {
    return to_soapy_ranges(device->getBandwidthRange(direction, channel));
  }
  SoapyRange gain_range(int direction, std::size_t channel) override {
    SoapySDR::Range const range = device->getGainRange(direction, channel);
    return SoapyRange{.min = range.minimum(), .max = range.maximum(), .step = range.step()};
  }
  SoapyRange gain_range(int direction, std::size_t channel, std::string const &element) override {
    SoapySDR::Range const range = device->getGainRange(direction, channel, element);
    return SoapyRange{.min = range.minimum(), .max = range.maximum(), .step = range.step()};
  }
  std::vector<std::string> list_gains(int direction, std::size_t channel) override { return device->listGains(direction, channel); }
  std::vector<std::string> list_antennas(int direction, std::size_t channel) override { return device->listAntennas(direction, channel); }

  double get_frequency(int direction, std::size_t channel) override { return device->getFrequency(direction, channel); }
  device::Result<void> set_frequency(int direction, std::size_t channel, double wanted_hz) override {
    // LimeSuite leaves the receive LO unlocked at exactly 1200 MHz and reports no error; 1 Hz beside it locks.
    double const frequency_hz = lime && direction == SOAPY_SDR_RX && std::abs(wanted_hz - lime_dead_hz) < 1 ? lime_dead_hz + 1 : wanted_hz;
    // The LimeSDR's receivers share one LO, but LimeSuite tunes each channel by itself: while it holds different
    // frequencies for the two, received or not, it parks the LO between them, shifts each back digitally and sets the
    // sample rate anew, which stalls a running stream for 0.3 s; the shift of a channel it is not asked to tune can stay
    // on, and that channel then reads a wrong frequency until the device is reopened.
    // Both received: the other channel is given the frequency first, by the LO's own call, and its own turn has nothing
    // left to do. One received: a frequency held for the other is taken away (0: none) before the first tune.
    constexpr double lime_lo_min_hz = 30e6; // below it LimeSuite mixes digitally
    bool const shared = lime && direction == SOAPY_SDR_RX;
    bool const pair = shared && rx_pair && frequency_hz >= lime_lo_min_hz;
    if(pair && channel == 1 && pair_hz == frequency_hz) {
      return {};
    }
    std::size_t const other = 1 - channel;
    return call(
        [&] {
          pair_hz = shared ? 0 : pair_hz;
          if(pair) {
            device->setFrequency(direction, other, "RF", frequency_hz);
            clear_shift(other);
          } else if(shared && !rx_pair && holds_frequency[other]) {
            device->setFrequency(direction, other, 0);
            clear_shift(other);
            clear_shift(channel);
            holds_frequency[other] = false;
          }
          device->setFrequency(direction, channel, frequency_hz);
          if(shared) {
            holds_frequency[channel] = true;
            holds_frequency[other] = holds_frequency[other] || pair;
            pair_hz = pair && channel == 0 ? frequency_hz : 0;
          }
        },
        "setFrequency");
  }
  double get_sample_rate(int direction, std::size_t channel) override { return device->getSampleRate(direction, channel); }
  device::Result<void> set_sample_rate(int direction, std::size_t channel, double rate_hz) override {
    return call([&] { device->setSampleRate(direction, channel, rate_hz); }, "setSampleRate");
  }
  double get_bandwidth(int direction, std::size_t channel) override { return device->getBandwidth(direction, channel); }
  device::Result<void> set_bandwidth(int direction, std::size_t channel, double bandwidth_hz) override {
    return call([&] { device->setBandwidth(direction, channel, bandwidth_hz); }, "setBandwidth");
  }
  double get_gain(int direction, std::size_t channel) override { return device->getGain(direction, channel); }
  device::Result<void> set_gain(int direction, std::size_t channel, double gain_db) override {
    return call([&] { device->setGain(direction, channel, gain_db); }, "setGain");
  }
  double get_gain(int direction, std::size_t channel, std::string const &element) override { return device->getGain(direction, channel, element); }
  device::Result<void> set_gain(int direction, std::size_t channel, std::string const &element, double gain_db) override {
    return call([&] { device->setGain(direction, channel, element, gain_db); }, "setGain");
  }
  std::string get_antenna(int direction, std::size_t channel) override { return device->getAntenna(direction, channel); }
  device::Result<void> set_antenna(int direction, std::size_t channel, std::string const &name) override {
    return call([&] { device->setAntenna(direction, channel, name); }, "setAntenna");
  }

  // The frontend corrections and the gain mode: each behind the device's has_* answer, so a driver that lacks one says
  // so and the plugin offers no parameter for it.
  bool has_dc_offset_mode(int direction, std::size_t channel) override {
    return guarded([&] { return device->hasDCOffsetMode(direction, channel); }, false);
  }
  bool get_dc_offset_mode(int direction, std::size_t channel) override {
    return guarded([&] { return device->getDCOffsetMode(direction, channel); }, false);
  }
  device::Result<void> set_dc_offset_mode(int direction, std::size_t channel, bool automatic) override {
    return call([&] { device->setDCOffsetMode(direction, channel, automatic); }, "setDCOffsetMode");
  }
  bool has_dc_offset(int direction, std::size_t channel) override {
    return guarded([&] { return device->hasDCOffset(direction, channel); }, false);
  }
  std::complex<double> get_dc_offset(int direction, std::size_t channel) override {
    return guarded([&] { return device->getDCOffset(direction, channel); }, std::complex<double>{});
  }
  device::Result<void> set_dc_offset(int direction, std::size_t channel, std::complex<double> offset) override {
    return call([&] { device->setDCOffset(direction, channel, offset); }, "setDCOffset");
  }
  bool has_iq_balance(int direction, std::size_t channel) override {
    return guarded([&] { return device->hasIQBalance(direction, channel); }, false);
  }
  std::complex<double> get_iq_balance(int direction, std::size_t channel) override {
    return guarded([&] { return device->getIQBalance(direction, channel); }, std::complex<double>{});
  }
  device::Result<void> set_iq_balance(int direction, std::size_t channel, std::complex<double> balance) override {
    return call([&] { device->setIQBalance(direction, channel, balance); }, "setIQBalance");
  }
  bool has_gain_mode(int direction, std::size_t channel) override {
    return guarded([&] { return device->hasGainMode(direction, channel); }, false);
  }
  bool get_gain_mode(int direction, std::size_t channel) override {
    return guarded([&] { return device->getGainMode(direction, channel); }, false);
  }
  device::Result<void> set_gain_mode(int direction, std::size_t channel, bool automatic) override {
    return call([&] { device->setGainMode(direction, channel, automatic); }, "setGainMode");
  }

  // The clocking.
  std::vector<std::string> list_clock_sources() override {
    return guarded([&] { return device->listClockSources(); }, std::vector<std::string>{});
  }
  std::string get_clock_source() override {
    return guarded([&] { return device->getClockSource(); }, std::string{});
  }
  device::Result<void> set_clock_source(std::string const &source) override {
    return call([&] { device->setClockSource(source); }, "setClockSource");
  }
  double get_reference_clock_rate() override {
    return guarded([&] { return device->getReferenceClockRate(); }, 0.0);
  }
  device::Result<void> set_reference_clock_rate(double rate_hz) override {
    return call([&] { device->setReferenceClockRate(rate_hz); }, "setReferenceClockRate");
  }
  double get_master_clock_rate() override {
    return guarded([&] { return device->getMasterClockRate(); }, 0.0);
  }

  // The settings: a read answers nullopt when the driver throws or carries no such setting (an empty string).
  std::optional<std::string> read_setting(int direction, std::size_t channel, std::string const &key) override {
    return guarded(
        [&]() -> std::optional<std::string> {
          std::string const value = device->readSetting(direction, channel, key);
          return value.empty() ? std::nullopt : std::optional<std::string>{value};
        },
        std::optional<std::string>{});
  }
  device::Result<void> write_setting(int direction, std::size_t channel, std::string const &key, std::string const &value) override {
    return call([&] { device->writeSetting(direction, channel, key, value); }, "writeSetting");
  }
  std::optional<std::string> read_device_setting(std::string const &key) override {
    return guarded(
        [&]() -> std::optional<std::string> {
          std::string const value = device->readSetting(key);
          return value.empty() ? std::nullopt : std::optional<std::string>{value};
        },
        std::optional<std::string>{});
  }
  device::Result<void> write_device_setting(std::string const &key, std::string const &value) override {
    return call([&] { device->writeSetting(key, value); }, "writeSetting");
  }

  // The sensors: the lists, their info and their values; a throw reads as no such sensor.
  std::vector<std::string> list_sensors() override {
    return guarded([&] { return device->listSensors(); }, std::vector<std::string>{});
  }
  std::vector<std::string> list_sensors(int direction, std::size_t channel) override {
    return guarded([&] { return device->listSensors(direction, channel); }, std::vector<std::string>{});
  }
  SoapySensorInfo sensor_info(std::string const &key) override {
    return guarded(
        [&] {
          SoapySDR::ArgInfo const info = device->getSensorInfo(key);
          return SoapySensorInfo{
              .is_bool = info.type == SoapySDR::ArgInfo::BOOL, .unit = info.units, .name = info.name.empty() ? info.key : info.name};
        },
        SoapySensorInfo{});
  }
  SoapySensorInfo sensor_info(int direction, std::size_t channel, std::string const &key) override {
    return guarded(
        [&] {
          SoapySDR::ArgInfo const info = device->getSensorInfo(direction, channel, key);
          return SoapySensorInfo{
              .is_bool = info.type == SoapySDR::ArgInfo::BOOL, .unit = info.units, .name = info.name.empty() ? info.key : info.name};
        },
        SoapySensorInfo{});
  }
  std::optional<std::string> read_sensor(std::string const &key) override {
    return guarded(
        [&]() -> std::optional<std::string> {
          std::string const value = device->readSensor(key);
          return value.empty() ? std::nullopt : std::optional<std::string>{value};
        },
        std::optional<std::string>{});
  }
  std::optional<std::string> read_sensor(int direction, std::size_t channel, std::string const &key) override {
    return guarded(
        [&]() -> std::optional<std::string> {
          std::string const value = device->readSensor(direction, channel, key);
          return value.empty() ? std::nullopt : std::optional<std::string>{value};
        },
        std::optional<std::string>{});
  }

  // The libiio attributes: the plugin's own context, present for the Ethernet transport only.
  std::optional<std::string> iio_device_attr_read(std::string const &device_name, std::string const &attr) override {
    return iio.has_value() ? iio->device_attr_read(device_name, attr) : std::nullopt;
  }
  device::Result<void> iio_device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) override {
    if(!iio.has_value()) {
      return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: no libiio context for " + device_name, .id = ""}};
    }
    if(!iio->device_attr_write(device_name, attr, value)) {
      return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: cannot write " + attr + " on " + device_name, .id = ""}};
    }
    return {};
  }
  std::optional<std::string> iio_channel_attr_read(std::string const &device_name, std::string const &channel_name,
                                                   std::string const &attr) override {
    return iio.has_value() ? iio->channel_attr_read(device_name, channel_name, attr) : std::nullopt;
  }
  device::Result<void> iio_channel_attr_write(std::string const &device_name, std::string const &channel_name, std::string const &attr,
                                              std::string const &value) override {
    if(!iio.has_value()) {
      return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: no libiio context for " + device_name, .id = ""}};
    }
    if(!iio->channel_attr_write(device_name, channel_name, attr, value)) {
      return std::unexpected{
          Error{.code = Code::unsupported, .message = "soapy: cannot write " + attr + " on " + device_name + "." + channel_name, .id = ""}};
    }
    return {};
  }

  // SkipCal: SoapyLMS7 otherwise runs a calibration in activateStream, which uses the chip's internal TX loopback.
  device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                      std::map<std::string, std::string> const &kwargs) override {
    try {
      SoapySDR::Kwargs args;
      for(auto const &[key, value] : kwargs) {
        args[key] = value;
      }
      // NOLINTNEXTLINE(misc-const-correctness): the stream is activated and read through the opaque void* handle, its pointee stays non-const
      SoapySDR::Stream *const stream = device->setupStream(direction, format, channels, args);
      if(direction == SOAPY_SDR_RX) {
        rx_pair = lime && channels.size() == 2;
        pair_hz = 0;
      }
      return static_cast<void *>(stream);
    } catch(std::exception const &failure) {
      return std::unexpected{Error{.code = Code::device_error, .message = std::string{"soapy: setupStream failed: "} + failure.what(), .id = ""}};
    }
  }
  // Both map a thrown driver exception and a negative code, so none escapes the plugin boundary; the destructor
  // deactivates, and a throw there would end the process.
  device::Result<void> activate_stream(void *stream) override {
    try {
      int const result = device->activateStream(static_cast<SoapySDR::Stream *>(stream), 0, 0, 0);
      if(result != 0) {
        return std::unexpected{
            Error{.code = Code::device_error, .message = "soapy: activateStream failed with code " + std::to_string(result), .id = ""}};
      }
      return {};
    } catch(std::exception const &failure) {
      return std::unexpected{Error{.code = Code::device_error, .message = std::string{"soapy: activateStream failed: "} + failure.what(), .id = ""}};
    }
  }
  device::Result<void> deactivate_stream(void *stream) override {
    try {
      int const result = device->deactivateStream(static_cast<SoapySDR::Stream *>(stream), 0, 0);
      if(result != 0) {
        return std::unexpected{
            Error{.code = Code::device_error, .message = "soapy: deactivateStream failed with code " + std::to_string(result), .id = ""}};
      }
      return {};
    } catch(std::exception const &failure) {
      return std::unexpected{
          Error{.code = Code::device_error, .message = std::string{"soapy: deactivateStream failed: "} + failure.what(), .id = ""}};
    }
  }
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two pointer parameters are the stream handle and the buffer list; the interface of soapy_api.hpp fixes them and every call names them
  StreamRead read_stream(void *stream, void *const *buffs, std::size_t num_elems, long timeout_us) override {
    int flags = 0;
    long long time_ns = 0;
    int const result = device->readStream(static_cast<SoapySDR::Stream *>(stream), buffs, num_elems, flags, time_ns, timeout_us);
    return StreamRead{.result = static_cast<long>(result), .flags = flags, .time_ns = time_ns};
  }
  long write_stream(void *stream, void const *const *buffs, std::size_t num_elems, long timeout_us) override {
    try {
      int flags = 0;
      return device->writeStream(static_cast<SoapySDR::Stream *>(stream), buffs, num_elems, flags, 0, timeout_us);
    } catch(std::exception const &) {
      return SOAPY_SDR_STREAM_ERROR;
    }
  }
  long long stream_time_ns([[maybe_unused]] void *stream) override {
    // The device's clock, which stamps the blocks too. readStreamStatus carries a time only with an event, so a stream
    // without one would read as no time and nothing stale would be dropped.
    try {
      return device->hasHardwareTime() ? device->getHardwareTime() : 0;
    } catch(std::exception const &) {
      return 0; // no exception crosses the plugin boundary; a device without a clock reads as no time
    }
  }
  void close_stream(void *stream) override {
    // closeStream throws in a driver that lost the stream, and the device destructor calls this; nothing escapes.
    // NOLINTNEXTLINE(bugprone-unused-return-value): a failed close has no caller to report to; the device is unmake'd right after
    (void)call([&] { device->closeStream(static_cast<SoapySDR::Stream *>(stream)); }, "closeStream");
  }

private:
  // Ends the digital shift LimeSuite left on in a receive channel of the LimeSDR.
  void clear_shift(std::size_t channel) {
    if(device->getFrequency(SOAPY_SDR_RX, channel, "BB") != 0) {
      device->setFrequency(SOAPY_SDR_RX, channel, "BB", 0);
    }
  }

  SoapySDR::Device *device;
  bool plutosdr;
  bool lime;
  bool rx_pair = false;                             // the receive stream runs on both of the LimeSDR's channels
  double pair_hz = 0;                               // the frequency channel 1 was given with channel 0
  std::array<bool, 2> holds_frequency{true, false}; // whether LimeSuite holds one for the receive channel; it tunes the first at make
  std::optional<IioAccess> iio;                     // the plugin's libiio context; empty over USB and for the LimeSDR
};

} // namespace

device::Result<std::unique_ptr<Soapy>> make_soapy_sdr(std::string const &driver, std::optional<std::string> const &serial,
                                                      std::optional<std::string> const &uri) {
  bool const pluto = driver == "plutosdr";
  // The module holds one libiio context per process; take the slot atomically before the make so two concurrent
  // plutosdr opens cannot both pass the check and dangle the first context.
  if(pluto && plutosdr_sessions().fetch_add(1) > 0) {
    --plutosdr_sessions();
    return std::unexpected{
        Error{.code = Code::busy, .message = "soapy: a plutosdr device is already open; the module holds one libiio context per process", .id = ""}};
  }
  SoapySDR::Kwargs args;
  args["driver"] = driver;
  if(serial.has_value()) {
    args["serial"] = *serial;
  }
  if(uri.has_value()) {
    args["uri"] = *uri;
  }
  // NOLINTNEXTLINE(misc-const-correctness): the device is handed to SoapySdr, which configures and unmake's it through the non-const pointer
  SoapySDR::Device *device = nullptr;
  try {
    std::scoped_lock const lock{enumeration_mutex()}; // make enumerates too
    device = SoapySDR::Device::make(args);
  } catch(std::exception const &failure) {
    if(pluto) {
      --plutosdr_sessions();
    }
    return std::unexpected{Error{.code = Code::device_error, .message = std::string{"soapy: cannot make the device: "} + failure.what(), .id = ""}};
  }
  if(device == nullptr) {
    if(pluto) {
      --plutosdr_sessions();
    }
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: no device for driver " + driver, .id = ""}};
  }
  auto sdr = std::make_unique<SoapySdr>(device, driver, uri);
  if(driver == "lime" && sdr->get_frequency(SOAPY_SDR_RX, 0) == lime_dead_hz) { // where LimeSuite starts
    if(auto const tuned = sdr->set_frequency(SOAPY_SDR_RX, 0, lime_dead_hz); !tuned.has_value()) {
      return std::unexpected{tuned.error()};
    }
  }
  return sdr;
}

std::vector<std::map<std::string, std::string>> enumerate_soapy(std::string const &driver) {
  std::vector<std::map<std::string, std::string>> out;
  try {
    std::scoped_lock const lock{enumeration_mutex()};
    // Only this driver is enumerated, so no other module's device is opened.
    SoapySDR::KwargsList const list = SoapySDR::Device::enumerate("driver=" + driver);
    for(SoapySDR::Kwargs const &kwargs : list) {
      out.push_back(kwargs);
    }
  } catch(...) { // NOLINT(bugprone-empty-catch): enumeration failed, so discovery returns with what it has (nothing from this driver)
  }
  return out;
}

} // namespace rfbench::plugins::soapy
