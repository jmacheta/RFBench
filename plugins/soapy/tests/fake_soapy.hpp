#ifndef RFBENCH_PLUGIN_SOAPY_FAKE_SOAPY_HPP
#define RFBENCH_PLUGIN_SOAPY_FAKE_SOAPY_HPP

// One mutex-protected global that each test resets.

#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"

#include "rfbench/plugins/soapy/soapy_api.hpp"

namespace rfbench::plugins::soapy::fake {

namespace s = rfbench::plugins::soapy;

inline constexpr std::size_t no_channel = ~std::size_t{0};

// -1 and no_channel when the method takes none.
struct Call {
  std::string method;
  int direction;
  std::size_t channel = no_channel;
};

struct SetupCall {
  std::string format;
  std::map<std::string, std::string> kwargs;
  std::vector<std::size_t> channels;
};

struct Fake {
  std::string driver_key = "lime";
  std::string hardware_key = "LimeSDR";
  std::map<std::string, std::string> hardware_info{{"name", "LimeSDR-USB"}, {"serial", "0009070602503135"}};
  std::size_t num_channels = 2;
  s::SoapyRangeList frequency_range{{70e6, 6e9, 0}};
  s::SoapyRangeList sample_rate_range{{1, 20e6, 0}, {20e6 + 1, 61e6, 0}}; // a gap, as a device's sample rate range can carry
  s::SoapyRangeList bandwidth_range{{200e3, 28e6, 0}};
  s::SoapyRange gain_range{0, 72, 1};
  std::vector<std::string> gain_elements{"LNA", "TIA"};
  std::map<std::string, s::SoapyRange> gain_element_ranges{{"LNA", {0, 40, 1}}, {"TIA", {0, 20, 1}}, {"VGA", {0, 15, 1}}};
  std::vector<std::string> antennas{"LNAP", "LNAW", "BX"};
  // What a channel other than 0 reports.
  std::vector<std::string> other_gain_elements{"LNA", "TIA", "VGA"};
  std::vector<std::string> other_antennas{"LNAP", "LNAW", "BX", "LNAH"};
  double full_scale = 32767;

  double frequency = 100e6;
  double sample_rate = 2e6;
  double bandwidth = 1e6;
  double gain = 20;
  std::map<std::string, double> element_gains{{"LNA", 20}, {"TIA", 0}};
  std::string antenna = "LNAP";
  std::vector<double> frequency_writes;
  // The TIA gain whenever a Lime would tune its filter: a changed bandwidth, a tune below 30 MHz or back.
  std::vector<double> tia_at_filter_tunes;

  // The Lime's answers; set_pluto() turns off what its module lacks.
  bool has_dc_offset_mode = true;
  bool dc_offset_mode_auto = false;
  std::complex<double> dc_offset{0.25, -0.5};
  bool has_dc_offset = true;
  bool has_iq_balance = true;
  std::complex<double> iq_balance{1.0, 0.0};
  bool has_gain_mode = false;
  bool gain_mode_auto = false;
  bool has_ppm = false;
  double ppm = 0;
  // After every retune this many samples of the old frequency, a strong tone, come first: those of the module's queue are there at
  // once, those in flight are not.
  std::size_t stale_queue = 0;
  std::size_t stale_flight = 0;
  std::size_t queued = 0;
  std::size_t in_flight = 0;
  std::vector<std::string> clock_sources{"internal", "external"};
  std::string clock_source = "internal";
  double reference_clock_rate = 0;
  double master_clock_rate = 40e6;
  std::map<std::string, std::string> device_settings{{"OVERSAMPLING", "0"}};
  std::map<std::string, std::string> channel_settings{{"ENABLE_GFIR_LPF", "-1"}};
  std::vector<std::string> sensors{"clock_locked", "lms7_temp"};
  std::map<std::string, s::SoapySensorInfo> sensor_infos{{"clock_locked", {.is_bool = true, .unit = "", .name = "Clock Locked"}},
                                                         {"lms7_temp", {.is_bool = false, .unit = "C", .name = "LMS7 Temperature"}}};
  std::map<std::string, std::string> sensor_values{{"clock_locked", "true"}, {"lms7_temp", "35.0"}};
  std::vector<std::string> channel_sensors{"lo_locked"};
  std::map<std::string, s::SoapySensorInfo> channel_sensor_infos{{"lo_locked", {.is_bool = true, .unit = "", .name = "LO Locked"}}};
  std::map<std::string, std::string> channel_sensor_values{{"lo_locked", "true"}};
  // Keyed "device.attr" or "device.channel.attr".
  bool iio_present = false;
  std::map<std::string, std::string> iio_attrs;
  std::vector<std::pair<std::string, std::string>> setting_writes;

  std::size_t tx_channels = 2;
  std::vector<std::string> tx_gain_elements{"PAD", "IAMP"};
  std::map<std::string, s::SoapyRange> tx_gain_ranges{{"PAD", {0, 52, 1}}, {"IAMP", {-12, 12, 1}}};
  std::vector<std::string> tx_antennas{"NONE", "BAND1", "BAND2"};
  s::SoapyRangeList tx_bandwidth_range{{5e6, 40e6, 0}};
  double tx_frequency = 1.2e9;
  double tx_sample_rate = 1e6;
  double tx_bandwidth = 10e6;
  std::string tx_antenna = "BAND1";
  std::map<std::string, double> tx_gains{{"PAD", 30}, {"IAMP", 0}};
  // The TX calls named here fail; a gain reads back this much above what was written; write_stream returns this code while it is
  // not 0; one write waits this long before it takes its samples.
  std::set<std::string> fail_tx;
  double tx_gain_surplus = 0;
  std::map<std::string, double> tx_gain_floor; // an element reads no lower than this
  bool tx_drop_frequency = false;              // set_frequency answers ok and keeps the old LO
  long tx_write_result = 0;
  std::chrono::microseconds tx_stall_once{0};
  bool tx_stream_open = false;
  bool tx_stream_active = false;
  std::size_t tx_written = 0;
  bool rx_active = false;
  int tx_setups_while_receiving = 0;
  std::vector<std::complex<float>> tx_samples; // the first samples of the last activation, up to 65536

