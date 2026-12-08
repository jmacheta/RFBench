#ifndef RFBENCH_DRIVER_HPP
#define RFBENCH_DRIVER_HPP

#include <algorithm>
#include <atomic>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "rfbench/plugin.h"

// The driver author's side of the plugin interface, header-only: a driver is a C++ class, and the tables below turn it into the C tables of
// plugin.h. Every function of the class reports failure as a Result; an exception that escapes it becomes RFBENCH_ERROR_INTERNAL.

namespace rfbench::driver {

// Why a call failed: the status, the text for a person and the fields bit of the setting that failed (0 when none).
struct Failure {
  RfbenchStatus status;
  std::string message;
  std::uint64_t field = 0;
};

using Result = std::expected<void, Failure>;

template <class T> using Outcome = std::expected<T, Failure>;

/**
 * Makes the failure value that a driver function returns.
 *
 * @param status the status, not RFBENCH_OK
 * @param message the text for a person
 * @param field the fields bit of the setting that failed, 0 when none
 *
 * @return the failure
 */
[[nodiscard]] inline std::unexpected<Failure> fail(RfbenchStatus status, std::string message, std::uint64_t field = 0) {
  return std::unexpected{Failure{.status = status, .message = std::move(message), .field = field}};
}

/**
 * Measures the UTF-8 character at the start of a text.
 *
 * @param text the text, not empty
 *
 * @return its length in bytes, or 0 when the text starts with no valid character (a stray byte, an overlong form, a surrogate, a NUL)
 */
[[nodiscard]] constexpr std::size_t utf8_length(std::string_view text) noexcept {
  auto const byte = [&](std::size_t index) { return static_cast<unsigned char>(text[index]); };
  unsigned char const lead = byte(0);
  std::size_t length = 0;
  char32_t code = 0;
  char32_t smallest = 0; // the smallest code point that needs this length
  if(lead < 0x80U) {
    return lead == 0 ? 0 : 1;
  }
  if(lead >= 0xC2U && lead <= 0xDFU) {
    length = 2;
    code = lead & 0x1FU;
    smallest = 0x80;
  } else if(lead >= 0xE0U && lead <= 0xEFU) {
    length = 3;
    code = lead & 0x0FU;
    smallest = 0x800;
  } else if(lead >= 0xF0U && lead <= 0xF4U) {
    length = 4;
    code = lead & 0x07U;
    smallest = 0x10000;
  } else {
    return 0;
  }
  if(text.size() < length) {
    return 0;
  }
  for(std::size_t index = 1; index < length; ++index) {
    if((byte(index) & 0xC0U) != 0x80U) {
      return 0;
    }
    code = (code << 6U) | (byte(index) & 0x3FU);
  }
  bool const surrogate = code >= 0xD800 && code <= 0xDFFF;
  return code < smallest || code > 0x10FFFF || surrogate ? 0 : length;
}

/**
 * The error text of this thread, kept until the next fill_error; the engine reads the message before it calls again.
 *
 * @return the thread's error message buffer
 */
[[nodiscard]] inline std::string &error_text() {
  thread_local std::string text;
  return text;
}

/**
 * Fills an error: each byte that is no part of a valid UTF-8 character becomes '?'; the message lives until the next fill_error on
 * this thread.
 *
 * @param error the error to fill
 * @param message the text for a person, e.g. raw bytes of a device
 * @param field the fields bit of the setting that failed, 0 when none
 */
inline void fill_error(RfbenchError &error, std::string_view message, std::uint64_t field = 0) noexcept {
  std::string &text = error_text();
  try {
    text.clear();
    while(!message.empty()) {
      std::size_t const length = utf8_length(message);
      if(length == 0) {
        text.push_back('?');
        message.remove_prefix(1);
      } else {
        text.append(message, 0, length);
        message.remove_prefix(length);
      }
    }
  } catch(...) { // out of memory: the status and the field still carry the failure
    text.clear();
  }
  error.message = text.c_str();
  error.field = field;
}

/**
 * Copies a structure of the caller into the driver's own layout: the fields both struct_size values cover are copied, the others are
 * zero, and struct_size is the driver's.
 *
 * @param caller the caller's structure
 *
 * @return the driver's view of it
 */
template <class T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] T import_struct(T const &caller) noexcept {
  T local{};
  std::memcpy(&local, &caller, std::min<std::size_t>(caller.struct_size, sizeof(T)));
  local.struct_size = sizeof(T);
  return local;
}

