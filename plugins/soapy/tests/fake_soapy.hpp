#ifndef RFBENCH_PLUGIN_SOAPY_FAKE_SOAPY_HPP
#define RFBENCH_PLUGIN_SOAPY_FAKE_SOAPY_HPP

// The fake of the Soapy interface for the unit tests (doc/plugins/soapy.md §2a): script, state and an ordered call log (with
// the direction of every call, so ASoapyMakesNoTransmitCall can check) in one mutex-protected global that each test resets.

#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <random>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"

#include "rfbench/plugins/soapy/soapy_api.hpp"

namespace rfbench::plugins::soapy::fake {

namespace s = rfbench::plugins::soapy;

// One logged call: the method name and the direction it was made with (-1 when the method takes none).
struct Call {
  std::string method;
  int direction;
};

// The format and kwargs one setup_stream call carried, so a test can check skipCal (§2b) and the wire format (§6d).
struct SetupCall {
  std::string format;
  std::map<std::string, std::string> kwargs;
};

struct Fake {
  // ---- script: what the device reports ----
  std::string driver_key = "lime";
  std::string hardware_key = "LimeSDR";
  std::map<std::string, std::string> hardware_info{{"name", "LimeSDR-USB"}, {"serial", "0009070602503135"}};
  std::size_t num_channels = 2;
  s::SoapyRangeList frequency_range{{70e6, 6e9, 0}};
  s::SoapyRangeList sample_rate_range{{1, 20e6, 0}, {20e6 + 1, 61e6, 0}}; // a gap, as the device model §3 describes
  s::SoapyRangeList bandwidth_range{{200e3, 28e6, 0}};
  s::SoapyRange gain_range{0, 72, 1};
  std::vector<std::string> gain_elements{"LNA", "TIA"};
  std::map<std::string, s::SoapyRange> gain_element_ranges{{"LNA", {0, 40, 1}}, {"TIA", {0, 20, 1}}, {"VGA", {0, 15, 1}}};
  std::vector<std::string> antennas{"LNAP", "LNAW", "BX"};
  // what a channel other than 0 reports, so a test can check the schema follows the channel (§4)
  std::vector<std::string> other_gain_elements{"LNA", "TIA", "VGA"};
  std::vector<std::string> other_antennas{"LNAP", "LNAW", "BX", "LNAH"};
  double full_scale = 32767;

  // ---- state: the current settings ----
  double frequency = 100e6;
  double sample_rate = 2e6;
  double bandwidth = 1e6;
  double gain = 20;
  std::map<std::string, double> element_gains{{"LNA", 20}, {"TIA", 0}};
  std::string antenna = "LNAP";
  // every set_frequency value in order, so a test can check the LOs a stepped sweep wrote (§3b step 8)
  std::vector<double> frequency_writes;

  // ---- read script ----
  std::int64_t tone_bin = 0;      // the FFT bin the generated tone sits at
  double tone_amplitude = 1.0;    // its amplitude; 1.0 with a rectangular window reads 0 dBFS
  double tone_amplitude_mod = 0;  // the depth of the tone's amplitude modulation; the envelope is 1 + depth·cos(2π·rate·t)
  double tone_mod_rate_hz = 0;    // the modulation rate in Hz; t runs on the fake's stream clock
  int burst_reads = 0;            // the tone is on for the first n read_stream calls and off after; 0 keeps it on
  double dc_amplitude = 0.0;      // a constant (DC) component at the LO, the spike the LO leakage makes (§3b)
  double noise_sigma = 0;         // the per-component sigma of the Gaussian noise added to every sample; 0 adds none
  int overflow_nth = 0;           // the nth read_stream call returns SOAPY_SDR_OVERFLOW; 0 never
  bool block_reads = false;       // read_stream waits out its timeout instead of returning data
  long long time_jump_ns = 0;     // one read's timestamp jumps this far ahead (a drop the readStream status never reports)
  long long time_lag_ns = 0;      // the blocks report a stream time this far behind the fake's own clock (stale samples)
  int read_count = 0;             // read_stream calls so far
  int setup_count = 0;            // setup_stream calls so far
  int activate_count = 0;         // activate_stream calls so far
  std::string last_setup_format;  // the format of the latest setup_stream; read() emits int16 I/Q pairs when it is CS16 (§6d)
  bool cs16_stream = false;       // set by the latest setup_stream, so read() fills the buffer the way the module does
  long long stream_time_ns = 1000000000; // the fake stream's clock, advanced by every read