  std::map<std::string, std::string> tx_setup_kwargs;

  std::int64_t tone_bin = 0;       // the FFT bin the generated tone sits at
  double tone_amplitude = 1.0;     // 1.0 with a rectangular window reads 0 dBFS
  double tone_amplitude_mod = 0;   // the envelope is 1 + depth·cos(2π·rate·t)
  double tone_mod_rate_hz = 0;     // on the fake's stream clock
  int burst_reads = 0;             // the tone is on for the first n read_stream calls and off after; 0 keeps it on
  std::set<int> silent_reads;      // the read_stream calls (by read_count) whose block carries no tone
  std::int64_t steady_bin = 0;     // a second tone of the first channel that silent_reads and burst_reads leave on
  double steady_amplitude = 0;     // 0 is none
  double dc_amplitude = 0.0;       // the spike the LO leakage makes
  double noise_sigma = 0;          // per I and Q; 0 adds no noise
  int overflow_nth = 0;            // the nth read_stream call returns SOAPY_SDR_OVERFLOW; 0 never
  long read_error = 0;             // read_stream returns this code while it is not 0
  bool block_reads = false;        // read_stream waits out its timeout instead of returning data
  long long time_jump_ns = 0;      // one read's timestamp jumps this far ahead: a drop the status does not report
  long long time_lag_ns = 0;       // the stream time is this far behind the fake's clock (stale samples)
  int read_count = 0;              // read_stream calls so far
  int setup_count = 0;             // setup_stream calls so far
  int fail_setups = 0;             // the next n setup_stream calls fail
  bool no_stream_time = false;     // the driver reports no stream time, as SoapyPlutoSDR
  std::set<double> untunable;      // RX bandwidths set_bandwidth fails at
  bool refuse_corrections = false; // the DC offset and IQ balance writes fail
  std::size_t max_read = 0;        // read_stream returns at most this many samples; 0 returns what was asked
  std::size_t tone_period = 0;     // the samples one tone cycle set spans; 0 is the read's size. Needed with max_read
  std::size_t tone_position = 0;   // where the tone stands after the reads so far, so pieces join into one tone
  std::string refused_setting;     // a value the write stores and then fails on, as the Lime module does
  int activate_count = 0;          // activate_stream calls so far
  std::string last_setup_format;   // of the latest setup_stream; read() emits int16 I/Q pairs when it is CS16
  bool cs16_stream = false;
  std::vector<std::size_t> stream_channels;
  // The second stream channel's own tone; the first keeps tone_bin and tone_amplitude.
  std::int64_t second_tone_bin = 8;
  double second_tone_amplitude = 0.5;
  // A channel without an entry answers the shared value.
  std::map<std::size_t, double> gain_answers;
  std::map<std::size_t, std::string> antenna_answers;
  long long stream_time_ns = 1000000000; // the fake stream's clock, advanced by every read

  // What RX channel 1 holds; the members above are channel 0's.
  struct Receiver {
    double gain = 20;
    std::map<std::string, double> element_gains{{"LNA", 20}, {"TIA", 0}};
    std::string antenna = "LNAP";
    bool dc_offset_mode_auto = false;
    std::complex<double> dc_offset{};
    std::complex<double> iq_balance{};
    bool gain_mode_auto = false;
  } second;
  struct Held {
    double &gain;
    std::map<std::string, double> &element_gains;
    std::string &antenna;
    bool &dc_offset_mode_auto;
    std::complex<double> &dc_offset;
    std::complex<double> &iq_balance;
    bool &gain_mode_auto;
  };
  Held held(std::size_t channel) {
    if(channel == 0) {
      return {gain, element_gains, antenna, dc_offset_mode_auto, dc_offset, iq_balance, gain_mode_auto};
    }
    return {second.gain,      second.element_gains, second.antenna,       second.dc_offset_mode_auto,
            second.dc_offset, second.iq_balance,    second.gain_mode_auto};
  }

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
    tia_at_filter_tunes.clear();
    has_dc_offset_mode = true;
    dc_offset_mode_auto = false;
    dc_offset = {0.25, -0.5};
    has_dc_offset = true;
    has_iq_balance = true;
    iq_balance = {1.0, 0.0};
    has_gain_mode = false;
    gain_mode_auto = false;
    has_ppm = false;
    ppm = 0;
    stale_queue = stale_flight = queued = in_flight = 0;
    clock_sources = {"internal", "external"};
    clock_source = "internal";
    reference_clock_rate = 0;
    master_clock_rate = 40e6;
    device_settings = {{"OVERSAMPLING", "0"}};
    channel_settings = {{"ENABLE_GFIR_LPF", "-1"}, {"CALIBRATE", "0"}}; // the Lime module carries CALIBRATE on every channel
    sensors = {"clock_locked", "lms7_temp"};
    sensor_infos = {{"clock_locked", {.is_bool = true, .unit = "", .name = "Clock Locked"}},
                    {"lms7_temp", {.is_bool = false, .unit = "C", .name = "LMS7 Temperature"}}};
    sensor_values = {{"clock_locked", "true"}, {"lms7_temp", "35.0"}};
    channel_sensors = {"lo_locked"};
    channel_sensor_infos = {{"lo_locked", {.is_bool = true, .unit = "", .name = "LO Locked"}}};
    channel_sensor_values = {{"lo_locked", "true"}};
    iio_present = false;
    iio_attrs.clear();
    setting_writes.clear();
    tx_channels = 2;
    tx_setup_channels.clear();
    tx_gain_channels.clear();
    tx_gain_elements = {"PAD", "IAMP"};
    tx_gain_ranges = {{"PAD", {0, 52, 1}}, {"IAMP", {-12, 12, 1}}};
    tx_antennas = {"NONE", "BAND1", "BAND2"};
    tx_bandwidth_range = {{5e6, 40e6, 0}};
    tx_frequency = 1.2e9;
    tx_sample_rate = 1e6;
    tx_bandwidth = 10e6;
    tx_antenna = "BAND1";
    tx_gains = {{"PAD", 30}, {"IAMP", 0}};
    fail_tx.clear();
    tx_drop_frequency = false;
    tx_gain_floor.clear();
    tx_gain_surplus = 0;
    tx_write_result = 0;
    tx_stall_once = std::chrono::microseconds{0};
    tx_stream_open = false;
    tx_stream_active = false;
    tx_written = 0;
    tx_samples.clear();
    tone_bin = 0;
    silent_reads.clear();
    steady_bin = 0;
    steady_amplitude = 0;
    tone_amplitude = 1.0;
    tone_amplitude_mod = 0;
    tone_mod_rate_hz = 0;
    burst_reads = 0;
    dc_amplitude = 0.0;
    noise_sigma = 0;
    rng.seed(20261212); // restarts with the script, so a test's frames are reproducible
    overflow_nth = 0;
    read_error = 0;
    block_reads = false;
    time_jump_ns = 0;
    time_lag_ns = 0;
    read_count = 0;
    setup_count = 0;
    fail_setups = 0;
    untunable.clear();
    refuse_corrections = false;
    max_read = 0;
    tone_period = 0;
    tone_position = 0;
    no_stream_time = false;
    refused_setting.clear();
    activate_count = 0;
    last_setup_format.clear();
    cs16_stream = false;
    stream_channels.clear();
    second_tone_bin = 8;
    second_tone_amplitude = 0.5;
    gain_answers.clear();
    second = {};
    antenna_answers.clear();
    stream_time_ns = 1000000000;
  }

