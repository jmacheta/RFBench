#ifndef RFBENCH_PLUGIN_H
#define RFBENCH_PLUGIN_H

/*
 * The C23 interface between the engine and its plugins; it compiles as C23 and as C++26. A plugin needs only this header.
 *
 * Revision: RFBENCH_PLUGIN_ABI_REVISION travels both ways, RfbenchHost.revision into the plugin and RfbenchPlugin.revision back. Until
 * the freeze, the engine refuses a plugin of another revision naming both revisions, and a plugin refuses a host of another revision
 * naming its own.
 * Structure sizes: every structure that starts with struct_size may grow within a revision by fields appended after its
 * last member, never into a reserved field; no structure has implicit padding (a test compiles this header with -Wpadded), so
 * every appended field changes the size. Reserved fields are zero. The caller sets struct_size to the size it was compiled with,
 * for input and output structures alike, and initializes an output structure before the call (doubles to NaN, everything else
 * to zero); the callee reads and writes only the fields both sizes cover, and leaves struct_size as it is. A capability's
 * function table and its settings grow the same way; a change in the meaning of anything published, or a new enumeration value
 * in a result, makes a new capability ID (spectrum.v2).
 * Unknown values: a request with a fields bit or an enumeration value the callee does not know fails with
 * RFBENCH_ERROR_UNSUPPORTED naming the field it concerns. An enumeration value in a result that the engine does not know is replaced by
 * the UNKNOWN member of that enumeration and logged once per instrument and field; the engine ignores result flags and mask bits it does
 * not know and treats a status it does not know as RFBENCH_ERROR_INTERNAL. A double the callee cannot fill is NaN.
 * Arrays of structures that can grow are arrays of pointers, never a T* indexed by sizeof.
 * Function pointers: none is nullptr unless its comment says so.
 * Targets: 64-bit only; the layouts above have no implicit padding there.
 * Flags: the engine refuses a plugin with a driver, and closes an instrument, whose flags it does not know.
 *
 * Settings: every capability's configure, and device_settings.v1 set, apply what is requested and fill applied with the settings
 * as the device has them now, also when they fail; a configure request with no fields only reads the settings back.
 * Actions: an operation that takes and returns no value (a zero, an autoset, a force trigger) is described among the device settings
 * with type RFBENCH_VALUE_ACTION and run through device_settings.v1 run; it changes what the device's readings and settings say.
 * Settings generations: an instrument's generation is 1 at open and grows with every configure or set that changes anything,
 * every RFBENCH_EVENT_SETTINGS_CHANGED and every mode switch; only equality is compared. A result reports the generation it was
 * taken in, the settings structures that have a settings_generation field report the current one, and the engine drops results
 * of another generation.
 * Modes: a device whose capabilities exclude each other (a generator mode and an analyzer mode) switches modes only in a
 * configure with fields or a set, and then raises RFBENCH_EVENT_MODE_CHANGED. limits works in every mode; any other function of a capability whose
 * mode is not active, a configure without fields included, fails with RFBENCH_ERROR_WRONG_MODE. The tables and the capability instances an
 * open instrument returns are valid until close.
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
 * Memory: the engine owns every buffer and output structure it passes; the memory of an RfbenchBuffer belongs to the engine and the driver
 * only writes into it; a string a driver returns is valid until the next call on that instrument, and the engine copies what it keeps.
 * Strings are NUL-terminated UTF-8.
 * Errors: a function that can fail returns RfbenchStatus and, on failure, fills the RfbenchError it gets, which is never nullptr. No function throws
 * or calls back into the engine other than through RfbenchHost.
 */

#include <stddef.h>
#include <stdint.h>

/* NOLINTBEGIN(modernize-use-using, performance-enum-size, cppcoreguidelines-use-enum-class): this is a C23 header and its typedefs and
 * fixed-width enum sizes are the ABI; the C++ style checks that want using-declarations or size changes are false positives here. */
static_assert(sizeof(void *) == 8, "plugins are built for 64-bit targets");

/*
 * The ABI revision, exchanged at the entry point; 0 until the freeze, when it grows and structures only get appended to.
 */
#define RFBENCH_PLUGIN_ABI_REVISION 0

#define RFBENCH_PLUGIN_CONCAT_TOKENS(a, b) a##b
#define RFBENCH_PLUGIN_CONCAT(a, b) RFBENCH_PLUGIN_CONCAT_TOKENS(a, b)
#define RFBENCH_PLUGIN_STRINGIFY_VALUE(x) #x
#define RFBENCH_PLUGIN_STRINGIFY(x) RFBENCH_PLUGIN_STRINGIFY_VALUE(x)

/* The entry point of a module, and of a built-in plugin named n; the revision is a field of the description, not of the name. */
#define RFBENCH_PLUGIN_ENTRY_SYMBOL rfbench_plugin_entry
#define RFBENCH_PLUGIN_ENTRY_NAME RFBENCH_PLUGIN_STRINGIFY(RFBENCH_PLUGIN_ENTRY_SYMBOL)
#define RFBENCH_BUILTIN_PLUGIN_ENTRY(n) RFBENCH_PLUGIN_CONCAT(RFBENCH_PLUGIN_CONCAT(RFBENCH_PLUGIN_ENTRY_SYMBOL, _), n)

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
  RFBENCH_ERROR_DISCONNECTED = 5,     /* the device is gone; every call fails it until the instrument is closed or reopened */
  RFBENCH_ERROR_IN_USE = 6,           /* the device is used by another program */
  RFBENCH_ERROR_DEVICE = 7,           /* the device reported an error, quoted in the message */
  RFBENCH_ERROR_INTERNAL = 8,         /* a fault of the driver */
  RFBENCH_ERROR_BUFFER_TOO_SMALL = 9, /* the result does not fit; the size it needs is filled in, and the result is kept */
  RFBENCH_ERROR_WRONG_MODE = 10,      /* the capability's mode is not active; a configure switches it */
  RFBENCH_ERROR_WRONG_STATE = 11,     /* the instrument's lifecycle state does not permit this call */
  RFBENCH_ERROR_BUSY = 12,            /* the instrument is closing right now; the caller may try again once it has closed */
};
typedef enum RfbenchStatus RfbenchStatus;

