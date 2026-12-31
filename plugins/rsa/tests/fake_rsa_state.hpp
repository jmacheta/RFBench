#ifndef RFBENCH_PLUGIN_RSA_FAKE_RSA_STATE_HPP
#define RFBENCH_PLUGIN_RSA_FAKE_RSA_STATE_HPP

// What the fake library holds: one mutex-protected global that each test resets.

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <ranges>
#include <set>
#include <string>
#include <vector>

#include "rfbench/device/clock.hpp"

#include "rfbench/plugins/rsa/rsa_api.hpp"

namespace rfbench::plugins::rsa::fake {

namespace v = vendor;

using std::views::enumerate;
using std::views::iota;

struct Device {
  std::string serial;
  std::string type = "RSA507A";
  int id = 1;
};

// The recording of the tone (tests/data, its .json): the traces in W, columns 384 to 416 of the persistence bitmap and the newest
// 20 lines of the spectrogram.
struct DpxRecording {
  static constexpr int width = 801;
  static constexpr int height = 201;
  static constexpr int first_column = 384;
  static constexpr int columns = 33;
  static constexpr int sogram_width = 267;
  static constexpr int sogram_lines = 20;
  std::vector<float> traces;
  std::vector<float> bitmap;
  std::vector<std::uint8_t> sogram;

  template <class Sample> static std::vector<Sample> load(char const *name) {
    std::ifstream file{std::string{RFBENCH_RSA_TEST_DATA} + "/dpx_cw_span10M_rbw100k_w801." + name, std::ios::binary};
    std::string const bytes{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    std::vector<Sample> out(bytes.size() / sizeof(Sample));
    std::memcpy(out.data(), bytes.data(), out.size() * sizeof(Sample));
    return out;
  }
  static DpxRecording const &get() {
    static DpxRecording const recording{load<float>("traces.f32"), load<float>("bitmap_c384.f32"), load<std::uint8_t>("sogram_l20.u8")};
    return recording;
  }
};

class Fake {
public:
  std::string version = "1.0.0014";
  std::vector<Device> devices{{"B010676", "RSA507A", 1}};
  std::string nomenclature = "RSA507A";
  std::string info_serial = "B010676";
  std::string firmware = "FW 3.4";
  bool generator_installed = true;
  bool gnss_installed = true;
  double min_center = 9e3;
  double max_center = 7.5e9;
  v::Spectrum_Limits limits{7.5e9, 1e3, 10e6, 10.0, 10e6, 1.0, 64001, 801};
  v::Spectrum_TraceInfo trace_info{0, 0};
  std::vector<float> levels;                   // empty: a ramp of traceLength points
  std::optional<int> trace_points;             // what SPECTRUM_GetTrace reports as written, when not the requested count
  int ready_after = 0;                         // WaitForTraceReady calls that return "not ready" per acquisition
  device::ManualClock *clock = nullptr;        // advanced by every not-ready wait
  bool generator_stays_on = false;             // TRKGEN_SetEnable(false) has no effect
  bool gnss_power_on = false;                  // the antenna power at connect
  bool external_reference_present = false;     // a 10 MHz reference at the input: FRS_EXTREF locks only then
  bool user_setting_stored = false;            // a stored user setting: FRS_USER takes only then (else status 0 and no change)
  v::GFR_STATE correction_state = v::GFRS_OFF; // what CONFIG_GetStatusGnssFreqRefCorrection reports
  v::GFR_QUALITY correction_quality = v::GFRQ_INVALID;
  bool time_aligned = false; // what CONFIG_GetStatusGnssTimeRefAlign reports
  v::REFTIME_SRC reference_time = v::RTSRC_SYSTEM;
  int power_status = v::errorAuxDataNotAvailable; // POWER_GetStatus: the RSA507A answers 3502 every time
  v::POWER_INFO power_info{};
  std::string nav_bytes;                  // returned by the next GNSS_GetNavMessageData, then cleared
  bool events[3] = {false, false, false}; // DEVICE_GetEventStatus
  double iq_min_bandwidth = 100;          // IQBLK_GetMinIQBandwidth
  double iq_max_bandwidth = 40e6;
  std::vector<double> iq_levels_dbm;      // the power of the IQ samples, repeated; empty: -50 dBm flat
  std::uint32_t iq_status = 0;            // IQBLK_ACQINFO.acqStatus
  double stream_min_bandwidth = 9765.625; // IQSTREAM_GetMinAcqBandwidth
  double stream_max_bandwidth = 40e6;
  int dpx_ready_after = 0;         // DPX_WaitForDataReady calls that return "not ready" before each frame
  int dpx_bitmap_width_off = 0;    // added to the width of the frame buffer, to script a buffer that does not fit
  std::uint32_t dpx_status = 0;    // DPX_FrameBuffer.acqDataStatus
  bool dpx_null_trace = false;     // the second trace of the frame buffer is missing
  int stream_block = 4096;         // IQSTREAM_GetIQDataBufferSize: the samples of a block
  std::uint32_t stream_status = 0; // IQSTRMIQINFO.acqStatus of every block

