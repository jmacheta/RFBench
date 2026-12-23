#ifndef RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP
#define RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP

// The scripted fake of the vendor library for the unit tests: script, state and an ordered call log in one
// mutex-protected global that each test resets. Each Get/Set pair is one state field.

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

// The DPX recording of the tone (tests/data, its .json): the traces in W, the columns 384 to 416 of the persistence
// bitmap (the rest of the recorded bitmap is cropped away) and the newest 20 lines of the spectrogram.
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
  // ---- script ----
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
  std::vector<float> levels;                   // the trace; empty: a ramp of traceLength points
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
  double iq_min_bandwidth = 100;          // IQBLK_GetMinIQBandwidth, the bench's 100 Hz
  double iq_max_bandwidth = 40e6;
  std::vector<double> iq_levels_dbm;      // the power of the IQ samples, repeated; empty: -50 dBm flat
  std::uint32_t iq_status = 0;            // IQBLK_ACQINFO.acqStatus
  double stream_min_bandwidth = 9765.625; // IQSTREAM_GetMinAcqBandwidth, the bench's value
  double stream_max_bandwidth = 40e6;
  int dpx_ready_after = 0;         // DPX_WaitForDataReady calls that return "not ready" before each frame
  int dpx_bitmap_width_off = 0;    // added to the width of the frame buffer, to script a buffer that does not fit
  std::uint32_t dpx_status = 0;    // DPX_FrameBuffer.acqDataStatus
  int stream_block = 4096;         // IQSTREAM_GetIQDataBufferSize: the samples of a block
  std::uint32_t stream_status = 0; // IQSTRMIQINFO.acqStatus of every block

  // ---- state ----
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
    dpx = {};
    preset();
    set_default();
  }

  // fail(function, status, nth): the nth call of the function from now on returns status and has no effect.
  void fail(std::string const &function, int status, int nth = 1) {
    std::scoped_lock const lock{mutex};
    failures[function].push_back({call_counts[function] + nth, status});
  }
  // coerce(rbw -> actual): SPECTRUM_GetSettings reports actual as the RBW when rbw was set.
  void coerce(double rbw, double actual) {
    std::scoped_lock const lock{mutex};
    coercions[rbw] = actual;
  }
  // gate(function): the next calls of the function block until release(function).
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

  // ---- the library ----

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
    return v::noError;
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

  // The DPX: what was set, and the buffers of the frame handed out.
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

  // The level the library holds for an RBW it was asked to set (a coerced read-back).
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