  std::vector<std::size_t> tx_setup_channels; // of the latest TX setup_stream
  std::set<std::size_t> tx_gain_channels;     // the TX channels whose gain was written

  // The bench LibreSDR. Call after reset().
  void set_pluto() {
    std::scoped_lock const lock{mutex};
    driver_key = "PlutoSDR";
    hardware_key = "ADALM-PLUTO";
    hardware_info = {{"library_version", "0.26"}, {"backend_version", "0.26"}, {"hw_serial", "10:00:00:00"}, {"fw_version", "ad9363-0.36"}};
    num_channels = 1;
    frequency_range = {{70e6, 6e9, 0}};
    sample_rate_range = {{25e6 / 384, 61440000, 0}}; // the module's range with libad9361 (PlutoSDR_Settings.cpp:656)
    bandwidth_range = {{0.2e6, 0.2e6, 0}, {1e6, 1e6, 0}, {2e6, 2e6, 0}, {3e6, 3e6, 0}, {4e6, 4e6, 0},  {5e6, 5e6, 0},
                       {6e6, 6e6, 0},     {7e6, 7e6, 0}, {8e6, 8e6, 0}, {9e6, 9e6, 0}, {10e6, 10e6, 0}};
    gain_range = {0, 73, 1};
    gain_elements = {"PGA"};
    gain_element_ranges = {{"PGA", {0, 73, 1}}};
    antennas = {"A_BALANCED"};
    tx_channels = 1;
    tx_gain_elements = {"PGA"};
    tx_gain_ranges = {{"PGA", {0, 89, 0}}};
    tx_antennas = {"A"};
    tx_bandwidth_range = bandwidth_range;
    tx_antenna = "A";
    tx_bandwidth = 2e6;
    tx_frequency = 2.45e9;
    tx_gains = {{"PGA", 79}};
    full_scale = 2048;
    frequency = 100e6;
    sample_rate = 2e6;
    bandwidth = 2e6;
    gain = 20;
    element_gains = {{"PGA", 20}};
    antenna = "A_BALANCED";
    // PlutoSDR_Settings.cpp; the libiio context comes only when a test opens one (ip:).
    has_dc_offset_mode = false;
    has_gain_mode = true;
    gain_mode_auto = false; // PlutoSDR_Settings.cpp:45
    clock_sources.clear();
    clock_source.clear();
    reference_clock_rate = 0;
    master_clock_rate = 0;
    device_settings.clear();
    channel_settings.clear();
    sensors = {"xadc_temp0",    "xadc_voltage0", "xadc_voltage1", "xadc_voltage2",    "xadc_voltage3",    "xadc_voltage4",    "xadc_voltage5",
               "xadc_voltage6", "xadc_voltage7", "xadc_voltage8", "adm1177_current0", "adm1177_voltage0", "ad9361-phy_temp0", "ad9361-phy_voltage2"};
    sensor_infos.clear();
    sensor_values.clear();
    for(std::string const &name : sensors) {
      std::string const unit = name.find("temp") != std::string::npos ? "C" : name.find("voltage") != std::string::npos ? "V" : "A";
      sensor_infos[name] = s::SoapySensorInfo{.is_bool = false, .unit = unit, .name = name};
      sensor_values[name] = "0.0";
    }
    channel_sensors.clear();
    channel_sensor_infos.clear();
    channel_sensor_values.clear();
    iio_present = false;
    iio_attrs.clear();
  }