typedef struct RfbenchError {
  uint64_t field;      /* the fields bit of the setting that failed, 0 when none */
  char const *message; /* why the call failed, for a person; filled on every failure; the engine copies it before it calls again, and a
                        * driver must keep it valid at least until its next failing call on this thread */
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
  uint32_t revision; /* RFBENCH_PLUGIN_ABI_REVISION of the engine: a plugin whose entry point or open gets a host of another one refuses it */
  void *context;     /* passed back to every function below */
  void (*log)(void *context, RfbenchLogLevel level, char const *message);
  /**
   * Reports that something happened on the device by itself. capability_id and capability_index name the capability instance the event
   * concerns, or are nullptr and 0 when it concerns the whole instrument. nullptr in the plugin's and discover's host.
   */
  void (*event)(void *context, RfbenchEventKind kind, char const *capability_id, uint32_t capability_index, char const *message);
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

/* An instrument's identity; the strings and the list are valid until close. */
typedef struct RfbenchIdentity {
  uint32_t struct_size;
  uint32_t reserved0;
  char const *vendor;
  char const *model;
  char const *serial;
  char const *firmware;
  char const *options;
  char const *const *capabilities;        /* the capability class IDs it offers, ending with nullptr, e.g. {"spectrum.v1", nullptr} */
  char const *const *active_capabilities; /* those usable in the current mode, ending with nullptr; the same list without modes */
} RfbenchIdentity;

enum RfbenchInstrumentFlags : uint32_t {
  RFBENCH_INSTRUMENT_CONCURRENT_READ = 1U << 0U, /* read functions may run while a control call runs */
};
typedef enum RfbenchInstrumentFlags RfbenchInstrumentFlags;

enum RfbenchCapabilityFlags : uint32_t {
  RFBENCH_CAPABILITY_ACTIVE = 1U << 0U, /* usable in the current mode; a driver without modes sets it on every instance */
};
typedef enum RfbenchCapabilityFlags RfbenchCapabilityFlags;

/* One capability instance of an instrument: {id, index, name}, e.g. {"iq.v1", 1, "rx1"}. */
typedef struct RfbenchCapabilityInfo {
  uint32_t struct_size;
  uint32_t index;   /* the instance's number within its class, from 0; an instrument numbers the instances of one class without gaps */
  char const *id;   /* the capability class ID, "iq.v1", valid until close */
  char const *name; /* the instance's name for people, "rx1"; never empty, valid until close */
  uint32_t flags;   /* RfbenchCapabilityFlags */
  uint32_t reserved0;
} RfbenchCapabilityInfo;

/*
 * One capability instance as a call reaches it: self is the instance's own object and ops its function table
 * (RfbenchSpectrumV1 for "spectrum.v1", ...); the instance's functions receive that self, never the instrument's. Two instances of one
 * class share one table and differ in self. Both are nullptr for an instance the instrument does not have.
 */
typedef struct RfbenchCapability {
  void *self;
  void const *ops;
} RfbenchCapability;

/* The functions of an open instrument; self is the driver's instrument object. */
typedef struct RfbenchInstrumentOps {
  uint32_t struct_size;
  uint32_t flags; /* RfbenchInstrumentFlags */
  /** Fills the identity. */
  RfbenchStatus (*identity)(void *self, RfbenchIdentity *identity, RfbenchError *error);
  /** The number of capability instances, constant while the instrument is open. */
  uint32_t (*capability_count)(void *self);
  /** Fills the info of the instance with this number among capability_count; an index at or above the count is RFBENCH_ERROR_INVALID_ARGUMENT. */
  RfbenchStatus (*capability_info)(void *self, uint32_t index, RfbenchCapabilityInfo *info, RfbenchError *error);
  /**
   * Returns the instance with this number: its own self and its function table, valid until close; both are nullptr when the index
   * is at or above capability_count. The instance's self is what the functions of that table take.
   */
  RfbenchCapability (*capability_ops)(void *self, uint32_t index);
  /**
   * Makes the running call return RFBENCH_ERROR_ABORTED as soon as possible; see Threads above. It must not block: the engine calls it
   * from its own thread while another waits on the driver, and a blocking abort would stall the engine behind it.
   */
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
  /* reserved for running the driver in a separate process; the engine ignores it */
  RFBENCH_DRIVER_ISOLATE = 1U << 0U,
  RFBENCH_DRIVER_ONE_DEVICE_PER_PROCESS = 1U << 1U, /* reserved for one process per open instrument; the engine ignores it */
};
typedef enum RfbenchDriverFlags RfbenchDriverFlags;

typedef struct RfbenchDriver {
  uint32_t struct_size;
  uint32_t flags;   /* RfbenchDriverFlags */
  char const *name; /* unique among all drivers, the prefix of its addresses without ':', e.g. "tinysa"; owned by the plugin, valid while it
                       is loaded */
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
  RFBENCH_UNIT_UNKNOWN = 4, /* the driver returned a unit it does not know */
  RFBENCH_UNIT_W = 5,       /* linear watts, of a power reading */
};
typedef enum RfbenchLevelUnit RfbenchLevelUnit;

enum RfbenchCalibration : uint32_t {
  RFBENCH_CALIBRATION_INSTRUMENT = 0, /* calibrated by the instrument */
  RFBENCH_CALIBRATION_USER = 1,       /* corrected by a user calibration table */
  RFBENCH_CALIBRATION_RELATIVE = 2,   /* no absolute meaning */
  RFBENCH_CALIBRATION_UNKNOWN = 3,    /* the driver returned a state it does not know */
};
typedef enum RfbenchCalibration RfbenchCalibration;

enum RfbenchResultFlags : uint32_t {
  RFBENCH_RESULT_OVERLOAD = 1U << 0U, /* input overload */
  RFBENCH_RESULT_ADC_OVERRANGE = 1U << 1U,
  RFBENCH_RESULT_UNCALIBRATED = 1U << 2U, /* the instrument's own UNCAL indication */
  RFBENCH_RESULT_NOT_SETTLED = 1U << 3U,
  RFBENCH_RESULT_GAP = 1U << 4U,           /* data were lost before this result */
  RFBENCH_RESULT_NOT_TRIGGERED = 1U << 5U, /* a waveform segment taken without a trigger (AUTO mode) */
};
typedef enum RfbenchResultFlags RfbenchResultFlags;

enum RfbenchTimeSource : uint32_t {
  RFBENCH_TIME_UNKNOWN = 0,    /* the driver does not say where the time comes from */
  RFBENCH_TIME_HOST = 1,       /* the computer's clock when the data arrived */
  RFBENCH_TIME_INSTRUMENT = 2, /* the instrument's clock */
  RFBENCH_TIME_GNSS = 3,       /* a GPS/PPS-disciplined clock; reserved, no device has it yet */
};
typedef enum RfbenchTimeSource RfbenchTimeSource;

/* One point in time: nanoseconds UTC with a femtosecond fraction, for sample rates where a nanosecond is already too coarse. */
typedef struct RfbenchTimestamp {
  int64_t ns;      /* nanoseconds since the Unix epoch */
  uint32_t fs;     /* the fraction of the nanosecond in femtoseconds, 0 to 999999 */
  uint32_t source; /* RfbenchTimeSource */
} RfbenchTimestamp;

enum RfbenchFrequencyReference : uint32_t {
  RFBENCH_REFERENCE_INTERNAL = 0,
  RFBENCH_REFERENCE_EXTERNAL = 1,
  RFBENCH_REFERENCE_GNSS = 2,
  RFBENCH_REFERENCE_UNKNOWN = 3, /* the driver returned a reference it does not know */
};
typedef enum RfbenchFrequencyReference RfbenchFrequencyReference;

/* ---- Common trigger ---- */

enum RfbenchTriggerSource : uint32_t {
  RFBENCH_TRIGGER_SOURCE_CHANNEL = 0,  /* a channel of the instance: source_index numbers it */
  RFBENCH_TRIGGER_SOURCE_EXTERNAL = 1, /* an external trigger input: source_index numbers the input */
  RFBENCH_TRIGGER_SOURCE_IF_POWER = 2, /* the power of the signal at the IF or at the input, against level in dBm */
  RFBENCH_TRIGGER_SOURCE_VIDEO = 3,    /* the detected video of a sweep, against level in the trace's unit */
  RFBENCH_TRIGGER_SOURCE_LINE = 4,     /* the mains */
  RFBENCH_TRIGGER_SOURCE_TIME = 5,     /* a schedule: the first trigger at time, repeating every period_s */
  RFBENCH_TRIGGER_SOURCE_SOFTWARE = 6, /* an action forces it */
  RFBENCH_TRIGGER_SOURCE_UNKNOWN = 7,  /* the driver returned a source it does not know */
};
typedef enum RfbenchTriggerSource RfbenchTriggerSource;

enum RfbenchTriggerType : uint32_t {
  RFBENCH_TRIGGER_TYPE_EDGE = 0,        /* the only type any device implements today */
  RFBENCH_TRIGGER_TYPE_PULSE_WIDTH = 1, /* reserved: a device that does not have it refuses a request naming it with UNSUPPORTED */
  RFBENCH_TRIGGER_TYPE_RUNT = 2,        /* reserved, same rule */
  RFBENCH_TRIGGER_TYPE_WINDOW = 3,      /* reserved, same rule */
  RFBENCH_TRIGGER_TYPE_TIMEOUT = 4,     /* reserved, same rule */
  RFBENCH_TRIGGER_TYPE_PATTERN = 5,     /* reserved, same rule */
  RFBENCH_TRIGGER_TYPE_UNKNOWN = 6,     /* the driver returned a type it does not know */
};
typedef enum RfbenchTriggerType RfbenchTriggerType;

enum RfbenchWaveformSlope : uint32_t {
  RFBENCH_SLOPE_RISING = 0,
  RFBENCH_SLOPE_FALLING = 1,
  RFBENCH_SLOPE_EITHER = 2,
  RFBENCH_SLOPE_UNKNOWN = 3, /* the driver returned a slope it does not know */
};
typedef enum RfbenchWaveformSlope RfbenchWaveformSlope;

enum RfbenchTriggerMode : uint32_t {
  RFBENCH_TRIGGER_MODE_AUTO = 0,    /* take the record at holdoff also when the trigger never comes; a sweep's free run */
  RFBENCH_TRIGGER_MODE_NORMAL = 1,  /* acquire waits for the trigger */
  RFBENCH_TRIGGER_MODE_SINGLE = 2,  /* like normal, and one acquire disarms until arm again */
  RFBENCH_TRIGGER_MODE_UNKNOWN = 3, /* the driver returned a mode it does not know */
};
typedef enum RfbenchTriggerMode RfbenchTriggerMode;

/*
 * One trigger: the common request of spectrum.v1, waveform.v1 and the block mode of iq.v1. level is in the source's unit: the
 * source channel's for CHANNEL, dBm for IF_POWER, the trace's unit for VIDEO, V for EXTERNAL; NaN when the trigger is armed by an
 * action alone. position is the part of the record before the trigger point; a value below 0 or above 1, within the limits, asks
 * for a delay past the trigger. holdoff_s is the shortest time between two triggers, NaN for none. time and period_s serve
 * SOURCE_TIME only: the first trigger and its repeat, period_s NaN for one. type and slope name what does not exist yet: keep
 * them at their first member. A source or type the device does not have makes a request that changes it fail UNSUPPORTED naming
 * the field; the capability's limits say which sources it has as a mask of 1 << RfbenchTriggerSource.
 */
typedef struct RfbenchTrigger {
  uint32_t struct_size;
  RfbenchTriggerSource source;
  RfbenchTriggerType type;
  uint32_t source_index; /* the channel or external input the source names */
  RfbenchWaveformSlope slope;
  RfbenchTriggerMode mode;
  RfbenchTimestamp time; /* SOURCE_TIME: the first trigger */
  double level;
  double position;
  double holdoff_s;
  double period_s; /* SOURCE_TIME: the repeat, NaN for one */
} RfbenchTrigger;

/* The most trigger positions one iq.v1 block can report; the engine copies at most this many of a driver's list. */
#define RFBENCH_MAX_IQ_TRIGGERS 100

/* The sample formats of an RfbenchBuffer: complex and real, floating and integer. */
enum RfbenchSampleFormat : uint32_t {
  RFBENCH_SAMPLES_CF32 = 0,    /* interleaved float I, Q; 8 bytes per sample */
  RFBENCH_SAMPLES_CI16 = 1,    /* interleaved int16_t I, Q; 4 bytes per sample */
  RFBENCH_SAMPLES_CI8 = 2,     /* interleaved int8_t I, Q; 2 bytes per sample */
  RFBENCH_SAMPLES_F32 = 3,     /* float; 4 bytes per sample */
  RFBENCH_SAMPLES_I16 = 4,     /* int16_t; 2 bytes per sample */
  RFBENCH_SAMPLES_I8 = 5,      /* int8_t; 1 byte per sample */
  RFBENCH_SAMPLES_UNKNOWN = 6, /* the driver returned a format it does not know */
};
typedef enum RfbenchSampleFormat RfbenchSampleFormat;

/*
 * A block of memory the engine owns and the driver writes: capacity_bytes covers the whole block and channel c of the data starts at
 * data + c * channel_stride_bytes, with the samples of a channel following each other; channel_stride_bytes is 0 for a single channel.
 * The value of a raw sample s of an integer format is s * scale + offset; scale and offset are 1 and 0 for the float formats. The
 * engine sets data, capacity_bytes, channel_stride_bytes and the format it can read and the driver leaves them; the driver sets the
 * channels it filled, and with a future integer format also its scale and offset. A waveform's format comes from its applied settings,
 * an integer format included, and there this buffer's scale and offset stay 1 and 0: a waveform scales per channel, see
 * RfbenchWaveformChannel.
 */
typedef struct RfbenchBuffer {
  void *data;
  uint64_t capacity_bytes;
  uint32_t channels;             /* at least 1 */
  uint32_t format;               /* RfbenchSampleFormat */
  uint64_t channel_stride_bytes; /* the distance between the starts of two channels, 0 for a single channel */
  double scale;                  /* of the integer formats; 1 for the float ones */
  double offset;                 /* of the integer formats; 0 for the float ones */
} RfbenchBuffer;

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
  RFBENCH_DETECTOR_UNKNOWN = 9,   /* the driver returned a detector it does not know */
};
typedef enum RfbenchDetector RfbenchDetector;