  void reset() {
    std::scoped_lock const lock{mutex};
    call_log.clear();
    setups.clear();
    driver_key = "lime";
    hardware_key = "LimeSDR";
    hardware_info = {{"name", "LimeSDR-USB"}, {"serial", "0009070602503135"}};
    num_channels = 2;
    frequency_range = {{70e6, 6e9, 0}};
    sample_rate_range = {{1, 20e6, 0}, {20e6 + 1, 61e6, 0}};
    bandwidth_range = {{200e3, 28e6, 0}};
    gain_range = {0, 72, 1};
    gain_elements = {"LNA", "TIA"};
    gain_element_ranges = {{"LNA", {0, 40, 1}}, {"TIA", {0, 20, 1}}, {"VGA", {0, 15, 1}}};
    antennas = {"LNAP", "LNAW", "BX"};
    other_gain_elements = {"LNA", "TIA", "VGA"};
    other_antennas = {"LNAP", "LNAW", "BX", "LNAH"};
    full_scale = 32767;
    frequency = 100e6;
    sample_rate = 2e6;
    bandwidth = 1e6;
    gain = 20;
    element_gains = {{"LNA", 20}, {"TIA", 0}};
    antenna = "LNAP";
    frequency_writes.clear();
    tone_bin = 0;
    tone_amplitude = 1.0;
    tone_amplitude_mod = 0;
    tone_mod_rate_hz = 0;
    burst_reads = 0;
    dc_amplitude = 0.0;
    noise_sigma = 0;
    rng.seed(20261212); // the noise generator restarts with the script, so a test's frames are reproducible
    overflow_nth = 0;
    block_reads = false;
    time_jump_ns = 0;
    time_lag_ns = 0;
    read_count = 0;
    setup_count = 0;
    activate_count = 0;
    last_setup_format.clear();
    cs16_stream = false;
    stream_time_ns = 1000000000;
  }

  // The Pluto-like script of the bench LibreSDR (doc/plugins/soapy.md §6b): one channel, the PGA element, the A_BALANCED
  // antenna, the module's ranges, and the CS16 full scale 2048. Called after reset() by the plutosdr unit tests.
  void set_pluto() {
    std::scoped_lock const lock{mutex};
    driver_key = "PlutoSDR";
    hardware_key = "ADALM-PLUTO";
    hardware_info = {{"library_version", "0.26"}, {"backend_version", "0.26"}, {"hw_serial", "10:00:00:00"}};
    num_channels = 1;
    frequency_range = {{70e6, 6e9, 0}};
    sample_rate_range = {{25e6 / 384, 61440000, 0}}; // the module's range with libad9361 (PlutoSDR_Settings.cpp:656)
    bandwidth_range = {{0.2e6, 0.2e6, 0}, {1e6, 1e6, 0}, {2e6, 2e6, 0}, {3e6, 3e6, 0}, {4e6, 4e6, 0},
                       {5e6, 5e6, 0}, {6e6, 6e6, 0}, {7e6, 7e6, 0}, {8e6, 8e6, 0}, {9e6, 9e6, 0}, {10e6, 10e6, 0}};
    gain_range = {0, 73, 1};
    gain_elements = {"PGA"};
    gain_element_ranges = {{"PGA", {0, 73, 1}}};
    antennas = {"A_BALANCED"};
    full_scale = 2048;
    frequency = 100e6;
    sample_rate = 2e6;
    bandwidth = 2e6;
    gain = 20;
    element_gains = {{"PGA", 20}};
    antenna = "A_BALANCED";
  }

