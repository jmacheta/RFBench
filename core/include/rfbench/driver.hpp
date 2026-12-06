#ifndef RFBENCH_DRIVER_HPP
#define RFBENCH_DRIVER_HPP

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
 * Fills an error: each byte that is no part of a valid UTF-8 character becomes '?', the message is cut before the character that does
 * not fit, and it is NUL-terminated.
 *
 * @param error the error to fill
 * @param message the text for a person, e.g. raw bytes of a device
 * @param field the fields bit of the setting that failed, 0 when none
 */
inline void fill_error(RfbenchError &error, std::string_view message, std::uint64_t field = 0) noexcept {
  std::size_t size = 0;
  while(!message.empty()) {
    std::size_t const length = utf8_length(message);
    std::size_t const take = std::max<std::size_t>(length, 1);
    if(size + take >= sizeof(error.message)) {
      break;
    }
    if(length == 0) {
      error.message[size] = '?';
    } else {
      std::memcpy(error.message + size, message.data(), length);
    }
    size += take;
    message.remove_prefix(take);
  }
  error.message[size] = '\0';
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

// An instrument class: identity fills the structure (its strings stay valid until the next call), capability returns the table of a
// capability or nullptr, abort may come from any thread.
template <class T>
concept Instrument = requires(T &instrument, RfbenchIdentity &identity, std::string_view id) {
  { instrument.identity(identity) } -> std::same_as<Result>;
  { instrument.capability(id) } -> std::same_as<void const *>;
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
    .capability = [](void *self, char const *id) noexcept -> void const * {
      try {
        return static_cast<T *>(self)->capability(id);
      } catch(...) {
        return nullptr;
      }
    },
    .abort = [](void *self) noexcept { static_cast<T *>(self)->abort(); },
    .close = [](void *self) noexcept { delete static_cast<T *>(self); },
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

// The spectrum.v1 table of a class. Each function sees the structures in the driver's own layout, and its changes are copied back also when it
// fails.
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

// A class that offers device_settings.v1; the strings that describe fills stay valid until the next call of describe or close.
template <class T>
concept DeviceSettingsCapability = requires(T &settings, std::uint32_t index, RfbenchSettingDescriptor *descriptor, std::string_view name,
                                            RfbenchValue const &requested, RfbenchValue &value) {
  { settings.describe(index, descriptor) } -> std::same_as<std::uint32_t>;
  { settings.get(name, value) } -> std::same_as<Result>;
  { settings.set(name, requested, value) } -> std::same_as<Result>;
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
        RfbenchValue local = import_struct(*value);
        Result result = static_cast<T *>(self)->get(name, local);
        export_struct(local, *value);
        return result;
      });
    },
    .set = [](void *self, char const *name, RfbenchValue const *requested, RfbenchValue *applied, RfbenchError *error) noexcept -> RfbenchStatus {
      return guard(error, [&]() -> Result {
        RfbenchValue const request = import_struct(*requested);
        RfbenchValue local = import_struct(*applied);
        Result result = static_cast<T *>(self)->set(name, request, local);
        export_struct(local, *applied);
        return result;
      });
    },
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
 * Makes a choice or text value; a text that does not fit is cut.
 *
 * @param type RFBENCH_VALUE_CHOICE or RFBENCH_VALUE_TEXT
 * @param text the value
 *
 * @return the value structure
 */
[[nodiscard]] inline RfbenchValue text_value(RfbenchValueType type, std::string_view text) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = type;
  std::memcpy(value.text, text.data(), std::min(text.size(), sizeof(value.text) - 1));
  return value;
}

} // namespace rfbench::driver

#endif