enum RfbenchTraceMode : uint32_t {
  RFBENCH_TRACE_CLEAR_WRITE = 0,
  RFBENCH_TRACE_MAX_HOLD = 1,
  RFBENCH_TRACE_MIN_HOLD = 2,
  RFBENCH_TRACE_AVERAGE = 3,
  RFBENCH_TRACE_UNKNOWN = 4, /* the driver returned a mode it does not know */
};
typedef enum RfbenchTraceMode RfbenchTraceMode;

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
  RFBENCH_SPECTRUM_TRIGGER = 1ULL << 11U,    /* trigger, the common RfbenchTrigger */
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
  double input_impedance_ohm;
  double external_reference_hz;
  RfbenchDetector detector;
  RfbenchTraceMode trace_mode;
  uint32_t average_count;
  RfbenchFrequencyReference frequency_reference;
  bool rbw_auto;
  bool vbw_auto;
  bool attenuation_auto;
  bool sweep_time_auto;
  bool preamp;
  uint8_t reserved0[3];
  RfbenchTrigger trigger;       /* the sweep's trigger; a free-running sweep keeps mode AUTO and no other field */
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
  uint32_t triggers;             /* bit 1 << RfbenchTriggerSource for each source it has */
  uint32_t frequency_references; /* bit 1 << RfbenchFrequencyReference for each reference it has */
  RfbenchRange sweep_time_s;
  RfbenchRange average_count;
  uint32_t const *points_values; /* the point counts it has when they are discrete, ascending, valid until the next limits call; else nullptr */
  uint32_t points_value_count;
  RfbenchLevelUnit unit; /* the unit of the trace's levels; dBm when left 0 */
} RfbenchSpectrumLimits;

