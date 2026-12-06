#ifndef RFBENCH_PLUGIN_H
#define RFBENCH_PLUGIN_H

/*
 * The C23 interface between the engine and its plugins; it compiles as C23 and as C++26. A plugin needs only this header.
 *
 * Structure sizes: every structure that starts with struct_size may grow within an ABI version by fields appended after its
 * last member, never into a reserved field; no structure has implicit padding (a test compiles this header with -Wpadded), so
 * every appended field changes the size. Reserved fields are zero. The caller sets struct_size to the size it was compiled with,
 * for input and output structures alike, and initializes an output structure before the call (doubles to NaN, everything else
 * to zero); the callee reads and writes only the fields both sizes cover, and leaves struct_size as it is. A capability's
 * function table and its settings grow the same way; a change in the meaning of anything published, or a new enumeration value
 * in a result, makes a new capability ID (spectrum.v2).
 * Unknown values: a request with a fields bit or an enumeration value the callee does not know fails with
 * RFBENCH_ERROR_UNSUPPORTED. The engine ignores result flags it does not know and treats a status it does not know as
 * RFBENCH_ERROR_INTERNAL. A double the callee cannot fill is NaN.
 * Function pointers: none is nullptr unless its comment says so.
 * Targets: 64-bit only; the layouts above have no implicit padding there.
 * Flags: the engine refuses a plugin with a driver, and closes an instrument, whose flags it does not know.
 *
 * Settings: every capability's configure, and device_settings.v1 set, apply what is requested and fill applied with the settings
 * as the device has them now, also when they fail; a configure request with no fields only reads the settings back.
 * Settings generations: an instrument's generation is 1 at open and grows with every configure or set that changes anything,
 * every RFBENCH_EVENT_SETTINGS_CHANGED and every mode switch; only equality is compared. A result reports the generation it was
 * taken in, the settings structures that have a settings_generation field report the current one, and the engine drops results
 * of another generation.
 * Modes: a device whose capabilities exclude each other (a generator mode and an analyzer mode) switches modes only in a
 * configure with fields or a set, and then raises RFBENCH_EVENT_MODE_CHANGED. limits works in every mode; any other function of
 * a capability whose mode is not active, a configure without fields included, fails with RFBENCH_ERROR_WRONG_MODE. The table
 * capability returns is valid until close.
 * Timeouts: a timeout_ns of 0 polls; a negative one is RFBENCH_ERROR_INVALID_ARGUMENT.
 *
 * Threads:
 * - discover, open and calls on different instruments may run concurrently: a driver protects the state its instruments share,
 *   and discover never disturbs a device that is open, in this process or another: it skips it or reports it as it can;
 * - the engine calls one instrument from one control thread at a time; the read functions (iq.v1 read) run on an acquisition
 *   thread, concurrently with control calls only when the instrument has RFBENCH_INSTRUMENT_CONCURRENT_READ;
 * - abort may come from any thread, repeatedly while a call runs: it ends the running control call and a blocking
 *   read, and is ignored when no call runs; the
 *   engine never calls it during or after close, and drops on its own side a call it aborted;
 * - the engine calls close only when no read runs; stop ends a blocking read with RFBENCH_ERROR_ABORTED;
 * - host functions may be called from any thread, also during a driver call; they never call into the driver;
 * - discover calls found on its own thread before it returns.
 * Memory: the engine owns every buffer and output structure it passes; strings a driver returns stay valid as documented next to
 * them. Strings are NUL-terminated UTF-8.
 * Errors: a function that can fail returns RfbenchStatus and, on failure, fills the RfbenchError it gets, which is never nullptr. No function throws
 * or calls back into the engine other than through RfbenchHost.
 */

#include <stddef.h>
#include <stdint.h>

static_assert(sizeof(void *) == 8, "plugins are built for 64-bit targets");

/*
 * The plugin ABI version is part of the entry point's name (rfbench_plugin_entry_v1), so a module built for another version
 * exports another name and is never called.
 */
#define RFBENCH_PLUGIN_ABI_VERSION 1

#define RFBENCH_PLUGIN_CONCAT_TOKENS(a, b) a##b
#define RFBENCH_PLUGIN_CONCAT(a, b) RFBENCH_PLUGIN_CONCAT_TOKENS(a, b)
#define RFBENCH_PLUGIN_STRINGIFY_VALUE(x) #x
#define RFBENCH_PLUGIN_STRINGIFY(x) RFBENCH_PLUGIN_STRINGIFY_VALUE(x)