/**
 * Copies the driver's structure back: only the fields both struct_size values cover, and the caller's struct_size stays.
 *
 * @param local the driver's structure
 * @param caller the caller's structure
 */
template <class T>
  requires std::is_trivially_copyable_v<T>
void export_struct(T const &local, T &caller) noexcept {
  std::uint32_t const size = caller.struct_size;
  std::memcpy(&caller, &local, std::min<std::size_t>(size, sizeof(T)));
  caller.struct_size = size;
}

/**
 * Tells how many samples of one channel fit in a buffer the engine passed.
 *
 * @param buffer the buffer
 * @param sample_bytes the size of one sample of the buffer's format
 *
 * @return the number of samples per channel
 */
[[nodiscard]] constexpr std::uint64_t buffer_capacity(RfbenchBuffer const &buffer, std::uint64_t sample_bytes) noexcept {
  return buffer.channels > 1 ? buffer.channel_stride_bytes / sample_bytes
                             : buffer.capacity_bytes / (sample_bytes * (buffer.channels == 0 ? 1 : buffer.channels));
}

/**
 * Points at the samples of one channel of a buffer, typed.
 *
 * @param buffer the buffer
 * @param channel the channel's number, below its channels
 *
 * @return the first sample
 */
template <class T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] constexpr T *buffer_channel(RfbenchBuffer &buffer, std::uint32_t channel) noexcept {
  return reinterpret_cast<T *>(static_cast<std::byte *>(buffer.data) + (channel == 0 ? 0 : buffer.channel_stride_bytes * channel));
}

/**
 * Points at the samples of one channel of a buffer, typed, read-only.
 *
 * @param buffer the buffer
 * @param channel the channel's number, below its channels
 *
 * @return the first sample
 */
template <class T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] constexpr T const *buffer_channel(RfbenchBuffer const &buffer, std::uint32_t channel) noexcept {
  return reinterpret_cast<T const *>(static_cast<std::byte const *>(buffer.data) + (channel == 0 ? 0 : buffer.channel_stride_bytes * channel));
}

/**
 * Runs a driver function that may fail or throw and turns its outcome into a status: nothing escapes.
 *
 * @param error the error to fill on failure
 * @param call a function without parameters that returns a Result
 *
 * @return RFBENCH_OK, the failure's status, or RFBENCH_ERROR_INTERNAL for an exception
 */
template <class Call> [[nodiscard]] RfbenchStatus guard(RfbenchError *error, Call &&call) noexcept {
  try {
    Result const result = std::forward<Call>(call)();
    if(result.has_value()) {
      return RFBENCH_OK;
    }
    fill_error(*error, result.error().message, result.error().field);
    return result.error().status;
  } catch(std::exception const &exception) {
    fill_error(*error, exception.what());
  } catch(...) {
    fill_error(*error, "unknown exception");
  }
  return RFBENCH_ERROR_INTERNAL;
}

// Lets abort, which may come from any thread at any time, end the control call that runs and no other: a call is a Call object, and abort
// marks the call that runs at that moment. An abort that arrives while no call runs is ignored, and one that arrives while a call runs is
// never lost, also when the call has just begun or is about to end; one that comes late cannot touch the next call. The engine may call
// abort again while the call runs, which changes nothing.
class AbortGate {
public:
  // One control call: its constructor starts it, its destructor ends it.
  class Call {
  public:
    /**
     * Starts a call.
     *
     * @param gate the instrument's gate, which must outlive the call
     */
    explicit Call(AbortGate &gate) noexcept;
    Call(Call const &) = delete;
    Call &operator=(Call const &) = delete;

    /** Ends the call. */
    ~Call();

  private:
    AbortGate &gate;
  };

  /** Ends the call that runs, if any: its aborted() is true from now on. Any thread may call it. */
  void abort() noexcept;