typedef struct RfbenchTrace {
  uint32_t struct_size;
  uint32_t points; /* points written, equally spaced from start_hz to stop_hz; the points needed with BUFFER_TOO_SMALL */
  uint32_t flags;  /* RfbenchResultFlags */
  uint32_t reserved0;
  /* The engine's buffer, of the F32 format, holding two channels: the levels, and space for the negative peaks of AUTO_PEAK.
   * The driver sets channels to 1 when it did not write the second channel. */
  RfbenchBuffer levels;
  double start_hz;
  double stop_hz;
  double level_accuracy_db; /* the device's specified level accuracy for these settings, NaN when unknown */
  RfbenchTimestamp start;   /* the time of the first point */
  RfbenchTimestamp end;     /* the time just after the last point */
  RfbenchLevelUnit unit;
  RfbenchCalibration calibration;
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
   * until average_count sweeps are in). With a span of 0 the points are equally spaced in time from start to end. It
   * returns RFBENCH_ERROR_TIMEOUT when that trace is not complete after timeout_ns, and the next call continues it; it returns
   * RFBENCH_ERROR_BUFFER_TOO_SMALL with points set when the trace has more points than the levels buffer holds per channel, and the
   * next call delivers that trace. With
   * AUTO_PEAK, the peaks go to the first channel of levels and the negative peaks to its second, with channels left at 2; a driver
   * without negative peaks sets channels to 1.
   */
  RfbenchStatus (*acquire)(void *self, int64_t timeout_ns, RfbenchTrace *trace, RfbenchSpectrumSettings *applied, RfbenchError *error);
  /**
   * Starts the sweep; starting a running sweep does nothing. Only a driver whose acquire starts a sweep whose healthy start outlives
   * an engine acquire slice has it: the engine then calls start as a call of its own, timed with a call's budget, before the first
   * acquire after open and after every configure or settings read (any of which may have stopped the sweep). A driver that stops the
   * sweep elsewhere restarts it inside acquire, and acquire therefore starts a stopped sweep in every case. nullptr when acquire
   * starts the sweep itself and needs no more room for it.
   */
  RfbenchStatus (*start)(void *self, RfbenchError *error);
  /**
   * Stops a spectrum's stream when the engine's mode switch leaves the class unpolled; stopping a stream that does not run does
   * nothing. The engine sets it for the spectrum it derives from an IQ stream, whose acquire starts that stream; a native driver
   * whose sweep the instrument's mode halts on its own leaves it nullptr.
   */
  void (*stop)(void *self);
} RfbenchSpectrumV1;