/* The entry point of a module, and of a built-in plugin named n. */
#define RFBENCH_PLUGIN_ENTRY_SYMBOL RFBENCH_PLUGIN_CONCAT(rfbench_plugin_entry_v, RFBENCH_PLUGIN_ABI_VERSION)
#define RFBENCH_PLUGIN_ENTRY_NAME RFBENCH_PLUGIN_STRINGIFY(RFBENCH_PLUGIN_ENTRY_SYMBOL)
#define RFBENCH_BUILTIN_PLUGIN_ENTRY(n) RFBENCH_PLUGIN_CONCAT(RFBENCH_PLUGIN_CONCAT(RFBENCH_PLUGIN_ENTRY_SYMBOL, _), n)

/* Exported by every module under the same name in every version, so that the engine can say which version a module needs. */
#define RFBENCH_PLUGIN_ABI_VERSION_NAME "rfbench_plugin_abi_version"

#ifdef __cplusplus
#define RFBENCH_PLUGIN_EXTERN_C extern "C"
#else
#define RFBENCH_PLUGIN_EXTERN_C
#endif

/* rfbench_add_plugin generates RFBENCH_PLUGIN_EXPORT with CMake's GenerateExportHeader; a build without it exports by default. */
#if __has_include("rfbench_plugin_export.h")
#include "rfbench_plugin_export.h"
#endif
#ifndef RFBENCH_PLUGIN_EXPORT
#define RFBENCH_PLUGIN_EXPORT
#endif

/* ---- Results and errors ---- */

enum RfbenchStatus : uint32_t {
  RFBENCH_OK = 0,
  RFBENCH_ERROR_INVALID_ARGUMENT = 1, /* a value the device can never take, or a malformed request */
  RFBENCH_ERROR_UNSUPPORTED = 2,      /* a setting, value or operation this device does not have */
  RFBENCH_ERROR_TIMEOUT = 3,          /* nothing within the timeout; the operation continues and the call may be repeated */
  RFBENCH_ERROR_ABORTED = 4,          /* abort was called */
  RFBENCH_ERROR_DISCONNECTED = 5,     /* the device is gone; the instrument only accepts close */
  RFBENCH_ERROR_IN_USE = 6,           /* the device is used by another program */
  RFBENCH_ERROR_DEVICE = 7,           /* the device reported an error, quoted in the message */
  RFBENCH_ERROR_INTERNAL = 8,         /* a fault of the driver */
  RFBENCH_ERROR_BUFFER_TOO_SMALL = 9, /* the result does not fit; the size it needs is filled in, and the result is kept */
  RFBENCH_ERROR_WRONG_MODE = 10,      /* the capability's mode is not active; a configure switches it */
};
typedef enum RfbenchStatus RfbenchStatus;

typedef struct RfbenchError {
  uint64_t field;    /* the fields bit of the setting that failed, 0 when none */
  char message[512]; /* why the call failed, for a person; always NUL-terminated, truncated at a UTF-8 character boundary */
} RfbenchError;

/* ---- Services of the engine ---- */

enum RfbenchLogLevel : uint32_t {
  RFBENCH_LOG_DEBUG = 0,
  RFBENCH_LOG_INFO = 1,
  RFBENCH_LOG_WARNING = 2,
  RFBENCH_LOG_ERROR = 3,
};
typedef enum RfbenchLogLevel RfbenchLogLevel;

enum RfbenchEventKind : uint32_t {
  RFBENCH_EVENT_DISCONNECTED = 0,     /* the device is gone */
  RFBENCH_EVENT_SETTINGS_CHANGED = 1, /* the device changed settings by itself (front panel): the engine reads them back */
  RFBENCH_EVENT_MODE_CHANGED = 2,     /* the device switched modes: the engine asks again for identity, capabilities, limits, descriptors */
};
typedef enum RfbenchEventKind RfbenchEventKind;

/* The engine's services for a plugin, a driver or an instrument. */
typedef struct RfbenchHost {
  uint32_t struct_size;
  uint32_t reserved0;
  void *context; /* passed back to every function below */
  void (*log)(void *context, RfbenchLogLevel level, char const *message);
  void (*event)(void *context, RfbenchEventKind kind, char const *message); /* nullptr in the plugin's and discover's host */
} RfbenchHost;

