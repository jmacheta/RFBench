#ifndef RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP
#define RFBENCH_PLUGIN_RSA_FAKE_RSA_HPP

// The fake library's functions.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "fake_rsa_state.hpp"

namespace rfbench::plugins::rsa::fake {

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
  // As the device: FRS_EXTREF with nothing at the input returns 3009, FRS_USER without a stored setting returns 0; the source stays.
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
  static v::ReturnStatus CONFIG_SetFreqRefUserSetting(char const *setting) {
    if(v::ReturnStatus const s = fake().enter("CONFIG_SetFreqRefUserSetting", setting == nullptr ? "null" : setting); s) {
      return s;
    }
    fake().user_setting_stored = true;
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
  // As the device: 302 while the source is internal and the receiver off.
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
  // As the device: the rate is 56 MS/s / 2^N, the smallest at or above 1.4 x the bandwidth, the longest record 2.25 s. The library
  // aborts an IQ block with the spectrum measurement enabled; the fake fails it with 3004.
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
  // Sample k has the power of iq_levels_dbm[k % size] across 50 ohm as I, Q = 0.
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
  // As the device: the rate is 56 MS/s / 2^N, the widest bandwidth 5/7 of it, the timestamp counts a 112 MHz clock.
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
    if(set.span < set.rbw) {
      return v::errorSpanIsLessThanRBW;
    }
    if(fake().center - (set.span / 2) < 0) {
      return v::errorFrequencyOutOfRange;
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
    if(fake().upside_down) {
      std::swap(out->actualStartFreq, out->actualStopFreq);
    }
    out->actualRBW = fake().coerced_rbw(out->rbw);
    out->actualVBW = 0; // the device reads 0 even with the VBW on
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
  // The first ready_after waits return "not ready" and move the clock by the timeout.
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
  // Trace 2 and 3 read 10 and 20 above trace 1; a disabled trace returns status 0 and zeros, as the device.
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
      return v::errorFailed; // 3004 while the generator is off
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
  // As the device: 107 while the receiver is off.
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
  // The scripted text once, then nothing.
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
  // The settings are taken only while the device is stopped (RSA-API: DPX_Configure needs the Stop state).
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
  // The device's ranges.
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
  // A not-ready wait takes its timeout on the clock.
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
  // The recording when the width is the recorded one's; else the traces are picked by index and the bitmap and spectrogram are
  // empty.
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
    if(fake().dpx_null_trace) {
      d.trace_pointers[1] = nullptr;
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

inline Api make_api() {
  Api api;
#define X(name) api.name = &Calls::name;
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  return api;
}

} // namespace rfbench::plugins::rsa::fake

#endif
