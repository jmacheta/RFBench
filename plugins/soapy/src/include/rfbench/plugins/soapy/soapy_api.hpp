#ifndef RFBENCH_PLUGIN_SOAPY_API_HPP
#define RFBENCH_PLUGIN_SOAPY_API_HPP

#include <complex>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// The thin interface over the few SoapySDR calls the plugin uses: one real implementation (SoapySdr, over
// SoapySDR::Device) and one fake for the unit tests, so the tests need neither SoapySDR nor hardware. Every method
// carries the SoapySDR direction and channel as the library does; soapysdr_tx goes out only for the generator.

namespace rfbench::plugins::soapy {

// The SoapySDR direction values (SoapySDR/Constants.h: SOAPY_SDR_TX 0, SOAPY_SDR_RX 1); the values match, so the real
// implementation forwards them unchanged.
inline constexpr int soapysdr_tx = 0;
inline constexpr int soapysdr_rx = 1;
// readStream and writeStream codes (SoapySDR/Errors.h)
inline constexpr long soapysdr_timeout = -1;
inline constexpr long soapysdr_stream_error = -2;
inline constexpr long soapysdr_corruption = -3;
inline constexpr long soapysdr_overflow = -4;
inline constexpr long soapysdr_not_supported = -5;
inline constexpr long soapysdr_underflow = -7;
// Below 30 MHz LimeSuite mixes digitally, by at most 15.5 times the sample rate: the rate that reaches 0 Hz.
inline constexpr double lime_lo_min_hz = 30e6;
inline constexpr double lime_mixing_rate_hz = 2e6;

// A SoapySDR range copied out of SoapySDR::Range, so the interface does not leak the library's type.
struct SoapyRange {
  double min = 0;
  double max = 0;
  double step = 0;
};
using SoapyRangeList = std::vector<SoapyRange>;

// The raw result of one SoapySDR readStream call: result >= 0 is the element count, < 0 a SOAPY_SDR_* error code; flags and
// time_ns are the stream's own (time_ns is the stream time of the block's first sample, in ns).
struct StreamRead {
  long result = 0;
  int flags = 0;
  long long time_ns = 0; // 0 is a time too: a rate write restarts the LimeSDR's clock

  [[nodiscard]] bool has_time() const { return (flags & 4) != 0; } // SOAPY_SDR_HAS_TIME
};

// The metadata one sensor carries: the device's getSensorInfo answer, copied out so the interface does not leak
// SoapySDR's ArgInfo.
struct SoapySensorInfo {
  bool is_bool = false; // the sensor reads as a boolean (a lock flag) rather than a real
  std::string unit;     // the device's unit string ("C", "V", "A", …); "" when none
  std::string name;     // the device's sensor name
};

class Soapy {
public:
  virtual ~Soapy() = default;

  virtual std::string driver_key() = 0;
  virtual std::string hardware_key() = 0;
  virtual std::map<std::string, std::string> hardware_info() = 0;
  virtual std::size_t num_channels(int direction) = 0;

  virtual SoapyRangeList frequency_range(int direction, std::size_t channel) = 0;
  virtual SoapyRangeList sample_rate_range(int direction, std::size_t channel) = 0;
  virtual SoapyRangeList bandwidth_range(int direction, std::size_t channel) = 0;
  virtual SoapyRange gain_range(int direction, std::size_t channel) = 0;
  virtual SoapyRange gain_range(int direction, std::size_t channel, std::string const &element) = 0;
  virtual std::vector<std::string> list_gains(int direction, std::size_t channel) = 0;
  virtual std::vector<std::string> list_antennas(int direction, std::size_t channel) = 0;

