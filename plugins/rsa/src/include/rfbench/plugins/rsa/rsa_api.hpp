#ifndef RFBENCH_PLUGIN_RSA_API_HPP
#define RFBENCH_PLUGIN_RSA_API_HPP

// The part of the Tektronix RSA API the plugin calls (RSA_API.h 1.0.0014), written with the header's names, enum values
// and C layout, and the struct Api of function pointers that production fills with dlsym and the unit tests with a
// scripted fake.

#include <cstddef>
#include <cstdint>

namespace rfbench::plugins::rsa::vendor {

// NOLINTBEGIN: the vendor's names, C types and arrays
/** The status of a call; int holds every code of the library. */
enum ReturnStatus : int {
  noError = 0,
  errorNotConnected = 101,
  errorIncompatibleFirmware = 102,
  errorGNSSNotInstalled = 106,
  errorGNSSNotEnabled = 107,
  errorParameter = 302,
  errorParameterTraceLength = 1101,
  errorSpanIsLessThanRBW = 1103,
  errorFrequencyOutOfRange = 1104,
  errorTimeout = 3001,
  errorTransfer = 3002,
  errorFailed = 3004,
  errorLOLockFailure = 3009,
  errorExternalReferenceNotEnabled = 3010,
  errorDisconnectedDeviceRemoved = 3101,
  errorDisconnectedDeviceNodeChangedAndRemoved = 3102,
  errorDisconnectedTimeoutWaitingForADcData = 3103,
  errorDisconnectedIOBeginTransfer = 3104,
  errorOperationNotSupportedInSimMode = 3105,
  errorDisconnectedIOFinishTransfer = 3106,
  errorAuxDataNotAvailable = 3502,
};

/** The array sizes of DEVICE_Search and DEVICE_GetInfo. */
enum { DEVSRCH_MAX_NUM_DEVICES = 20, DEVSRCH_SERIAL_MAX_STRLEN = 100, DEVSRCH_TYPE_MAX_STRLEN = 20, DEVINFO_MAX_STRLEN = 100 };

/** The identification strings of the analyzer. */
struct DEVICE_INFO {
  char nomenclature[DEVINFO_MAX_STRLEN];
  char serialNum[DEVINFO_MAX_STRLEN];
  char apiVersion[DEVINFO_MAX_STRLEN];
  char fwVersion[DEVINFO_MAX_STRLEN];
  char fpgaVersion[DEVINFO_MAX_STRLEN];
  char hwVersion[DEVINFO_MAX_STRLEN];
};

enum FREQREF_SOURCE : int { FRS_INTERNAL = 0, FRS_EXTREF = 1, FRS_GNSS = 2, FRS_USER = 3 };

// The reference, GNSS, time and power types, the header's names and values (RSA_API.h 1.0.0014).
enum GFR_MODE : int { GFRM_OFF = 0, GFRM_FREQTRACK = 2, GFRM_PHASETRACK = 3, GFRM_HOLD = 4 };
enum GFR_STATE : int { GFRS_OFF = 0, GFRS_ACQUIRING = 1, GFRS_FREQTRACKING = 2, GFRS_PHASETRACKING = 3, GFRS_HOLDING = 4 };
enum GFR_QUALITY : int { GFRQ_INVALID = 0, GFRQ_LOW = 1, GFRQ_MEDIUM = 2, GFRQ_HIGH = 3 };
enum GNSS_SATSYS : int { GNSS_NOSYS = 0, GNSS_GPS_GLONASS = 1, GNSS_GPS_BEIDOU = 2, GNSS_GPS = 3, GNSS_GLONASS = 4, GNSS_BEIDOU = 5 };
enum REFTIME_SRC : int { RTSRC_NONE = 0, RTSRC_SYSTEM = 1, RTSRC_GNSS = 2, RTSRC_USER = 3 };
enum { DEVEVENT_OVERRANGE = 0, DEVEVENT_TRIGGER = 1, DEVEVENT_1PPS = 2 };
struct POWER_INFO {
  bool externalPowerPresent;
  bool batteryPresent;
  double batteryChargeLevel; // in percent
  bool batteryCharging;
  bool batteryOverTemperature;
  bool batteryHardwareError;
};

enum SpectrumWindows : int {
  SpectrumWindow_Kaiser = 0,
  SpectrumWindow_Mil6dB = 1,
  SpectrumWindow_BlackmanHarris = 2,
  SpectrumWindow_Rectangle = 3,
  SpectrumWindow_FlatTop = 4,
  SpectrumWindow_Hann = 5
};
enum SpectrumTraces : int { SpectrumTrace1 = 0, SpectrumTrace2 = 1, SpectrumTrace3 = 2 };
enum SpectrumDetectors : int {
  SpectrumDetector_PosPeak = 0,
  SpectrumDetector_NegPeak = 1,
  SpectrumDetector_AverageVRMS = 2,
  SpectrumDetector_Sample = 3
};
enum SpectrumVerticalUnits : int {
  SpectrumVerticalUnit_dBm = 0,
  SpectrumVerticalUnit_Watt = 1,
  SpectrumVerticalUnit_Volt = 2,
  SpectrumVerticalUnit_Amp = 3,
  SpectrumVerticalUnit_dBmV = 4
};

// The trigger enums, the header's names and values (RSA_API.h 1.0.0014, the trigger chapter).
enum TriggerMode : int { freeRun = 0, triggered = 1 };
enum TriggerSource : int { TriggerSourceExternal = 0, TriggerSourceIFPowerLevel = 1, TriggerSourceTime = 2 };
enum TriggerTransition : int { TriggerTransitionLH = 1, TriggerTransitionHL = 2, TriggerTransitionEither = 3 };

/** The spectrum settings and, from SPECTRUM_GetSettings, the values the library actually uses. */
struct Spectrum_Settings {
  double span;
  double rbw;
  bool enableVBW;
  double vbw;
  int traceLength;
  SpectrumWindows window;
  SpectrumVerticalUnits verticalUnit;
  double actualStartFreq;
  double actualStopFreq;
  double actualFreqStepSize;
  double actualRBW;
  double actualVBW;
  int actualNumIQSamples;
};
struct Spectrum_Limits {
  double maxSpan;
  double minSpan;
  double maxRBW;
  double minRBW;
  double maxVBW;
  double minVBW;
  int maxTraceLength;
  int minTraceLength;
};
struct Spectrum_TraceInfo {
  std::uint64_t timestamp;
  std::uint16_t acqDataStatus;
};
enum {
  AcqDataStatus_ADC_OVERRANGE = 0x1,
  AcqDataStatus_REF_OSC_UNLOCK = 0x2,
  AcqDataStatus_LOW_SUPPLY_VOLTAGE = 0x10,
  AcqDataStatus_ADC_DATA_LOST = 0x20,
};

// The IQ block of the zero span: the acquisition's status word bits and info.
constexpr std::uint32_t IQBLK_STATUS_INPUT_OVERRANGE = 1U << 0U;
constexpr std::uint32_t IQBLK_STATUS_FREQREF_UNLOCKED = 1U << 1U;
constexpr std::uint32_t IQBLK_STATUS_ACQ_SYS_ERROR = 1U << 2U;
constexpr std::uint32_t IQBLK_STATUS_DATA_XFER_ERROR = 1U << 3U;
struct IQBLK_ACQINFO {
  std::uint64_t sample0Timestamp;
  std::uint64_t triggerSampleIndex;
  std::uint64_t triggerTimestamp;
  std::uint32_t acqStatus;
};

static_assert(sizeof(IQBLK_ACQINFO) == 32);

// The IQ stream of the IQ mode: the output destination and type, the block info and the status bits.
enum IQSOUTDEST { IQSOD_CLIENT = 0 };
enum IQSOUTDTYPE { IQSODT_SINGLE = 0 };
constexpr std::uint32_t IQSTRM_STATUS_OVERRANGE = 1U << 0U;
constexpr std::uint32_t IQSTRM_STATUS_XFER_DISCONTINUITY = 1U << 1U;
constexpr std::uint32_t IQSTRM_STATUS_IBUFF75PCT = 1U << 2U;
constexpr std::uint32_t IQSTRM_STATUS_IBUFFOVFLOW = 1U << 3U;
constexpr std::uint32_t IQSTRM_STATUS_OBUFF75PCT = 1U << 4U;
constexpr std::uint32_t IQSTRM_STATUS_OBUFFOVFLOW = 1U << 5U;
struct IQSTRMIQINFO {
  std::uint64_t timestamp;
  int triggerCount;
  int *triggerIndices;
  double scaleFactor;
  std::uint32_t acqStatus;
};
static_assert(sizeof(IQSTRMIQINFO) == 40);
static_assert(sizeof(Spectrum_Settings) == 96 && sizeof(Spectrum_Limits) == 56 && sizeof(Spectrum_TraceInfo) == 16 && sizeof(DEVICE_INFO) == 600 &&
              sizeof(POWER_INFO) == 24);
static_assert(offsetof(Spectrum_Settings, traceLength) == 32 && offsetof(Spectrum_Settings, actualStartFreq) == 48 &&
              offsetof(Spectrum_Settings, actualNumIQSamples) == 88);

// The DPX stream: the trace types, the unit of the bitmap's level axis, the frame buffer and the settings read back.
enum TraceType : int { TraceTypeAverage = 0, TraceTypeMax = 1, TraceTypeMaxHold = 2, TraceTypeMin = 3, TraceTypeMinHold = 4 };
enum VerticalUnitType : int { VerticalUnit_dBm = 0, VerticalUnit_Watt = 1, VerticalUnit_Volt = 2, VerticalUnit_Amp = 3 };
struct DPX_FrameBuffer {
  std::int32_t fftPerFrame;
  std::int64_t fftCount;
  std::int64_t frameCount;
  double timestamp;
  std::uint32_t acqDataStatus;
  double minSigDuration;
  bool minSigDurOutOfRange;
  std::int32_t spectrumBitmapWidth;
  std::int32_t spectrumBitmapHeight;
  std::int32_t spectrumBitmapSize;
  std::int32_t spectrumTraceLength;
  std::int32_t numSpectrumTraces;
  bool spectrumEnabled;
  bool spectrogramEnabled;
  float *spectrumBitmap;
  float **spectrumTraces;
  std::int32_t sogramBitmapWidth;
  std::int32_t sogramBitmapHeight;
  std::int32_t sogramBitmapSize;
  std::int32_t sogramBitmapNumValidLines;
  std::uint8_t *sogramBitmap;
  double *sogramBitmapTimestampArray;
  std::int16_t *sogramBitmapContainTriggerArray;
};
struct DPX_SettingsStruct {
  bool enableSpectrum;
  bool enableSpectrogram;
  std::int32_t bitmapWidth;
  std::int32_t bitmapHeight;
  std::int32_t traceLength;
  float decayFactor;
  double actualRBW;
};
static_assert(sizeof(DPX_FrameBuffer) == 136 && sizeof(DPX_SettingsStruct) == 32);
static_assert(offsetof(DPX_FrameBuffer, spectrumBitmapWidth) == 52 && offsetof(DPX_FrameBuffer, spectrumBitmap) == 80 &&
              offsetof(DPX_FrameBuffer, sogramBitmap) == 112 && offsetof(DPX_SettingsStruct, actualRBW) == 24);

// The signatures, declared only to give the function-pointer types of Api; nothing here is defined or called.
ReturnStatus DEVICE_GetAPIVersion(char *);
ReturnStatus DEVICE_Search(int *, int[], char[][DEVSRCH_SERIAL_MAX_STRLEN], char[][DEVSRCH_TYPE_MAX_STRLEN]);
ReturnStatus DEVICE_Connect(int);
ReturnStatus DEVICE_Disconnect();
ReturnStatus DEVICE_GetInfo(DEVICE_INFO *);
ReturnStatus DEVICE_Run();
ReturnStatus DEVICE_Stop();
ReturnStatus DEVICE_GetOverTemperatureStatus(bool *);
char const *DEVICE_GetErrorString(ReturnStatus);
ReturnStatus ALIGN_GetWarmupStatus(bool *);
ReturnStatus ALIGN_GetAlignmentNeeded(bool *);
ReturnStatus ALIGN_RunAlignment();
ReturnStatus DEVICE_GetEventStatus(int, bool *, std::uint64_t *);
ReturnStatus REFTIME_GetReferenceTimeSource(REFTIME_SRC *);
ReturnStatus POWER_GetStatus(POWER_INFO *);
ReturnStatus CONFIG_Preset();
ReturnStatus CONFIG_GetMinCenterFreq(double *);
ReturnStatus CONFIG_GetMaxCenterFreq(double *);
ReturnStatus CONFIG_SetCenterFreq(double);
ReturnStatus CONFIG_GetCenterFreq(double *);
ReturnStatus CONFIG_SetReferenceLevel(double);
ReturnStatus CONFIG_GetReferenceLevel(double *);
ReturnStatus CONFIG_SetRFPreampEnable(bool);
ReturnStatus CONFIG_GetRFPreampEnable(bool *);
ReturnStatus CONFIG_SetAutoAttenuationEnable(bool);
ReturnStatus CONFIG_GetAutoAttenuationEnable(bool *);
ReturnStatus CONFIG_SetRFAttenuator(double);
ReturnStatus CONFIG_GetRFAttenuator(double *);
ReturnStatus CONFIG_SetFrequencyReferenceSource(FREQREF_SOURCE);
ReturnStatus CONFIG_GetFrequencyReferenceSource(FREQREF_SOURCE *);
ReturnStatus CONFIG_GetExternalRefFrequency(double *);
ReturnStatus CONFIG_SetFreqRefUserSetting(char const *);
ReturnStatus CONFIG_SetModeGnssFreqRefCorrection(GFR_MODE);
ReturnStatus CONFIG_GetModeGnssFreqRefCorrection(GFR_MODE *);
ReturnStatus CONFIG_GetStatusGnssFreqRefCorrection(GFR_STATE *, GFR_QUALITY *);
ReturnStatus CONFIG_SetEnableGnssTimeRefAlign(bool);
ReturnStatus CONFIG_GetEnableGnssTimeRefAlign(bool *);
ReturnStatus CONFIG_GetStatusGnssTimeRefAlign(bool *);
ReturnStatus SPECTRUM_SetEnable(bool);
ReturnStatus SPECTRUM_SetDefault();
ReturnStatus SPECTRUM_SetSettings(Spectrum_Settings);
ReturnStatus SPECTRUM_GetSettings(Spectrum_Settings *);
ReturnStatus SPECTRUM_SetTraceType(SpectrumTraces, bool, SpectrumDetectors);
ReturnStatus SPECTRUM_GetTraceType(SpectrumTraces, bool *, SpectrumDetectors *);
ReturnStatus SPECTRUM_GetLimits(Spectrum_Limits *);
ReturnStatus SPECTRUM_AcquireTrace();
ReturnStatus SPECTRUM_WaitForTraceReady(int, bool *);
ReturnStatus SPECTRUM_GetTrace(SpectrumTraces, int, float *, int *);
ReturnStatus SPECTRUM_GetTraceInfo(Spectrum_TraceInfo *);
ReturnStatus IQBLK_GetMaxIQBandwidth(double *);
ReturnStatus IQBLK_GetMinIQBandwidth(double *);
ReturnStatus IQBLK_SetIQBandwidth(double);
ReturnStatus IQBLK_GetIQBandwidth(double *);
ReturnStatus IQBLK_GetIQSampleRate(double *);
ReturnStatus IQBLK_GetMaxIQRecordLength(int *);
ReturnStatus IQBLK_SetIQRecordLength(int);
ReturnStatus IQBLK_GetIQRecordLength(int *);
ReturnStatus IQBLK_AcquireIQData();
ReturnStatus IQBLK_WaitForIQDataReady(int, bool *);
ReturnStatus IQBLK_GetIQData(float *, int *, int);
ReturnStatus IQBLK_FinishedIQData();
ReturnStatus IQBLK_GetIQAcqInfo(IQBLK_ACQINFO *);
ReturnStatus IQSTREAM_GetMaxAcqBandwidth(double *);
ReturnStatus IQSTREAM_GetMinAcqBandwidth(double *);
ReturnStatus IQSTREAM_SetAcqBandwidth(double);
ReturnStatus IQSTREAM_GetAcqParameters(double *, double *);
ReturnStatus IQSTREAM_SetOutputConfiguration(IQSOUTDEST, IQSOUTDTYPE);
ReturnStatus IQSTREAM_SetIQDataBufferSize(int);
ReturnStatus IQSTREAM_GetIQDataBufferSize(int *);
ReturnStatus IQSTREAM_Start();
ReturnStatus IQSTREAM_Stop();
ReturnStatus IQSTREAM_WaitForIQDataReady(int, bool *);
ReturnStatus IQSTREAM_GetIQData(void *, int *, IQSTRMIQINFO *);
void IQSTREAM_ClearAcqStatus();
ReturnStatus TRIG_SetTriggerMode(TriggerMode);
ReturnStatus TRIG_GetTriggerMode(TriggerMode *);
ReturnStatus TRIG_SetTriggerSource(TriggerSource);
ReturnStatus TRIG_GetTriggerSource(TriggerSource *);
ReturnStatus TRIG_SetTriggerTransition(TriggerTransition);
ReturnStatus TRIG_GetTriggerTransition(TriggerTransition *);
ReturnStatus TRIG_SetIFPowerTriggerLevel(double);
ReturnStatus TRIG_GetIFPowerTriggerLevel(double *);
ReturnStatus TRIG_SetTriggerPositionPercent(double);
ReturnStatus TRIG_GetTriggerPositionPercent(double *);
ReturnStatus TRKGEN_GetHwInstalled(bool *);
ReturnStatus TRKGEN_SetEnable(bool);
ReturnStatus TRKGEN_GetEnable(bool *);
ReturnStatus TRKGEN_SetOutputLevel(double);
ReturnStatus TRKGEN_GetOutputLevel(double *);
ReturnStatus GNSS_GetHwInstalled(bool *);
ReturnStatus GNSS_SetAntennaPower(bool);
ReturnStatus GNSS_GetAntennaPower(bool *);
ReturnStatus GNSS_SetEnable(bool);
ReturnStatus GNSS_GetEnable(bool *);
ReturnStatus GNSS_SetSatSystem(GNSS_SATSYS);
ReturnStatus GNSS_GetSatSystem(GNSS_SATSYS *);
ReturnStatus GNSS_GetNavMessageData(int *, char const **);
ReturnStatus DPX_SetEnable(bool);
ReturnStatus DPX_SetParameters(double, double, std::int32_t, std::int32_t, VerticalUnitType, double, double, bool, double, bool);
ReturnStatus DPX_Configure(bool, bool);
ReturnStatus DPX_GetSettings(DPX_SettingsStruct *);
ReturnStatus DPX_SetSpectrumTraceType(std::int32_t, TraceType);
ReturnStatus DPX_GetRBWRange(double, double *, double *);
ReturnStatus DPX_WaitForDataReady(int, bool *);
ReturnStatus DPX_GetFrameBuffer(DPX_FrameBuffer *);
ReturnStatus DPX_FinishFrameBuffer();
ReturnStatus DPX_SetSogramParameters(double, double, double, double);
ReturnStatus DPX_SetSogramTraceType(TraceType);
// NOLINTEND

// The functions the plugin calls: the one list for the struct, the loader and the fake. DEVICE_Reset is not in it.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): an X-macro
#define RFBENCH_RSA_FUNCTIONS(X)                                                                                                                     \
  X(DEVICE_GetErrorString)                                                                                                                           \
  X(DEVICE_GetAPIVersion)                                                                                                                            \
  X(DEVICE_Search)                                                                                                                                   \
  X(DEVICE_Connect)                                                                                                                                  \
  X(DEVICE_Disconnect)                                                                                                                               \
  X(DEVICE_GetInfo)                                                                                                                                  \
  X(DEVICE_Run)                                                                                                                                      \
  X(DEVICE_Stop)                                                                                                                                     \
  X(DEVICE_GetOverTemperatureStatus)                                                                                                                 \
  X(ALIGN_GetWarmupStatus)                                                                                                                           \
  X(ALIGN_GetAlignmentNeeded)                                                                                                                        \
  X(ALIGN_RunAlignment)                                                                                                                              \
  X(DEVICE_GetEventStatus)                                                                                                                           \
  X(REFTIME_GetReferenceTimeSource)                                                                                                                  \
  X(POWER_GetStatus)                                                                                                                                 \
  X(CONFIG_Preset)                                                                                                                                   \
  X(CONFIG_GetMinCenterFreq)                                                                                                                         \
  X(CONFIG_GetMaxCenterFreq)                                                                                                                         \
  X(CONFIG_SetCenterFreq)                                                                                                                            \
  X(CONFIG_GetCenterFreq)                                                                                                                            \
  X(CONFIG_SetReferenceLevel)                                                                                                                        \
  X(CONFIG_GetReferenceLevel)                                                                                                                        \
  X(CONFIG_SetRFPreampEnable)                                                                                                                        \
  X(CONFIG_GetRFPreampEnable)                                                                                                                        \
  X(CONFIG_SetAutoAttenuationEnable)                                                                                                                 \
  X(CONFIG_GetAutoAttenuationEnable)                                                                                                                 \
  X(CONFIG_SetRFAttenuator)                                                                                                                          \
  X(CONFIG_GetRFAttenuator)                                                                                                                          \
  X(CONFIG_SetFrequencyReferenceSource)                                                                                                              \
  X(CONFIG_GetFrequencyReferenceSource)                                                                                                              \
  X(CONFIG_GetExternalRefFrequency)                                                                                                                  \
  X(CONFIG_SetFreqRefUserSetting)                                                                                                                    \
  X(CONFIG_SetModeGnssFreqRefCorrection)                                                                                                             \
  X(CONFIG_GetModeGnssFreqRefCorrection)                                                                                                             \
  X(CONFIG_GetStatusGnssFreqRefCorrection)                                                                                                           \
  X(CONFIG_SetEnableGnssTimeRefAlign)                                                                                                                \
  X(CONFIG_GetEnableGnssTimeRefAlign)                                                                                                                \
  X(CONFIG_GetStatusGnssTimeRefAlign)                                                                                                                \
  X(SPECTRUM_SetEnable)                                                                                                                              \
  X(SPECTRUM_SetDefault)                                                                                                                             \
  X(SPECTRUM_SetSettings)                                                                                                                            \
  X(SPECTRUM_GetSettings)                                                                                                                            \
  X(SPECTRUM_SetTraceType)                                                                                                                           \
  X(SPECTRUM_GetTraceType)                                                                                                                           \
  X(SPECTRUM_GetLimits)                                                                                                                              \
  X(SPECTRUM_AcquireTrace)                                                                                                                           \
  X(SPECTRUM_WaitForTraceReady)                                                                                                                      \
  X(SPECTRUM_GetTrace)                                                                                                                               \
  X(SPECTRUM_GetTraceInfo)                                                                                                                           \
  X(IQBLK_GetMaxIQBandwidth)                                                                                                                         \
  X(IQBLK_GetMinIQBandwidth)                                                                                                                         \
  X(IQBLK_SetIQBandwidth)                                                                                                                            \
  X(IQBLK_GetIQBandwidth)                                                                                                                            \
  X(IQBLK_GetIQSampleRate)                                                                                                                           \
  X(IQBLK_GetMaxIQRecordLength)                                                                                                                      \
  X(IQBLK_SetIQRecordLength)                                                                                                                         \
  X(IQBLK_GetIQRecordLength)                                                                                                                         \
  X(IQBLK_AcquireIQData)                                                                                                                             \
  X(IQBLK_WaitForIQDataReady)                                                                                                                        \
  X(IQBLK_GetIQData)                                                                                                                                 \
  X(IQBLK_FinishedIQData)                                                                                                                            \
  X(IQBLK_GetIQAcqInfo)                                                                                                                              \
  X(IQSTREAM_GetMaxAcqBandwidth)                                                                                                                     \
  X(IQSTREAM_GetMinAcqBandwidth)                                                                                                                     \
  X(IQSTREAM_SetAcqBandwidth)                                                                                                                        \
  X(IQSTREAM_GetAcqParameters)                                                                                                                       \
  X(IQSTREAM_SetOutputConfiguration)                                                                                                                 \
  X(IQSTREAM_SetIQDataBufferSize)                                                                                                                    \
  X(IQSTREAM_GetIQDataBufferSize)                                                                                                                    \
  X(IQSTREAM_Start)                                                                                                                                  \
  X(IQSTREAM_Stop)                                                                                                                                   \
  X(IQSTREAM_WaitForIQDataReady)                                                                                                                     \
  X(IQSTREAM_GetIQData)                                                                                                                              \
  X(IQSTREAM_ClearAcqStatus)                                                                                                                         \
  X(TRIG_SetTriggerMode)                                                                                                                             \
  X(TRIG_GetTriggerMode)                                                                                                                             \
  X(TRIG_SetTriggerSource)                                                                                                                           \
  X(TRIG_GetTriggerSource)                                                                                                                           \
  X(TRIG_SetTriggerTransition)                                                                                                                       \
  X(TRIG_GetTriggerTransition)                                                                                                                       \
  X(TRIG_SetIFPowerTriggerLevel)                                                                                                                     \
  X(TRIG_GetIFPowerTriggerLevel)                                                                                                                     \
  X(TRIG_SetTriggerPositionPercent)                                                                                                                  \
  X(TRIG_GetTriggerPositionPercent)                                                                                                                  \
  X(TRKGEN_GetHwInstalled)                                                                                                                           \
  X(TRKGEN_SetEnable)                                                                                                                                \
  X(TRKGEN_GetEnable)                                                                                                                                \
  X(TRKGEN_SetOutputLevel)                                                                                                                           \
  X(TRKGEN_GetOutputLevel)                                                                                                                           \
  X(GNSS_GetHwInstalled)                                                                                                                             \
  X(GNSS_SetAntennaPower)                                                                                                                            \
  X(GNSS_GetAntennaPower)                                                                                                                            \
  X(GNSS_SetEnable)                                                                                                                                  \
  X(GNSS_GetEnable)                                                                                                                                  \
  X(GNSS_SetSatSystem)                                                                                                                               \
  X(GNSS_GetSatSystem)                                                                                                                               \
  X(GNSS_GetNavMessageData)                                                                                                                          \
  X(DPX_SetEnable)                                                                                                                                   \
  X(DPX_SetParameters)                                                                                                                               \
  X(DPX_Configure)                                                                                                                                   \
  X(DPX_GetSettings)                                                                                                                                 \
  X(DPX_SetSpectrumTraceType)                                                                                                                        \
  X(DPX_GetRBWRange)                                                                                                                                 \
  X(DPX_WaitForDataReady)                                                                                                                            \
  X(DPX_GetFrameBuffer)                                                                                                                              \
  X(DPX_FinishFrameBuffer)                                                                                                                           \
  X(DPX_SetSogramParameters)                                                                                                                         \
  X(DPX_SetSogramTraceType)

} // namespace rfbench::plugins::rsa::vendor

namespace rfbench::plugins::rsa {

// One pointer per entry of RFBENCH_RSA_FUNCTIONS; a copy is cheap and every copy calls the same library.
struct Api {
#define X(name) decltype(&vendor::name) name = nullptr; // NOLINT(bugprone-macro-parentheses,cppcoreguidelines-macro-usage)
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
};

} // namespace rfbench::plugins::rsa

#endif