  // What the modules of the receive-only units answer after make, by their sources. Call after reset().
  void set_receiver(std::string const &driver) {
    std::scoped_lock const lock{mutex};
    num_channels = 1;
    hardware_info.clear();
    antennas = {"RX"};
    antenna = "RX";
    has_dc_offset_mode = has_dc_offset = has_iq_balance = false;
    has_gain_mode = true;
    gain_mode_auto = false;
    clock_sources.clear();
    device_settings.clear();
    channel_settings.clear();
    sensors.clear();
    channel_sensors.clear();
    tx_channels = 0;
    bandwidth_range.clear();
    bandwidth = 0;
    gain = 0;
    no_stream_time = driver != "rtlsdr";
    if(driver == "rtlsdr") {
      driver_key = "RTLSDR";
      hardware_key = "R820T";
      sample_rate = 2048000;
      hardware_info = {{"serial", "00000001"}};
      frequency_range = {{24e6, 1764e6, 0}};
      sample_rate_range = {{225001, 300000, 0}, {900001, 3200000, 0}};
      bandwidth_range = {{0, 8e6, 0}};
      gain_range = {0, 49.6, 0};
      gain_elements = {"TUNER"};
      gain_element_ranges = {{"TUNER", {0, 49.6, 0}}};
      device_settings = {{"biastee", "false"}, {"digital_agc", "false"}};
      has_ppm = true;
    } else if(driver == "hackrf") {
      driver_key = "HackRF";
      hardware_key = "HackRF One";
      frequency_range = {{0, 7.25e9, 0}};
      frequency = 0;
      sample_rate = 0;
      sample_rate_range = {{2e6, 20e6, 0}};
      bandwidth_range = {{1.75e6, 1.75e6, 0}, {2.5e6, 2.5e6, 0}, {5e6, 5e6, 0}, {10e6, 10e6, 0}, {20e6, 20e6, 0}, {28e6, 28e6, 0}};
      gain_range = {0, 116, 0};
      gain_elements = {"LNA", "AMP", "VGA"};
      gain_element_ranges = {{"LNA", {0, 40, 8}}, {"AMP", {0, 14, 14}}, {"VGA", {0, 62, 2}}};
      has_gain_mode = false;
      device_settings = {{"bias_tx", "false"}};
      tx_channels = 1;
    } else if(driver == "airspy") {
      driver_key = hardware_key = "Airspy";
      sample_rate = 3e6; // none of an Airspy R2's
      frequency_range = {{24e6, 1800e6, 0}};
      sample_rate_range = {{2.5e6, 2.5e6, 0}, {10e6, 10e6, 0}};
      gain_range = {0, 45, 0};
      gain_elements = {"LNA", "MIX", "VGA"};
      gain_element_ranges = {{"LNA", {0, 15, 0}}, {"MIX", {0, 15, 0}}, {"VGA", {0, 15, 0}}};
      device_settings = {{"biastee", "false"}, {"bitpack", "false"}};
    } else {
      driver_key = hardware_key = "AirspyHF";
      sample_rate = 768e3;
      frequency_range = {{9e3, 31e6, 0}, {60e6, 260e6, 0}};
      sample_rate_range = {{192e3, 192e3, 0}, {384e3, 384e3, 0}, {768e3, 768e3, 0}, {912e3, 912e3, 0}};
      gain_range = {0, 0, 0};
      gain_elements.clear();
      has_gain_mode = false;
    }
    element_gains.clear();
    for(std::string const &element : gain_elements) {
      element_gains[element] = 0;
    }
  }

  void log(std::string method, int direction, std::size_t channel = no_channel) {
    std::scoped_lock const lock{mutex};
    call_log.push_back(Call{.method = std::move(method), .direction = direction, .channel = channel});
  }
  [[nodiscard]] std::vector<Call> calls() const {
    std::scoped_lock const lock{mutex};
    return call_log;
  }
  [[nodiscard]] std::vector<SetupCall> setup_calls() const {
    std::scoped_lock const lock{mutex};
    return setups;
  }
  [[nodiscard]] bool saw_tx() const {
    std::scoped_lock const lock{mutex};
    for(Call const &call : call_log) {
      if(call.direction == s::soapysdr_tx) {
        return true;
      }
    }
    return false;
  }
  // Everything but the queries.
  void clear_calls() {
    std::scoped_lock const lock{mutex};
    call_log.clear();
  }
  [[nodiscard]] std::vector<std::string> tx_writes() const {
    std::scoped_lock const lock{mutex};
    std::vector<std::string> out;
    for(Call const &call : call_log) {
      bool const query = call.method.starts_with("get_") || call.method.starts_with("list_") || call.method.ends_with("_range") ||
                         call.method == "gain_range_element" || call.method == "num_channels";
      if(call.direction == s::soapysdr_tx && !query) {
        out.push_back(call.method);
      }
    }
    return out;
  }
  // "" none.
  void tx_fail(std::string const &method) {
    std::scoped_lock const lock{mutex};
    fail_tx = {method};
  }
  [[nodiscard]] device::Result<void> tx_call(std::string const &method) {
    log(method, s::soapysdr_tx, 0);
    std::scoped_lock const lock{mutex};
    if(fail_tx.contains(method)) {
      return std::unexpected{device::Error{.code = device::Code::device_error, .message = method + " refused", .id = ""}};
    }
    return {};
  }
  // Takes the samples at the pace of the sample rate, as a blocking driver does.
  long write(void const *const *buffs, std::size_t num_elems, long timeout_us) {
    std::chrono::microseconds wait{0};
    long result = 0;
    {
      std::scoped_lock const lock{mutex};
      result = tx_write_result;
      if(result == 0) {
        auto const *samples = static_cast<std::complex<float> const *>(buffs[0]);
        for(std::size_t index = 0; index < num_elems && tx_samples.size() < 65536; ++index) {
          tx_samples.push_back(samples[index]);
        }
        tx_written += num_elems;
        result = static_cast<long>(num_elems);
        wait = std::chrono::microseconds(std::min(timeout_us, static_cast<long>(static_cast<double>(num_elems) * 1e6 / tx_sample_rate))) +
               std::exchange(tx_stall_once, std::chrono::microseconds{0});
      } else {
        wait = std::chrono::microseconds(std::min(timeout_us, 1000L));
      }
    }
    std::this_thread::sleep_for(wait);
    return result;
  }

  [[nodiscard]] bool every_setup_skips_calibration() const {
    std::scoped_lock const lock{mutex};
    if(setups.empty()) {
      return false;
    }
    for(SetupCall const &setup : setups) {
      auto const skip = setup.kwargs.find("skipCal");
      if(skip == setup.kwargs.end() || skip->second != "true") {
        return false;
      }
    }
    return true;
  }
  void record_setup(std::string const &format, std::map<std::string, std::string> const &kwargs, std::vector<std::size_t> const &channels) {
    std::scoped_lock const lock{mutex};
    setups.push_back(SetupCall{.format = format, .kwargs = kwargs, .channels = channels});
    last_setup_format = format;
    cs16_stream = format == "CS16"; // the module's CS16 path copies raw int16 I/Q pairs (PlutoSDR_Streaming.cpp:401-404)
    stream_channels = channels;
  }