  virtual double get_frequency(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_frequency(int direction, std::size_t channel, double hz) = 0;
  virtual double get_sample_rate(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_sample_rate(int direction, std::size_t channel, double hz) = 0;
  virtual double get_bandwidth(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_bandwidth(int direction, std::size_t channel, double hz) = 0;
  virtual double get_gain(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_gain(int direction, std::size_t channel, double db) = 0;
  virtual double get_gain(int direction, std::size_t channel, std::string const &element) = 0;
  virtual device::Result<void> set_gain(int direction, std::size_t channel, std::string const &element, double db) = 0;
  virtual std::string get_antenna(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_antenna(int direction, std::size_t channel, std::string const &name) = 0;

  // The stream handle is opaque (a SoapySDR::Stream* in the real implementation); a TX stream is set up only while the generator is on.
  virtual device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                              std::map<std::string, std::string> const &kwargs) = 0;
  virtual device::Result<void> activate_stream(void *stream) = 0;
  virtual device::Result<void> deactivate_stream(void *stream) = 0;
  // The buffer list as SoapySDR's readStream takes it: one buffer per stream channel, each num_elems samples of its
  // channel.
  virtual StreamRead read_stream(void *stream, void *const *buffs, std::size_t num_elems, long timeout_us) = 0;
  // One write of the single TX channel's samples: the samples taken, or a SOAPY_SDR_* error code (< 0).
  virtual long write_stream(void *stream, void const *const *buffs, std::size_t num_elems, long timeout_us) = 0;
  // The stream's time now, in ns.
  virtual std::optional<long long> stream_time_ns(void *stream) = 0;
  virtual void close_stream(void *stream) = 0;

  // Frontend corrections: the DC offset mode, the manual DC offset and the IQ balance, each behind the device's has_*
  // answer. The offsets and balances are complex, as SoapySDR carries them.
  virtual bool has_dc_offset_mode(int direction, std::size_t channel) = 0;
  virtual bool get_dc_offset_mode(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_dc_offset_mode(int direction, std::size_t channel, bool automatic) = 0;
  virtual bool has_dc_offset(int direction, std::size_t channel) = 0;
  virtual std::complex<double> get_dc_offset(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_dc_offset(int direction, std::size_t channel, std::complex<double> offset) = 0;
  virtual bool has_iq_balance(int direction, std::size_t channel) = 0;
  virtual std::complex<double> get_iq_balance(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_iq_balance(int direction, std::size_t channel, std::complex<double> balance) = 0;

  // In ppm, of the device's reference.
  virtual bool has_frequency_correction(int direction, std::size_t channel) = 0;
  virtual double get_frequency_correction(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_frequency_correction(int direction, std::size_t channel, double ppm) = 0;

  // Gain mode: the AGC on/off the module maps onto gain_control_mode.
  virtual bool has_gain_mode(int direction, std::size_t channel) = 0;
  virtual bool get_gain_mode(int direction, std::size_t channel) = 0;
  virtual device::Result<void> set_gain_mode(int direction, std::size_t channel, bool automatic) = 0;

  // Clocking: the sources, the reference rate and the master rate.
  virtual std::vector<std::string> list_clock_sources() = 0;
  virtual std::string get_clock_source() = 0;
  virtual device::Result<void> set_clock_source(std::string const &source) = 0;
  virtual double get_reference_clock_rate() = 0;
  virtual device::Result<void> set_reference_clock_rate(double hz) = 0;
  virtual double get_master_clock_rate() = 0;

  // Settings: the channel-level and the device-level read/write; a read answers std::nullopt when the driver throws or
  // carries no such setting.
  virtual std::optional<std::string> read_setting(int direction, std::size_t channel, std::string const &key) = 0;
  virtual device::Result<void> write_setting(int direction, std::size_t channel, std::string const &key, std::string const &value) = 0;
  virtual std::optional<std::string> read_device_setting(std::string const &key) = 0;
  virtual device::Result<void> write_device_setting(std::string const &key, std::string const &value) = 0;

  // Sensors: the global and the per-channel lists, their info and their values; a read that throws answers
  // std::nullopt.
  virtual std::vector<std::string> list_sensors() = 0;
  virtual std::vector<std::string> list_sensors(int direction, std::size_t channel) = 0;
  virtual SoapySensorInfo sensor_info(std::string const &key) = 0;
  virtual SoapySensorInfo sensor_info(int direction, std::size_t channel, std::string const &key) = 0;
  virtual std::optional<std::string> read_sensor(std::string const &key) = 0;
  virtual std::optional<std::string> read_sensor(int direction, std::size_t channel, std::string const &key) = 0;

  // libiio attributes: the plugin's own context, present for a plutosdr device over the Ethernet transport only. A read
  // answers std::nullopt and a write an Error{Code::unsupported} when there is no context or the attribute is absent.
  virtual std::optional<std::string> iio_device_attr_read(std::string const &device, std::string const &attr) = 0;
  virtual device::Result<void> iio_device_attr_write(std::string const &device, std::string const &attr, std::string const &value) = 0;
  virtual std::optional<std::string> iio_channel_attr_read(std::string const &device, std::string const &channel, std::string const &attr) = 0;
  virtual device::Result<void> iio_channel_attr_write(std::string const &device, std::string const &channel, std::string const &attr,
                                                      std::string const &value) = 0;
};

} // namespace rfbench::plugins::soapy

#endif