  /**
   * Tells whether the call that runs was aborted; only the control thread asks, inside a call.
   *
   * @return true when abort marked this call
   */
  [[nodiscard]] bool aborted() const noexcept;

private:
  std::uint64_t last_id = 0;                 // control thread only
  std::atomic<std::uint64_t> running = 0;    // the ID of the call that runs, 0 when none
  std::atomic<std::uint64_t> aborted_id = 0; // the ID of the last call that abort marked
};

inline AbortGate::Call::Call(AbortGate &gate) noexcept : gate{gate} { gate.running = ++gate.last_id; }

inline AbortGate::Call::~Call() { gate.running = 0; }

inline void AbortGate::abort() noexcept {
  if(std::uint64_t const id = running; id != 0) {
    aborted_id = id;
  }
}

inline bool AbortGate::aborted() const noexcept {
  std::uint64_t const id = running;
  return id != 0 && aborted_id == id;
}

// An instrument class: identity fills the structure (its strings stay valid until close), capability_count and capability_info
// enumerate the capability instances (their names stay valid until close), capability_ops returns an instance's own self with its
// table (valid until close; both nullptr for an index the instrument does not have), abort may come from any thread. An instance's
// self is the object whose class implements the capability; the class tables below cast it back.
template <class T>
concept Instrument = requires(T &instrument, RfbenchIdentity &identity, RfbenchCapabilityInfo &info, std::uint32_t index) {
  { instrument.identity(identity) } -> std::same_as<Result>;
  { instrument.capability_count() } -> std::same_as<std::uint32_t>;
  { instrument.capability_info(index, info) } -> std::same_as<Result>;
  { instrument.capability_ops(index) } -> std::same_as<RfbenchCapability>;
  { instrument.abort() } -> std::same_as<void>;
};

// An instrument class with outputs: outputs_off switches them all off.
template <class T>
concept HasOutputs = requires(T &instrument) {
  { instrument.outputs_off() } -> std::same_as<Result>;
};

// The instrument table of a class, whose objects are created with new and deleted by close; outputs_off is nullptr unless the class has it.
template <Instrument T, std::uint32_t Flags = 0>
inline constexpr RfbenchInstrumentOps instrument_ops{
    .struct_size = sizeof(RfbenchInstrumentOps),
    .flags = Flags,
    .identity = [](void *self, RfbenchIdentity *identity, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchIdentity local = import_struct(*identity);
        Result result = static_cast<T *>(self)->identity(local);
        export_struct(local, *identity);
        return result;
      });
    },
    .capability_count = [](void *self) noexcept -> std::uint32_t {
      try {
        return static_cast<T *>(self)->capability_count();
      } catch(...) { // a C caller must not see an exception
        return 0;
      }
    },
    .capability_info = [](void *self, std::uint32_t index, RfbenchCapabilityInfo *info, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchCapabilityInfo local = import_struct(*info);
        Result result = static_cast<T *>(self)->capability_info(index, local);
        export_struct(local, *info);
        return result;
      });
    },
    .capability_ops = [](void *self, std::uint32_t index) noexcept -> RfbenchCapability {
      try {
        return static_cast<T *>(self)->capability_ops(index);
      } catch(...) {
        return {};
      }
    },
    .abort =
        [](void *self) noexcept {
          try {
            static_cast<T *>(self)->abort();
          } catch(...) { // a C caller must not see an exception, and abort has no way to report one
          }
        },
    .close =
        [](void *self) noexcept {
          try {
            delete static_cast<T *>(self);
          } catch(...) { // a C caller must not see an exception, and close has no way to report one
          }
        },
    .outputs_off = []() -> decltype(RfbenchInstrumentOps::outputs_off) {
      if constexpr(HasOutputs<T>) {
        return [](void *self, RfbenchError *error) noexcept -> RfbenchStatus {
          return guard(error, [&] { return static_cast<T *>(self)->outputs_off(); });
        };
      } else {
        return nullptr;
      }
    }(),
};

// A class that offers spectrum.v1.
template <class T>
concept SpectrumCapability = requires(T &spectrum, RfbenchSpectrumLimits &limits, RfbenchSpectrumSettings const &requested,
                                      RfbenchSpectrumSettings &applied, RfbenchTrace &trace, std::int64_t timeout_ns) {
  { spectrum.limits(limits) } -> std::same_as<Result>;
  { spectrum.configure(requested, applied) } -> std::same_as<Result>;
  { spectrum.acquire(timeout_ns, trace, applied) } -> std::same_as<Result>;
};