/* ---- iq.v1: complex samples at a center frequency ---- */

#define RFBENCH_IQ_V1 "iq.v1"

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
  uint64_t read_block_samples;      /* the samples per channel a read delivers best at once (the library's block, a transfer's worth); the
                                     * engine sizes its buffers to a multiple of it; 0 when any size is as good */
} RfbenchIqLimits;

/* One input channel of an iq.v1 block: the channel's own scale for a device whose channels differ. */
typedef struct RfbenchIqChannel {
  uint32_t struct_size;
  uint32_t reserved0;
  double full_scale; /* the raw sample magnitude of 0 dBFS of this channel */
} RfbenchIqChannel;

typedef struct RfbenchIqBlock {
  uint32_t struct_size;
  uint32_t count; /* samples written, of the format of the buffer */
  uint32_t flags; /* RfbenchResultFlags */
  uint32_t reserved0;
  /* The engine's buffer, of the applied format the engine has set; the driver writes its samples and the channels it filled. */
  RfbenchBuffer samples;
  /* index of the first sample since start, counted on across restarts inside configure; a jump shows lost samples */
  uint64_t first_sample;
  uint64_t settings_generation; /* the settings generation (see Settings above) every sample of the block was taken in */
  double full_scale;            /* the raw sample magnitude of 0 dBFS; of every channel when channels_info is nullptr, else of channel 0 */
  double level_accuracy_db;     /* NaN when unknown */
  RfbenchTimestamp time;        /* the time of the first sample */
  RfbenchCalibration calibration;
  uint32_t reserved1;
  /* exactly samples.channels entries, the number the host reads, valid until the driver's next call; nullptr when every channel shares full_scale. */
  RfbenchIqChannel const *const *channels_info;
  /* trigger_count entries, the index within this block of the sample each trigger fired on, ascending, valid until the driver's
   * next call; the engine copies at most RFBENCH_MAX_IQ_TRIGGERS of them into the result. nullptr and 0 when the block carries none. */
  uint64_t const *trigger_samples;
  uint32_t trigger_count;
  uint32_t reserved2;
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
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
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

/* ---- waveform.v1: triggered records of many channels at once (an oscilloscope) ---- */

#define RFBENCH_WAVEFORM_V1 "waveform.v1"

/* The waveform trigger is the common RfbenchTrigger (see Common trigger above): its source is normally a channel, with
 * source_index the channel's number below channel_count. */

/* One input channel of a waveform instance and how its samples become values: value = raw * scale + offset, in unit.
 * scale and offset are 1 and 0 for a float format that already carries the unit; they are the probe attenuation and the
 * position of a scope's input stage. */
typedef struct RfbenchWaveformChannel {
  uint32_t struct_size;
  uint32_t reserved0;
  char const *name; /* the channel's name for people, "CH1"; a driver's string is valid until the next call on this instrument */
  char const *unit; /* SI symbol of the values, "V"; empty when none */
  double scale;
  double offset;
} RfbenchWaveformChannel;

enum RfbenchWaveformField : uint64_t {
  RFBENCH_WAVEFORM_CHANNELS = 1ULL << 0U,    /* channel_count and channels */
  RFBENCH_WAVEFORM_SAMPLE_RATE = 1ULL << 1U, /* sample_rate_hz, of every channel at once */
  RFBENCH_WAVEFORM_RECORD = 1ULL << 2U,      /* record_samples */
  RFBENCH_WAVEFORM_FORMAT = 1ULL << 3U,      /* format */
  RFBENCH_WAVEFORM_TRIGGER = 1ULL << 4U,     /* trigger */
  RFBENCH_WAVEFORM_SEGMENTS = 1ULL << 5U,    /* segments per acquire (FastFrame) */
};
typedef enum RfbenchWaveformField RfbenchWaveformField;

typedef struct RfbenchWaveformSettings {
  uint32_t struct_size;
  uint32_t channel_count; /* the channels to acquire: the bits set in enabled_channels */
  uint64_t fields;        /* RfbenchWaveformField bits */
  /* With CHANNELS: the inputs to acquire, bit i for the instance's input i (below the limits' channels). 0 means the first
   * channel_count inputs; a channel_count that is not its popcount, or a bit at or above the limits' channels, is INVALID_ARGUMENT. */
  uint64_t enabled_channels;
  RfbenchSampleFormat format;
  uint32_t segments;       /* segments one acquire delivers, at least 1 */
  uint64_t record_samples; /* samples per channel and segment */
  double sample_rate_hz;
  /* With CHANNELS in a request: channel_count entries, the ones to change; an entry left nullptr stays as it is.
   * In applied: the driver's array of channel_count entries, valid until the next call on this instrument. */
  RfbenchWaveformChannel const *const *channels;
  RfbenchTrigger trigger;       /* the record's trigger, the common structure; the source is usually a channel */
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
} RfbenchWaveformSettings;

typedef struct RfbenchWaveformLimits {
  uint32_t struct_size;
  uint32_t channels;        /* the input channels the instance has, at least 1 */
  uint64_t fields;          /* the RfbenchWaveformField bits the device can set */
  uint32_t formats;         /* bit 1 << RfbenchSampleFormat for each format it delivers */
  uint32_t slopes;          /* bit 1 << RfbenchWaveformSlope for each slope it has */
  uint32_t trigger_modes;   /* bit 1 << RfbenchTriggerMode for each mode it has */
  uint32_t trigger_sources; /* bit 1 << RfbenchTriggerSource for each source it has */
  RfbenchRange sample_rate_hz;
  RfbenchRange record_samples;
  RfbenchRange segments;
  RfbenchRange trigger_level; /* in the unit set on the source channel */
  RfbenchRange position;
  RfbenchRange holdoff_s;
} RfbenchWaveformLimits;

typedef struct RfbenchWaveformBlock {
  uint32_t struct_size;
  uint32_t channels; /* channels the driver filled */
  uint32_t segments; /* segments the driver filled, at most the applied settings' segments */
  uint32_t flags;    /* RfbenchResultFlags of the whole record */
  uint64_t samples;  /* samples written per channel of a segment */
  /* The engine's buffer, laid out for the record of the applied settings: channel c of segment s starts at
   * data + c * channel_stride_bytes + s * segment_stride_bytes. The engine sets data, capacity_bytes, channels, format,
   * channel_stride_bytes and segment_stride_bytes from those settings and the driver leaves them; the driver writes its
   * samples and sets the block's channels and segments to what it filled. The engine's scale and offset stay 1 and 0:
   * a waveform scales per channel, see RfbenchWaveformChannel. */
  RfbenchBuffer data;
  uint64_t segment_stride_bytes;                     /* the distance between the same channel of two segments; 0 when segments is 1 */
  RfbenchWaveformChannel const *const *channel_info; /* channels entries as the driver has them, valid until the next call */
  /* channels entries: the input channel each position of the block holds, per the applied settings' enabled_channels;
   * nullptr when the position is the input's number. */
  uint32_t const *channel_of_position;
  RfbenchTimestamp const *segment_times; /* segments entries: the time of each segment's trigger point, the driver's, until its next call */
  /* segments entries: RfbenchResultFlags of each segment (RFBENCH_RESULT_NOT_TRIGGERED for an AUTO segment);
   * nullptr when no segment has anything to report. */
  uint32_t const *segment_flags;
  double x_origin_s;            /* seconds from the first sample of a segment to its trigger: −position × record / sample rate */
  double x_increment_s;         /* seconds between two samples of one channel: 1 / sample_rate */
  uint64_t settings_generation; /* the settings generation every sample of the record was taken in */
} RfbenchWaveformBlock;

typedef struct RfbenchWaveformV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits for the current settings, in any mode. */
  RfbenchStatus (*limits)(void *self, RfbenchWaveformLimits *limits, RfbenchError *error);
  /** Applies the requested groups (see Settings above); a request that includes TRIGGER restarts the arming. */
  RfbenchStatus (*configure)(void *self, RfbenchWaveformSettings const *requested, RfbenchWaveformSettings *applied, RfbenchError *error);
  /** Arms the trigger: the next acquire waits for it per the trigger settings; arming again re-arms a SINGLE that fired. */
  RfbenchStatus (*arm)(void *self, RfbenchError *error);
  /**
   * Delivers one record of the applied settings: the segments, each taken around its trigger (AUTO takes a forced segment at
   * holdoff when the trigger does not come), and the settings it was taken with. It returns RFBENCH_ERROR_TIMEOUT when no
   * complete record is there within timeout_ns and the next call continues it, RFBENCH_ERROR_BUFFER_TOO_SMALL when the buffer
   * holds less than the record — applied says with what settings, and a next call with a buffer for their channels × segments ×
   * record_samples × the format's bytes delivers that record — and RFBENCH_ERROR_INVALID_ARGUMENT when a SINGLE is not armed.
   */
  RfbenchStatus (*acquire)(void *self, int64_t timeout_ns, RfbenchWaveformBlock *block, RfbenchWaveformSettings *applied, RfbenchError *error);
} RfbenchWaveformV1;