  void log(std::string method, int direction) {
    std::scoped_lock const lock{mutex};
    call_log.push_back(Call{.method = std::move(method), .direction = direction});
  }
  [[nodiscard]] std::vector<Call> calls() const {
    std::scoped_lock const lock{mutex};
    return call_log;
  }
  // True when any logged call was made with the transmit direction.
  [[nodiscard]] bool saw_tx() const {
    std::scoped_lock const lock{mutex};
    for (Call const &call : call_log) {
      if (call.direction == s::soapysdr_tx) {
        return true;
      }
    }
    return false;
  }
  // True when every setup_stream the plugin made carried skipCal=true (§2b).
  [[nodiscard]] bool every_setup_skips_calibration() const {
    std::scoped_lock const lock{mutex};
    if (setups.empty()) {
      return false;
    }
    for (SetupCall const &setup : setups) {
      auto const skip = setup.kwargs.find("skipCal");
      if (skip == setup.kwargs.end() || skip->second != "true") {
        return false;
      }
    }
    return true;
  }
  void record_setup(std::string const &format, std::map<std::string, std::string> const &kwargs) {
    std::scoped_lock const lock{mutex};
    setups.push_back(SetupCall{.format = format, .kwargs = kwargs});
    last_setup_format = format;
    cs16_stream = format == "CS16"; // the module's CS16 path memcpy's raw int16 I/Q pairs (PlutoSDR_Streaming.cpp:401-404)
  }

  // read_stream: fills the buffer with the generated tone, or scripts an overflow or a blocked read.
  s::StreamRead read(void *buffer, std::size_t num_elems, long timeout_us) {
    std::unique_lock lock{mutex};
    ++read_count;
    int const count = read_count;
    if (block_reads) {
      condition.wait_for(lock, std::chrono::microseconds(timeout_us), [this] { return !block_reads; });
      return s::StreamRead{.result = -1}; // SOAPY_SDR_TIMEOUT
    }
    if (overflow_nth != 0 && count == overflow_nth) {
      return s::StreamRead{.result = -4}; // SOAPY_SDR_OVERFLOW
    }
    constexpr double two_pi = 6.283185307179586;
    // The distribution is only constructed with a positive sigma (the debug assertions refuse 0); draws happen only
    // when noise_sigma is set, so a test without noise never touches the generator.
    std::normal_distribution<double> noise(0.0, noise_sigma > 0 ? noise_sigma : 1.0);
    // The tone's amplitude over the block: the burst switch and the AM envelope, whose time runs on the fake's clock.
    double const block_start_s = static_cast<double>(stream_time_ns) / 1e9;
    double const rate = sample_rate > 0 ? sample_rate : 1.0;
    bool const burst_on = burst_reads == 0 || count <= static_cast<int>(burst_reads);
    auto amplitude_at = [&](std::size_t sample) {
      double const envelope = tone_amplitude_mod > 0
                                  ? 1.0 + tone_amplitude_mod * std::cos(two_pi * tone_mod_rate_hz *
                                                                        (block_start_s + static_cast<double>(sample) / rate))
                                  : 1.0;
      return tone_amplitude * (burst_on ? envelope : 0.0);
    };
    if (cs16_stream) {
      // The module's CS16 read fills interleaved I/Q int16 pairs at the device's full scale (PlutoSDR_Streaming.cpp:401-404).
      auto *out16 = static_cast<std::int16_t *>(buffer);
      double const dc = dc_amplitude * full_scale;
      for (std::size_t const sample : std::views::iota(std::size_t{0}, num_elems)) {
        double const phase = two_pi * static_cast<double>(tone_bin) * static_cast<double>(sample) / static_cast<double>(num_elems);
        double const ni = noise_sigma > 0 ? noise(rng) : 0.0;
        double const nq = noise_sigma > 0 ? noise(rng) : 0.0;
        double const amplitude = amplitude_at(sample);
        out16[2 * sample] = static_cast<std::int16_t>(std::lround(amplitude * full_scale * std::cos(phase) + dc + ni * full_scale));
        out16[(2 * sample) + 1] = static_cast<std::int16_t>(std::lround(amplitude * full_scale * std::sin(phase) + nq * full_scale));
      }
    } else {
      auto *out = static_cast<std::complex<float> *>(buffer);
      for (std::size_t const sample : std::views::iota(std::size_t{0}, num_elems)) {
        double const phase = two_pi * static_cast<double>(tone_bin) * static_cast<double>(sample) / static_cast<double>(num_elems);
        double const ni = noise_sigma > 0 ? noise(rng) : 0.0;
        double const nq = noise_sigma > 0 ? noise(rng) : 0.0;
        double const amplitude = amplitude_at(sample);
        out[sample] = std::complex<float>(static_cast<float>(amplitude * std::cos(phase) + dc_amplitude + ni),
                                          static_cast<float>(amplitude * std::sin(phase) + nq));
      }
    }
    // The fake's stream clock: every block covers num_elems samples at the current sample rate.
    long long const block_ns = sample_rate > 0 ? static_cast<long long>(static_cast<double>(num_elems) * 1e9 / sample_rate) : 0;
    long long const reported = stream_time_ns - time_lag_ns;
    stream_time_ns += block_ns + time_jump_ns;
    return s::StreamRead{.result = static_cast<long>(num_elems), .flags = 0, .time_ns = reported};
  }
  void release_reads() {
    {
      std::scoped_lock const lock{mutex};
      block_reads = false;
    }
    condition.notify_all();
  }

