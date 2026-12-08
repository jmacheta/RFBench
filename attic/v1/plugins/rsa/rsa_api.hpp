#ifndef RFBENCH_RSA_API_HPP
#define RFBENCH_RSA_API_HPP

// The part of the Tektronix RSA API that the driver calls, declared from the public RSA API Programmer Manual for interoperability, and the table
// of the functions that the vendor library provides. The library is opened and its functions are resolved at run time, in open and in discovery,
// never when the module loads.

#include <cstdint>
#include <ctime>
#include <expected>
#include <string>

// NOLINTBEGIN: the vendor's names, C types and arrays
namespace RSA_API { // the vendor's namespace
extern "C" {

/** The status that the calls return; int holds every code of the library (-1 to 9999). */
enum ReturnStatus : int {
  noError = 0,
  errorNotConnected = 101,
  errorGNSSNotInstalled = 106,
  errorGNSSNotEnabled = 107,
  errorParameter = 302,
  errorDataNotReady = 303,
  errorParameterTraceLength = 1101,
  errorMeasurementNotEnabled = 1102,
  errorSpanIsLessThanRBW = 1103,
  errorFrequencyOutOfRange = 1104,
  errorStreamingInvalidParameters = 1209,
  errorIQStreamBandwidthOutOfRange = 1303,
  errorTimeout = 3001,
  errorFailed = 3004,
  errorDisconnectedDeviceRemoved = 3101,
  errorAuxDataNotAvailable = 3502,
};

/** The array sizes of DEVICE_Search and DEVICE_GetInfo. */
enum { DEVSRCH_MAX_NUM_DEVICES = 20, DEVSRCH_SERIAL_MAX_STRLEN = 100, DEVSRCH_TYPE_MAX_STRLEN = 20, DEVINFO_MAX_STRLEN = 100 };

/** The identification strings of the analyzer. */
typedef struct {
  char nomenclature[DEVINFO_MAX_STRLEN];
  char serialNum[DEVINFO_MAX_STRLEN];
  char apiVersion[DEVINFO_MAX_STRLEN];
  char fwVersion[DEVINFO_MAX_STRLEN];
  char fpgaVersion[DEVINFO_MAX_STRLEN];
  char hwVersion[DEVINFO_MAX_STRLEN];
} DEVICE_INFO;

/** Lists the connected analyzers: the number found, the ID of each for DEVICE_Connect, the serial number and the model. */
ReturnStatus DEVICE_Search(int *numDevicesFound, int deviceIDs[], char deviceSerial[][DEVSRCH_SERIAL_MAX_STRLEN],
                           char deviceType[][DEVSRCH_TYPE_MAX_STRLEN]);
/** Connects to one analyzer; one connection per process. */
ReturnStatus DEVICE_Connect(int deviceID);
/** Disconnects from the analyzer. */
ReturnStatus DEVICE_Disconnect();
/** Starts the acquisition. */
ReturnStatus DEVICE_Run();
/** Stops the acquisition; configuration changes need it stopped. */
ReturnStatus DEVICE_Stop();
/** Reads the version of the library, e.g. "1.0.0014". */
ReturnStatus DEVICE_GetAPIVersion(char *apiVersion);
/** Reads the identification strings. */
ReturnStatus DEVICE_GetInfo(DEVICE_INFO *devInfo);
/** Describes a status; the text belongs to the library. */
char const *DEVICE_GetErrorString(ReturnStatus status);
/** Reads the over-temperature flag. */
ReturnStatus DEVICE_GetOverTemperatureStatus(bool *overTemperature);

/** Reads whether the analyzer has warmed up. */
ReturnStatus ALIGN_GetWarmupStatus(bool *warmedUp);
/** Reads whether the analyzer asks for an alignment. */
ReturnStatus ALIGN_GetAlignmentNeeded(bool *needed);

/** The frequency reference: internal oscillator, the 10 MHz input, GNSS, or a user calibration. */
typedef enum { FRS_INTERNAL = 0, FRS_EXTREF = 1, FRS_GNSS = 2, FRS_USER = 3 } FREQREF_SOURCE;

/** Puts the configuration back to its defaults. */
ReturnStatus CONFIG_Preset();
ReturnStatus CONFIG_SetCenterFreq(double cf);
ReturnStatus CONFIG_GetCenterFreq(double *cf);
ReturnStatus CONFIG_GetMinCenterFreq(double *minCF);
ReturnStatus CONFIG_GetMaxCenterFreq(double *maxCF);
ReturnStatus CONFIG_SetReferenceLevel(double refLevel);
ReturnStatus CONFIG_GetReferenceLevel(double *refLevel);
ReturnStatus CONFIG_GetRFPreampEnable(bool *enable);
ReturnStatus CONFIG_SetRFPreampEnable(bool enable);
ReturnStatus CONFIG_GetAutoAttenuationEnable(bool *enable);
ReturnStatus CONFIG_SetAutoAttenuationEnable(bool enable);
/** The attenuator in negative dB (0 to -51). */
ReturnStatus CONFIG_GetRFAttenuator(double *value);
ReturnStatus CONFIG_SetRFAttenuator(double value);
ReturnStatus CONFIG_GetFrequencyReferenceSource(FREQREF_SOURCE *src);
ReturnStatus CONFIG_SetFrequencyReferenceSource(FREQREF_SOURCE src);

/** The spectrum windows. */
typedef enum {
  SpectrumWindow_Kaiser = 0,
  SpectrumWindow_Mil6dB = 1,
  SpectrumWindow_BlackmanHarris = 2,
  SpectrumWindow_Rectangle = 3,
  SpectrumWindow_FlatTop = 4,
  SpectrumWindow_Hann = 5
} SpectrumWindows;
/** The three traces of one acquisition. */
typedef enum { SpectrumTrace1 = 0, SpectrumTrace2 = 1, SpectrumTrace3 = 2 } SpectrumTraces;
/** The detectors of a trace. */
typedef enum {
  SpectrumDetector_PosPeak = 0,
  SpectrumDetector_NegPeak = 1,
  SpectrumDetector_AverageVRMS = 2,
  SpectrumDetector_Sample = 3
} SpectrumDetectors;
/** The vertical unit of the traces. */
typedef enum {
  SpectrumVerticalUnit_dBm = 0,
  SpectrumVerticalUnit_Watt = 1,
  SpectrumVerticalUnit_Volt = 2,
  SpectrumVerticalUnit_Amp = 3,
  SpectrumVerticalUnit_dBmV = 4
} SpectrumVerticalUnits;

/** The spectrum settings, and the values the library actually uses (from SPECTRUM_GetSettings). */
typedef struct {
  double span;
  double rbw;
  bool enableVBW;
  double vbw;
  int traceLength; // must be odd
  SpectrumWindows window;
  SpectrumVerticalUnits verticalUnit;
  double actualStartFreq;
  double actualStopFreq;
  double actualFreqStepSize;
  double actualRBW;
  double actualVBW;
  int actualNumIQSamples;
} Spectrum_Settings;

/** The limits of the spectrum settings. */
typedef struct {
  double maxSpan;
  double minSpan;
  double maxRBW;
  double minRBW;
  double maxVBW;
  double minVBW;
  int maxTraceLength;
  int minTraceLength;
} Spectrum_Limits;

/** What a trace tells about its acquisition: the timestamp counter at its first sample and the AcqDataStatus bits. */
typedef struct {
  uint64_t timestamp;
  uint16_t acqDataStatus;
} Spectrum_TraceInfo;

/** The bits of Spectrum_TraceInfo::acqDataStatus. */
enum {
  AcqDataStatus_ADC_OVERRANGE = 0x1,
  AcqDataStatus_REF_OSC_UNLOCK = 0x2,
  AcqDataStatus_LOW_SUPPLY_VOLTAGE = 0x10,
  AcqDataStatus_ADC_DATA_LOST = 0x20,
};

ReturnStatus SPECTRUM_SetEnable(bool enable);
ReturnStatus SPECTRUM_SetDefault();
ReturnStatus SPECTRUM_SetSettings(Spectrum_Settings settings);
ReturnStatus SPECTRUM_GetSettings(Spectrum_Settings *settings);
ReturnStatus SPECTRUM_SetTraceType(SpectrumTraces trace, bool enable, SpectrumDetectors detector);
ReturnStatus SPECTRUM_GetLimits(Spectrum_Limits *limits);
/** Starts one acquisition of the enabled traces; the device must run. */
ReturnStatus SPECTRUM_AcquireTrace();
/** Waits up to timeoutMsec for the trace; ready stays false on a timeout, which is no error. */
ReturnStatus SPECTRUM_WaitForTraceReady(int timeoutMsec, bool *ready);
ReturnStatus SPECTRUM_GetTrace(SpectrumTraces trace, int maxTracePoints, float *traceData, int *outTracePoints);
ReturnStatus SPECTRUM_GetTraceInfo(Spectrum_TraceInfo *traceInfo);

/** Where the IQ stream goes: the client, or a file of the given format. */
typedef enum { IQSOD_CLIENT = 0, IQSOD_FILE_TIQ = 1, IQSOD_FILE_SIQ = 2, IQSOD_FILE_SIQ_SPLIT = 3 } IQSOUTDEST;
/** The IQ sample type: float32 in volts into 50 ohm, int32 or int16 scaled by IQSTRMIQINFO::scaleFactor. */
typedef enum { IQSODT_SINGLE = 0, IQSODT_INT32 = 1, IQSODT_INT16 = 2 } IQSOUTDTYPE;

/** The bits of IQSTRMIQINFO::acqStatus: the low half for this block, the same bits shifted by 16 for the whole run. */
enum {
  IQSTRM_STATUS_OVERRANGE = (1 << 0),
  IQSTRM_STATUS_XFER_DISCONTINUITY = (1 << 1),
  IQSTRM_STATUS_IBUFF75PCT = (1 << 2),
  IQSTRM_STATUS_IBUFFOVFLOW = (1 << 3),
  IQSTRM_STATUS_OBUFF75PCT = (1 << 4),
  IQSTRM_STATUS_OBUFFOVFLOW = (1 << 5),
  IQSTRM_STATUS_NONSTICKY_SHIFT = 0,
  IQSTRM_STATUS_STICKY_SHIFT = 16,
};

/** What IQSTREAM_GetIQData tells about a block. */
typedef struct {
  uint64_t timestamp;  // the timestamp counter at the first pair
  int triggerCount;    // triggers in the block
  int *triggerIndices; // their pair indices, owned by the library
  double scaleFactor;  // sample value to volts into 50 ohm, for the integer types
  uint32_t acqStatus;  // IQSTRM_STATUS_* bits
} IQSTRMIQINFO;

ReturnStatus IQSTREAM_GetMaxAcqBandwidth(double *maxBandwidthHz);
ReturnStatus IQSTREAM_GetMinAcqBandwidth(double *minBandwidthHz);
/** Requests the IQ bandwidth; the library picks the sample rate for it. */
ReturnStatus IQSTREAM_SetAcqBandwidth(double bwHz_req);
ReturnStatus IQSTREAM_GetAcqParameters(double *bwHz_act, double *srSps);
ReturnStatus IQSTREAM_SetOutputConfiguration(IQSOUTDEST dest, IQSOUTDTYPE dtype);
/** Requests the block size in IQ pairs; the library rounds it up to its minimum for the rate. */
ReturnStatus IQSTREAM_SetIQDataBufferSize(int reqSize);
ReturnStatus IQSTREAM_GetIQDataBufferSize(int *maxSize);
ReturnStatus IQSTREAM_Start();
ReturnStatus IQSTREAM_Stop();
/** Takes the next block without waiting: iqlen is the capacity in pairs on entry and the pairs delivered on return, 0 when no block is ready. */
ReturnStatus IQSTREAM_GetIQData(void *iqdata, int *iqlen, IQSTRMIQINFO *iqinfo);
void IQSTREAM_ClearAcqStatus();

/** Where the library takes its reference time from. */
typedef enum { RTSRC_NONE = 0, RTSRC_SYSTEM = 1, RTSRC_GNSS = 2, RTSRC_USER = 3 } REFTIME_SRC;
ReturnStatus REFTIME_GetTimestampRate(uint64_t *o_refTimestampRate);
ReturnStatus REFTIME_GetCurrentTime(time_t *o_timeSec, uint64_t *o_timeNsec, uint64_t *o_timestamp);
ReturnStatus REFTIME_GetTimeFromTimestamp(uint64_t i_timestamp, time_t *o_timeSec, uint64_t *o_timeNsec);
ReturnStatus REFTIME_GetReferenceTimeSource(REFTIME_SRC *source);

ReturnStatus TRKGEN_GetHwInstalled(bool *installed);
ReturnStatus TRKGEN_SetEnable(bool enable);
ReturnStatus TRKGEN_GetEnable(bool *enable);
/** Sets the level in dBm; it fails with 3004 while the generator is disabled. */
ReturnStatus TRKGEN_SetOutputLevel(double leveldBm);
ReturnStatus TRKGEN_GetOutputLevel(double *leveldBm);

ReturnStatus GNSS_GetHwInstalled(bool *installed);
ReturnStatus GNSS_SetEnable(bool enable);
ReturnStatus GNSS_GetEnable(bool *enable);
/** Switches the bias voltage at the GNSS antenna input; the receiver must be enabled. */
ReturnStatus GNSS_SetAntennaPower(bool powered);
ReturnStatus GNSS_GetAntennaPower(bool *powered);

} // extern "C"
} // namespace RSA_API
// NOLINTEND