/* ---- power_sensor.v1: an absolute power reading at a frequency ---- */

#define RFBENCH_POWER_SENSOR_V1 "power_sensor.v1"

enum RfbenchPowerSensorField : uint64_t {
  RFBENCH_POWER_FREQUENCY = 1ULL << 0U, /* frequency_hz: the sensor applies its cal factor for it */
  RFBENCH_POWER_AVERAGING = 1ULL << 1U, /* averaging_count */
  RFBENCH_POWER_UNIT = 1ULL << 2U,      /* unit: dBm or W */
};
typedef enum RfbenchPowerSensorField RfbenchPowerSensorField;

typedef struct RfbenchPowerSensorSettings {
  uint32_t struct_size;
  RfbenchLevelUnit unit; /* RFBENCH_UNIT_DBM or RFBENCH_UNIT_W */
  uint64_t fields;       /* RfbenchPowerSensorField bits */
  double frequency_hz;
  uint32_t averaging_count; /* readings folded into one, at least 1 */
  uint32_t reserved0;
  double zero_offset_db;        /* what the zero action stored; 0 when the sensor is not zeroed */
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
} RfbenchPowerSensorSettings;

typedef struct RfbenchPowerSensorLimits {
  uint32_t struct_size;
  uint32_t reserved0;
  uint64_t fields; /* the RfbenchPowerSensorField bits the device can set */
  RfbenchRange frequency_hz;
  RfbenchRange level_dbm; /* the measurable range */
  RfbenchRange averaging_count;
  double calibration_uncertainty_db; /* the cal factor's uncertainty at the set frequency, NaN when unknown */
} RfbenchPowerSensorLimits;