  s::StreamRead read(void *const *buffs, std::size_t num_elems, long timeout_us) {
    std::unique_lock lock{mutex};
    ++read_count;
    int const count = read_count;
    if(block_reads) {
      condition.wait_for(lock, std::chrono::microseconds(timeout_us), [this] { return !block_reads; });
      return s::StreamRead{.result = -1}; // SOAPY_SDR_TIMEOUT
    }
    if(read_error != 0) {
      return s::StreamRead{.result = read_error};
    }
    if(overflow_nth != 0 && count == overflow_nth) {
      return s::StreamRead{.result = -4}; // SOAPY_SDR_OVERFLOW
    }
    if(timeout_us == 0 && queued == 0) {
      return s::StreamRead{.result = -1}; // SOAPY_SDR_TIMEOUT
    }
    std::size_t &old = queued != 0 ? queued : in_flight;
    if(old != 0) {
      num_elems = std::min(num_elems, old);
    }
    if(max_read != 0) {
      num_elems = std::min(num_elems, max_read);
    }
    std::size_t const period = tone_period != 0 ? tone_period : num_elems;
    constexpr double two_pi = 6.283185307179586;
    // The debug assertions refuse a sigma of 0.
    std::normal_distribution<double> noise(0.0, noise_sigma > 0 ? noise_sigma : 1.0);
    double const stale_cycles = old != 0 ? 0.35 : 0; // per sample
    old -= std::min(old, num_elems);
    double const block_start_s = static_cast<double>(stream_time_ns) / 1e9;
    double const rate = sample_rate > 0 ? sample_rate : 1.0;
    bool const burst_on = (burst_reads == 0 || count <= static_cast<int>(burst_reads)) && !silent_reads.contains(count);
    auto amplitude_at = [&](std::size_t sample, double base) {
      double const envelope =
          tone_amplitude_mod > 0
              ? 1.0 + tone_amplitude_mod * std::cos(two_pi * tone_mod_rate_hz * (block_start_s + static_cast<double>(sample) / rate))
              : 1.0;
      return base * (burst_on ? envelope : 0.0);
    };
    std::size_t const buffers = stream_channels.empty() ? 1 : stream_channels.size();
    for(std::size_t const channel : std::views::iota(std::size_t{0}, buffers)) {
      if(buffs[channel] == nullptr) {
        continue; // the plugin passed no buffer for this channel
      }
      std::int64_t const bin = channel == 0 ? tone_bin : second_tone_bin;
      double const base = channel == 0 ? tone_amplitude : second_tone_amplitude;
      for(std::size_t const sample : std::views::iota(std::size_t{0}, num_elems)) {
        double const phase = two_pi * static_cast<double>(bin) * static_cast<double>(tone_position + sample) / static_cast<double>(period);
        double const ni = noise_sigma > 0 ? noise(rng) : 0.0;
        double const nq = noise_sigma > 0 ? noise(rng) : 0.0;
        double const amplitude = amplitude_at(sample, base);
        double const steady = channel == 0 ? steady_amplitude : 0.0;
        double const steady_phase =
            two_pi * static_cast<double>(steady_bin) * static_cast<double>(tone_position + sample) / static_cast<double>(period);
        double re = amplitude * std::cos(phase) + steady * std::cos(steady_phase) + dc_amplitude + ni;
        double im = amplitude * std::sin(phase) + steady * std::sin(steady_phase) + nq;
        if(stale_cycles != 0) {
          re = std::cos(two_pi * stale_cycles * static_cast<double>(sample));
          im = std::sin(two_pi * stale_cycles * static_cast<double>(sample));
        }
        if(cs16_stream) {
          // The module's CS16 read fills int16 I/Q pairs at the device's full scale (PlutoSDR_Streaming.cpp:401-404).
          auto *out16 = static_cast<std::int16_t *>(buffs[channel]);
          out16[2 * sample] = static_cast<std::int16_t>(std::lround(re * full_scale));
          out16[(2 * sample) + 1] = static_cast<std::int16_t>(std::lround(im * full_scale));
        } else {
          static_cast<std::complex<float> *>(buffs[channel])[sample] = std::complex<float>(static_cast<float>(re), static_cast<float>(im));
        }
      }
    }
    if(tone_period != 0) {
      tone_position = (tone_position + num_elems) % tone_period;
    }
    long long const block_ns = sample_rate > 0 ? static_cast<long long>(static_cast<double>(num_elems) * 1e9 / sample_rate) : 0;
    long long const reported = stream_time_ns - time_lag_ns;
    stream_time_ns += block_ns + time_jump_ns;
    return s::StreamRead{.result = static_cast<long>(num_elems), .flags = no_stream_time ? 0 : 4, .time_ns = no_stream_time ? 0 : reported};
  }
  void release_reads() {
    {
      std::scoped_lock const lock{mutex};
      block_reads = false;
    }
    condition.notify_all();
  }

  mutable std::mutex mutex;
  std::mt19937 rng{20261212}; // reset() reseeds it and read() draws it under mutex

private:
  std::condition_variable condition;
  std::vector<Call> call_log;
  std::vector<SetupCall> setups;
};

inline Fake &fake() {
  static Fake instance;
  return instance;
}