  bool connected = false;
  bool running = false;
  bool spectrum_enabled = false;
  double center = 1.5e9;
  double center_error = 0; // Hz the center read-back is off by
  double reference = 0;
  bool preamp = false;
  bool auto_attenuation = true;
  double attenuator = 0;
  bool trace_enabled[3] = {true, false, false};
  v::SpectrumDetectors trace_detector[3] = {v::SpectrumDetector_PosPeak, v::SpectrumDetector_NegPeak, v::SpectrumDetector_AverageVRMS};
  v::Spectrum_Settings settings{};
  v::TriggerMode trigger_mode = v::freeRun;
  v::TriggerSource trigger_source = v::TriggerSourceExternal;
  v::TriggerTransition trigger_transition = v::TriggerTransitionLH;
  double trigger_level = 0;
  double trigger_position = 50;
  bool generator_on = false;
  double generator_level = -30;
  bool over_temperature = false;
  bool warmed_up = true;
  bool alignment_needed = true;
  int acquisitions = 0;
  bool pending = false;
  int waits = 0;
  double iq_bandwidth = 40e6;
  int iq_length = 1024;
  bool iq_pending = false;
  int iq_acquisitions = 0;
  double stream_bandwidth = 40e6;
  bool streaming = false;
  std::uint64_t stream_ticks = 1000; // the timestamp of the next block
  bool upside_down = false;          // the window read back ends below its start
  int stream_blocks = 0;
  bool gnss_power = false;
  v::FREQREF_SOURCE ref_source = v::FRS_INTERNAL;
  bool gnss_enabled = false;
  v::GNSS_SATSYS sat_system = v::GNSS_GPS_GLONASS;
  v::GFR_MODE correction_mode = v::GFRM_OFF;
  bool time_align = false;
  int alignments = 0;

  Fake() { reset(); }

  void reset() {
    std::scoped_lock const lock{mutex};
    gates.clear();
    failures.clear();
    call_counts.clear();
    coercions.clear();
    upside_down = false;
    call_log.clear();
    version = "1.0.0014";
    devices = {{"B010676", "RSA507A", 1}};
    nomenclature = "RSA507A";
    info_serial = "B010676";
    firmware = "FW 3.4";
    generator_installed = gnss_installed = true;
    min_center = 9e3;
    max_center = 7.5e9;
    limits = {7.5e9, 1e3, 10e6, 10.0, 10e6, 1.0, 64001, 801};
    trace_enabled[0] = true;
    trace_enabled[1] = trace_enabled[2] = false;
    trace_detector[0] = v::SpectrumDetector_PosPeak;
    trace_detector[1] = v::SpectrumDetector_NegPeak;
    trace_detector[2] = v::SpectrumDetector_AverageVRMS;
    trace_info = {0, 0};
    levels.clear();
    trace_points.reset();
    ready_after = 0;
    clock = nullptr;
    generator_stays_on = false;
    gnss_power_on = false;
    gnss_power = false;
    external_reference_present = user_setting_stored = false;
    correction_state = v::GFRS_OFF;
    correction_quality = v::GFRQ_INVALID;
    time_aligned = false;
    reference_time = v::RTSRC_SYSTEM;
    power_status = v::errorAuxDataNotAvailable;
    power_info = {};
    nav_bytes.clear();
    events[0] = events[1] = events[2] = false;
    ref_source = v::FRS_INTERNAL;
    gnss_enabled = false;
    sat_system = v::GNSS_GPS_GLONASS;
    correction_mode = v::GFRM_OFF;
    time_align = false;
    alignments = 0;
    connected = running = spectrum_enabled = false;
    generator_on = false;
    generator_level = -30;
    trigger_mode = v::freeRun;
    trigger_source = v::TriggerSourceExternal;
    trigger_transition = v::TriggerTransitionLH;
    trigger_level = 0;
    trigger_position = 50;
    over_temperature = false;
    warmed_up = true;
    alignment_needed = true;
    acquisitions = 0;
    pending = false;
    waits = 0;
    iq_min_bandwidth = 100;
    iq_max_bandwidth = 40e6;
    iq_levels_dbm.clear();
    iq_status = 0;
    iq_bandwidth = 40e6;
    iq_length = 1024;
    iq_pending = false;
    iq_acquisitions = 0;
    stream_min_bandwidth = 9765.625;
    stream_max_bandwidth = 40e6;
    stream_block = 4096;
    stream_status = 0;
    stream_bandwidth = 40e6;
    streaming = false;
    stream_ticks = 1000;
    stream_blocks = 0;
    center_error = 0;
    dpx_ready_after = 0;
    dpx_bitmap_width_off = 0;
    dpx_status = 0;
    dpx_null_trace = false;
    dpx = {};
    preset();
    set_default();
  }