/* ---- Drivers and instruments ---- */

/* A device a driver found; the strings are valid during the callback only. */
typedef struct RfbenchDeviceInfo {
  uint32_t struct_size;
  uint32_t reserved0;
  char const *address; /* what open takes, e.g. "tinysa:/dev/ttyACM1" or "soapy:driver=lime,serial=0009070602503135" */
  char const *vendor;
  char const *model;
  char const *serial; /* empty when unknown */
  char const *label;  /* a name for people */
} RfbenchDeviceInfo;

typedef void (*RfbenchDeviceFound)(void *context, RfbenchDeviceInfo const *device);

/* An instrument's identity; the strings and the list are valid until the next identity call or close. */
typedef struct RfbenchIdentity {
  uint32_t struct_size;
  uint32_t reserved0;
  char const *vendor;
  char const *model;
  char const *serial;
  char const *firmware;
  char const *options;
  char const *const *capabilities;        /* the capability IDs it offers, ending with nullptr, e.g. {"spectrum.v1", nullptr} */
  char const *const *active_capabilities; /* those usable in the current mode, ending with nullptr; the same list without modes */
} RfbenchIdentity;

enum RfbenchInstrumentFlags : uint32_t {
  RFBENCH_INSTRUMENT_CONCURRENT_READ = 1U << 0U, /* read functions may run while a control call runs */
};
typedef enum RfbenchInstrumentFlags RfbenchInstrumentFlags;

/* The functions of an open instrument; self is the driver's instrument object. */
typedef struct RfbenchInstrumentOps {
  uint32_t struct_size;
  uint32_t flags; /* RfbenchInstrumentFlags */
  /** Fills the identity. */
  RfbenchStatus (*identity)(void *self, RfbenchIdentity *identity, RfbenchError *error);
  /** Returns the function table of a capability (RfbenchSpectrumV1 for "spectrum.v1", ...), or nullptr when it is not offered. */
  void const *(*capability)(void *self, char const *id);
  /** Makes the running call return RFBENCH_ERROR_ABORTED as soon as possible; see Threads above. */
  void (*abort)(void *self);
  /** Switches outputs off, releases the device and self; nothing else is called afterwards. */
  void (*close)(void *self);
  /**
   * Switches every output off (signal_source.v1 and the device settings flagged RFBENCH_SETTING_OUTPUT) in any mode, without changing
   * other settings; a control call. nullptr for an instrument that has no output.
   */
  RfbenchStatus (*outputs_off)(void *self, RfbenchError *error);
} RfbenchInstrumentOps;

typedef struct RfbenchInstrument {
  void *self;
  RfbenchInstrumentOps const *ops;
} RfbenchInstrument;

enum RfbenchDriverFlags : uint32_t {
  /* the engine runs this driver in a local relay; its vendor library is loaded in open, never when the module loads */
  RFBENCH_DRIVER_ISOLATE = 1U << 0U,
  RFBENCH_DRIVER_ONE_DEVICE_PER_PROCESS = 1U << 1U, /* each open instrument gets a local relay of its own */
};
typedef enum RfbenchDriverFlags RfbenchDriverFlags;

typedef struct RfbenchDriver {
  uint32_t struct_size;
  uint32_t flags;   /* RfbenchDriverFlags */
  char const *name; /* unique among all drivers, the prefix of its addresses without ':', e.g. "tinysa" */
  /** Reports every device the driver reaches without configuration; it returns within a few seconds. */
  RfbenchStatus (*discover)(RfbenchHost const *host, RfbenchDeviceFound found, void *context, RfbenchError *error);
  /** Connects to the device at address; host stays valid until the instrument is closed. */
  RfbenchStatus (*open)(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error);
} RfbenchDriver;

/* ---- Common types of the capabilities ---- */

typedef struct RfbenchRange {
  double min;
  double max;
} RfbenchRange;

enum RfbenchLevelUnit : uint32_t {
  RFBENCH_UNIT_DBM = 0,
  RFBENCH_UNIT_DBFS = 1,
  RFBENCH_UNIT_DBMV = 2,
  RFBENCH_UNIT_DBUV = 3,
};
typedef enum RfbenchLevelUnit RfbenchLevelUnit;