// The functions that the driver resolves, the one list for the table and the loader; tests compare it with the vendor header.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): an X-macro
#define RFBENCH_RSA_FUNCTIONS(X)                                                                                                                     \
  X(ALIGN_GetAlignmentNeeded)                                                                                                                        \
  X(ALIGN_GetWarmupStatus)                                                                                                                           \
  X(CONFIG_GetAutoAttenuationEnable)                                                                                                                 \
  X(CONFIG_GetCenterFreq)                                                                                                                            \
  X(CONFIG_GetFrequencyReferenceSource)                                                                                                              \
  X(CONFIG_GetMaxCenterFreq)                                                                                                                         \
  X(CONFIG_GetMinCenterFreq)                                                                                                                         \
  X(CONFIG_GetRFAttenuator)                                                                                                                          \
  X(CONFIG_GetRFPreampEnable)                                                                                                                        \
  X(CONFIG_GetReferenceLevel)                                                                                                                        \
  X(CONFIG_Preset)                                                                                                                                   \
  X(CONFIG_SetAutoAttenuationEnable)                                                                                                                 \
  X(CONFIG_SetCenterFreq)                                                                                                                            \
  X(CONFIG_SetFrequencyReferenceSource)                                                                                                              \
  X(CONFIG_SetRFAttenuator)                                                                                                                          \
  X(CONFIG_SetRFPreampEnable)                                                                                                                        \
  X(CONFIG_SetReferenceLevel)                                                                                                                        \
  X(DEVICE_Connect)                                                                                                                                  \
  X(DEVICE_Disconnect)                                                                                                                               \
  X(DEVICE_GetAPIVersion)                                                                                                                            \
  X(DEVICE_GetErrorString)                                                                                                                           \
  X(DEVICE_GetInfo)                                                                                                                                  \
  X(DEVICE_GetOverTemperatureStatus)                                                                                                                 \
  X(DEVICE_Run)                                                                                                                                      \
  X(DEVICE_Search)                                                                                                                                   \
  X(DEVICE_Stop)                                                                                                                                     \
  X(GNSS_GetAntennaPower)                                                                                                                            \
  X(GNSS_GetEnable)                                                                                                                                  \
  X(GNSS_GetHwInstalled)                                                                                                                             \
  X(GNSS_SetAntennaPower)                                                                                                                            \
  X(GNSS_SetEnable)                                                                                                                                  \
  X(IQSTREAM_ClearAcqStatus)                                                                                                                         \
  X(IQSTREAM_GetAcqParameters)                                                                                                                       \
  X(IQSTREAM_GetIQData)                                                                                                                              \
  X(IQSTREAM_GetIQDataBufferSize)                                                                                                                    \
  X(IQSTREAM_GetMaxAcqBandwidth)                                                                                                                     \
  X(IQSTREAM_GetMinAcqBandwidth)                                                                                                                     \
  X(IQSTREAM_SetAcqBandwidth)                                                                                                                        \
  X(IQSTREAM_SetIQDataBufferSize)                                                                                                                    \
  X(IQSTREAM_SetOutputConfiguration)                                                                                                                 \
  X(IQSTREAM_Start)                                                                                                                                  \
  X(IQSTREAM_Stop)                                                                                                                                   \
  X(REFTIME_GetCurrentTime)                                                                                                                          \
  X(REFTIME_GetReferenceTimeSource)                                                                                                                  \
  X(REFTIME_GetTimeFromTimestamp)                                                                                                                    \
  X(REFTIME_GetTimestampRate)                                                                                                                        \
  X(SPECTRUM_AcquireTrace)                                                                                                                           \
  X(SPECTRUM_GetLimits)                                                                                                                              \
  X(SPECTRUM_GetSettings)                                                                                                                            \
  X(SPECTRUM_GetTrace)                                                                                                                               \
  X(SPECTRUM_GetTraceInfo)                                                                                                                           \
  X(SPECTRUM_SetDefault)                                                                                                                             \
  X(SPECTRUM_SetEnable)                                                                                                                              \
  X(SPECTRUM_SetSettings)                                                                                                                            \
  X(SPECTRUM_SetTraceType)                                                                                                                           \
  X(SPECTRUM_WaitForTraceReady)                                                                                                                      \
  X(TRKGEN_GetEnable)                                                                                                                                \
  X(TRKGEN_GetHwInstalled)                                                                                                                           \
  X(TRKGEN_GetOutputLevel)                                                                                                                           \
  X(TRKGEN_SetEnable)                                                                                                                                \
  X(TRKGEN_SetOutputLevel)