  // The nth call of the function from now on returns status and has no effect.
  void fail(std::string const &function, int status, int nth = 1) {
    std::scoped_lock const lock{mutex};
    failures[function].push_back({call_counts[function] + nth, status});
  }
  // SPECTRUM_GetSettings reports `actual` as the RBW when `rbw` was set.
  void coerce(double rbw, double actual) {
    std::scoped_lock const lock{mutex};
    coercions[rbw] = actual;
  }
  // The next calls of the function block until release(function).
  void gate(std::string const &function) {
    std::scoped_lock const lock{mutex};
    gates.insert(function);
  }
  void release(std::string const &function) {
    {
      std::scoped_lock const lock{mutex};
      gates.erase(function);
    }
    cv.notify_all();
  }
  void release_all() {
    {
      std::scoped_lock const lock{mutex};
      gates.clear();
    }
    cv.notify_all();
  }

  [[nodiscard]] std::vector<std::string> calls() const {
    std::scoped_lock const lock{mutex};
    return call_log;
  }
  void clear_calls() {
    std::scoped_lock const lock{mutex};
    call_log.clear();
  }
  [[nodiscard]] int count_of(std::string const &prefix) const {
    auto const all = calls();
    return static_cast<int>(std::ranges::count_if(all, [&](std::string const &call) { return call.starts_with(prefix); }));
  }

  // Logs the call, blocks on its gate and returns the scripted failure, or noError.
  v::ReturnStatus enter(std::string const &function, std::string const &args = {}) {
    std::unique_lock lock{mutex};
    call_log.push_back(function + (args.empty() ? "" : "(" + args + ")"));
    int const number = ++call_counts[function];
    cv.wait(lock, [&] { return !gates.contains(function); });
    auto &queue = failures[function];
    if(!queue.empty() && queue.front().first == number) {
      auto const status = static_cast<v::ReturnStatus>(queue.front().second);
      queue.pop_front();
      return status;
    }
    return running && sets_while_stopped_only(function) ? v::errorFailed : v::noError;
  }

  // The library changes settings only while stopped. The output configuration of the IQ stream is set on the running device.
  static bool sets_while_stopped_only(std::string const &function) {
    bool const group = function.starts_with("CONFIG_Set") || function.starts_with("TRIG_Set") || function.starts_with("SPECTRUM_Set") ||
                       (function.starts_with("IQ") && function.find("_Set") != std::string::npos);
    return group && function != "IQSTREAM_SetOutputConfiguration";
  }

  static std::string num(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.10g", value);
    return buffer;
  }

  void preset() {
    center = 1.5e9;
    reference = 0;
    preamp = false;
    auto_attenuation = true;
    attenuator = 0;
  }
  void set_default() {
    settings = {};
    settings.span = 40e6;
    settings.rbw = 300e3;
    settings.traceLength = 801;
    settings.window = v::SpectrumWindow_Kaiser;
    settings.verticalUnit = v::SpectrumVerticalUnit_dBm;
  }

  struct Dpx {
    double span = 0, rbw = 0, top = 0, bottom = 0, persistence = 0, line_time = 0, resolution = 0, sogram_top = 0, sogram_bottom = 0;
    int width = 0, points_per_pixel = 0, unit = -1, sogram_type = -1, waits = 0, frames = 0;
    bool infinite = false, trigger_only = false, spectrum = false, sogram = false, enabled = false, outstanding = false;
    std::array<int, 3> traces{-1, -1, -1};
    std::vector<float> bitmap;
    std::array<std::vector<float>, 3> trace_data;
    std::array<float *, 3> trace_pointers{};
    std::vector<std::uint8_t> sogram_bitmap;
    std::vector<double> sogram_times;
    std::vector<std::int16_t> sogram_triggers;
  } dpx;

  [[nodiscard]] double coerced_rbw(double rbw) const {
    std::scoped_lock const lock{mutex};
    auto const found = coercions.find(rbw);
    return found == coercions.end() ? rbw : found->second;
  }

private:
  mutable std::mutex mutex;
  std::condition_variable cv;
  std::set<std::string> gates;
  std::map<std::string, std::deque<std::pair<int, int>>> failures;
  std::map<std::string, int> call_counts;
  std::map<double, double> coercions;
  std::vector<std::string> call_log;
};

inline Fake &fake() {
  static Fake instance;
  return instance;
}

} // namespace rfbench::plugins::rsa::fake

#endif