class FakeSoapy final : public s::Soapy {
  static inline char tx_handle = 0; // the address is the TX stream's handle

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
    return direction == s::soapysdr_tx ? fake().tx_channels : fake().num_channels;
  }
  s::SoapyRangeList frequency_range(int direction, std::size_t channel) override {
    fake().log("frequency_range", direction, channel);
    return fake().frequency_range;
  }
  s::SoapyRangeList sample_rate_range(int direction, std::size_t channel) override {
    fake().log("sample_rate_range", direction, channel);
    return fake().sample_rate_range;
  }
  s::SoapyRangeList bandwidth_range(int direction, std::size_t channel) override {
    fake().log("bandwidth_range", direction, channel);
    return direction == s::soapysdr_tx ? fake().tx_bandwidth_range : fake().bandwidth_range;
  }
  s::SoapyRange gain_range(int direction, std::size_t channel) override {
    fake().log("gain_range", direction, channel);
    return fake().gain_range;
  }
  s::SoapyRange gain_range(int direction, std::size_t channel, std::string const &element) override {
    fake().log("gain_range_element", direction, channel);
    auto const &ranges = direction == s::soapysdr_tx ? fake().tx_gain_ranges : fake().gain_element_ranges;
    auto const found = ranges.find(element);
    return found != ranges.end() ? found->second : s::SoapyRange{};
  }
  std::vector<std::string> list_gains(int direction, std::size_t channel) override {
    fake().log("list_gains", direction, channel);
    if(direction == s::soapysdr_tx) {
      return fake().tx_gain_elements;
    }
    return channel == 0 ? fake().gain_elements : fake().other_gain_elements;
  }
  std::vector<std::string> list_antennas(int direction, std::size_t channel) override {
    fake().log("list_antennas", direction, channel);
    if(direction == s::soapysdr_tx) {
      return fake().tx_antennas;
    }
    return channel == 0 ? fake().antennas : fake().other_antennas;
  }
  double get_frequency(int direction, std::size_t channel) override {
    fake().log("get_frequency", direction, channel);
    return direction == s::soapysdr_tx ? fake().tx_frequency : fake().frequency;
  }
  device::Result<void> set_frequency(int direction, std::size_t channel, double frequency_hz) override {
    if(direction == s::soapysdr_tx) {
      auto const done = fake().tx_call("set_frequency");
      if(done.has_value()) {
        if(!fake().tx_drop_frequency) {
          fake().tx_frequency = frequency_hz;
        }
      }
      return done;
    }
    fake().log("set_frequency", direction, channel);
    if(std::min(fake().frequency, frequency_hz) < 30e6) {
      fake().tia_at_filter_tunes.push_back(fake().held(channel).element_gains["TIA"]);
    }
    fake().frequency = frequency_hz;
    fake().frequency_writes.push_back(frequency_hz);
    fake().queued = fake().stale_queue;
    fake().in_flight = fake().stale_flight;
    return {};
  }
  double get_sample_rate(int direction, std::size_t channel) override {
    fake().log("get_sample_rate", direction, channel);
    return direction == s::soapysdr_tx ? fake().tx_sample_rate : fake().sample_rate;
  }
  device::Result<void> set_sample_rate(int direction, std::size_t channel, double rate_hz) override {
    if(direction == s::soapysdr_tx) {
      auto const done = fake().tx_call("set_sample_rate");
      if(done.has_value()) {
        fake().tx_sample_rate = rate_hz;
      }
      return done;
    }
    fake().log("set_sample_rate", direction, channel);
    fake().sample_rate = rate_hz;
    return {};
  }
  double get_bandwidth(int direction, std::size_t channel) override {
    fake().log("get_bandwidth", direction, channel);
    return direction == s::soapysdr_tx ? fake().tx_bandwidth : fake().bandwidth;
  }
  device::Result<void> set_bandwidth(int direction, std::size_t channel, double bandwidth_hz) override {
    if(direction == s::soapysdr_tx) {
      auto const done = fake().tx_call("set_bandwidth");
      if(done.has_value()) {
        fake().tx_bandwidth = bandwidth_hz;
      }
      return done;
    }
    fake().log("set_bandwidth", direction, channel);
    if(bandwidth_hz != fake().bandwidth) {
      fake().tia_at_filter_tunes.push_back(fake().held(channel).element_gains["TIA"]);
    }
    if(fake().untunable.contains(bandwidth_hz)) {
      return std::unexpected(device::Error{.code = device::Code::device_error, .message = "soapy: setBandwidth failed", .id = ""});
    }
    fake().bandwidth = bandwidth_hz;
    return {};
  }
  double get_gain(int direction, std::size_t channel) override {
    fake().log("get_gain", direction, channel);
    auto const answered = fake().gain_answers.find(channel);
    return answered != fake().gain_answers.end() ? answered->second : fake().held(channel).gain;
  }
  device::Result<void> set_gain(int direction, std::size_t channel, double gain_db) override {
    fake().log("set_gain", direction, channel);
    (direction == s::soapysdr_tx ? fake().gain : fake().held(channel).gain) = gain_db;
    return {};
  }
  double get_gain(int direction, std::size_t channel, std::string const &element) override {
    fake().log("get_gain_element", direction, channel);
    if(direction == s::soapysdr_tx) {
      double const held = fake().tx_gains[element] + fake().tx_gain_surplus;
      auto const floor = fake().tx_gain_floor.find(element);
      return floor != fake().tx_gain_floor.end() ? std::max(held, floor->second) : held;
    }
    auto &gains = fake().held(channel).element_gains;
    auto const found = gains.find(element);
    return found != gains.end() ? found->second : 0;
  }
  device::Result<void> set_gain(int direction, std::size_t channel, std::string const &element, double gain_db) override {
    if(direction == s::soapysdr_tx) {
      auto const done = fake().tx_call("set_gain_element");
      if(done.has_value()) {
        fake().tx_gain_channels.insert(channel);
        fake().tx_gains[element] = gain_db;
      }
      return done;
    }
    fake().log("set_gain_element", direction, channel);
    fake().held(channel).element_gains[element] = gain_db;
    return {};
  }
  std::string get_antenna(int direction, std::size_t channel) override {
    fake().log("get_antenna", direction, channel);
    if(direction == s::soapysdr_tx) {
      return fake().tx_antenna;
    }
    auto const answered = fake().antenna_answers.find(channel);
    return answered != fake().antenna_answers.end() ? answered->second : fake().held(channel).antenna;
  }
  device::Result<void> set_antenna(int direction, std::size_t channel, std::string const &name) override {
    if(direction == s::soapysdr_tx) {
      auto const done = fake().tx_call("set_antenna");
      if(done.has_value()) {
        fake().tx_antenna = name;
      }
      return done;
    }
    fake().log("set_antenna", direction, channel);
    fake().held(channel).antenna = name;
    return {};
  }
  device::Result<void *> setup_stream(int direction, std::string const &format, std::vector<std::size_t> const &channels,
                                      std::map<std::string, std::string> const &kwargs) override {
    if(direction == s::soapysdr_tx) {
      if(auto const done = fake().tx_call("setup_stream"); !done.has_value()) {
        return std::unexpected(done.error());
      }
      fake().tx_setup_kwargs = kwargs;
      fake().tx_setup_channels = channels;
      fake().tx_stream_open = true;
      fake().tx_setups_while_receiving += fake().rx_active ? 1 : 0;
      return static_cast<void *>(&tx_handle);
    }
    fake().log("setup_stream", direction);
    fake().record_setup(format, kwargs, channels);
    ++fake().setup_count;
    if(fake().fail_setups > 0) {
      --fake().fail_setups;
      return std::unexpected{device::Error{.code = device::Code::device_error, .message = "setup refused", .id = ""}};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a non-null sentinel handle for the opaque stream pointer
    return reinterpret_cast<void *>(&fake());
  }
  device::Result<void> activate_stream(void *stream) override {
    if(stream == &tx_handle) {
      auto const done = fake().tx_call("activate_stream");
      if(done.has_value()) {
        fake().tx_stream_active = true;
        fake().tx_samples.clear();
      }
      return done;
    }
    fake().log("activate_stream", -1);
    ++fake().activate_count;
    fake().rx_active = true;
    return {};
  }
  device::Result<void> deactivate_stream(void *stream) override {
    if(stream == &tx_handle) {
      auto const done = fake().tx_call("deactivate_stream");
      if(done.has_value()) {
        fake().tx_stream_active = false;
      }
      return done;
    }
    fake().log("deactivate_stream", -1);
    fake().rx_active = false;
    return {};
  }
  s::StreamRead read_stream(void *, void *const *buffs, std::size_t num_elems, long timeout_us) override {
    fake().log("read_stream", -1);
    return fake().read(buffs, num_elems, timeout_us);
  }
  long long stream_time_ns(void *) override {
    std::scoped_lock const lock{fake().mutex};
    return fake().no_stream_time ? 0 : fake().stream_time_ns;
  }
  long write_stream(void *stream, void const *const *buffs, std::size_t num_elems, long timeout_us) override {
    return stream == &tx_handle ? fake().write(buffs, num_elems, timeout_us) : -5;
  }
  void close_stream(void *stream) override {
    if(stream == &tx_handle) {
      fake().log("close_stream", s::soapysdr_tx, 0);
      fake().tx_stream_open = false;
      fake().tx_stream_active = false;
      return;
    }
    fake().log("close_stream", -1);
  }

  bool has_dc_offset_mode(int direction, std::size_t channel) override {
    fake().log("has_dc_offset_mode", direction, channel);
    return fake().has_dc_offset_mode;
  }
  bool get_dc_offset_mode(int direction, std::size_t channel) override {
    fake().log("get_dc_offset_mode", direction, channel);
    return fake().held(channel).dc_offset_mode_auto;
  }
  device::Result<void> set_dc_offset_mode(int direction, std::size_t channel, bool automatic) override {
    fake().log("set_dc_offset_mode", direction, channel);
    fake().held(channel).dc_offset_mode_auto = automatic;
    return {};
  }
  bool has_dc_offset(int direction, std::size_t channel) override {
    fake().log("has_dc_offset", direction, channel);
    return fake().has_dc_offset;
  }
  std::complex<double> get_dc_offset(int direction, std::size_t channel) override {
    fake().log("get_dc_offset", direction, channel);
    return fake().held(channel).dc_offset;
  }
  device::Result<void> set_dc_offset(int direction, std::size_t channel, std::complex<double> offset) override {
    fake().log("set_dc_offset", direction, channel);
    if(fake().refuse_corrections) {
      return std::unexpected{device::Error{.code = device::Code::device_error, .message = "correction refused", .id = ""}};
    }
    fake().held(channel).dc_offset = offset;
    return {};
  }
  bool has_iq_balance(int direction, std::size_t channel) override {
    fake().log("has_iq_balance", direction, channel);
    return fake().has_iq_balance;
  }
  std::complex<double> get_iq_balance(int direction, std::size_t channel) override {
    fake().log("get_iq_balance", direction, channel);
    return fake().held(channel).iq_balance;
  }
  device::Result<void> set_iq_balance(int direction, std::size_t channel, std::complex<double> balance) override {
    fake().log("set_iq_balance", direction, channel);
    if(fake().refuse_corrections) {
      return std::unexpected{device::Error{.code = device::Code::device_error, .message = "correction refused", .id = ""}};
    }
    fake().held(channel).iq_balance = balance;
    return {};
  }
  bool has_frequency_correction(int direction, std::size_t channel) override {
    fake().log("has_frequency_correction", direction, channel);
    return fake().has_ppm;
  }
  double get_frequency_correction(int direction, std::size_t channel) override {
    fake().log("get_frequency_correction", direction, channel);
    return fake().ppm;
  }
  device::Result<void> set_frequency_correction(int direction, std::size_t channel, double ppm) override {
    fake().log("set_frequency_correction", direction, channel);
    fake().ppm = std::trunc(ppm); // librtlsdr takes whole ones
    return {};
  }
  bool has_gain_mode(int direction, std::size_t channel) override {
    fake().log("has_gain_mode", direction, channel);
    return fake().has_gain_mode;
  }
  bool get_gain_mode(int direction, std::size_t channel) override {
    fake().log("get_gain_mode", direction, channel);
    return fake().held(channel).gain_mode_auto;
  }
  device::Result<void> set_gain_mode(int direction, std::size_t channel, bool automatic) override {
    fake().log("set_gain_mode", direction, channel);
    fake().held(channel).gain_mode_auto = automatic;
    return {};
  }
  std::vector<std::string> list_clock_sources() override {
    fake().log("list_clock_sources", -1);
    return fake().clock_sources;
  }
  std::string get_clock_source() override {
    fake().log("get_clock_source", -1);
    return fake().clock_source;
  }
  device::Result<void> set_clock_source(std::string const &source) override {
    fake().log("set_clock_source", -1);
    fake().clock_source = source;
    return {};
  }
  double get_reference_clock_rate() override {
    fake().log("get_reference_clock_rate", -1);
    return fake().reference_clock_rate;
  }
  device::Result<void> set_reference_clock_rate(double hz) override {
    fake().log("set_reference_clock_rate", -1);
    fake().reference_clock_rate = hz;
    return {};
  }
  double get_master_clock_rate() override {
    fake().log("get_master_clock_rate", -1);
    return fake().master_clock_rate;
  }
  std::optional<std::string> read_setting(int direction, std::size_t channel, std::string const &key) override {
    fake().log("read_setting", direction, channel);
    if(fake().driver_key == "PlutoSDR") {
      return std::nullopt; // the module's readSetting is empty (PlutoSDR_Settings.cpp:316-321)
    }
    auto const found = fake().channel_settings.find(key);
    return found == fake().channel_settings.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  device::Result<void> write_setting(int direction, std::size_t channel, std::string const &key, std::string const &value) override {
    fake().log("write_setting", direction, channel);
    fake().setting_writes.emplace_back(key, value);
    if(key == "ENABLE_GFIR_LPF") {
      fake().channel_settings[key] = value;
    } else if(key == "DISABLE_GFIR_LPF") {
      fake().channel_settings["ENABLE_GFIR_LPF"] = "-1";
    }
    return {};
  }
  std::optional<std::string> read_device_setting(std::string const &key) override {
    fake().log("read_device_setting", -1);
    if(fake().driver_key == "PlutoSDR") {
      return std::nullopt; // the module's readSetting is empty (PlutoSDR_Settings.cpp:316-321)
    }
    auto const found = fake().device_settings.find(key);
    return found == fake().device_settings.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  device::Result<void> write_device_setting(std::string const &key, std::string const &value) override {
    fake().log("write_device_setting", -1);
    fake().setting_writes.emplace_back(key, value);
    fake().device_settings[key] = value;
    if(value == fake().refused_setting) {
      return std::unexpected{device::Error{.code = device::Code::device_error, .message = "setting refused", .id = ""}};
    }
    return {};
  }
  std::vector<std::string> list_sensors() override {
    fake().log("list_sensors", -1);
    return fake().sensors;
  }
  std::vector<std::string> list_sensors(int direction, std::size_t channel) override {
    fake().log("list_sensors_channel", direction, channel);
    return fake().channel_sensors;
  }
  s::SoapySensorInfo sensor_info(std::string const &key) override {
    fake().log("sensor_info", -1);
    auto const found = fake().sensor_infos.find(key);
    return found == fake().sensor_infos.end() ? s::SoapySensorInfo{} : found->second;
  }
  s::SoapySensorInfo sensor_info(int direction, std::size_t channel, std::string const &key) override {
    fake().log("sensor_info_channel", direction, channel);
    auto const found = fake().channel_sensor_infos.find(key);
    return found == fake().channel_sensor_infos.end() ? s::SoapySensorInfo{} : found->second;
  }
  std::optional<std::string> read_sensor(std::string const &key) override {
    fake().log("read_sensor", -1);
    auto const found = fake().sensor_values.find(key);
    return found == fake().sensor_values.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  std::optional<std::string> read_sensor(int direction, std::size_t channel, std::string const &key) override {
    fake().log("read_sensor_channel", direction, channel);
    auto const found = fake().channel_sensor_values.find(key);
    return found == fake().channel_sensor_values.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  std::optional<std::string> iio_device_attr_read(std::string const &device, std::string const &attr) override {
    fake().log("iio_device_attr_read", -1);
    if(!fake().iio_present) {
      return std::nullopt;
    }
    auto const found = fake().iio_attrs.find(device + "." + attr);
    return found == fake().iio_attrs.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  device::Result<void> iio_device_attr_write(std::string const &device, std::string const &attr, std::string const &value) override {
    fake().log("iio_device_attr_write", -1);
    if(!fake().iio_present) {
      return std::unexpected{device::Error{.code = device::Code::unsupported, .message = "no libiio context", .id = ""}};
    }
    fake().iio_attrs[device + "." + attr] = value;
    return {};
  }
  std::optional<std::string> iio_channel_attr_read(std::string const &device, std::string const &channel, std::string const &attr) override {
    fake().log("iio_channel_attr_read", -1);
    if(!fake().iio_present) {
      return std::nullopt;
    }
    auto const found = fake().iio_attrs.find(device + "." + channel + "." + attr);
    return found == fake().iio_attrs.end() ? std::nullopt : std::optional<std::string>{found->second};
  }
  device::Result<void> iio_channel_attr_write(std::string const &device, std::string const &channel, std::string const &attr,
                                              std::string const &value) override {
    fake().log("iio_channel_attr_write", -1);
    if(!fake().iio_present) {
      return std::unexpected{device::Error{.code = device::Code::unsupported, .message = "no libiio context", .id = ""}};
    }
    fake().iio_attrs[device + "." + channel + "." + attr] = value;
    return {};
  }
};

inline std::vector<std::string> &pluto_enumerated() {
  static std::vector<std::string> asked;
  return asked;
}

// The bench LibreSDR once per transport, with the kwargs the module's find produces: device, uri, label; no serial, no name.
inline std::vector<std::map<std::string, std::string>> pluto_enumerate(std::string const &driver) {
  pluto_enumerated().push_back(driver);
  if(driver != "plutosdr") {
    return {};
  }
  return {{{"device", "PlutoSDR"}, {"uri", "usb:3.45.5"}, {"label", "PlutoSDR #0 usb:3.45.5"}},
          {{"device", "PlutoSDR"}, {"uri", "ip:libre.local"}, {"label", "PlutoSDR #0 ip:libre.local"}}};
}

inline std::unique_ptr<s::Soapy> make() { return std::make_unique<FakeSoapy>(); }

} // namespace rfbench::plugins::soapy::fake

#endif