enum RfbenchCalibration : uint32_t {
  RFBENCH_CALIBRATION_INSTRUMENT = 0, /* calibrated by the instrument */
  RFBENCH_CALIBRATION_USER = 1,       /* corrected by a user calibration table */
  RFBENCH_CALIBRATION_RELATIVE = 2,   /* no absolute meaning */
};
typedef enum RfbenchCalibration RfbenchCalibration;

enum RfbenchResultFlags : uint32_t {
  RFBENCH_RESULT_OVERLOAD = 1U << 0U, /* input overload */
  RFBENCH_RESULT_ADC_OVERRANGE = 1U << 1U,
  RFBENCH_RESULT_UNCALIBRATED = 1U << 2U, /* the instrument's own UNCAL indication */
  RFBENCH_RESULT_NOT_SETTLED = 1U << 3U,
  RFBENCH_RESULT_GAP = 1U << 4U, /* data were lost before this result */
};
typedef enum RfbenchResultFlags RfbenchResultFlags;

enum RfbenchTimeSource : uint32_t {
  RFBENCH_TIME_HOST = 0,       /* the computer's clock when the data arrived */
  RFBENCH_TIME_INSTRUMENT = 1, /* the instrument's clock */
  RFBENCH_TIME_GNSS = 2,
};
typedef enum RfbenchTimeSource RfbenchTimeSource;

enum RfbenchFrequencyReference : uint32_t {
  RFBENCH_REFERENCE_INTERNAL = 0,
  RFBENCH_REFERENCE_EXTERNAL = 1,
  RFBENCH_REFERENCE_GNSS = 2,
};
typedef enum RfbenchFrequencyReference RfbenchFrequencyReference;

/* ---- spectrum.v1: a swept or FFT spectrum trace ---- */

#define RFBENCH_SPECTRUM_V1 "spectrum.v1"

enum RfbenchDetector : uint32_t {
  RFBENCH_DETECTOR_PEAK = 0,
  RFBENCH_DETECTOR_NEGATIVE_PEAK = 1,
  RFBENCH_DETECTOR_SAMPLE = 2,
  RFBENCH_DETECTOR_RMS = 3,
  RFBENCH_DETECTOR_AVERAGE = 4,
  RFBENCH_DETECTOR_QUASI_PEAK = 5,
  RFBENCH_DETECTOR_CISPR_AVERAGE = 6,
  RFBENCH_DETECTOR_NORMAL = 7,    /* Rosenfell: peak and negative peak alternating where the signal is noise-like */
  RFBENCH_DETECTOR_AUTO_PEAK = 8, /* peak and negative peak of each point together */
};
typedef enum RfbenchDetector RfbenchDetector;

enum RfbenchTraceMode : uint32_t {
  RFBENCH_TRACE_CLEAR_WRITE = 0,
  RFBENCH_TRACE_MAX_HOLD = 1,
  RFBENCH_TRACE_MIN_HOLD = 2,
  RFBENCH_TRACE_AVERAGE = 3,
};
typedef enum RfbenchTraceMode RfbenchTraceMode;

enum RfbenchTrigger : uint32_t {
  RFBENCH_TRIGGER_FREE_RUN = 0,
  RFBENCH_TRIGGER_VIDEO = 1,
  RFBENCH_TRIGGER_EXTERNAL = 2,
  RFBENCH_TRIGGER_IF_POWER = 3,
};
typedef enum RfbenchTrigger RfbenchTrigger;