// A spectrum whose acquire starts a sweep that needs more room at its start than an engine acquire slice. The methods are named
// apart from iq.v1's start and stop because one class may serve both capabilities, as the RSA does.
template <class T>
concept SpectrumHasStart = requires(T &spectrum) {
  { spectrum.start_spectrum() } -> std::same_as<Result>;
};

// A spectrum that started a driver stream of its own inside acquire; stop_spectrum gives it back.
template <class T>
concept SpectrumHasStop = requires(T &spectrum) {
  { spectrum.stop_spectrum() } -> std::same_as<void>;
};

// The spectrum.v1 table of a class. Each function sees the structures in the driver's own layout, and its changes are copied back also when it
// fails. start and stop are nullptr for a class without them.
template <SpectrumCapability T>
inline constexpr RfbenchSpectrumV1 spectrum_v1{
    .struct_size = sizeof(RfbenchSpectrumV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchSpectrumLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSpectrumLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchSpectrumSettings const *requested, RfbenchSpectrumSettings *applied,
                    RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSpectrumSettings const request = import_struct(*requested);
        RfbenchSpectrumSettings local = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(request, local);
        export_struct(local, *applied);
        return result;
      });
    },
    .acquire = [](void *self, std::int64_t timeout_ns, RfbenchTrace *trace, RfbenchSpectrumSettings *applied,
                  RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchTrace local_trace = import_struct(*trace);
        RfbenchSpectrumSettings local_applied = import_struct(*applied);
        Result result = static_cast<T *>(self)->acquire(timeout_ns, local_trace, local_applied);
        export_struct(local_trace, *trace);
        export_struct(local_applied, *applied);
        return result;
      });
    },
    .start = []() -> decltype(RfbenchSpectrumV1::start) {
      if constexpr(SpectrumHasStart<T>) {
        return [](void *self, RfbenchError *error) noexcept -> RfbenchStatus {
          return guard(error, [&] { return static_cast<T *>(self)->start_spectrum(); });
        };
      } else {
        return nullptr;
      }
    }(),
    .stop = []() -> decltype(RfbenchSpectrumV1::stop) {
      if constexpr(SpectrumHasStop<T>) {
        return [](void *self) noexcept {
          try {
            static_cast<T *>(self)->stop_spectrum();
          } catch(...) { // a C caller must not see an exception, and stop has no way to report one
          }
        };
      } else {
        return nullptr;
      }
    }(),
};

// A class that offers iq.v1; stop never fails.
template <class T>
concept IqCapability = requires(T &iq, RfbenchIqLimits &limits, RfbenchIqSettings const &requested, RfbenchIqSettings &applied, RfbenchIqBlock &block,
                                std::int64_t timeout_ns) {
  { iq.limits(limits) } -> std::same_as<Result>;
  { iq.configure(requested, applied) } -> std::same_as<Result>;
  { iq.start() } -> std::same_as<Result>;
  { iq.read(timeout_ns, block) } -> std::same_as<Result>;
  { iq.stop() } -> std::same_as<void>;
};

// The iq.v1 table of a class, in the same way as spectrum_v1.
template <IqCapability T>
inline constexpr RfbenchIqV1 iq_v1{
    .struct_size = sizeof(RfbenchIqV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchIqLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchIqLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchIqSettings const *requested, RfbenchIqSettings *applied, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchIqSettings const request = import_struct(*requested);
        RfbenchIqSettings local = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(request, local);
        export_struct(local, *applied);
        return result;
      });
    },
    .start = [](void *self, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result { return static_cast<T *>(self)->start(); });
    },
    .read = [](void *self, std::int64_t timeout_ns, RfbenchIqBlock *block, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchIqBlock local = import_struct(*block);
        Result result = static_cast<T *>(self)->read(timeout_ns, local);
        export_struct(local, *block);
        return result;
      });
    },
    .stop =
        [](void *self) noexcept {
          try {
            static_cast<T *>(self)->stop();
          } catch(...) { // a C caller must not see an exception, and stop has no way to report one
          }
        },
};