typedef struct RfbenchPowerReading {
  uint32_t struct_size;
  uint32_t flags; /* RfbenchResultFlags */
  double value;   /* per unit: dBm or watts */
  RfbenchLevelUnit unit;
  RfbenchCalibration calibration;
  RfbenchTimestamp time; /* when the reading was taken */
  double accuracy_db;    /* NaN when unknown */
  uint64_t settings_generation;
} RfbenchPowerReading;

typedef struct RfbenchPowerSensorV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits. */
  RfbenchStatus (*limits)(void *self, RfbenchPowerSensorLimits *limits, RfbenchError *error);
  /** Applies the requested groups (see Settings above). */
  RfbenchStatus (*configure)(void *self, RfbenchPowerSensorSettings const *requested, RfbenchPowerSensorSettings *applied, RfbenchError *error);
  /**
   * One reading of the averaged power; it returns RFBENCH_ERROR_TIMEOUT when the sensor delivers none within timeout_ns.
   * Zeroing and calibrating are actions, run through the instrument's device_settings.v1.
   */
  RfbenchStatus (*read)(void *self, int64_t timeout_ns, RfbenchPowerReading *reading, RfbenchPowerSensorSettings *applied, RfbenchError *error);
} RfbenchPowerSensorV1;

/* ---- s_parameters.v1: complex S-parameters over a frequency sweep (a VNA) ---- */

#define RFBENCH_S_PARAMETERS_V1 "s_parameters.v1"

/* The bit of S<receive><drive> in a parameter mask, for ports 1 to 4: S21, port 1 driving and port 2 receiving, is RFBENCH_S_PARAMETER(2, 1). */
#define RFBENCH_S_PARAMETER(receive, drive) (1U << ((((unsigned)(receive)) - 1U) * 4U + (((unsigned)(drive)) - 1U)))

enum RfbenchSParametersField : uint64_t {
  RFBENCH_S_PARAMETERS_FREQUENCY = 1ULL << 0U, /* start_hz and stop_hz */
  RFBENCH_S_PARAMETERS_POINTS = 1ULL << 1U,
  RFBENCH_S_PARAMETERS_IF_BANDWIDTH = 1ULL << 2U,
  /* stimulus_level_dbm: what a driving port puts on its connector while a sweep runs; the engine's safety limit applies */
  RFBENCH_S_PARAMETERS_STIMULUS_LEVEL = 1ULL << 3U,
  RFBENCH_S_PARAMETERS_PARAMETERS = 1ULL << 4U, /* parameters */
  RFBENCH_S_PARAMETERS_AVERAGING = 1ULL << 5U,  /* average_count */
};
typedef enum RfbenchSParametersField RfbenchSParametersField;

typedef struct RfbenchSParametersSettings {
  uint32_t struct_size;
  uint32_t points; /* points per parameter, equally spaced from start_hz to stop_hz */
  uint64_t fields; /* RfbenchSParametersField bits */
  double start_hz;
  double stop_hz;
  double if_bandwidth_hz;
  double stimulus_level_dbm;
  uint32_t parameters;          /* the RFBENCH_S_PARAMETER bits one sweep measures, at least one */
  uint32_t average_count;       /* sweeps averaged into one result, at least 1 */
  uint64_t settings_generation; /* in applied settings only: the current settings generation */
} RfbenchSParametersSettings;

typedef struct RfbenchSParametersLimits {
  uint32_t struct_size;
  uint32_t ports;      /* the instance's test ports, 1 to 4 */
  uint64_t fields;     /* the RfbenchSParametersField bits the device can set */
  uint32_t parameters; /* the RFBENCH_S_PARAMETER bits it can measure */
  uint32_t reserved0;
  RfbenchRange frequency_hz;
  RfbenchRange points;
  RfbenchRange if_bandwidth_hz;
  RfbenchRange stimulus_level_dbm;
  RfbenchRange average_count;
  double reference_impedance_ohm; /* the impedance the parameters are normalized to */
} RfbenchSParametersLimits;

typedef struct RfbenchSParametersSweep {
  uint32_t struct_size;
  uint32_t points;     /* points written per parameter; the points needed with BUFFER_TOO_SMALL */
  uint32_t parameters; /* the RFBENCH_S_PARAMETER bits the data holds */
  uint32_t flags;      /* RfbenchResultFlags */
  /* The engine's buffer, of the CF32 format: channel c holds the parameter of the c-th lowest bit of parameters, as linear complex
   * values, one per point. The engine sets data, capacity_bytes, channel_stride_bytes and the format from the applied settings and the
   * driver leaves them; the driver sets channels to the parameters it wrote. */
  RfbenchBuffer data;
  double start_hz;
  double stop_hz;
  double reference_impedance_ohm;
  RfbenchTimestamp start;         /* the time the sweep started */
  RfbenchTimestamp end;           /* the time just after its last point */
  RfbenchCalibration calibration; /* INSTRUMENT for the device's factory correction, USER for a calibration the user made on it */
  uint32_t reserved0;
  uint64_t settings_generation; /* the settings generation the sweep was taken in */
} RfbenchSParametersSweep;

typedef struct RfbenchSParametersV1 {
  uint32_t struct_size;
  uint32_t reserved0;
  /** Fills the limits for the current settings, in any mode. */
  RfbenchStatus (*limits)(void *self, RfbenchSParametersLimits *limits, RfbenchError *error);
  /**
   * Applies the requested groups (see Settings above); the engine has checked the stimulus level against its safety limits. A configure
   * that enters the VNA mode starts its stimulus at the applied level, which the engine checks as well.
   */
  RfbenchStatus (*configure)(void *self, RfbenchSParametersSettings const *requested, RfbenchSParametersSettings *applied, RfbenchError *error);
  /**
   * Delivers one sweep not delivered before, taken entirely in the current settings generation (average_count sweeps averaged), and
   * the settings it was taken with. It returns RFBENCH_ERROR_TIMEOUT when the sweep is not complete after timeout_ns, and the next call
   * continues it; it returns RFBENCH_ERROR_BUFFER_TOO_SMALL with points set when the buffer holds less than the sweep's parameters ×
   * points, and the next call delivers that sweep.
   */
  RfbenchStatus (*acquire)(void *self, int64_t timeout_ns, RfbenchSParametersSweep *sweep, RfbenchSParametersSettings *applied, RfbenchError *error);
} RfbenchSParametersV1;