/* One bit per group of RfbenchSpectrumSettings: in a request the groups to change, in applied settings the groups the device has. */
enum RfbenchSpectrumField : uint64_t {
  RFBENCH_SPECTRUM_FREQUENCY = 1ULL << 0U, /* center_hz and span_hz */
  RFBENCH_SPECTRUM_POINTS = 1ULL << 1U,
  RFBENCH_SPECTRUM_RBW = 1ULL << 2U, /* rbw_hz and rbw_auto */
  RFBENCH_SPECTRUM_VBW = 1ULL << 3U, /* vbw_hz and vbw_auto */
  RFBENCH_SPECTRUM_DETECTOR = 1ULL << 4U,
  RFBENCH_SPECTRUM_TRACE_MODE = 1ULL << 5U, /* trace_mode and average_count */
  RFBENCH_SPECTRUM_REFERENCE_LEVEL = 1ULL << 6U,
  RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET = 1ULL << 7U,
  RFBENCH_SPECTRUM_ATTENUATION = 1ULL << 8U, /* attenuation_db and attenuation_auto */
  RFBENCH_SPECTRUM_PREAMP = 1ULL << 9U,
  RFBENCH_SPECTRUM_SWEEP_TIME = 1ULL << 10U, /* sweep_time_s and sweep_time_auto */
  RFBENCH_SPECTRUM_TRIGGER = 1ULL << 11U,    /* trigger and trigger_level_dbm */
  RFBENCH_SPECTRUM_INPUT_IMPEDANCE = 1ULL << 12U,
  RFBENCH_SPECTRUM_FREQUENCY_REFERENCE = 1ULL << 13U, /* frequency_reference and external_reference_hz */
};
typedef enum RfbenchSpectrumField RfbenchSpectrumField;

typedef struct RfbenchSpectrumSettings {
  uint32_t struct_size;
  uint32_t points;
  uint64_t fields; /* RfbenchSpectrumField bits */
  double center_hz;
  double span_hz; /* 0 is the time domain at center_hz */
  double rbw_hz;  /* at −3 dB, −6 dB for the CISPR bandwidths */
  double vbw_hz;
  double reference_level_dbm;
  double reference_level_offset_db; /* external gain or loss added to every level */
  double attenuation_db;
  double sweep_time_s;
  double trigger_level_dbm; /* for video and IF power triggers */
  double input_impedance_ohm;
  double external_reference_hz;
  RfbenchDetector detector;
  RfbenchTraceMode trace_mode;
  uint32_t average_count;
  RfbenchTrigger trigger;
  RfbenchFrequencyReference frequency_reference;
  bool rbw_auto;
  bool vbw_auto;
  bool attenuation_auto;
  bool sweep_time_auto;
  bool preamp;
  uint8_t reserved0[7];
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
} RfbenchSpectrumSettings;

typedef struct RfbenchSpectrumLimits {
  uint32_t struct_size;
  uint32_t rbw_value_count;
  uint64_t fields; /* the RfbenchSpectrumField bits the device can set */
  RfbenchRange frequency_hz;
  RfbenchRange span_hz;
  RfbenchRange points;
  RfbenchRange rbw_hz;
  RfbenchRange vbw_hz;
  RfbenchRange reference_level_dbm;
  RfbenchRange attenuation_db;
  double attenuation_step_db;
  double rbw_enbw_ratio;         /* equivalent noise bandwidth over RBW of its RBW filter, NaN when unknown */
  double const *rbw_values;      /* the RBWs it has when they are discrete, ascending, valid until the next limits call; else nullptr */
  uint32_t detectors;            /* bit 1 << RfbenchDetector for each detector it has */
  uint32_t trace_modes;          /* bit 1 << RfbenchTraceMode for each mode it has */
  uint32_t triggers;             /* bit 1 << RfbenchTrigger for each trigger it has */
  uint32_t frequency_references; /* bit 1 << RfbenchFrequencyReference for each reference it has */
  RfbenchRange sweep_time_s;
  RfbenchRange average_count;
  uint32_t const *points_values; /* the point counts it has when they are discrete, ascending, valid until the next limits call; else nullptr */
  uint32_t points_value_count;
  RfbenchLevelUnit unit; /* the unit of the trace's levels; dBm when left 0 */
} RfbenchSpectrumLimits;

typedef struct RfbenchTrace {
  uint32_t struct_size;
  uint32_t capacity; /* points the buffer holds */
  float *levels;     /* the engine's buffer */
  uint32_t points;   /* points written, equally spaced from start_hz to stop_hz; the points needed with BUFFER_TOO_SMALL */
  uint32_t flags;    /* RfbenchResultFlags */
  double start_hz;
  double stop_hz;
  double level_accuracy_db; /* the device's specified level accuracy for these settings, NaN when unknown */
  int64_t start_ns;         /* acquisition start, UTC nanoseconds */
  int64_t end_ns;
  RfbenchLevelUnit unit;
  RfbenchCalibration calibration;
  RfbenchTimeSource time_source;
  uint32_t reserved0;
  float *negative_levels;       /* the engine's buffer of capacity points for the negative peaks of AUTO_PEAK, or nullptr */
  uint64_t settings_generation; /* the settings generation the trace was taken in */
} RfbenchTrace;