struct Calls {
  static v::ReturnStatus DEVICE_GetAPIVersion(char *out) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_GetAPIVersion"); s) {
      return s;
    }
    std::strncpy(out, fake().version.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Search(int *n, int ids[], char serials[][v::DEVSRCH_SERIAL_MAX_STRLEN], char types[][v::DEVSRCH_TYPE_MAX_STRLEN]) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_Search"); s) {
      return s;
    }
    *n = static_cast<int>(fake().devices.size());
    for(auto const [index, device] : enumerate(fake().devices)) {
      ids[index] = device.id;
      std::strncpy(serials[index], device.serial.c_str(), v::DEVSRCH_SERIAL_MAX_STRLEN - 1);
      std::strncpy(types[index], device.type.c_str(), v::DEVSRCH_TYPE_MAX_STRLEN - 1);
    }
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Connect(int id) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_Connect", std::to_string(id)); s) {
      return s;
    }
    fake().connected = true;
    fake().gnss_power = fake().gnss_power_on;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Disconnect() {
    if(v::ReturnStatus const s = fake().enter("DEVICE_Disconnect"); s) {
      return s;
    }
    fake().connected = false;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_GetInfo(v::DEVICE_INFO *info) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_GetInfo"); s) {
      return s;
    }
    *info = {};
    std::strncpy(info->nomenclature, fake().nomenclature.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    std::strncpy(info->serialNum, fake().info_serial.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    std::strncpy(info->apiVersion, fake().version.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    std::strncpy(info->fwVersion, fake().firmware.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    std::strncpy(info->fpgaVersion, "FPGA 1", v::DEVINFO_MAX_STRLEN - 1);
    std::strncpy(info->hwVersion, "HW 2", v::DEVINFO_MAX_STRLEN - 1);
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Run() {
    if(v::ReturnStatus const s = fake().enter("DEVICE_Run"); s) {
      return s;
    }
    fake().running = true;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Stop() {
    if(v::ReturnStatus const s = fake().enter("DEVICE_Stop"); s) {
      return s;
    }
    fake().running = false;
    fake().pending = false;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_GetOverTemperatureStatus(bool *out) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_GetOverTemperatureStatus"); s) {
      return s;
    }
    *out = fake().over_temperature;
    return v::noError;
  }
  static char const *DEVICE_GetErrorString(v::ReturnStatus status) {
    return status == v::errorFailed ? "Failed" : status == v::errorTimeout ? "Timeout" : "Scripted error";
  }
  static v::ReturnStatus ALIGN_GetWarmupStatus(bool *out) {
    if(v::ReturnStatus const s = fake().enter("ALIGN_GetWarmupStatus"); s) {
      return s;
    }
    *out = fake().warmed_up;
    return v::noError;
  }
  static v::ReturnStatus ALIGN_GetAlignmentNeeded(bool *out) {
    if(v::ReturnStatus const s = fake().enter("ALIGN_GetAlignmentNeeded"); s) {
      return s;
    }
    *out = fake().alignment_needed;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_Preset() {
    if(v::ReturnStatus const s = fake().enter("CONFIG_Preset"); s) {
      return s;
    }
    fake().preset();
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetMinCenterFreq(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetMinCenterFreq"); s) {
      return s;
    }
    *out = fake().min_center;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetMaxCenterFreq(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetMaxCenterFreq"); s) {
      return s;
    }
    *out = fake().max_center;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetCenterFreq(double x) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetCenterFreq", Fake::num(x)); s) {
      return s;
    }
    fake().center = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetCenterFreq(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetCenterFreq"); s) {
      return s;
    }
    *out = fake().center + fake().center_error;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetReferenceLevel(double x) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetReferenceLevel", Fake::num(x)); s) {
      return s;
    }
    fake().reference = x;
    if(fake().auto_attenuation) { // the automatic attenuator follows the reference level
      fake().attenuator = -std::floor(std::max(0.0, x + 30) / 3);
    }
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetReferenceLevel(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetReferenceLevel"); s) {
      return s;
    }
    *out = fake().reference;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetRFPreampEnable(bool x) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetRFPreampEnable", std::to_string(x)); s) {
      return s;
    }
    fake().preamp = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetRFPreampEnable(bool *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetRFPreampEnable"); s) {
      return s;
    }
    *out = fake().preamp;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetAutoAttenuationEnable(bool x) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetAutoAttenuationEnable", std::to_string(x)); s) {
      return s;
    }
    fake().auto_attenuation = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetAutoAttenuationEnable(bool *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetAutoAttenuationEnable"); s) {
      return s;
    }
    *out = fake().auto_attenuation;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetRFAttenuator(double x) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetRFAttenuator", Fake::num(x)); s) {
      return s;
    }
    fake().attenuator = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetRFAttenuator(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetRFAttenuator"); s) {
      return s;
    }
    *out = fake().attenuator;
    return v::noError;
  }
  // The bench (2026-12-14): FRS_EXTREF with nothing at the input returns 3009 and the source stays; FRS_GNSS is accepted;
  // FRS_USER without a stored setting returns 0 and the source stays.
  static v::ReturnStatus CONFIG_SetFrequencyReferenceSource(v::FREQREF_SOURCE src) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetFrequencyReferenceSource", std::to_string(static_cast<int>(src))); s) {
      return s;
    }
    if(src == v::FRS_EXTREF && !fake().external_reference_present) {
      return v::errorLOLockFailure;
    }
    if(src != v::FRS_USER || fake().user_setting_stored) {
      fake().ref_source = src;
    }
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetFrequencyReferenceSource(v::FREQREF_SOURCE *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetFrequencyReferenceSource"); s) {
      return s;
    }
    *out = fake().ref_source;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetExternalRefFrequency(double *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetExternalRefFrequency"); s) {
      return s;
    }
    if(fake().ref_source != v::FRS_EXTREF) {
      return v::errorExternalReferenceNotEnabled;
    }
    *out = 10e6;
    return v::noError;
  }
  // The bench: the correction mode is refused with 302 while the source is internal and the receiver off.
  static v::ReturnStatus CONFIG_SetModeGnssFreqRefCorrection(v::GFR_MODE mode) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetModeGnssFreqRefCorrection", std::to_string(static_cast<int>(mode))); s) {
      return s;
    }
    if(fake().ref_source == v::FRS_INTERNAL && !fake().gnss_enabled) {
      return v::errorParameter;
    }
    fake().correction_mode = mode;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetModeGnssFreqRefCorrection(v::GFR_MODE *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetModeGnssFreqRefCorrection"); s) {
      return s;
    }
    *out = fake().correction_mode;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetStatusGnssFreqRefCorrection(v::GFR_STATE *state, v::GFR_QUALITY *quality) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetStatusGnssFreqRefCorrection"); s) {
      return s;
    }
    *state = fake().correction_state;
    *quality = fake().correction_quality;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetEnableGnssTimeRefAlign(bool enable) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetEnableGnssTimeRefAlign", std::to_string(enable)); s) {
      return s;
    }
    fake().time_align = enable;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetEnableGnssTimeRefAlign(bool *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetEnableGnssTimeRefAlign"); s) {
      return s;
    }
    *out = fake().time_align;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetStatusGnssTimeRefAlign(bool *out) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_GetStatusGnssTimeRefAlign"); s) {
      return s;
    }
    *out = fake().time_aligned;
    return v::noError;
  }
  static v::ReturnStatus ALIGN_RunAlignment() {
    if(v::ReturnStatus const s = fake().enter("ALIGN_RunAlignment"); s) {
      return s;
    }
    ++fake().alignments;
    fake().alignment_needed = false;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_GetEventStatus(int event, bool *occurred, std::uint64_t *timestamp) {
    if(v::ReturnStatus const s = fake().enter("DEVICE_GetEventStatus", std::to_string(event)); s) {
      return s;
    }
    *occurred = fake().events[event];
    *timestamp = 0;
    return v::noError;
  }
  static v::ReturnStatus REFTIME_GetReferenceTimeSource(v::REFTIME_SRC *out) {
    if(v::ReturnStatus const s = fake().enter("REFTIME_GetReferenceTimeSource"); s) {
      return s;
    }
    *out = fake().reference_time;
    return v::noError;
  }
  static v::ReturnStatus POWER_GetStatus(v::POWER_INFO *out) {
    if(v::ReturnStatus const s = fake().enter("POWER_GetStatus"); s) {
      return s;
    }
    if(fake().power_status != v::noError) {
      return static_cast<v::ReturnStatus>(fake().power_status);
    }
    *out = fake().power_info;
    return v::noError;
  }
  // The IQ block (bench 2026-12-15): the rate is 56 MS/s / 2^N, the smallest rate at or above 1.4 x the bandwidth's N, and the longest
  // record 2.25 s; the library aborts an IQ block with the spectrum measurement enabled, the fake fails it with status 3004.
  static double iq_rate_of(double bandwidth) {
    double rate = 56e6;
    while(rate / 2 >= bandwidth * 1.4 - 1e-6) {
      rate /= 2;
    }
    return rate;
  }
  static v::ReturnStatus IQBLK_GetMinIQBandwidth(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetMinIQBandwidth"); s) {
      return s;
    }
    *out = fake().iq_min_bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetMaxIQBandwidth(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetMaxIQBandwidth"); s) {
      return s;
    }
    *out = fake().iq_max_bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_SetIQBandwidth(double bandwidth) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_SetIQBandwidth", Fake::num(bandwidth)); s) {
      return s;
    }
    fake().iq_bandwidth = bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetIQBandwidth(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetIQBandwidth"); s) {
      return s;
    }
    *out = fake().iq_bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetIQSampleRate(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetIQSampleRate"); s) {
      return s;
    }
    *out = iq_rate_of(fake().iq_bandwidth);
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetMaxIQRecordLength(int *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetMaxIQRecordLength"); s) {
      return s;
    }
    *out = static_cast<int>(2.25 * iq_rate_of(fake().iq_bandwidth));
    return v::noError;
  }
  static v::ReturnStatus IQBLK_SetIQRecordLength(int length) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_SetIQRecordLength", std::to_string(length)); s) {
      return s;
    }
    fake().iq_length = length;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetIQRecordLength(int *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetIQRecordLength"); s) {
      return s;
    }
    *out = fake().iq_length;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_AcquireIQData() {
    if(v::ReturnStatus const s = fake().enter("IQBLK_AcquireIQData"); s) {
      return s;
    }
    if(fake().spectrum_enabled) {
      return v::errorFailed;
    }
    ++fake().iq_acquisitions;
    fake().iq_pending = true;
    fake().waits = 0;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_WaitForIQDataReady(int timeout_ms, bool *ready) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_WaitForIQDataReady", std::to_string(timeout_ms)); s) {
      return s;
    }
    *ready = fake().waits++ >= fake().ready_after;
    if(!*ready && fake().clock != nullptr) {
      fake().clock->advance(std::chrono::milliseconds(timeout_ms));
    }
    return v::noError;
  }
  // Interleaved I and Q: sample k has the power of iq_levels_dbm[k % size] across 50 ohm as I, Q = 0.
  static v::ReturnStatus IQBLK_GetIQData(float *data, int *out, int requested) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetIQData", std::to_string(requested)); s) {
      return s;
    }
    int const length = std::min(requested, fake().iq_length);
    for(auto const sample : iota(0, length)) {
      auto const index = static_cast<std::size_t>(sample);
      double const dbm = fake().iq_levels_dbm.empty() ? -50.0 : fake().iq_levels_dbm[index % fake().iq_levels_dbm.size()];
      data[2 * index] = static_cast<float>(std::sqrt(100.0 * std::pow(10.0, (dbm - 30.0) / 10.0)));
      data[(2 * index) + 1] = 0.0F;
    }
    *out = length;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_FinishedIQData() {
    if(v::ReturnStatus const s = fake().enter("IQBLK_FinishedIQData"); s) {
      return s;
    }
    fake().iq_pending = false;
    return v::noError;
  }
  static v::ReturnStatus IQBLK_GetIQAcqInfo(v::IQBLK_ACQINFO *out) {
    if(v::ReturnStatus const s = fake().enter("IQBLK_GetIQAcqInfo"); s) {
      return s;
    }
    *out = {};
    out->acqStatus = fake().iq_status;
    return v::noError;
  }
  // The IQ stream (bench 2026-12-15): the rate is 56 MS/s / 2^N with the widest bandwidth of a rate 5/7 of it, the timestamp counts
  // ticks of a 112 MHz clock, and a block's samples have the power of iq_levels_dbm like the IQ block's.
  static double stream_rate_of(double bandwidth) {
    double rate = 56e6;
    while(rate / 2 * 5.0 / 7.0 >= bandwidth - 1e-6 && rate > 56e6 / 4096) {
      rate /= 2;
    }
    return rate;
  }
  static v::ReturnStatus IQSTREAM_GetMinAcqBandwidth(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_GetMinAcqBandwidth"); s) {
      return s;
    }
    *out = fake().stream_min_bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_GetMaxAcqBandwidth(double *out) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_GetMaxAcqBandwidth"); s) {
      return s;
    }
    *out = fake().stream_max_bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_SetAcqBandwidth(double bandwidth) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_SetAcqBandwidth", Fake::num(bandwidth)); s) {
      return s;
    }
    if(fake().streaming) {
      return v::errorFailed;
    }
    fake().stream_bandwidth = bandwidth;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_GetAcqParameters(double *bandwidth, double *rate) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_GetAcqParameters"); s) {
      return s;
    }
    *bandwidth = fake().stream_bandwidth;
    *rate = stream_rate_of(fake().stream_bandwidth);
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_SetOutputConfiguration(v::IQSOUTDEST dest, v::IQSOUTDTYPE type) {
    return fake().enter("IQSTREAM_SetOutputConfiguration", std::to_string(static_cast<int>(dest)) + "," + std::to_string(static_cast<int>(type)));
  }
  static v::ReturnStatus IQSTREAM_SetIQDataBufferSize(int size) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_SetIQDataBufferSize", std::to_string(size)); s) {
      return s;
    }
    fake().stream_block = size;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_GetIQDataBufferSize(int *out) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_GetIQDataBufferSize"); s) {
      return s;
    }
    *out = fake().stream_block;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_Start() {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_Start"); s) {
      return s;
    }
    if(fake().spectrum_enabled || !fake().running) {
      return v::errorFailed;
    }
    fake().streaming = true;
    fake().waits = 0;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_Stop() {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_Stop"); s) {
      return s;
    }
    fake().streaming = false;
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_WaitForIQDataReady(int timeout_ms, bool *ready) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_WaitForIQDataReady", std::to_string(timeout_ms)); s) {
      return s;
    }
    *ready = fake().waits++ >= fake().ready_after;
    if(!*ready && fake().clock != nullptr) {
      fake().clock->advance(std::chrono::milliseconds(timeout_ms));
    }
    return v::noError;
  }
  static v::ReturnStatus IQSTREAM_GetIQData(void *data, int *out, v::IQSTRMIQINFO *info) {
    if(v::ReturnStatus const s = fake().enter("IQSTREAM_GetIQData"); s) {
      return s;
    }
    auto *const floats = static_cast<float *>(data);
    int const length = fake().stream_block;
    for(auto const sample : iota(0, length)) {
      auto const index = static_cast<std::size_t>(sample);
      double const dbm = fake().iq_levels_dbm.empty() ? -50.0 : fake().iq_levels_dbm[index % fake().iq_levels_dbm.size()];
      floats[2 * index] = static_cast<float>(std::sqrt(100.0 * std::pow(10.0, (dbm - 30.0) / 10.0)));
      floats[(2 * index) + 1] = 0.0F;
    }
    *out = length;
    *info = {};
    info->timestamp = fake().stream_ticks;
    info->acqStatus = fake().stream_status;
    fake().stream_ticks += static_cast<std::uint64_t>(std::llround(length * 112e6 / stream_rate_of(fake().stream_bandwidth)));
    ++fake().stream_blocks;
    fake().waits = 0;
    return v::noError;
  }
  static void IQSTREAM_ClearAcqStatus() { (void)fake().enter("IQSTREAM_ClearAcqStatus"); }
  static v::ReturnStatus SPECTRUM_SetEnable(bool x) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_SetEnable", std::to_string(x)); s) {
      return s;
    }
    fake().spectrum_enabled = x;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetDefault() {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_SetDefault"); s) {
      return s;
    }
    fake().set_default();
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetSettings(v::Spectrum_Settings set) {
    if(v::ReturnStatus const s = fake().enter(
           "SPECTRUM_SetSettings", "span=" + Fake::num(set.span) + " rbw=" + Fake::num(set.rbw) + " points=" + std::to_string(set.traceLength) +
                                       " window=" + std::to_string(static_cast<int>(set.window)) + " vbw=" + Fake::num(set.vbw) +
                                       " vbw_on=" + std::to_string(set.enableVBW) + " unit=" + std::to_string(static_cast<int>(set.verticalUnit)));
       s) {
      return s;
    }
    fake().settings = set;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetSettings(v::Spectrum_Settings *out) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_GetSettings"); s) {
      return s;
    }
    *out = fake().settings;
    out->actualStartFreq = fake().center - out->span / 2;
    out->actualStopFreq = fake().center + out->span / 2;
    out->actualRBW = fake().coerced_rbw(out->rbw);
    out->actualVBW = 0; // the bench reads 0 even with the VBW on
    out->actualFreqStepSize = out->span / (out->traceLength - 1);
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetTraceType(v::SpectrumTraces trace, bool enable, v::SpectrumDetectors detector) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_SetTraceType", std::to_string(static_cast<int>(trace)) + "," + std::to_string(enable) + "," +
                                                                           std::to_string(static_cast<int>(detector)));
       s) {
      return s;
    }
    fake().trace_enabled[trace] = enable;
    fake().trace_detector[trace] = detector;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetTraceType(v::SpectrumTraces trace, bool *enable, v::SpectrumDetectors *detector) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_GetTraceType", std::to_string(static_cast<int>(trace))); s) {
      return s;
    }
    *enable = fake().trace_enabled[trace];
    *detector = fake().trace_detector[trace];
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetLimits(v::Spectrum_Limits *out) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_GetLimits"); s) {
      return s;
    }
    *out = fake().limits;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_AcquireTrace() {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_AcquireTrace"); s) {
      return s;
    }
    ++fake().acquisitions;
    fake().pending = true;
    fake().waits = 0;
    return v::noError;
  }
  // The first ready_after waits return "not ready" and move the clock by the timeout; the next one is ready.
  static v::ReturnStatus SPECTRUM_WaitForTraceReady(int timeout_ms, bool *ready) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_WaitForTraceReady", std::to_string(timeout_ms)); s) {
      return s;
    }
    *ready = fake().waits++ >= fake().ready_after;
    if(!*ready && fake().clock != nullptr) {
      fake().clock->advance(std::chrono::milliseconds(timeout_ms));
    }
    return v::noError;
  }
  // Trace 2 and 3 read 10 and 20 above trace 1; a disabled trace returns status 0 and zeros (bench 2026-12-14).
  static v::ReturnStatus SPECTRUM_GetTrace(v::SpectrumTraces trace, int max_points, float *data, int *out_points) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_GetTrace", std::to_string(static_cast<int>(trace)) + "," + std::to_string(max_points)); s) {
      return s;
    }
    fake().pending = false;
    int const points = fake().trace_points.value_or(max_points);
    for(auto const point : iota(0, std::min(points, max_points))) {
      auto const index = static_cast<std::size_t>(point);
      float const level = index < fake().levels.size() ? fake().levels[index] : -100.0F + 0.01F * static_cast<float>(point);
      data[point] = fake().trace_enabled[trace] ? level + (10.0F * static_cast<float>(trace)) : 0.0F;
    }
    *out_points = points;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetTraceInfo(v::Spectrum_TraceInfo *out) {
    if(v::ReturnStatus const s = fake().enter("SPECTRUM_GetTraceInfo"); s) {
      return s;
    }
    *out = fake().trace_info;
    return v::noError;
  }
  static v::ReturnStatus TRIG_SetTriggerMode(v::TriggerMode mode) {
    if(v::ReturnStatus const s = fake().enter("TRIG_SetTriggerMode", std::to_string(static_cast<int>(mode))); s) {
      return s;
    }
    fake().trigger_mode = mode;
    return v::noError;
  }
  static v::ReturnStatus TRIG_GetTriggerMode(v::TriggerMode *out) {
    if(v::ReturnStatus const s = fake().enter("TRIG_GetTriggerMode"); s) {
      return s;
    }
    *out = fake().trigger_mode;
    return v::noError;
  }
  static v::ReturnStatus TRIG_SetTriggerSource(v::TriggerSource source) {
    if(v::ReturnStatus const s = fake().enter("TRIG_SetTriggerSource", std::to_string(static_cast<int>(source))); s) {
      return s;
    }
    fake().trigger_source = source;
    return v::noError;
  }
  static v::ReturnStatus TRIG_GetTriggerSource(v::TriggerSource *out) {
    if(v::ReturnStatus const s = fake().enter("TRIG_GetTriggerSource"); s) {
      return s;
    }
    *out = fake().trigger_source;
    return v::noError;
  }
  static v::ReturnStatus TRIG_SetTriggerTransition(v::TriggerTransition transition) {
    if(v::ReturnStatus const s = fake().enter("TRIG_SetTriggerTransition", std::to_string(static_cast<int>(transition))); s) {
      return s;
    }
    fake().trigger_transition = transition;
    return v::noError;
  }
  static v::ReturnStatus TRIG_GetTriggerTransition(v::TriggerTransition *out) {
    if(v::ReturnStatus const s = fake().enter("TRIG_GetTriggerTransition"); s) {
      return s;
    }
    *out = fake().trigger_transition;
    return v::noError;
  }
  static v::ReturnStatus TRIG_SetIFPowerTriggerLevel(double x) {
    if(v::ReturnStatus const s = fake().enter("TRIG_SetIFPowerTriggerLevel", Fake::num(x)); s) {
      return s;
    }
    fake().trigger_level = x;
    return v::noError;
  }
  static v::ReturnStatus TRIG_GetIFPowerTriggerLevel(double *out) {
    if(v::ReturnStatus const s = fake().enter("TRIG_GetIFPowerTriggerLevel"); s) {
      return s;
    }
    *out = fake().trigger_level;
    return v::noError;
  }
  static v::ReturnStatus TRIG_SetTriggerPositionPercent(double x) {
    if(v::ReturnStatus const s = fake().enter("TRIG_SetTriggerPositionPercent", Fake::num(x)); s) {
      return s;
    }
    fake().trigger_position = x;
    return v::noError;
  }
  static v::ReturnStatus TRIG_GetTriggerPositionPercent(double *out) {
    if(v::ReturnStatus const s = fake().enter("TRIG_GetTriggerPositionPercent"); s) {
      return s;
    }
    *out = fake().trigger_position;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetHwInstalled(bool *out) {
    if(v::ReturnStatus const s = fake().enter("TRKGEN_GetHwInstalled"); s) {
      return s;
    }
    *out = fake().generator_installed;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_SetEnable(bool x) {
    if(v::ReturnStatus const s = fake().enter("TRKGEN_SetEnable", std::to_string(x)); s) {
      return s;
    }
    if(!x && fake().generator_stays_on) {
      return v::noError;
    }
    fake().generator_on = x;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetEnable(bool *out) {
    if(v::ReturnStatus const s = fake().enter("TRKGEN_GetEnable"); s) {
      return s;
    }
    *out = fake().generator_on || fake().generator_stays_on;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_SetOutputLevel(double x) {
    if(v::ReturnStatus const s = fake().enter("TRKGEN_SetOutputLevel", Fake::num(x)); s) {
      return s;
    }
    if(!fake().generator_on) {
      return v::errorFailed; // 3004 while the generator is off (SoapyRSA rsa507a.md)
    }
    fake().generator_level = std::max(x, -43.0); // the library clamps below -43 dBm
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetOutputLevel(double *out) {
    if(v::ReturnStatus const s = fake().enter("TRKGEN_GetOutputLevel"); s) {
      return s;
    }
    *out = fake().generator_level;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetHwInstalled(bool *out) {
    if(v::ReturnStatus const s = fake().enter("GNSS_GetHwInstalled"); s) {
      return s;
    }
    *out = fake().gnss_installed;
    return v::noError;
  }
  static v::ReturnStatus GNSS_SetAntennaPower(bool x) {
    if(v::ReturnStatus const s = fake().enter("GNSS_SetAntennaPower", std::to_string(x)); s) {
      return s;
    }
    fake().gnss_power = x;
    return v::noError;
  }
  static v::ReturnStatus GNSS_SetEnable(bool enable) {
    if(v::ReturnStatus const s = fake().enter("GNSS_SetEnable", std::to_string(enable)); s) {
      return s;
    }
    fake().gnss_enabled = enable;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetEnable(bool *out) {
    if(v::ReturnStatus const s = fake().enter("GNSS_GetEnable"); s) {
      return s;
    }
    *out = fake().gnss_enabled;
    return v::noError;
  }
  // The bench: the satellite system reads 107 while the receiver is off.
  static v::ReturnStatus GNSS_SetSatSystem(v::GNSS_SATSYS system) {
    if(v::ReturnStatus const s = fake().enter("GNSS_SetSatSystem", std::to_string(static_cast<int>(system))); s) {
      return s;
    }
    if(!fake().gnss_enabled) {
      return v::errorGNSSNotEnabled;
    }
    fake().sat_system = system;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetSatSystem(v::GNSS_SATSYS *out) {
    if(v::ReturnStatus const s = fake().enter("GNSS_GetSatSystem"); s) {
      return s;
    }
    if(!fake().gnss_enabled) {
      return v::errorGNSSNotEnabled;
    }
    *out = fake().sat_system;
    return v::noError;
  }
  // The bytes the receiver wrote since the last call: the scripted text once, then nothing.
  static v::ReturnStatus GNSS_GetNavMessageData(int *length, char const **message) {
    if(v::ReturnStatus const s = fake().enter("GNSS_GetNavMessageData"); s) {
      return s;
    }
    if(!fake().gnss_enabled) {
      return v::errorGNSSNotEnabled;
    }
    static std::string buffer;
    buffer = std::move(fake().nav_bytes);
    fake().nav_bytes.clear();
    *length = static_cast<int>(buffer.size());
    *message = buffer.c_str();
    return v::noError;
  }
  // The DPX: the settings are taken only while the device is stopped (RSA-API: DPX_Configure needs the Stop state).
  static v::ReturnStatus DPX_SetEnable(bool x) {
    if(v::ReturnStatus const s = fake().enter("DPX_SetEnable", std::to_string(x)); s) {
      return s;
    }
    if(x && fake().spectrum_enabled) {
      return v::errorFailed;
    }
    fake().dpx.enabled = x;
    return v::noError;
  }
  static v::ReturnStatus DPX_SetParameters(double span, double rbw, std::int32_t width, std::int32_t points, v::VerticalUnitType unit, double top,
                                           double bottom, bool infinite, double persistence, bool trigger_only) {
    std::string const args = Fake::num(span) + "," + Fake::num(rbw) + "," + std::to_string(width) + "," + std::to_string(points) + "," +
                             std::to_string(static_cast<int>(unit)) + "," + Fake::num(top) + "," + Fake::num(bottom) + "," +
                             std::to_string(infinite) + "," + Fake::num(persistence) + "," + std::to_string(trigger_only);
    if(v::ReturnStatus const s = fake().enter("DPX_SetParameters", args); s) {
      return s;
    }
    if(fake().running) {
      return v::errorFailed;
    }
    Fake::Dpx &d = fake().dpx;
    d.span = span;
    d.rbw = rbw;
    d.width = width;
    d.points_per_pixel = points;
    d.unit = unit;
    d.top = top;
    d.bottom = bottom;
    d.infinite = infinite;
    d.persistence = persistence;
    d.trigger_only = trigger_only;
    return v::noError;
  }
  static v::ReturnStatus DPX_Configure(bool spectrum, bool sogram) {
    if(v::ReturnStatus const s = fake().enter("DPX_Configure", std::to_string(spectrum) + "," + std::to_string(sogram)); s) {
      return s;
    }
    if(fake().running) {
      return v::errorFailed;
    }
    fake().dpx.spectrum = spectrum;
    fake().dpx.sogram = sogram;
    return v::noError;
  }
  static v::ReturnStatus DPX_GetSettings(v::DPX_SettingsStruct *out) {
    if(v::ReturnStatus const s = fake().enter("DPX_GetSettings"); s) {
      return s;
    }
    Fake::Dpx const &d = fake().dpx;
    *out = {d.spectrum, d.sogram, d.width, DpxRecording::height, d.width * d.points_per_pixel, 0.5F, fake().coerced_rbw(d.rbw)};
    return v::noError;
  }
  static v::ReturnStatus DPX_SetSpectrumTraceType(std::int32_t index, v::TraceType type) {
    if(v::ReturnStatus const s = fake().enter("DPX_SetSpectrumTraceType", std::to_string(index) + "," + std::to_string(type)); s) {
      return s;
    }
    fake().dpx.traces.at(static_cast<std::size_t>(index)) = type;
    return v::noError;
  }
  // The bench's ranges (probe 2026-12-15).
  static v::ReturnStatus DPX_GetRBWRange(double span, double *minimum, double *maximum) {
    if(v::ReturnStatus const s = fake().enter("DPX_GetRBWRange", Fake::num(span)); s) {
      return s;
    }
    *minimum = 999.881;
    *maximum = span <= 100e3 ? 312e3 : span <= 1e6 ? 3.12e6 : 5e6;
    return v::noError;
  }
  static v::ReturnStatus DPX_SetSogramParameters(double line_time, double resolution, double top, double bottom) {
    std::string const args = Fake::num(line_time) + "," + Fake::num(resolution) + "," + Fake::num(top) + "," + Fake::num(bottom);
    if(v::ReturnStatus const s = fake().enter("DPX_SetSogramParameters", args); s) {
      return s;
    }
    fake().dpx.line_time = line_time;
    fake().dpx.resolution = resolution;
    fake().dpx.sogram_top = top;
    fake().dpx.sogram_bottom = bottom;
    return v::noError;
  }
  static v::ReturnStatus DPX_SetSogramTraceType(v::TraceType type) {
    if(v::ReturnStatus const s = fake().enter("DPX_SetSogramTraceType", std::to_string(type)); s) {
      return s;
    }
    fake().dpx.sogram_type = type;
    return v::noError;
  }
  // Ready after the scripted number of waits; a not-ready wait takes its timeout on the clock.
  static v::ReturnStatus DPX_WaitForDataReady(int timeout_ms, bool *ready) {
    if(v::ReturnStatus const s = fake().enter("DPX_WaitForDataReady"); s) {
      return s;
    }
    Fake::Dpx &d = fake().dpx;
    *ready = d.enabled && fake().running && ++d.waits > fake().dpx_ready_after;
    if(!*ready && fake().clock != nullptr) {
      fake().clock->advance(std::chrono::milliseconds(timeout_ms));
    }
    return v::noError;
  }
  // The recording, at its place when the configuration is the recorded one's width; the traces are picked by index for
  // other lengths, the bitmap and the spectrogram are empty then.
  static v::ReturnStatus DPX_GetFrameBuffer(v::DPX_FrameBuffer *out) {
    if(v::ReturnStatus const s = fake().enter("DPX_GetFrameBuffer"); s) {
      return s;
    }
    Fake::Dpx &d = fake().dpx;
    if(d.outstanding) {
      return v::errorFailed; // the frame before was not finished
    }
    d.outstanding = true;
    d.waits = 0;
    ++d.frames;
    DpxRecording const &recording = DpxRecording::get();
    *out = {};
    out->fftPerFrame = 843;
    out->frameCount = d.frames;
    out->fftCount = std::int64_t{843} * d.frames;
    out->acqDataStatus = fake().dpx_status;
    auto const width = static_cast<std::size_t>(d.width + fake().dpx_bitmap_width_off);
    d.bitmap.assign(width * DpxRecording::height, 0.0F);
    if(width == DpxRecording::width) {
      for(int row = 0; row < DpxRecording::height; ++row) {
        std::copy_n(recording.bitmap.begin() + (row * DpxRecording::columns), DpxRecording::columns,
                    d.bitmap.begin() + (row * DpxRecording::width) + DpxRecording::first_column);
      }
    }
    out->spectrumBitmapWidth = static_cast<std::int32_t>(width);
    out->spectrumBitmapHeight = DpxRecording::height;
    out->spectrumBitmapSize = static_cast<std::int32_t>(d.bitmap.size());
    out->spectrumEnabled = true;
    out->spectrumBitmap = d.bitmap.data();
    auto const points = static_cast<std::size_t>(d.width) * static_cast<std::size_t>(d.points_per_pixel);
    for(std::size_t trace = 0; trace < 3; ++trace) {
      d.trace_data[trace].resize(points);
      for(std::size_t point = 0; point < points; ++point) {
        d.trace_data[trace][point] = recording.traces[(trace * DpxRecording::width) + (point * DpxRecording::width / points)];
      }
      d.trace_pointers[trace] = d.trace_data[trace].data();
    }
    out->numSpectrumTraces = 3;
    out->spectrumTraceLength = static_cast<std::int32_t>(points);
    out->spectrumTraces = d.trace_pointers.data();
    if(d.sogram) {
      out->spectrogramEnabled = true;
      out->sogramBitmapWidth = d.width / 3;
      out->sogramBitmapHeight = 500;
      out->sogramBitmapSize = out->sogramBitmapWidth * out->sogramBitmapHeight;
      out->sogramBitmapNumValidLines = DpxRecording::sogram_lines;
      d.sogram_bitmap.assign(static_cast<std::size_t>(out->sogramBitmapSize), 0);
      if(out->sogramBitmapWidth == DpxRecording::sogram_width) {
        std::ranges::copy(recording.sogram, d.sogram_bitmap.begin());
      }
      d.sogram_times.assign(500, 0);
      for(std::size_t line = 0; line < d.sogram_times.size(); ++line) { // newest first, ticks of 112 MHz
        d.sogram_times[line] = 1e12 - (static_cast<double>(line) * d.line_time * 112e6);
      }
      d.sogram_triggers.assign(500, 0);
      out->sogramBitmap = d.sogram_bitmap.data();
      out->sogramBitmapTimestampArray = d.sogram_times.data();
      out->sogramBitmapContainTriggerArray = d.sogram_triggers.data();
    }
    return v::noError;
  }
  static v::ReturnStatus DPX_FinishFrameBuffer() {
    if(v::ReturnStatus const s = fake().enter("DPX_FinishFrameBuffer"); s) {
      return s;
    }
    fake().dpx.outstanding = false;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetAntennaPower(bool *out) {
    if(v::ReturnStatus const s = fake().enter("GNSS_GetAntennaPower"); s) {
      return s;
    }
    *out = fake().gnss_power;
    return v::noError;
  }
};

// The Api that routes every function to the fake.
inline Api make_api() {
  Api api;
#define X(name) api.name = &Calls::name;
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  return api;
}

} // namespace rfbench::plugins::rsa::fake

#endif
