#include <SoapySDR/Constants.h>
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Modules.hpp>
#include <SoapySDR/Registry.hpp>
#include <SoapySDR/Types.hpp>
#include <SoapySDR/Version.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <complex>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "rfbench/plugins/soapy/soapy_device.hpp"

#include "iio_access.hpp"

namespace rfbench::plugins::soapy {
namespace {

using namespace rfbench::device;

constexpr double lime_dead_hz = 1200e6;

constexpr char const *phy = "ad9361-phy";
constexpr double transmit_attenuation_db = 89; // the largest; the module counts its TX gain up from it

// "73.000000 dB"
std::optional<double> leading_number(std::optional<std::string> const &text) {
  double number = 0;
  if(!text.has_value() || std::from_chars(text->data(), text->data() + text->size(), number).ec != std::errc{}) {
    return std::nullopt;
  }
  return number;
}

// The plutosdr module holds its libiio context in a file-static that the first make creates and the first destructor
// destroys, so a second open plutosdr would dangle: it is refused.
std::atomic<int> &plutosdr_sessions() {
  static std::atomic<int> sessions{0};
  return sessions;
}

SoapyRangeList to_soapy_ranges(SoapySDR::RangeList const &ranges) {
  SoapyRangeList out;
  out.reserve(ranges.size());
  for(SoapySDR::Range const &range : ranges) {
    if(range.minimum() <= range.maximum()) { // a driver's inverted range would be undefined to clamp into
      out.push_back(SoapyRange{.min = range.minimum(), .max = range.maximum(), .step = range.step()});
    }
  }
  return out;
}

// No exception of a driver crosses the plugin boundary.
template <class Call> device::Result<void> call(Call &&action, char const *what) {
  try {
    std::forward<Call>(action)();
    return {};
  } catch(std::exception const &failure) {
    return std::unexpected{
        device::Error{.code = device::Code::device_error, .message = std::string{"soapy: "} + what + " failed: " + failure.what(), .id = ""}};
  }
}

// `fallback` when the driver throws.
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

// The release archive brings the modules of the LimeSDR and the PlutoSDR alone. Those of the other drivers, some under the GPL, are
// taken from where the distribution installs them.
void load_modules() {
  static std::once_flag once;
  std::call_once(once, [] {
    SoapySDR::loadModules();
#ifndef _WIN32
    constexpr std::array<std::pair<char const *, char const *>, 6> modules{
        {{"rtlsdr", "rtlsdr"}, {"hackrf", "HackRF"}, {"airspy", "airspy"}, {"airspyhf", "airspyhf"}, {"bladerf", "bladeRF"}, {"uhd", "uhd"}}};
    for(auto const &[driver, name] : modules) {
      for(std::string const directory : {"/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu", "/usr/lib64", "/usr/lib", "/usr/local/lib"}) {
        std::string const file = std::format("{}/SoapySDR/modules{}/lib{}Support.so", directory, SoapySDR::getABIVersion(), name);
        std::error_code ignored;
        if(!SoapySDR::Registry::listFindFunctions().contains(driver) && std::filesystem::exists(file, ignored)) {
          if(std::string const failure = SoapySDR::loadModule(file); !failure.empty()) {
            std::println(stderr, "{}: {}", file, failure);
          }
        }
      }
    }
#endif
  });
}

class SoapySdr final : public Soapy {
public:
  SoapySdr(SoapySDR::Device *device, std::string const &driver, std::map<std::string, std::string> const &unit)
      : device(device), plutosdr(driver == "plutosdr"), lime(driver == "lime") {
    if(auto const serial = unit.find("serial"); serial != unit.end() && !plutosdr && !lime) {
      named_serial = serial->second;
    }
    auto const uri = unit.find("uri");
    // Not over USB: a second context there resets the pipes of the module's own.
    if(plutosdr && uri != unit.end() && uri->second.starts_with("ip:")) {
      iio = IioAccess::open(uri->second);
      if(iio.has_value()) {
        second_receiver = iio->stream(false, {1}) != nullptr && iio->has_channel(phy, "voltage1", false);
        second_transmitter = iio->stream(true, {1}) != nullptr && iio->has_channel(phy, "voltage1", true);
      }
    }
  }
  ~SoapySdr() override {
    own_receive.reset();
    own_transmit.reset();
    if(device != nullptr) {
      try {
        if(plutosdr) {
          delete device; // NOLINT(cppcoreguidelines-owning-memory): make_plutosdr() passed SoapySDR's own table by
        } else {
          SoapySDR::Device::unmake(device);
        }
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
  std::map<std::string, std::string> hardware_info() override {
    auto info = device->getHardwareInfo();
    if(!named_serial.empty()) {
      info.try_emplace("serial", named_serial); // SoapyRTLSDR tells it only in the enumeration
    }
    return info;
  }
  // The plutosdr module knows one channel of each direction, whatever the unit's firmware has.
  std::size_t num_channels(int direction) override {
    bool const second = direction == SOAPY_SDR_RX ? second_receiver : second_transmitter;
    return second ? 2 : device->getNumChannels(direction);
  }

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
    // LimeSuite stalls the stream for 0.3 s and shifts digitally while it holds different frequencies for the two receivers:
    // the other one is given the same frequency first, or has its own taken away (0: none).
    bool const shared = lime && direction == SOAPY_SDR_RX;
    bool const pair = shared && rx_pair && frequency_hz >= lime_lo_min_hz;
    if(pair && channel == 1 && pair_hz == frequency_hz) {
      return {};
    }
    std::size_t const other = 1 - channel;
    return call(
        [&] {
          pair_hz = shared ? 0 : pair_hz;
          bool const releases = shared && !rx_pair && holds_frequency[other];
          if(shared && (releases || frequency_hz < lime_lo_min_hz) && device->getSampleRate(direction, channel) < lime_mixing_rate_hz) {
            device->setSampleRate(direction, channel, lime_mixing_rate_hz); // the tune fails at a lower one
          }
          if(pair) {
            device->setFrequency(direction, other, "RF", frequency_hz);
            clear_shift(other);
          } else if(releases) {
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
    // Every write on the plutosdr takes 1 to 4 s, and one sets both directions and channels.
    if(plutosdr && rate_hz == written_rate_hz && std::abs(device->getSampleRate(direction, 0) - rate_hz) < 1) {
      return {};
    }
    auto const set = call([&] { device->setSampleRate(direction, channel, rate_hz); }, "setSampleRate");
    written_rate_hz = set.has_value() ? rate_hz : 0;
    if(set.has_value() && direction == SOAPY_SDR_RX && own_receive && own_receive->running() && own_length == 0) {
      return start_own_receive(); // its buffers last as long at the new rate
    }
    return set;
  }
  double get_bandwidth(int direction, std::size_t channel) override { return device->getBandwidth(direction, channel); }
  device::Result<void> set_bandwidth(int direction, std::size_t channel, double bandwidth_hz) override {
    return call([&] { device->setBandwidth(direction, channel, bandwidth_hz); }, "setBandwidth");
  }
  double get_gain(int direction, std::size_t channel) override { return is_own(channel) ? own_gain(direction) : device->getGain(direction, channel); }
  device::Result<void> set_gain(int direction, std::size_t channel, double gain_db) override {
    return is_own(channel) ? set_own_gain(direction, gain_db) : call([&] { device->setGain(direction, channel, gain_db); }, "setGain");
  }
  double get_gain(int direction, std::size_t channel, std::string const &element) override {
    return is_own(channel) ? own_gain(direction) : device->getGain(direction, channel, element);
  }
  device::Result<void> set_gain(int direction, std::size_t channel, std::string const &element, double gain_db) override {
    return is_own(channel) ? set_own_gain(direction, gain_db) : call([&] { device->setGain(direction, channel, element, gain_db); }, "setGain");
  }
  std::string get_antenna(int direction, std::size_t channel) override { return device->getAntenna(direction, channel); }
  device::Result<void> set_antenna(int direction, std::size_t channel, std::string const &name) override {
    return call([&] { device->setAntenna(direction, channel, name); }, "setAntenna");
  }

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
  bool has_frequency_correction(int direction, std::size_t channel) override {
    return guarded([&] { return device->hasFrequencyCorrection(direction, channel); }, false);
  }
  double get_frequency_correction(int direction, std::size_t channel) override {
    return guarded([&] { return device->getFrequencyCorrection(direction, channel); }, 0.0);
  }
  device::Result<void> set_frequency_correction(int direction, std::size_t channel, double ppm) override {
    return call([&] { device->setFrequencyCorrection(direction, channel, ppm); }, "setFrequencyCorrection");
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

  // nullopt when the driver throws or has no such setting (an empty string).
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

  // skipCal: SoapyLMS7 otherwise calibrates in activateStream, over the chip's internal TX loopback.
  device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                      std::map<std::string, std::string> const &kwargs) override {
    if(plutosdr && channels != std::vector<std::size_t>{0}) {
      return setup_own_stream(direction, format, channels, kwargs);
    }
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
  // A throw in the destructor, which deactivates too, would end the process.
  device::Result<void> activate_stream(void *stream) override {
    if(stream == &own_receive) {
      return start_own_receive();
    }
    if(stream == &own_transmit) {
      return start_own_transmit();
    }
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
    if(IioStream *const own = own_of(stream); own != nullptr) {
      own->stop();
      return {};
    }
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
    if(IioStream *const own = own_of(stream); own != nullptr) {
      return StreamRead{.result = stream_code(own->read(buffs, num_elems, own_cs16)), .flags = 0, .time_ns = 0};
    }
    int flags = 0;
    long long time_ns = 0;
    int const result = device->readStream(static_cast<SoapySDR::Stream *>(stream), buffs, num_elems, flags, time_ns, timeout_us);
    return StreamRead{.result = static_cast<long>(result), .flags = flags, .time_ns = time_ns};
  }
  long write_stream(void *stream, void const *const *buffs, std::size_t num_elems, long timeout_us) override {
    if(IioStream *const own = own_of(stream); own != nullptr) {
      return stream_code(own->write(buffs, num_elems));
    }
    try {
      int flags = 0;
      return device->writeStream(static_cast<SoapySDR::Stream *>(stream), buffs, num_elems, flags, 0, timeout_us);
    } catch(std::exception const &) {
      return SOAPY_SDR_STREAM_ERROR;
    }
  }
  std::optional<long long> stream_time_ns([[maybe_unused]] void *stream) override {
    // The clock that stamps the blocks. readStreamStatus carries a time only with an event.
    try {
      return device->hasHardwareTime() ? std::optional<long long>{device->getHardwareTime()} : std::nullopt;
    } catch(std::exception const &) {
      return std::nullopt; // a device without a clock reads as no time
    }
  }
  void close_stream(void *stream) override {
    if(stream == &own_receive) {
      own_receive.reset();
      power_lo(receive_lo, false);
      return;
    }
    if(stream == &own_transmit) {
      own_transmit.reset();
      power_lo(transmit_lo, false);
      return;
    }
    // closeStream throws in a driver that lost the stream, and the device destructor calls this; nothing escapes.
    // NOLINTNEXTLINE(bugprone-unused-return-value): a failed close has no caller to report to; the device is unmake'd right after
    (void)call([&] { device->closeStream(static_cast<SoapySDR::Stream *>(stream)); }, "closeStream");
  }

private:
  static constexpr char const *receive_lo = "altvoltage0";
  static constexpr char const *transmit_lo = "altvoltage1";
  // As the module does around a stream.
  bool power_lo(char const *channel, bool powered) {
    return iio.has_value() && iio->channel_attr_write(phy, channel, "powerdown", powered ? "0" : "1", true);
  }

  // The second channel of a plutosdr, which only libiio reaches; frequency, rate and bandwidth are common to both.
  [[nodiscard]] bool is_own(std::size_t channel) const { return plutosdr && channel == 1; }
  [[nodiscard]] double own_gain(int direction) const {
    bool const output = direction == SOAPY_SDR_TX;
    if(!iio.has_value()) {
      return 0;
    }
    double const read = leading_number(iio->channel_attr_read(phy, "voltage1", "hardwaregain", output)).value_or(0);
    return output ? read + transmit_attenuation_db : read; // the module counts the attenuation from its largest
  }
  device::Result<void> set_own_gain(int direction, double gain_db) {
    bool const output = direction == SOAPY_SDR_TX;
    std::string const text = std::to_string(output ? gain_db - transmit_attenuation_db : gain_db);
    if(!iio.has_value() || !iio->channel_attr_write(phy, "voltage1", "hardwaregain", text, output)) {
      return failed("the AD9361 refuses the gain " + text + " dB of its second channel");
    }
    return {};
  }

  // The handle is the slot's address: the transmitter's thread ends its own stream while the other one is read.
  [[nodiscard]] IioStream *own_of(void const *stream) const {
    if(stream == &own_receive) {
      return own_receive.get();
    }
    return stream == &own_transmit ? own_transmit.get() : nullptr;
  }
  static long stream_code(long result) {
    if(result >= 0) {
      return result;
    }
    return result == -ETIMEDOUT || result == -EAGAIN ? SOAPY_SDR_TIMEOUT : SOAPY_SDR_STREAM_ERROR;
  }
  static std::unexpected<Error> failed(std::string const &message) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + message, .id = ""}};
  }

  device::Result<void *> setup_own_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                          std::map<std::string, std::string> const &kwargs) {
    bool const output = direction == SOAPY_SDR_TX;
    auto made = iio.has_value() ? iio->stream(output, channels) : nullptr;
    if(made == nullptr) {
      return failed("the PlutoSDR has no second channel over this connection");
    }
    auto &slot = output ? own_transmit : own_receive;
    slot = std::move(made);
    if(!output) {
      auto const length = kwargs.find("bufflen");
      own_length = length == kwargs.end() ? 0 : std::stoul(length->second);
      own_cs16 = format == "CS16";
    }
    return static_cast<void *>(&slot);
  }
  device::Result<void> start_own_receive() {
    constexpr double buffers_per_second = 100;
    constexpr std::size_t shortest = 4096;
    double const rate = device->getSampleRate(SOAPY_SDR_RX, 0);
    std::size_t const usual = std::bit_ceil(std::max(shortest, static_cast<std::size_t>(rate / buffers_per_second)));
    return power_lo(receive_lo, true) && own_receive->start(own_length == 0 ? usual : own_length) ? device::Result<void>{}
                                                                                                  : failed("cannot start the second receiver");
  }
  device::Result<void> start_own_transmit() {
    constexpr std::size_t length = 16384;
    if(!power_lo(transmit_lo, true) || !own_transmit->start(length)) {
      return failed("cannot start the second transmitter");
    }
    return {};
  }

  // Ends the digital shift LimeSuite left on in a receive channel of the LimeSDR.
  void clear_shift(std::size_t channel) {
    if(device->getFrequency(SOAPY_SDR_RX, channel, "BB") != 0) {
      device->setFrequency(SOAPY_SDR_RX, channel, "BB", 0);
    }
  }

  SoapySDR::Device *device;
  bool plutosdr;
  bool lime;
  std::string named_serial;
  bool rx_pair = false;                             // the receive stream runs on both of the LimeSDR's channels
  double pair_hz = 0;                               // the frequency channel 1 was given with channel 0
  std::array<bool, 2> holds_frequency{true, false}; // whether LimeSuite holds one for the receive channel; it tunes the first at make
  std::optional<IioAccess> iio;                     // empty over USB and for the LimeSDR
  double written_rate_hz = 0;
  bool second_receiver = false; // of a plutosdr
  bool second_transmitter = false;
  std::unique_ptr<IioStream> own_receive; // both end before `iio`
  std::unique_ptr<IioStream> own_transmit;
  std::size_t own_length = 0; // of the receive buffers in samples; 0: by the rate
  bool own_cs16 = false;
};

// SoapySDR's own make replaces the URI with that of the first unit the module ever found, whose list it keeps: a LibreSDR on
// both transports was opened over USB whichever was asked for.
SoapySDR::Device *make_plutosdr(SoapySDR::Kwargs const &args) {
  auto const makers = SoapySDR::Registry::listMakeFunctions();
  auto const maker = makers.find("plutosdr");
  return maker == makers.end() ? nullptr : maker->second(args);
}

} // namespace

device::Result<std::unique_ptr<Soapy>> make_soapy_sdr(std::string const &driver, std::map<std::string, std::string> const &unit) {
  bool const pluto = driver == "plutosdr";
  // Taken before the make, so that two concurrent opens cannot both pass the check.
  if(pluto && plutosdr_sessions().fetch_add(1) > 0) {
    --plutosdr_sessions();
    return std::unexpected{
        Error{.code = Code::busy, .message = "soapy: a plutosdr device is already open; the module holds one libiio context per process", .id = ""}};
  }
  SoapySDR::Kwargs args{unit};
  args["driver"] = driver;
  // NOLINTNEXTLINE(misc-const-correctness): the device is handed to SoapySdr, which configures and unmake's it through the non-const pointer
  SoapySDR::Device *device = nullptr;
  try {
    std::scoped_lock const lock{enumeration_mutex()}; // make enumerates too
    load_modules();
    device = pluto ? make_plutosdr(args) : SoapySDR::Device::make(args);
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
  auto sdr = std::make_unique<SoapySdr>(device, driver, unit);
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
    load_modules();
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