typedef struct RfbenchSpectrumV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits for the current settings, in any mode. */
  RfbenchStatus (*limits)(void *self, RfbenchSpectrumLimits *limits, RfbenchError *error);
  /** Applies the requested groups (see Settings above); a request that includes TRACE_MODE restarts a hold or an average. */
  RfbenchStatus (*configure)(void *self, RfbenchSpectrumSettings const *requested, RfbenchSpectrumSettings *applied, RfbenchError *error);
  /**
   * Delivers a trace not delivered before, taken entirely in the current settings generation, and the settings it was taken
   * with: one sweep in clear write and the hold modes, the running average after each sweep in average mode (flagged NOT_SETTLED
   * until average_count sweeps are in). With a span of 0 the points are equally spaced in time from start_ns to end_ns. It
   * returns RFBENCH_ERROR_TIMEOUT when that trace is not complete after timeout_ns, and the next call continues it; it returns
   * RFBENCH_ERROR_BUFFER_TOO_SMALL with points set when the trace exceeds capacity, and the next call delivers that trace. With
   * AUTO_PEAK, levels gets the peaks and negative_levels, when not nullptr, the negative peaks.
   */
  RfbenchStatus (*acquire)(void *self, int64_t timeout_ns, RfbenchTrace *trace, RfbenchSpectrumSettings *applied, RfbenchError *error);
} RfbenchSpectrumV1;

/* ---- iq.v1: complex samples at a center frequency ---- */

#define RFBENCH_IQ_V1 "iq.v1"

enum RfbenchSampleFormat : uint32_t {
  RFBENCH_SAMPLES_CF32 = 0, /* interleaved float I, Q */
  RFBENCH_SAMPLES_CS16 = 1, /* interleaved int16_t I, Q */
};
typedef enum RfbenchSampleFormat RfbenchSampleFormat;

enum RfbenchIqField : uint64_t {
  RFBENCH_IQ_FREQUENCY = 1ULL << 0U, /* center_hz */
  RFBENCH_IQ_SAMPLE_RATE = 1ULL << 1U,
  RFBENCH_IQ_BANDWIDTH = 1ULL << 2U,
  RFBENCH_IQ_REFERENCE_LEVEL = 1ULL << 3U,
  RFBENCH_IQ_FORMAT = 1ULL << 4U,
  RFBENCH_IQ_FREQUENCY_REFERENCE = 1ULL << 5U, /* frequency_reference and external_reference_hz */
  RFBENCH_IQ_GAIN = 1ULL << 6U,                /* gain_db; reference_level_dbm then follows from it; requesting both is INVALID_ARGUMENT */
};
typedef enum RfbenchIqField RfbenchIqField;

typedef struct RfbenchIqSettings {
  uint32_t struct_size;
  RfbenchSampleFormat format;
  uint64_t fields; /* RfbenchIqField bits */
  double center_hz;
  double sample_rate_hz;
  double bandwidth_hz;
  double gain_db; /* the total gain of the receive chain, as RFBENCH_IQ_GAIN sets it or as reference_level_dbm makes the driver choose it */
  double reference_level_dbm; /* the input level that reaches full scale */
  double external_reference_hz;
  RfbenchFrequencyReference frequency_reference;
  uint32_t reserved0;
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
} RfbenchIqSettings;

typedef struct RfbenchIqLimits {
  uint32_t struct_size;
  uint32_t formats; /* bit 1 << RfbenchSampleFormat for each format it delivers */
  uint64_t fields;  /* the RfbenchIqField bits the device can set */
  RfbenchRange frequency_hz;
  RfbenchRange sample_rate_hz;
  RfbenchRange bandwidth_hz;
  RfbenchRange reference_level_dbm;
  RfbenchRange gain_db;
  double usable_bandwidth_fraction; /* the part of the sample rate around the center where the response is flat, NaN when unknown */
  double dc_exclusion_hz;           /* the distance from the center within which the device's own DC and LO spurs lie, NaN when unknown */
  double settle_time_s;             /* how long the samples after a retune or a start are unreliable, NaN when unknown */
} RfbenchIqLimits;