namespace rfbench::rsa {

/** The resolved RSA API functions, one pointer per entry of RFBENCH_RSA_FUNCTIONS. */
struct Api {
#define X(name) decltype(&RSA_API::name) name = nullptr; // NOLINT(bugprone-macro-parentheses,cppcoreguidelines-macro-usage): a declarator
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
};

/** Opens the vendor library and resolves its functions; a function that the library lacks is named in the error. */
using Loader = std::expected<Api, std::string> (*)();

/**
 * Loads the vendor library of Linux: libRSA_API.so with its libcyusb_shared.so, from RFBENCH_RSA_API_LIBRARY, else the library path, else
 * /usr/local/lib.
 *
 * @return the functions, or why the library cannot be loaded
 */
[[nodiscard]] std::expected<Api, std::string> load_vendor_library();

/**
 * Replaces the loader, which the first call of api() uses, and forgets a library loaded before.
 *
 * @param loader the new loader; load_vendor_library is the default
 */
void set_loader(Loader loader);

/**
 * Tells the functions of the library, loading it by the first call. A library of the version 2.0.0096, which delivers every IQ block twice,
 * is refused; the failure is returned by every call.
 *
 * @return the functions, valid for the life of the process, or why the library is not usable
 */
[[nodiscard]] std::expected<Api const *, std::string> api();

} // namespace rfbench::rsa

#endif
