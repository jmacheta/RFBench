#ifndef RFBENCH_PLUGIN_SOAPY_API_HPP
#define RFBENCH_PLUGIN_SOAPY_API_HPP

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// The thin interface over the few SoapySDR calls the plugin uses (doc/plugins/soapy.md §2a): one real implementation
// (SoapySdr, over SoapySDR::Device) and one fake for the unit tests, so the tests need neither SoapySDR nor hardware.
// Every method carries the SoapySDR direction and channel as the library does; the plugin only ever passes soapysdr_rx.

namespace rfbench::plugins::soapy {

// The SoapySDR direction values (SoapySDR/Constants.h: SOAPY_SDR_TX 0, SOAPY_SDR_RX 1); the values match, so the real
// implementation forwards them unchanged.
inline constexpr int soapysdr_tx = 0;
inline constexpr int soapysdr_rx = 1;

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
  long long time_ns = 0;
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

  // The stream handle is opaque (a SoapySDR::Stream* in the real implementation); the plugin only sets up soapysdr_rx.
  virtual device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                              std::map<std::string, std::string> const &kwargs) = 0;
  virtual device::Result<void> activate_stream(void *stream) = 0;
  virtual device::Result<void> deactivate_stream(void *stream) = 0;
  virtual StreamRead read_stream(void *stream, void *buffer, std::size_t num_elems, long timeout_us) = 0;
  // The stream's time now, in ns; 0 when the driver reports none (doc/plugins/soapy.md §3).
  virtual long long stream_time_ns(void *stream) = 0;
  virtual void close_stream(void *stream) = 0;
};

} // namespace rfbench::plugins::soapy

#endif