typedef struct RfbenchIqBlock {
  uint32_t struct_size;
  uint32_t capacity; /* samples (I and Q pairs) the buffer holds */
  void *samples;     /* the engine's buffer, in the applied format */
  uint32_t count;    /* samples written */
  uint32_t flags;    /* RfbenchResultFlags */
  /* index of the first sample since start, counted on across restarts inside configure; a jump shows lost samples */
  uint64_t first_sample;
  uint64_t settings_generation; /* the settings generation (see Settings above) every sample of the block was taken in */
  double full_scale;            /* the sample magnitude of 0 dBFS */
  double level_accuracy_db;     /* NaN when unknown */
  int64_t time_ns;              /* time of the first sample, UTC nanoseconds */
  RfbenchCalibration calibration;
  RfbenchTimeSource time_source;
} RfbenchIqBlock;

typedef struct RfbenchIqV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits for the current settings, in any mode. */
  RfbenchStatus (*limits)(void *self, RfbenchIqLimits *limits, RfbenchError *error);
  /**
   * Applies the requested groups (see Settings above). The driver restarts a running stream itself when the device needs it, and
   * drops the samples taken before the change.
   */
  RfbenchStatus (*configure)(void *self, RfbenchIqSettings const *requested, RfbenchIqSettings *applied, RfbenchError *error);
  /** Starts streaming with the applied settings; first_sample starts at 0. Starting a running stream does nothing. */
  RfbenchStatus (*start)(void *self, RfbenchError *error);
  /**
   * Fills the block with the next samples as soon as at least one is there, up to capacity; it returns RFBENCH_ERROR_TIMEOUT when
   * none arrived within timeout_ns, and RFBENCH_ERROR_INVALID_ARGUMENT when the stream is not started.
   */
  RfbenchStatus (*read)(void *self, int64_t timeout_ns, RfbenchIqBlock *block, RfbenchError *error);
  /** Stops streaming; stopping a stopped stream does nothing. */
  void (*stop)(void *self);
} RfbenchIqV1;

/* ---- signal_source.v1: a CW output ---- */

#define RFBENCH_SIGNAL_SOURCE_V1 "signal_source.v1"

enum RfbenchSignalSourceField : uint64_t {
  RFBENCH_SOURCE_FREQUENCY = 1ULL << 0U,
  RFBENCH_SOURCE_LEVEL = 1ULL << 1U,
  RFBENCH_SOURCE_OUTPUT = 1ULL << 2U,
};
typedef enum RfbenchSignalSourceField RfbenchSignalSourceField;

typedef struct RfbenchSignalSourceSettings {
  uint32_t struct_size;
  bool output_on;
  uint8_t reserved0[3];
  uint64_t fields; /* RfbenchSignalSourceField bits */
  double frequency_hz;
  double level_dbm;
} RfbenchSignalSourceSettings;

typedef struct RfbenchSignalSourceLimits {
  uint32_t struct_size;
  uint32_t reserved0;
  uint64_t fields; /* the RfbenchSignalSourceField bits the device can set */
  RfbenchRange frequency_hz;
  RfbenchRange level_dbm;
} RfbenchSignalSourceLimits;

typedef struct RfbenchSignalSourceV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits. */
  RfbenchStatus (*limits)(void *self, RfbenchSignalSourceLimits *limits, RfbenchError *error);
  /** Applies the requested groups (see Settings above); the engine has checked the level against its safety limits. */
  RfbenchStatus (*configure)(void *self, RfbenchSignalSourceSettings const *requested, RfbenchSignalSourceSettings *applied, RfbenchError *error);
} RfbenchSignalSourceV1;

/* ---- device_settings.v1: settings outside the capabilities, described by the device ---- */

#define RFBENCH_DEVICE_SETTINGS_V1 "device_settings.v1"

enum RfbenchValueType : uint32_t {
  RFBENCH_VALUE_BOOL = 0,
  RFBENCH_VALUE_INTEGER = 1,
  RFBENCH_VALUE_NUMBER = 2,
  RFBENCH_VALUE_CHOICE = 3, /* one of the descriptor's choices */
  RFBENCH_VALUE_TEXT = 4,
};
typedef enum RfbenchValueType RfbenchValueType;