// A class that offers signal_source.v1.
template <class T>
concept SignalSourceCapability =
    requires(T &source, RfbenchSignalSourceLimits &limits, RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
      { source.limits(limits) } -> std::same_as<Result>;
      { source.configure(requested, applied) } -> std::same_as<Result>;
    };

// The signal_source.v1 table of a class, in the same way as spectrum_v1.
template <SignalSourceCapability T>
inline constexpr RfbenchSignalSourceV1 signal_source_v1{
    .struct_size = sizeof(RfbenchSignalSourceV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchSignalSourceLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSignalSourceLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchSignalSourceSettings const *requested, RfbenchSignalSourceSettings *applied,
                    RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSignalSourceSettings const request = import_struct(*requested);
        RfbenchSignalSourceSettings local = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(request, local);
        export_struct(local, *applied);
        return result;
      });
    },
};

// A class that offers waveform.v1.
template <class T>
concept WaveformCapability = requires(T &waveform, RfbenchWaveformLimits &limits, RfbenchWaveformSettings const &requested,
                                      RfbenchWaveformSettings &applied, RfbenchWaveformBlock &block, std::int64_t timeout_ns) {
  { waveform.limits(limits) } -> std::same_as<Result>;
  { waveform.configure(requested, applied) } -> std::same_as<Result>;
  { waveform.arm() } -> std::same_as<Result>;
  { waveform.acquire(timeout_ns, block, applied) } -> std::same_as<Result>;
};

// The waveform.v1 table of a class, in the same way as spectrum_v1.
template <WaveformCapability T>
inline constexpr RfbenchWaveformV1 waveform_v1{
    .struct_size = sizeof(RfbenchWaveformV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchWaveformLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchWaveformLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchWaveformSettings const *requested, RfbenchWaveformSettings *applied,
                    RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchWaveformSettings const request = import_struct(*requested);
        RfbenchWaveformSettings local = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(request, local);
        export_struct(local, *applied);
        return result;
      });
    },
    .arm = [](void *self, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result { return static_cast<T *>(self)->arm(); });
    },
    .acquire = [](void *self, std::int64_t timeout_ns, RfbenchWaveformBlock *block, RfbenchWaveformSettings *applied,
                  RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchWaveformBlock local_block = import_struct(*block);
        RfbenchWaveformSettings local_applied = import_struct(*applied);
        Result result = static_cast<T *>(self)->acquire(timeout_ns, local_block, local_applied);
        export_struct(local_block, *block);
        export_struct(local_applied, *applied);
        return result;
      });
    },
};

// A class that offers power_sensor.v1.
template <class T>
concept PowerSensorCapability = requires(T &sensor, RfbenchPowerSensorLimits &limits, RfbenchPowerSensorSettings const &requested,
                                         RfbenchPowerSensorSettings &applied, RfbenchPowerReading &reading, std::int64_t timeout_ns) {
  { sensor.limits(limits) } -> std::same_as<Result>;
  { sensor.configure(requested, applied) } -> std::same_as<Result>;
  { sensor.read(timeout_ns, reading, applied) } -> std::same_as<Result>;
};

// The power_sensor.v1 table of a class, in the same way as spectrum_v1.
template <PowerSensorCapability T>
inline constexpr RfbenchPowerSensorV1 power_sensor_v1{
    .struct_size = sizeof(RfbenchPowerSensorV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchPowerSensorLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchPowerSensorLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchPowerSensorSettings const *requested, RfbenchPowerSensorSettings *applied,
                    RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchPowerSensorSettings const request = import_struct(*requested);
        RfbenchPowerSensorSettings local = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(request, local);
        export_struct(local, *applied);
        return result;
      });
    },
    .read = [](void *self, std::int64_t timeout_ns, RfbenchPowerReading *reading, RfbenchPowerSensorSettings *applied,
               RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchPowerReading local_reading = import_struct(*reading);
        RfbenchPowerSensorSettings local_applied = import_struct(*applied);
        Result result = static_cast<T *>(self)->read(timeout_ns, local_reading, local_applied);
        export_struct(local_reading, *reading);
        export_struct(local_applied, *applied);
        return result;
      });
    },
};

