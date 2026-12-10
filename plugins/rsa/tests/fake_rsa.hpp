#ifndef RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP
#define RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP

// The scripted fake of the vendor library for the unit tests (doc/plugins/rsa.md §2b): script, state and an ordered call log in one
// mutex-protected global that each test resets. Each Get/Set pair is one state field.

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "rfbench/device/clock.hpp"

#include "rsa_api.hpp"

namespace rfbench::plugins::rsa::fake {

namespace v = vendor;

struct Device {
  std::string serial;
  std::string type = "RSA507A";
  int id = 1;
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
  v::Spectrum_Limits limits{7.5e9, 1e3, 10e6, 10.0, 0, 0, 64001, 801};
  v::Spectrum_TraceInfo trace_info{0, 0};
  std::vector<float> levels;          // the trace; empty: a ramp of traceLength points
  std::optional<int> trace_points;    // what SPECTRUM_GetTrace reports as written, when not the requested count
  int ready_after = 0;                // WaitForTraceReady calls that return "not ready" per acquisition
  device::ManualClock *clock = nullptr; // advanced by every not-ready wait
  bool generator_stays_on = false;    // TRKGEN_SetEnable(false) has no effect
  bool gnss_power_on = false;         // the antenna power at connect

  // ---- state ----
  bool connected = false;
  bool running = false;
  bool spectrum_enabled = false;
  double center = 1.5e9;
  double reference = 0;
  bool preamp = false;
  bool auto_attenuation = true;
  double attenuator = 0;
  bool trace_enabled[3] = {true, false, false};
  v::SpectrumDetectors trace_detector[3] = {v::SpectrumDetector_PosPeak, v::SpectrumDetector_NegPeak, v::SpectrumDetector_AverageVRMS};
  v::Spectrum_Settings settings{};
  bool generator_on = false;
  double generator_level = -30;
  bool over_temperature = false;
  bool warmed_up = true;
  bool alignment_needed = true;
  int acquisitions = 0;
  bool pending = false;
  int waits = 0;

  Fake() { reset(); }

  void reset() {
    std::scoped_lock const lock{mutex_};
    gates_.clear();
    failures_.clear();
    counts_.clear();
    coercions_.clear();
    log_.clear();
    version = "1.0.0014";
    devices = {{"B010676", "RSA507A", 1}};
    nomenclature = "RSA507A";
    info_serial = "B010676";
    firmware = "FW 3.4";
    generator_installed = gnss_installed = true;
    min_center = 9e3;
    max_center = 7.5e9;
    limits = {7.5e9, 1e3, 10e6, 10.0, 0, 0, 64001, 801};
    trace_info = {0, 0};
    levels.clear();
    trace_points.reset();
    ready_after = 0;
    clock = nullptr;
    generator_stays_on = false;
    gnss_power_on = false;
    gnss_power = false;
    connected = running = spectrum_enabled = false;
    generator_on = false;
    generator_level = -30;
    over_temperature = false;
    warmed_up = true;
    alignment_needed = true;
    acquisitions = 0;
    pending = false;
    waits = 0;
    preset();
    set_default();
  }

  // fail(function, status, nth): the nth call of the function from now on returns status and has no effect.
  void fail(std::string const &function, int status, int nth = 1) {
    std::scoped_lock const lock{mutex_};
    failures_[function].push_back({counts_[function] + nth, status});
  }
  // coerce(rbw -> actual): SPECTRUM_GetSettings reports actual as the RBW when rbw was set.
  void coerce(double rbw, double actual) {
    std::scoped_lock const lock{mutex_};
    coercions_[rbw] = actual;
  }
  // gate(function): the next calls of the function block until release(function).
  void gate(std::string const &function) {
    std::scoped_lock const lock{mutex_};
    gates_.insert(function);
  }
  void release(std::string const &function) {
    {
      std::scoped_lock const lock{mutex_};
      gates_.erase(function);
    }
    cv_.notify_all();
  }
  void release_all() {
    {
      std::scoped_lock const lock{mutex_};
      gates_.clear();
    }
    cv_.notify_all();
  }