typedef struct RfbenchValue {
  uint32_t struct_size;
  RfbenchValueType type;
  int64_t integer;
  double number;
  bool boolean;
  char text[128]; /* the choice or the text */
  uint8_t reserved0[7];
} RfbenchValue;

enum RfbenchSettingFlags : uint32_t {
  RFBENCH_SETTING_READ_ONLY = 1U << 0U,
  RFBENCH_SETTING_OUTPUT = 1U << 1U, /* it can put power on a connector; the engine's safety limits apply */
};
typedef enum RfbenchSettingFlags RfbenchSettingFlags;

/* A setting's description; the strings are valid until the next describe call or close. */
typedef struct RfbenchSettingDescriptor {
  uint32_t struct_size;
  RfbenchValueType type;
  char const *name; /* "<driver>.<setting>", e.g. "tinysa.spur_removal" */
  char const *label;
  char const *help;
  char const *unit;           /* SI symbol, empty when none */
  RfbenchRange range;         /* for integer and number */
  char const *const *choices; /* for choice, ending with nullptr */
  uint32_t flags;             /* RfbenchSettingFlags */
  uint32_t reserved0;
} RfbenchSettingDescriptor;

typedef struct RfbenchDeviceSettingsV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /**
   * Returns the number of settings, and fills the description of setting index when descriptor is not nullptr; it returns UINT32_MAX
   * when it cannot describe them (the device is gone).
   */
  uint32_t (*describe)(void *self, uint32_t index, RfbenchSettingDescriptor *descriptor);
  /** Reads a setting; an unknown name is RFBENCH_ERROR_UNSUPPORTED. */
  RfbenchStatus (*get)(void *self, char const *name, RfbenchValue *value, RfbenchError *error);
  /** Sets a setting and fills applied with the value the device took; a value of another type is RFBENCH_ERROR_INVALID_ARGUMENT. */
  RfbenchStatus (*set)(void *self, char const *name, RfbenchValue const *value, RfbenchValue *applied, RfbenchError *error);
} RfbenchDeviceSettingsV1;

/* ---- The plugin ---- */

/* A plugin's description, owned by the plugin and valid until shutdown returns. */
typedef struct RfbenchPlugin {
  uint32_t struct_size; /* sizeof(RfbenchPlugin) as the plugin was compiled */
  uint32_t abi_version; /* RFBENCH_PLUGIN_ABI_VERSION */
  char const *name;     /* unique among the loaded plugins */
  char const *version;
  RfbenchDriver const *const *drivers; /* the drivers it contributes */
  uint32_t driver_count;
  uint32_t reserved0;
  /* called once before the engine exits, after every instrument is closed, or when the engine refuses this description; may be
   * nullptr */
  void (*shutdown)(void);
} RfbenchPlugin;

/*
 * Returns the plugin's description, or nullptr when the plugin cannot work here, after logging why through host; host is valid
 * during the call only.
 */
typedef RfbenchPlugin const *(*RfbenchPluginEntry)(RfbenchHost const *host);

/*
 * Defines the plugin's entry point, with its parameter named host; the function body follows and returns the plugin's
 * description. Built with RFBENCH_PLUGIN_BUILTIN=<name> the entry point is named for a built-in plugin, otherwise it is exported
 * from the module with the ABI version function.
 */
#ifdef RFBENCH_PLUGIN_BUILTIN
#define RFBENCH_PLUGIN_DEFINE_ENTRY                                                                                                                  \
  RFBENCH_PLUGIN_EXTERN_C RfbenchPlugin const *RFBENCH_BUILTIN_PLUGIN_ENTRY(RFBENCH_PLUGIN_BUILTIN)([[maybe_unused]] RfbenchHost const *host)
#else
#define RFBENCH_PLUGIN_DEFINE_ENTRY                                                                                                                  \
  RFBENCH_PLUGIN_EXTERN_C RFBENCH_PLUGIN_EXPORT uint32_t rfbench_plugin_abi_version(void) { return RFBENCH_PLUGIN_ABI_VERSION; }                     \
  RFBENCH_PLUGIN_EXTERN_C RFBENCH_PLUGIN_EXPORT RfbenchPlugin const *RFBENCH_PLUGIN_ENTRY_SYMBOL([[maybe_unused]] RfbenchHost const *host)
#endif

#endif