// A class that offers s_parameters.v1.
template <class T>
concept SParametersCapability = requires(T &vna, RfbenchSParametersLimits &limits, RfbenchSParametersSettings const &requested,
                                         RfbenchSParametersSettings &applied, RfbenchSParametersSweep &sweep, std::int64_t timeout_ns) {
  { vna.limits(limits) } -> std::same_as<Result>;
  { vna.configure(requested, applied) } -> std::same_as<Result>;
  { vna.acquire(timeout_ns, sweep, applied) } -> std::same_as<Result>;
};

// The s_parameters.v1 table of a class, in the same way as spectrum_v1.
template <SParametersCapability T>
inline constexpr RfbenchSParametersV1 s_parameters_v1{
    .struct_size = sizeof(RfbenchSParametersV1),
    .reserved0 = 0,
    .limits = [](void *self, RfbenchSParametersLimits *limits, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSParametersLimits local = import_struct(*limits);
        Result result = static_cast<T *>(self)->limits(local);
        export_struct(local, *limits);
        return result;
      });
    },
    .configure = [](void *self, RfbenchSParametersSettings const *requested, RfbenchSParametersSettings *applied,
                    RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSParametersSettings const local_requested = import_struct(*requested);
        RfbenchSParametersSettings local_applied = import_struct(*applied);
        Result result = static_cast<T *>(self)->configure(local_requested, local_applied);
        export_struct(local_applied, *applied);
        return result;
      });
    },
    .acquire = [](void *self, std::int64_t timeout_ns, RfbenchSParametersSweep *sweep, RfbenchSParametersSettings *applied,
                  RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchSParametersSweep local_sweep = import_struct(*sweep);
        RfbenchSParametersSettings local_applied = import_struct(*applied);
        Result result = static_cast<T *>(self)->acquire(timeout_ns, local_sweep, local_applied);
        export_struct(local_sweep, *sweep);
        export_struct(local_applied, *applied);
        return result;
      });
    },
};

// The texts a driver returns in the values of one call, kept until the next call on the instrument; the tables below clear the member
// named value_text of a settings class before every get and set.
class ValueText {
public:
  /**
   * Copies a text and points at the copy, which stays valid until the next clear.
   *
   * @param text the choice or the text
   *
   * @return the pointer, NUL-terminated
   */
  [[nodiscard]] char const *store(std::string_view text);

  /** Drops the copies. */
  void clear() noexcept;

private:
  std::deque<std::string> texts; // a deque: a stored pointer stays valid while more texts arrive
};

inline char const *ValueText::store(std::string_view text) {
  texts.emplace_back(text);
  return texts.back().c_str();
}

inline void ValueText::clear() noexcept { texts.clear(); }

// A settings class that keeps its value texts in a member the tables clear.
template <class T>
concept HasValueText = requires(T &settings) {
  { settings.value_text } -> std::same_as<ValueText &>;
};

// A class that offers device_settings.v1; the strings that describe fills stay valid until the next call of describe or close.
template <class T>
concept DeviceSettingsCapability = requires(T &settings, std::uint32_t index, RfbenchSettingDescriptor *descriptor, std::string_view name,
                                            RfbenchValue const &requested, RfbenchValue &value) {
  { settings.describe(index, descriptor) } -> std::same_as<std::uint32_t>;
  { settings.get(name, value) } -> std::same_as<Result>;
  { settings.set(name, requested, value) } -> std::same_as<Result>;
};

// A device_settings class that also has actions; the table below leaves run nullptr for one that does not.
template <class T>
concept HasActions = requires(T &settings, std::string_view name) {
  { settings.run(name) } -> std::same_as<Result>;
};