  [[nodiscard]] std::vector<std::string> calls() const {
    std::scoped_lock const lock{mutex_};
    return log_;
  }
  // The calls without the waits, which only fill the log.
  [[nodiscard]] std::vector<std::string> calls_without_waits() const {
    auto all = calls();
    std::erase_if(all, [](std::string const &c) { return c.starts_with("SPECTRUM_WaitForTraceReady"); });
    return all;
  }
  void clear_calls() {
    std::scoped_lock const lock{mutex_};
    log_.clear();
  }
  [[nodiscard]] int count_of(std::string const &prefix) const {
    auto const all = calls();
    return static_cast<int>(std::ranges::count_if(all, [&](std::string const &c) { return c.starts_with(prefix); }));
  }

  // ---- the library ----

  // Logs the call, blocks on its gate and returns the scripted failure, or noError.
  v::ReturnStatus enter(std::string const &function, std::string const &args = {}) {
    std::unique_lock lock{mutex_};
    log_.push_back(function + (args.empty() ? "" : "(" + args + ")"));
    int const n = ++counts_[function];
    cv_.wait(lock, [&] { return !gates_.contains(function); });
    auto &queue = failures_[function];
    if (!queue.empty() && queue.front().first == n) {
      auto const status = static_cast<v::ReturnStatus>(queue.front().second);
      queue.pop_front();
      return status;
    }
    return v::noError;
  }

  static std::string num(double x) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.10g", x);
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