  mutable std::mutex mutex;
  std::mt19937 rng{20261212}; // the noise generator; reset() reseeds it and read() draws it under mutex

private:
  std::condition_variable condition;
  std::vector<Call> call_log;
  std::vector<SetupCall> setups;
};

inline Fake &fake() {
  static Fake instance;
  return instance;
}

// The Soapy that routes every call to the global fake and logs it with its direction.
class FakeSoapy final : public s::Soapy {
public:
  std::string driver_key() override {
    fake().log("driver_key", -1);
    return fake().driver_key;
  }
  std::string hardware_key() override {
    fake().log("hardware_key", -1);
    return fake().hardware_key;
  }
  std::map<std::string, std::string> hardware_info() override {
    fake().log("hardware_info", -1);
    return fake().hardware_info;
  }
  std::size_t num_channels(int direction) override {
    fake().log("num_channels", direction);
    return fake().num_channels;
  }
  s::SoapyRangeList frequency_range(int direction, std::size_t) override {
    fake().log("frequency_range", direction);
    return fake().frequency_range;
  }
  s::SoapyRangeList sample_rate_range(int direction, std::size_t) override {
    fake().log("sample_rate_range", direction);
    return fake().sample_rate_range;
  }
  s::SoapyRangeList bandwidth_range(int direction, std::size_t) override {
    fake().log("bandwidth_range", direction);
    return fake().bandwidth_range;
  }
  s::SoapyRange gain_range(int direction, std::size_t) override {
    fake().log("gain_range", direction);
    return fake().gain_range;
  }
  s::SoapyRange gain_range(int direction, std::size_t, std::string const &element) override {
    fake().log("gain_range_element", direction);
    auto const found = fake().gain_element_ranges.find(element);
    return found != fake().gain_element_ranges.end() ? found->second : s::SoapyRange{};
  }
  std::vector<std::string> list_gains(int direction, std::size_t channel) override {
    fake().log("list_gains", direction);
    return channel == 0 ? fake().gain_elements : fake().other_gain_elements;
  }
  std::vector<std::string> list_antennas(int direction, std::size_t channel) override {
    fake().log("list_antennas", direction);
    return channel == 0 ? fake().antennas : fake().other_antennas;
  }
  double get_frequency(int direction, std::size_t) override {
    fake().log("get_frequency", direction);
    return fake().frequency;
  }
  device::Result<void> set_frequency(int direction, std::size_t, double frequency_hz) override {
    fake().log("set_frequency", direction);
    fake().frequency = frequency_hz;
    fake().frequency_writes.push_back(frequency_hz);
    return {};
  }
  double get_sample_rate(int direction, std::size_t) override {
    fake().log("get_sample_rate", direction);
    return fake().sample_rate;
  }
  device::Result<void> set_sample_rate(int direction, std::size_t, double rate_hz) override {
    fake().log("set_sample_rate", direction);
    fake().sample_rate = rate_hz;
    return {};
  }
  double get_bandwidth(int direction, std::size_t) override {
    fake().log("get_bandwidth", direction);
    return fake().bandwidth;
  }
  device::Result<void> set_bandwidth(int direction, std::size_t, double bandwidth_hz) override {
    fake().log("set_bandwidth", direction);
    fake().bandwidth = bandwidth_hz;
    return {};
  }
  double get_gain(int direction, std::size_t) override {
    fake().log("get_gain", direction);
    return fake().gain;
  }
  device::Result<void> set_gain(int direction, std::size_t, double gain_db) override {
    fake().log("set_gain", direction);
    fake().gain = gain_db;
    return {};
  }
  double get_gain(int direction, std::size_t, std::string const &element) override {
    fake().log("get_gain_element", direction);
    auto const found = fake().element_gains.find(element);
    return found != fake().element_gains.end() ? found->second : 0;
  }
  device::Result<void> set_gain(int direction, std::size_t, std::string const &element, double gain_db) override {
    fake().log("set_gain_element", direction);
    fake().element_gains[element] = gain_db;
    return {};
  }
  std::string get_antenna(int direction, std::size_t) override {
    fake().log("get_antenna", direction);
    return fake().antenna;
  }
  device::Result<void> set_antenna(int direction, std::size_t, std::string const &name) override {
    fake().log("set_antenna", direction);
    fake().antenna = name;
    return {};
  }
  device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &,
                                      std::map<std::string, std::string> const &kwargs) override {
    fake().log("setup_stream", direction);
    fake().record_setup(format, kwargs);
    ++fake().setup_count;
    return reinterpret_cast<void *>(&fake()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): a non-null sentinel handle for the opaque stream pointer
  }
  device::Result<void> activate_stream(void *) override {
    fake().log("activate_stream", -1);
    ++fake().activate_count;
    return {};
  }
  device::Result<void> deactivate_stream(void *) override {
    fake().log("deactivate_stream", -1);
    return {};
  }
  s::StreamRead read_stream(void *, void *buffer, std::size_t num_elems, long timeout_us) override {
    fake().log("read_stream", -1);
    return fake().read(buffer, num_elems, timeout_us);
  }
  long long stream_time_ns(void *) override {
    std::scoped_lock const lock{fake().mutex};
    return fake().stream_time_ns;
  }
  void close_stream(void *) override { fake().log("close_stream", -1); }
};

// The drivers the fake enumeration was asked for, so a discovery test can check it walked the plugin's driver list and
// nothing else (doc/plugins/soapy.md §6e).
inline std::vector<std::string> &pluto_enumerated() {
  static std::vector<std::string> asked;
  return asked;
}

// The fake enumeration of the plutosdr driver: the bench LibreSDR listed twice, once per transport, with the kwargs the
// module's find produces (device, uri, label; no serial, no name — doc/plugins/soapy.md §6a). Empty for every other driver.
inline std::vector<std::map<std::string, std::string>> pluto_enumerate(std::string const &driver) {
  pluto_enumerated().push_back(driver);
  if (driver != "plutosdr") {
    return {};
  }
  return {{{"device", "PlutoSDR"}, {"uri", "usb:3.45.5"}, {"label", "PlutoSDR #0 usb:3.45.5"}},
          {{"device", "PlutoSDR"}, {"uri", "ip:libre.local"}, {"label", "PlutoSDR #0 ip:libre.local"}}};
}

inline std::unique_ptr<s::Soapy> make() {
  return std::make_unique<FakeSoapy>();
}

} // namespace rfbench::plugins::soapy::fake

#endif