// The device_settings.v1 table of a class, in the same way as spectrum_v1.
template <DeviceSettingsCapability T>
inline constexpr RfbenchDeviceSettingsV1 device_settings_v1{
    .struct_size = sizeof(RfbenchDeviceSettingsV1),
    .reserved0 = 0,
    .describe = [](void *self, std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept -> std::uint32_t {
      try {
        if(descriptor == nullptr) {
          return static_cast<T *>(self)->describe(index, nullptr);
        }
        RfbenchSettingDescriptor local = import_struct(*descriptor);
        std::uint32_t const count = static_cast<T *>(self)->describe(index, &local);
        export_struct(local, *descriptor);
        return count;
      } catch(...) { // a C caller must not see an exception
        return UINT32_MAX;
      }
    },
    .get = [](void *self, char const *name, RfbenchValue *value, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        if constexpr(HasValueText<T>) {
          static_cast<T *>(self)->value_text.clear(); // the texts of the call before this one may go
        }
        RfbenchValue local = import_struct(*value);
        Result result = static_cast<T *>(self)->get(name, local);
        export_struct(local, *value);
        return result;
      });
    },
    .set = [](void *self, char const *name, RfbenchValue const *requested, RfbenchValue *applied, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchValue request_source = import_struct(*requested); // only the fields both sizes cover, never past the caller's structure
        std::string request_text; // keeps a request text that points into the instrument's own arena across its clearing
        if constexpr(HasValueText<T>) {
          if(request_source.text != nullptr) {
            request_text.assign(request_source.text);
          }
          static_cast<T *>(self)->value_text.clear();
          if(request_source.text != nullptr) {
            request_source.text = request_text.c_str();
          }
        }
        RfbenchValue const request = request_source;
        RfbenchValue local = import_struct(*applied);
        Result result = static_cast<T *>(self)->set(name, request, local);
        export_struct(local, *applied);
        return result;
      });
    },
    .run = []() -> decltype(RfbenchDeviceSettingsV1::run) {
      if constexpr(HasActions<T>) {
        return [](void *self, char const *name, RfbenchError *error) noexcept -> RfbenchStatus {
          return guard(error, [&] { return static_cast<T *>(self)->run(name); });
        };
      } else {
        return nullptr;
      }
    }(),
};

/**
 * Makes a boolean value.
 *
 * @param boolean the value
 *
 * @return the value structure
 */
[[nodiscard]] inline RfbenchValue bool_value(bool boolean) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = RFBENCH_VALUE_BOOL;
  value.boolean = boolean;
  return value;
}

/**
 * Makes an integer value.
 *
 * @param integer the value
 *
 * @return the value structure
 */
[[nodiscard]] inline RfbenchValue integer_value(std::int64_t integer) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = RFBENCH_VALUE_INTEGER;
  value.integer = integer;
  return value;
}

/**
 * Makes a number value.
 *
 * @param number the value
 *
 * @return the value structure
 */
[[nodiscard]] inline RfbenchValue number_value(double number) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = RFBENCH_VALUE_NUMBER;
  value.number = number;
  return value;
}

/**
 * Makes a choice or text value that points at the given NUL-terminated string, which must outlive every use of the value: a static
 * text or one the caller keeps.
 *
 * @param type RFBENCH_VALUE_CHOICE or RFBENCH_VALUE_TEXT
 * @param text the value
 *
 * @return the value structure
 */
[[nodiscard]] inline RfbenchValue text_value(RfbenchValueType type, char const *text) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = type;
  value.text = text;
  return value;
}

/**
 * Tells whether two values carry the same content: equal types, and the member of that type equal; texts are compared as text, so a
 * nullptr and an empty text are the same, and pointers that differ may carry the same value.
 *
 * @param first one value
 * @param second the other
 *
 * @return whether they carry the same content
 */
[[nodiscard]] inline bool value_equals(RfbenchValue const &first, RfbenchValue const &second) noexcept {
  if(first.type != second.type) {
    return false;
  }
  switch(first.type) {
  case RFBENCH_VALUE_BOOL:
    return first.boolean == second.boolean;
  case RFBENCH_VALUE_INTEGER:
    return first.integer == second.integer;
  case RFBENCH_VALUE_NUMBER:
    return first.number == second.number || (std::isnan(first.number) && std::isnan(second.number)); // two unknowns are the same value
  case RFBENCH_VALUE_CHOICE:
  case RFBENCH_VALUE_TEXT: {
    std::string_view const a{first.text == nullptr ? "" : first.text};
    std::string_view const b{second.text == nullptr ? "" : second.text};
    return a == b;
  }
  case RFBENCH_VALUE_UNKNOWN:
  case RFBENCH_VALUE_ACTION:
    return true; // neither carries a value to compare
  }
  return true;
}

} // namespace rfbench::driver

#endif