/* ---- device_settings.v1: settings outside the capabilities, described by the device ---- */

#define RFBENCH_DEVICE_SETTINGS_V1 "device_settings.v1"

enum RfbenchValueType : uint32_t {
  RFBENCH_VALUE_BOOL = 0,
  RFBENCH_VALUE_INTEGER = 1,
  RFBENCH_VALUE_NUMBER = 2,
  RFBENCH_VALUE_CHOICE = 3, /* one of the descriptor's choices */
  RFBENCH_VALUE_TEXT = 4,
  RFBENCH_VALUE_UNKNOWN = 5, /* the driver returned a type it does not know */
  RFBENCH_VALUE_ACTION = 6,  /* an operation with no value: run it with run, never set it */
};
typedef enum RfbenchValueType RfbenchValueType;

typedef struct RfbenchValue {
  uint32_t struct_size;
  RfbenchValueType type;
  int64_t integer;
  double number;
  bool boolean;
  uint8_t reserved0[7];
  /* the choice or the text; nullptr when the type carries none. In a request the caller's string, read during the call; in a reply the
   * driver's string, valid until the next call on this instrument. */
  char const *text;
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
  /** Sets a setting and fills applied with the value the device took; a value whose type is not the setting's, an unknown type included,
   * is RFBENCH_ERROR_INVALID_ARGUMENT — the general UNKNOWN_ENUM rule's UNSUPPORTED does not reach here. Setting one described as
   * RFBENCH_VALUE_ACTION is RFBENCH_ERROR_UNSUPPORTED. */
  RfbenchStatus (*set)(void *self, char const *name, RfbenchValue const *value, RfbenchValue *applied, RfbenchError *error);
  /**
   * Runs the named action ("zero", "autoset", "force_trigger"), as pressing the device's button does, and changes what its readings
   * and settings say from now on; a change starts a new settings generation. An unknown name is RFBENCH_ERROR_UNSUPPORTED. Actions
   * are described among the settings with type RFBENCH_VALUE_ACTION. It may be nullptr for an instrument that has no actions.
   */
  RfbenchStatus (*run)(void *self, char const *name, RfbenchError *error);
} RfbenchDeviceSettingsV1;

/* ---- The plugin ---- */

/* A plugin's description, owned by the plugin and valid until shutdown returns. */
typedef struct RfbenchPlugin {
  uint32_t struct_size; /* sizeof(RfbenchPlugin) as the plugin was compiled */
  uint32_t revision;    /* RFBENCH_PLUGIN_ABI_REVISION the plugin was built for; the engine refuses another one */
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
 * during the call only. A plugin checks host->revision first: a host of another revision it cannot serve means nullptr and a logged
 * reason.
 */
typedef RfbenchPlugin const *(*RfbenchPluginEntry)(RfbenchHost const *host);

/*
 * Defines the plugin's entry point, with its parameter named host; the function body follows and returns the plugin's
 * description. Built with RFBENCH_PLUGIN_BUILTIN=<name> the entry point is named for a built-in plugin, otherwise it is exported
 * from the module.
 */
#ifdef RFBENCH_PLUGIN_BUILTIN
#define RFBENCH_PLUGIN_DEFINE_ENTRY                                                                                                                  \
  RFBENCH_PLUGIN_EXTERN_C RfbenchPlugin const *RFBENCH_BUILTIN_PLUGIN_ENTRY(RFBENCH_PLUGIN_BUILTIN)([[maybe_unused]] RfbenchHost const *host)
#else
#define RFBENCH_PLUGIN_DEFINE_ENTRY                                                                                                                  \
  RFBENCH_PLUGIN_EXTERN_C RFBENCH_PLUGIN_EXPORT RfbenchPlugin const *RFBENCH_PLUGIN_ENTRY_SYMBOL([[maybe_unused]] RfbenchHost const *host)
#endif

/* The smallest RfbenchHost struct_size whose revision, respectively log, an entry point may read. */
#define RFBENCH_PLUGIN_HOST_HAS_REVISION (offsetof(RfbenchHost, revision) + sizeof(((RfbenchHost *)0)->revision))
#define RFBENCH_PLUGIN_HOST_HAS_LOG (offsetof(RfbenchHost, log) + sizeof(((RfbenchHost *)0)->log))

/*
 * The check an entry point does first: a host of another revision, one whose struct_size does not even cover the revision, or
 * none gets a logged reason when logging is reachable, and no description. The body of RFBENCH_PLUGIN_DEFINE_ENTRY starts with it.
 */
#define RFBENCH_PLUGIN_CHECK_HOST(host)                                                                                                              \
  do {                                                                                                                                               \
    RfbenchHost const *const rfbench_checked_host_ = (host);                                                                                         \
    bool const rfbench_host_covers_ = rfbench_checked_host_ != nullptr && rfbench_checked_host_->struct_size >= RFBENCH_PLUGIN_HOST_HAS_REVISION;    \
    if(!rfbench_host_covers_ || rfbench_checked_host_->revision != RFBENCH_PLUGIN_ABI_REVISION) {                                                    \
      if(rfbench_checked_host_ != nullptr && rfbench_checked_host_->struct_size >= RFBENCH_PLUGIN_HOST_HAS_LOG &&                                    \
         rfbench_checked_host_->log != nullptr) {                                                                                                    \
        rfbench_checked_host_->log(rfbench_checked_host_->context, RFBENCH_LOG_ERROR,                                                                \
                                   "this plugin is built for plugin ABI revision " RFBENCH_PLUGIN_STRINGIFY(RFBENCH_PLUGIN_ABI_REVISION));           \
      }                                                                                                                                              \
      return nullptr;                                                                                                                                \
    }                                                                                                                                                \
  } while(false)

/* NOLINTEND(modernize-use-using, performance-enum-size, cppcoreguidelines-use-enum-class) */

#endif