  bool gnss_power = false;

private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::set<std::string> gates_;
  std::map<std::string, std::deque<std::pair<int, int>>> failures_;
  std::map<std::string, int> counts_;
  std::map<double, double> coercions_;
  std::vector<std::string> log_;

public:
  double coerced_rbw(double rbw) const {
    std::scoped_lock const lock{mutex_};
    auto const found = coercions_.find(rbw);
    return found == coercions_.end() ? rbw : found->second;
  }
};

inline Fake &fake() {
  static Fake instance;
  return instance;
}

struct Calls {
  static v::ReturnStatus DEVICE_GetAPIVersion(char *out) {
    if (v::ReturnStatus const s = fake().enter("DEVICE_GetAPIVersion"); s) {
      return s;
    }
    std::strncpy(out, fake().version.c_str(), v::DEVINFO_MAX_STRLEN - 1);
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Search(int *n, int ids[], char serials[][v::DEVSRCH_SERIAL_MAX_STRLEN], char types[][v::DEVSRCH_TYPE_MAX_STRLEN]) {
    if (v::ReturnStatus const s = fake().enter("DEVICE_Search"); s) {
      return s;
    }
    *n = static_cast<int>(fake().devices.size());
    for (std::size_t i = 0; i < fake().devices.size(); ++i) {
      ids[i] = fake().devices[i].id;
      std::strncpy(serials[i], fake().devices[i].serial.c_str(), v::DEVSRCH_SERIAL_MAX_STRLEN - 1);
      std::strncpy(types[i], fake().devices[i].type.c_str(), v::DEVSRCH_TYPE_MAX_STRLEN - 1);
    }
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Connect(int id) {
    if (v::ReturnStatus const s = fake().enter("DEVICE_Connect", std::to_string(id)); s) {
      return s;
    }
    fake().connected = true;
    fake().gnss_power = fake().gnss_power_on;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Disconnect() {
    if (v::ReturnStatus const s = fake().enter("DEVICE_Disconnect"); s) {
      return s;
    }
    fake().connected = false;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_GetInfo(v::DEVICE_INFO *info) {
    if (v::ReturnStatus const s = fake().enter("DEVICE_GetInfo"); s) {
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
    if (v::ReturnStatus const s = fake().enter("DEVICE_Run"); s) {
      return s;
    }
    fake().running = true;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_Stop() {
    if (v::ReturnStatus const s = fake().enter("DEVICE_Stop"); s) {
      return s;
    }
    fake().running = false;
    fake().pending = false;
    return v::noError;
  }
  static v::ReturnStatus DEVICE_GetOverTemperatureStatus(bool *out) {
    if (v::ReturnStatus const s = fake().enter("DEVICE_GetOverTemperatureStatus"); s) {
      return s;
    }
    *out = fake().over_temperature;
    return v::noError;
  }
  static char const *DEVICE_GetErrorString(v::ReturnStatus status) {
    return status == v::errorFailed ? "Failed" : status == v::errorTimeout ? "Timeout" : "Scripted error";
  }
  static v::ReturnStatus ALIGN_GetWarmupStatus(bool *out) {
    if (v::ReturnStatus const s = fake().enter("ALIGN_GetWarmupStatus"); s) {
      return s;
    }
    *out = fake().warmed_up;
    return v::noError;
  }
  static v::ReturnStatus ALIGN_GetAlignmentNeeded(bool *out) {
    if (v::ReturnStatus const s = fake().enter("ALIGN_GetAlignmentNeeded"); s) {
      return s;
    }
    *out = fake().alignment_needed;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_Preset() {
    if (v::ReturnStatus const s = fake().enter("CONFIG_Preset"); s) {
      return s;
    }
    fake().preset();
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetMinCenterFreq(double *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetMinCenterFreq"); s) {
      return s;
    }
    *out = fake().min_center;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetMaxCenterFreq(double *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetMaxCenterFreq"); s) {
      return s;
    }
    *out = fake().max_center;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetCenterFreq(double x) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_SetCenterFreq", Fake::num(x)); s) {
      return s;
    }
    fake().center = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetCenterFreq(double *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetCenterFreq"); s) {
      return s;
    }
    *out = fake().center;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetReferenceLevel(double x) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_SetReferenceLevel", Fake::num(x)); s) {
      return s;
    }
    fake().reference = x;
    if (fake().auto_attenuation) { // the automatic attenuator follows the reference level
      fake().attenuator = -std::floor(std::max(0.0, x + 30) / 3);
    }
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetReferenceLevel(double *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetReferenceLevel"); s) {
      return s;
    }
    *out = fake().reference;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetRFPreampEnable(bool x) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_SetRFPreampEnable", std::to_string(x)); s) {
      return s;
    }
    fake().preamp = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetRFPreampEnable(bool *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetRFPreampEnable"); s) {
      return s;
    }
    *out = fake().preamp;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetAutoAttenuationEnable(bool x) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_SetAutoAttenuationEnable", std::to_string(x)); s) {
      return s;
    }
    fake().auto_attenuation = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetAutoAttenuationEnable(bool *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetAutoAttenuationEnable"); s) {
      return s;
    }
    *out = fake().auto_attenuation;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetRFAttenuator(double x) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_SetRFAttenuator", Fake::num(x)); s) {
      return s;
    }
    fake().attenuator = x;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_GetRFAttenuator(double *out) {
    if (v::ReturnStatus const s = fake().enter("CONFIG_GetRFAttenuator"); s) {
      return s;
    }
    *out = fake().attenuator;
    return v::noError;
  }
  static v::ReturnStatus CONFIG_SetFrequencyReferenceSource(v::FREQREF_SOURCE src) {
    return fake().enter("CONFIG_SetFrequencyReferenceSource", std::to_string(static_cast<int>(src)));
  }
  static v::ReturnStatus SPECTRUM_SetEnable(bool x) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_SetEnable", std::to_string(x)); s) {
      return s;
    }
    fake().spectrum_enabled = x;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetDefault() {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_SetDefault"); s) {
      return s;
    }
    fake().set_default();
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetSettings(v::Spectrum_Settings set) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_SetSettings", "span=" + Fake::num(set.span) + " rbw=" + Fake::num(set.rbw) +
                                                               " points=" + std::to_string(set.traceLength) +
                                                               " window=" + std::to_string(static_cast<int>(set.window)) +
                                                               " unit=" + std::to_string(static_cast<int>(set.verticalUnit)));
        s) {
      return s;
    }
    fake().settings = set;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetSettings(v::Spectrum_Settings *out) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_GetSettings"); s) {
      return s;
    }
    *out = fake().settings;
    out->actualStartFreq = fake().center - out->span / 2;
    out->actualStopFreq = fake().center + out->span / 2;
    out->actualRBW = fake().coerced_rbw(out->rbw);
    out->actualFreqStepSize = out->span / (out->traceLength - 1);
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_SetTraceType(v::SpectrumTraces trace, bool enable, v::SpectrumDetectors detector) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_SetTraceType", std::to_string(static_cast<int>(trace)) + "," + std::to_string(enable) + "," +
                                                                std::to_string(static_cast<int>(detector)));
        s) {
      return s;
    }
    fake().trace_enabled[trace] = enable;
    fake().trace_detector[trace] = detector;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetTraceType(v::SpectrumTraces trace, bool *enable, v::SpectrumDetectors *detector) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_GetTraceType", std::to_string(static_cast<int>(trace))); s) {
      return s;
    }
    *enable = fake().trace_enabled[trace];
    *detector = fake().trace_detector[trace];
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetLimits(v::Spectrum_Limits *out) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_GetLimits"); s) {
      return s;
    }
    *out = fake().limits;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_AcquireTrace() {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_AcquireTrace"); s) {
      return s;
    }
    ++fake().acquisitions;
    fake().pending = true;
    fake().waits = 0;
    return v::noError;
  }
  // The first ready_after waits return "not ready" and move the clock by the timeout; the next one is ready.
  static v::ReturnStatus SPECTRUM_WaitForTraceReady(int timeout_ms, bool *ready) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_WaitForTraceReady", std::to_string(timeout_ms)); s) {
      return s;
    }
    *ready = fake().waits++ >= fake().ready_after;
    if (!*ready && fake().clock != nullptr) {
      fake().clock->advance(std::chrono::milliseconds(timeout_ms));
    }
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetTrace(v::SpectrumTraces, int max_points, float *data, int *out_points) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_GetTrace", std::to_string(max_points)); s) {
      return s;
    }
    fake().pending = false;
    int const points = fake().trace_points.value_or(max_points);
    for (int i = 0; i < std::min(points, max_points); ++i) {
      auto const index = static_cast<std::size_t>(i);
      data[i] = index < fake().levels.size() ? fake().levels[index] : -100.0F + 0.01F * static_cast<float>(i);
    }
    *out_points = points;
    return v::noError;
  }
  static v::ReturnStatus SPECTRUM_GetTraceInfo(v::Spectrum_TraceInfo *out) {
    if (v::ReturnStatus const s = fake().enter("SPECTRUM_GetTraceInfo"); s) {
      return s;
    }
    *out = fake().trace_info;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetHwInstalled(bool *out) {
    if (v::ReturnStatus const s = fake().enter("TRKGEN_GetHwInstalled"); s) {
      return s;
    }
    *out = fake().generator_installed;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_SetEnable(bool x) {
    if (v::ReturnStatus const s = fake().enter("TRKGEN_SetEnable", std::to_string(x)); s) {
      return s;
    }
    if (!x && fake().generator_stays_on) {
      return v::noError;
    }
    fake().generator_on = x;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetEnable(bool *out) {
    if (v::ReturnStatus const s = fake().enter("TRKGEN_GetEnable"); s) {
      return s;
    }
    *out = fake().generator_on || fake().generator_stays_on;
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_SetOutputLevel(double x) {
    if (v::ReturnStatus const s = fake().enter("TRKGEN_SetOutputLevel", Fake::num(x)); s) {
      return s;
    }
    if (!fake().generator_on) {
      return v::errorFailed; // 3004 while the generator is off (SoapyRSA rsa507a.md)
    }
    fake().generator_level = std::max(x, -43.0); // the library clamps below -43 dBm
    return v::noError;
  }
  static v::ReturnStatus TRKGEN_GetOutputLevel(double *out) {
    if (v::ReturnStatus const s = fake().enter("TRKGEN_GetOutputLevel"); s) {
      return s;
    }
    *out = fake().generator_level;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetHwInstalled(bool *out) {
    if (v::ReturnStatus const s = fake().enter("GNSS_GetHwInstalled"); s) {
      return s;
    }
    *out = fake().gnss_installed;
    return v::noError;
  }
  static v::ReturnStatus GNSS_SetAntennaPower(bool x) {
    if (v::ReturnStatus const s = fake().enter("GNSS_SetAntennaPower", std::to_string(x)); s) {
      return s;
    }
    fake().gnss_power = x;
    return v::noError;
  }
  static v::ReturnStatus GNSS_GetAntennaPower(bool *out) {
    if (v::ReturnStatus const s = fake().enter("GNSS_GetAntennaPower"); s) {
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
