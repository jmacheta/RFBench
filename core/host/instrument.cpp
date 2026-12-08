#include "rfbench/instrument.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <span>
#include <tuple>
#include <utility>

#include "rfbench/derived_spectrum.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/log.hpp"
#include "rfbench/plugins.hpp"

namespace rfbench {

namespace {

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr RfbenchRange nan_range{.min = nan, .max = nan};
constexpr std::uint32_t default_points = 1001;
constexpr std::size_t max_sweep_bytes = static_cast<std::size_t>(1U) << 30U; // the largest sweep the engine takes into a block of its own
constexpr std::uint32_t max_points = 1U << 24U;                              // what a driver may ask for with BUFFER_TOO_SMALL

// The fields of the C tables this core calls: a table's struct_size must cover them.
constexpr std::size_t known_ops_size = offsetof(RfbenchInstrumentOps, close) + sizeof(RfbenchInstrumentOps::close);
constexpr std::size_t known_spectrum_size = offsetof(RfbenchSpectrumV1, acquire) + sizeof(RfbenchSpectrumV1::acquire);
constexpr std::size_t spectrum_start_size = offsetof(RfbenchSpectrumV1, start) + sizeof(RfbenchSpectrumV1::start);
constexpr std::size_t spectrum_stop_size = offsetof(RfbenchSpectrumV1, stop) + sizeof(RfbenchSpectrumV1::stop);
constexpr std::size_t known_iq_size = offsetof(RfbenchIqV1, stop) + sizeof(RfbenchIqV1::stop);
constexpr std::size_t known_settings_size = offsetof(RfbenchDeviceSettingsV1, set) + sizeof(RfbenchDeviceSettingsV1::set);
constexpr std::size_t known_source_size = offsetof(RfbenchSignalSourceV1, configure) + sizeof(RfbenchSignalSourceV1::configure);
constexpr std::size_t known_waveform_size = offsetof(RfbenchWaveformV1, acquire) + sizeof(RfbenchWaveformV1::acquire);
constexpr std::size_t known_power_size = offsetof(RfbenchPowerSensorV1, read) + sizeof(RfbenchPowerSensorV1::read);
constexpr std::size_t known_s_parameters_size = offsetof(RfbenchSParametersV1, acquire) + sizeof(RfbenchSParametersV1::acquire);
constexpr std::size_t device_run_size = offsetof(RfbenchDeviceSettingsV1, run) + sizeof(RfbenchDeviceSettingsV1::run);
constexpr std::size_t outputs_off_size = offsetof(RfbenchInstrumentOps, outputs_off) + sizeof(RfbenchInstrumentOps::outputs_off);

// The highest enumeration value of each kind that this core knows; a result above it becomes the UNKNOWN member.
constexpr std::uint32_t highest_detector = RFBENCH_DETECTOR_AUTO_PEAK;
constexpr std::uint32_t highest_trace_mode = RFBENCH_TRACE_AVERAGE;
constexpr std::uint32_t highest_trigger_source = RFBENCH_TRIGGER_SOURCE_SOFTWARE;
constexpr std::uint32_t highest_trigger_type = RFBENCH_TRIGGER_TYPE_EDGE;
constexpr std::uint32_t highest_frequency_reference = RFBENCH_REFERENCE_GNSS;
constexpr std::uint32_t highest_level_unit = RFBENCH_UNIT_W;
constexpr std::uint32_t highest_calibration = RFBENCH_CALIBRATION_RELATIVE;
constexpr std::uint32_t highest_sample_format = RFBENCH_SAMPLES_I8;
constexpr std::uint32_t highest_value_type = RFBENCH_VALUE_ACTION;
constexpr std::uint32_t highest_time_source = RFBENCH_TIME_GNSS;
constexpr std::uint32_t highest_slope = RFBENCH_SLOPE_EITHER;
constexpr std::uint32_t highest_trigger_mode = RFBENCH_TRIGGER_MODE_SINGLE;

/**
 * Makes an Error of a failed call. A status this core does not know is RFBENCH_ERROR_INTERNAL.
 *
 * @param status what the driver returned
 * @param error what it filled
 *
 * @return the error
 */
[[nodiscard]] Error make_error(RfbenchStatus status, RfbenchError const &error) {
  std::int64_t const raw =
      static_cast<std::int64_t>(status); // widened first: a C enum's value from a foreign driver can be outside its enumerators, of either sign
  RfbenchStatus const known = raw < RFBENCH_OK || raw > RFBENCH_ERROR_BUSY ? RFBENCH_ERROR_INTERNAL : status;
  return {.status = known, .field = error.field, .message = error.message == nullptr ? std::string{} : std::string{error.message}};
}

/**
 * Makes an Error of a fault of the driver.
 *
 * @param message what is wrong
 *
 * @return the error with RFBENCH_ERROR_INTERNAL
 */
[[nodiscard]] Error internal_error(std::string message) { return {.status = RFBENCH_ERROR_INTERNAL, .field = 0, .message = std::move(message)}; }

/**
 * Multiplies two counts, refusing the wrap.
 *
 * @param a one factor
 * @param b the other factor
 * @param out the product, 0 when the multiplication refuses
 *
 * @return true when the product fits
 */
[[nodiscard]] constexpr bool ckd_mul(std::size_t a, std::size_t b, std::size_t &out) noexcept {
  if(a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
    out = 0;
    return false;
  }
  out = a * b;
  return true;
}

/**
 * Frees a block of storage the engine allocated itself, with the alignment it was made with.
 *
 * @param context unused
 * @param memory the block
 */
void free_owned_block(void *context, std::byte *memory) noexcept {
  std::ignore = context;
  ::operator delete(memory, std::align_val_t{64});
}

/**
 * Takes a block of memory that frees itself when its owner lets go; what Spectrum::acquire uses when its caller has no BufferPool.
 *
 * @param bytes the size of the block
 *
 * @return the block, aligned like the blocks of a BufferPool
 */
[[nodiscard]] ResultBlock own_block(std::size_t bytes) {
  return {static_cast<std::byte *>(::operator new(bytes, std::align_val_t{64})), bytes, &free_owned_block};
}

/**
 * Calls a driver function and turns a failure into an Error.
 *
 * @param call a function that takes the RfbenchError to fill and returns the status
 *
 * @return nothing, or the error
 */
template <class Call> [[nodiscard]] std::expected<void, Error> checked(Call &&call) {
  RfbenchError error{};
  RfbenchStatus const status = std::forward<Call>(call)(&error);
  if(status == RFBENCH_OK) {
    return {};
  }
  return std::unexpected{make_error(status, error)};
}

/**
 * Copies a string of a driver.
 *
 * @param text the string, or nullptr
 *
 * @return the copy, empty for nullptr
 */
[[nodiscard]] std::string copy(char const *text) { return text == nullptr ? std::string{} : std::string{text}; }

/**
 * Copies a list of strings that ends with nullptr.
 *
 * @param list the list, or nullptr
 *
 * @return the copy
 */
[[nodiscard]] std::vector<std::string> copy_list(char const *const *list) {
  std::vector<std::string> copied;
  for(; list != nullptr && *list != nullptr; ++list) {
    copied.emplace_back(*list);
  }
  return copied;
}

/**
 * Maps an enumeration value of a result that this core does not know to the UNKNOWN member and logs it once per instrument and
 * field.
 *
 * @param value the value the driver returned
 * @param highest_known the highest value of this enumeration this core knows
 * @param unknown the UNKNOWN member to map to
 * @param enums the instrument's log of values already reported
 * @param address the instrument's address, for the message
 * @param field the result field the value came from, for the message
 *
 * @return value as an enumeration, or unknown
 */
template <class E>
[[nodiscard]] E sanitize(std::uint32_t value, std::uint32_t highest_known, E unknown, EnumLog &enums, std::string_view address,
                         std::string_view field) {
  if(value <= highest_known) {
    return static_cast<E>(value);
  }
  bool first = false;
  {
    std::scoped_lock const lock{enums.mutex};
    first = enums.seen.insert(std::string{field}).second;
  }
  if(first) {
    log(RFBENCH_LOG_WARNING, std::string{address} + ": " + std::string{field} + ": the driver returned the unknown value " + std::to_string(value) +
                                 ", mapped to UNKNOWN");
  }
  return unknown;
}

/**
 * Sanitizes the time source of a timestamp in place.
 *
 * @param time the timestamp a driver filled
 * @param enums the instrument's enum log
 * @param address the instrument's address
 * @param field the result field the timestamp came from
 */
void sanitize_timestamp_source(RfbenchTimestamp &time, EnumLog &enums, std::string_view address, std::string_view field) {
  time.source = sanitize(time.source, highest_time_source, RFBENCH_TIME_UNKNOWN, enums, address, field);
}

/**
 * Sanitizes the enumeration members of a common RfbenchTrigger in place.
 *
 * @param trigger the trigger a driver filled
 * @param enums the instrument's enum log
 * @param address the instrument's address
 * @param field the name of the field, for the log
 */
void sanitize_trigger(RfbenchTrigger &trigger, EnumLog &enums, std::string_view address, std::string_view field) {
  auto const member = [&](std::string_view name) { return std::string{field} + "." + std::string{name}; };
  trigger.source = sanitize(trigger.source, highest_trigger_source, RFBENCH_TRIGGER_SOURCE_UNKNOWN, enums, address, member("source"));
  trigger.type = sanitize(trigger.type, highest_trigger_type, RFBENCH_TRIGGER_TYPE_UNKNOWN, enums, address, member("type"));
  trigger.slope = sanitize(trigger.slope, highest_slope, RFBENCH_SLOPE_UNKNOWN, enums, address, member("slope"));
  trigger.mode = sanitize(trigger.mode, highest_trigger_mode, RFBENCH_TRIGGER_MODE_UNKNOWN, enums, address, member("mode"));
  sanitize_timestamp_source(trigger.time, enums, address, member("time.source"));
}

/**
 * Sanitizes the enumeration members of applied spectrum settings.
 *
 * @param applied the settings a driver filled
 * @param enums the instrument's enum log
 * @param address the instrument's address
 */
void sanitize_spectrum_settings(RfbenchSpectrumSettings &applied, EnumLog &enums, std::string_view address) {
  applied.detector = sanitize(applied.detector, highest_detector, RFBENCH_DETECTOR_UNKNOWN, enums, address, "spectrum.applied.detector");
  applied.trace_mode = sanitize(applied.trace_mode, highest_trace_mode, RFBENCH_TRACE_UNKNOWN, enums, address, "spectrum.applied.trace_mode");
  sanitize_trigger(applied.trigger, enums, address, "spectrum.applied.trigger");
  applied.frequency_reference = sanitize(applied.frequency_reference, highest_frequency_reference, RFBENCH_REFERENCE_UNKNOWN, enums, address,
                                         "spectrum.applied.frequency_reference");
}

/**
 * The log function of every host: it prefixes the message with the string that the context points to.
 *
 * @param context the prefix, a std::string
 * @param level the message's level
 * @param message the text
 */
void host_log(void *context, RfbenchLogLevel level, char const *message) noexcept {
  try { // a C caller must not see an exception
    log(level, *static_cast<std::string const *>(context) + ": " + (message == nullptr ? "" : message));
  } catch(...) {
  }
}

/**
 * Makes a host that logs with a prefix.
 *
 * @param prefix the prefix, which must outlive the host
 * @param event the event function, nullptr for none
 *
 * @return the host
 */
[[nodiscard]] RfbenchHost make_host(std::string &prefix, decltype(RfbenchHost::event) event) noexcept {
  return {.struct_size = sizeof(RfbenchHost), .revision = RFBENCH_PLUGIN_ABI_REVISION, .context = &prefix, .log = host_log, .event = event};
}

// The context of an instrument's host.
struct InstrumentHost {
  std::string prefix;                     // the address, which every message starts with
  std::atomic<bool> mode_changed = false; // set by the driver's event from any thread
  mutable std::mutex events_mutex;        // guards last_event
  std::optional<Event> last_event;        // the last event the driver reported, taken by take_event
};

/**
 * The log function of an instrument's host.
 *
 * @param context the InstrumentHost
 * @param level the message's level
 * @param message the text
 */
void instrument_log(void *context, RfbenchLogLevel level, char const *message) noexcept {
  host_log(&static_cast<InstrumentHost *>(context)->prefix, level, message);
}

/**
 * The event function of an instrument's host: a mode switch is noted for take_mode_change, every event is kept for take_event
 * with the capability instance it names, and every event is logged.
 *
 * @param context the InstrumentHost
 * @param kind what happened
 * @param capability_id the class ID of the instance the event concerns, nullptr for the whole instrument
 * @param capability_index the instance's number within that class
 * @param message the text
 */
void instrument_event(void *context, RfbenchEventKind kind, char const *capability_id, std::uint32_t capability_index, char const *message) noexcept {
  auto &host = *static_cast<InstrumentHost *>(context);
  if(kind == RFBENCH_EVENT_MODE_CHANGED) {
    host.mode_changed = true;
  }
  try { // a C caller must not see an exception
    {
      std::scoped_lock const lock{host.events_mutex};
      host.last_event = Event{.kind = kind,
                              .capability = capability_id == nullptr ? std::string{} : std::string{capability_id},
                              .index = capability_index,
                              .message = message == nullptr ? std::string{} : std::string{message}};
    }
    host_log(&host.prefix, kind == RFBENCH_EVENT_MODE_CHANGED ? RFBENCH_LOG_INFO : RFBENCH_LOG_WARNING,
             ("event " + std::to_string(static_cast<std::uint32_t>(kind)) + " " + (capability_id == nullptr ? "" : capability_id) + "#" +
              std::to_string(capability_index) + ": " + (message == nullptr ? "" : message))
                 .c_str());
  } catch(...) {
  }
}

// One capability instance as the host of an instrument keeps it: the driver's self and table, valid until close. The names and the
// active flags are read from the driver afresh by Instrument::capabilities, so only the addressing, the self and the table are cached.
struct CapabilityEntry {
  std::string id;
  std::uint32_t index;
  void *self;        // the instance's own object, which the table's functions take
  void const *table; // the instance's function table
};

} // namespace

/**
 * Tells the least block size that holds a waveform record: the room of every channel is rounded so that the strides derived from
 * it still fit every segment, the way Waveform::acquire_into lays the block out. A driver's applied settings are untrusted input:
 * the products are checked, and an overflow is no usable record.
 *
 * @param shape the applied settings naming the record
 * @param bytes_per_sample the bytes of one sample of the format
 *
 * @return the bytes, 0 when the settings name no usable record
 */
std::size_t waveform_record_bytes(RfbenchWaveformSettings const &shape, std::size_t bytes_per_sample) {
  if(shape.channel_count == 0 || shape.segments == 0 || shape.record_samples == 0 || bytes_per_sample == 0) {
    return 0;
  }
  std::size_t segment_bytes = 0;
  if(!ckd_mul(static_cast<std::size_t>(shape.record_samples), bytes_per_sample, segment_bytes) ||
     segment_bytes > std::numeric_limits<std::size_t>::max() - 7U) {
    return 0;
  }
  segment_bytes = (segment_bytes + 7U) & ~static_cast<std::size_t>(7U); // every segment's room is rounded to 8 bytes, like the engine's strides
  std::size_t per_channel = 0;
  if(!ckd_mul(shape.segments, segment_bytes, per_channel)) {
    return 0;
  }
  if(shape.channel_count == 1) {
    return per_channel;
  }
  std::size_t all = 0;
  if(!ckd_mul(shape.channel_count, per_channel, all)) {
    return 0;
  }
  return all;
}

std::vector<DeviceInfo> discover() {
  std::vector<DeviceInfo> devices;
  for(DriverInfo const &driver : drivers()) {
    std::string prefix = driver.name;
    RfbenchHost const host = make_host(prefix, nullptr);
    struct Found {
      std::string const &driver;
      std::vector<DeviceInfo> &devices;
    } found{.driver = driver.name, .devices = devices};
    auto const result = checked([&](RfbenchError *error) {
      return driver.driver->discover(
          &host,
          [](void *context, RfbenchDeviceInfo const *reported) noexcept {
            auto &sink = *static_cast<Found *>(context);
            RfbenchDeviceInfo const device =
                rfbench::driver::import_struct(*reported); // the fields the driver's struct_size covers; the others are nullptr
            sink.devices.push_back({.address = copy(device.address),
                                    .driver = sink.driver,
                                    .vendor = copy(device.vendor),
                                    .model = copy(device.model),
                                    .serial = copy(device.serial),
                                    .label = copy(device.label)});
          },
          &found, error);
    });
    if(!result.has_value()) {
      log(RFBENCH_LOG_WARNING, driver.name + ": discover failed: " + result.error().message);
    }
  }
  return devices;
}

RfbenchSpectrumSettings make_spectrum_settings() noexcept {
  RfbenchSpectrumSettings settings{};
  settings.struct_size = sizeof(RfbenchSpectrumSettings);
  settings.center_hz = settings.span_hz = settings.rbw_hz = settings.vbw_hz = nan;
  settings.reference_level_dbm = settings.reference_level_offset_db = settings.attenuation_db = settings.sweep_time_s = nan;
  settings.input_impedance_ohm = settings.external_reference_hz = nan;
  settings.trigger.struct_size = sizeof(RfbenchTrigger);
  settings.trigger.level = settings.trigger.holdoff_s = settings.trigger.period_s = nan;
  settings.trigger.position = 0.5;
  return settings;
}

RfbenchIqSettings make_iq_settings() noexcept {
  RfbenchIqSettings settings{};
  settings.struct_size = sizeof(RfbenchIqSettings);
  settings.center_hz = settings.sample_rate_hz = settings.bandwidth_hz = settings.gain_db = nan;
  settings.reference_level_dbm = settings.external_reference_hz = nan;
  return settings;
}

RfbenchSignalSourceSettings make_source_settings() noexcept {
  RfbenchSignalSourceSettings settings{};
  settings.struct_size = sizeof(RfbenchSignalSourceSettings);
  settings.frequency_hz = settings.level_dbm = nan;
  return settings;
}

RfbenchWaveformSettings make_waveform_settings() noexcept {
  RfbenchWaveformSettings settings{};
  settings.struct_size = sizeof(RfbenchWaveformSettings);
  settings.sample_rate_hz = nan;
  settings.trigger.struct_size = sizeof(RfbenchTrigger);
  settings.trigger.level = settings.trigger.holdoff_s = settings.trigger.period_s = nan;
  settings.trigger.position = 0.5;
  return settings;
}

RfbenchPowerSensorSettings make_power_sensor_settings() noexcept {
  RfbenchPowerSensorSettings settings{};
  settings.struct_size = sizeof(RfbenchPowerSensorSettings);
  settings.frequency_hz = nan;
  return settings;
}

RfbenchSParametersSettings make_s_parameters_settings() noexcept {
  RfbenchSParametersSettings settings{};
  settings.struct_size = sizeof(RfbenchSParametersSettings);
  settings.start_hz = settings.stop_hz = settings.if_bandwidth_hz = settings.stimulus_level_dbm = nan;
  return settings;
}

Spectrum::Spectrum(void *self, RfbenchSpectrumV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)}, instance{index} {}

std::uint32_t Spectrum::index() const noexcept { return instance; }

std::expected<SpectrumLimits, Error> Spectrum::limits() const {
  RfbenchSpectrumLimits raw{};
  raw.struct_size = sizeof(raw);
  raw.frequency_hz = raw.span_hz = raw.points = raw.rbw_hz = raw.vbw_hz = nan_range;
  raw.reference_level_dbm = raw.attenuation_db = raw.sweep_time_s = raw.average_count = nan_range;
  raw.attenuation_step_db = raw.rbw_enbw_ratio = nan;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &raw, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  SpectrumLimits limits{.limits = raw, .rbw_values = {}, .points_values = {}};
  limits.limits.unit = sanitize(raw.unit, highest_level_unit, RFBENCH_UNIT_UNKNOWN, *enums, address, "spectrum.limits.unit");
  if(raw.rbw_values != nullptr) {
    limits.rbw_values.assign(raw.rbw_values, raw.rbw_values + raw.rbw_value_count);
  }
  if(raw.points_values != nullptr) {
    limits.points_values.assign(raw.points_values, raw.points_values + raw.points_value_count);
  }
  limits.limits.rbw_values = nullptr;
  limits.limits.points_values = nullptr;
  return limits;
}

std::expected<RfbenchSpectrumSettings, Error> Spectrum::configure(RfbenchSpectrumSettings const &requested) const {
  RfbenchSpectrumSettings applied = make_spectrum_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  sanitize_spectrum_settings(applied, *enums, address);
  return applied;
}

std::expected<RfbenchSpectrumSettings, Error> Spectrum::settings() const { return configure(make_spectrum_settings()); }

bool Spectrum::has_start() const noexcept { return table->struct_size >= spectrum_start_size && table->start != nullptr; }

std::expected<void, Error> Spectrum::start() const {
  if(!has_start()) {
    return {}; // a driver that starts its sweep inside acquire has no start to call
  }
  return checked([&](RfbenchError *error) { return table->start(self, error); });
}

void Spectrum::stop() const noexcept {
  if(table->struct_size >= spectrum_stop_size && table->stop != nullptr) {
    table->stop(self);
  }
}

std::expected<PooledTrace, AcquireFailure> Spectrum::acquire_into(std::chrono::nanoseconds timeout, ResultBlock block) const {
  using driver::buffer_capacity;
  using driver::buffer_channel;

  std::size_t const capacity_bytes = block.capacity();
  if(capacity_bytes < 2 * sizeof(float)) {
    return std::unexpected{AcquireFailure{.error = internal_error("the trace block is too small for two channels")}};
  }
  // The engine's shape of the block: what the driver must hand back unchanged, so that no view can reach past the memory.
  auto const stride = (capacity_bytes / 2) & ~static_cast<std::size_t>(alignof(float) - 1);
  PooledTrace pooled{.block = std::move(block), .trace = {}, .applied = make_spectrum_settings()};
  RfbenchTrace &raw = pooled.trace;
  raw.struct_size = sizeof(raw);
  raw.levels.data = pooled.block.data();
  raw.levels.capacity_bytes = capacity_bytes;
  raw.levels.channels = 2;
  raw.levels.format = RFBENCH_SAMPLES_F32;
  raw.levels.channel_stride_bytes = stride;
  raw.levels.scale = 1.0;
  raw.levels.offset = 0.0;
  raw.start_hz = raw.stop_hz = raw.level_accuracy_db = nan;
  for(std::size_t channel = 0; channel < 2; ++channel) {
    auto *const values = buffer_channel<float>(raw.levels, static_cast<std::uint32_t>(channel));
    std::fill_n(values, stride / sizeof(float), static_cast<float>(nan)); // a channel the driver leaves alone stays NaN
  }
  RfbenchError error{};
  RfbenchStatus const status = table->acquire(self, timeout.count(), &raw, &pooled.applied, &error);
  if(status != RFBENCH_OK) {
    return std::unexpected{AcquireFailure{.error = make_error(status, error), .points_needed = raw.points}};
  }
  bool const shape_kept = raw.levels.data == pooled.block.data() && raw.levels.capacity_bytes == capacity_bytes &&
                          raw.levels.channel_stride_bytes == stride && raw.levels.format == RFBENCH_SAMPLES_F32;
  if(!shape_kept || raw.levels.channels == 0 || raw.levels.channels > 2) {
    return std::unexpected{AcquireFailure{.error = internal_error("the driver changed the trace buffer it was given")}};
  }
  if(raw.points > buffer_capacity(raw.levels, sizeof(float))) {
    return std::unexpected{AcquireFailure{.error = internal_error("the driver wrote more points than the buffer holds")}};
  }
  sanitize_spectrum_settings(pooled.applied, *enums, address);
  sanitize_timestamp_source(raw.start, *enums, address, "spectrum.trace.start.source");
  sanitize_timestamp_source(raw.end, *enums, address, "spectrum.trace.end.source");
  raw.unit = sanitize(raw.unit, highest_level_unit, RFBENCH_UNIT_UNKNOWN, *enums, address, "spectrum.trace.unit");
  raw.calibration = sanitize(raw.calibration, highest_calibration, RFBENCH_CALIBRATION_UNKNOWN, *enums, address, "spectrum.trace.calibration");
  return pooled;
}

std::expected<Result, Error> Spectrum::acquire(std::chrono::nanoseconds timeout) const {
  constexpr std::size_t channel_bytes = sizeof(float);
  std::size_t points = last_points != 0 ? last_points : default_points;
  for(int attempt = 0;; ++attempt) {
    std::size_t const capacity_bytes = points * 2 * channel_bytes;
    auto pooled = acquire_into(timeout, own_block(capacity_bytes));
    if(!pooled.has_value()) {
      AcquireFailure failure = std::move(pooled).error();
      if(failure.error.status == RFBENCH_ERROR_BUFFER_TOO_SMALL && attempt == 0 && failure.points_needed > points &&
         failure.points_needed <= max_points) {
        points = failure.points_needed; // the next call delivers the same trace
        continue;
      }
      return std::unexpected{std::move(failure.error)};
    }
    last_points = pooled->trace.points;
    return make_spectrum_result(RFBENCH_SPECTRUM_V1, instance, pooled->trace, pooled->applied, std::move(pooled->block));
  }
}

Iq::Iq(void *self, RfbenchIqV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)}, instance{index} {}

std::uint32_t Iq::index() const noexcept { return instance; }

std::expected<RfbenchIqLimits, Error> Iq::limits() const {
  RfbenchIqLimits limits{};
  limits.struct_size = sizeof(limits);
  limits.frequency_hz = limits.sample_rate_hz = limits.bandwidth_hz = limits.reference_level_dbm = limits.gain_db = nan_range;
  limits.usable_bandwidth_fraction = limits.dc_exclusion_hz = limits.settle_time_s = nan;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &limits, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return limits;
}

std::expected<RfbenchIqSettings, Error> Iq::configure(RfbenchIqSettings const &requested) const {
  RfbenchIqSettings applied = make_iq_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  applied.format = sanitize(applied.format, highest_sample_format, RFBENCH_SAMPLES_UNKNOWN, *enums, address, "iq.applied.format");
  applied.frequency_reference = sanitize(applied.frequency_reference, highest_frequency_reference, RFBENCH_REFERENCE_UNKNOWN, *enums, address,
                                         "iq.applied.frequency_reference");
  return applied;
}

std::expected<RfbenchIqSettings, Error> Iq::settings() const { return configure(make_iq_settings()); }

std::expected<void, Error> Iq::start() const {
  return checked([&](RfbenchError *error) { return table->start(self, error); });
}

std::expected<IqBlock, Error> Iq::read(std::chrono::nanoseconds timeout, std::span<std::complex<float>> samples) const {
  RfbenchIqBlock raw{};
  raw.struct_size = sizeof(raw);
  raw.samples.data = samples.data();
  raw.samples.capacity_bytes = samples.size() * sizeof(std::complex<float>);
  raw.samples.channels = 1;
  raw.samples.format = RFBENCH_SAMPLES_CF32;
  raw.samples.scale = 1.0;
  raw.samples.offset = 0.0;
  raw.full_scale = raw.level_accuracy_db = nan;
  auto const result = checked([&](RfbenchError *error) { return table->read(self, timeout.count(), &raw, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  std::size_t const held = samples.size() * sizeof(std::complex<float>); // the engine's size: what the driver must hand back unchanged
  bool const shape_kept = raw.samples.data == samples.data() && raw.samples.capacity_bytes == held && raw.samples.format == RFBENCH_SAMPLES_CF32 &&
                          raw.samples.channels == 1;
  if(!shape_kept) {
    return std::unexpected{internal_error("the driver changed the sample buffer it was given")};
  }
  if(static_cast<std::size_t>(raw.count) * sizeof(std::complex<float>) > held) {
    return std::unexpected{internal_error("the driver wrote more samples than the buffer holds")};
  }
  sanitize_timestamp_source(raw.time, *enums, address, "iq.block.time.source");
  double const first_full_scale = raw.channels_info != nullptr && raw.channels_info[0] != nullptr
                                      ? rfbench::driver::import_struct(*raw.channels_info[0]).full_scale
                                      : raw.full_scale;
  return IqBlock{.count = raw.count,
                 .flags = raw.flags,
                 .first_sample = raw.first_sample,
                 .settings_generation = raw.settings_generation,
                 .full_scale = first_full_scale,
                 .level_accuracy_db = raw.level_accuracy_db,
                 .time = raw.time,
                 .calibration = sanitize(raw.calibration, highest_calibration, RFBENCH_CALIBRATION_UNKNOWN, *enums, address, "iq.block.calibration"),
                 .trigger_samples = import_trigger_samples(raw)};
}

std::expected<Result, Error> Iq::read(std::chrono::nanoseconds timeout, ResultBlock block) const {
  std::size_t const capacity_bytes = block.capacity();
  RfbenchIqBlock raw{};
  raw.struct_size = sizeof(raw);
  raw.samples.data = block.data();
  raw.samples.capacity_bytes = capacity_bytes;
  raw.samples.channels = 1;
  raw.samples.format = RFBENCH_SAMPLES_CF32;
  raw.samples.scale = 1.0;
  raw.samples.offset = 0.0;
  raw.full_scale = raw.level_accuracy_db = nan;
  RfbenchError error{};
  RfbenchStatus const status = table->read(self, timeout.count(), &raw, &error);
  if(status != RFBENCH_OK) {
    return std::unexpected{make_error(status, error)};
  }
  bool const shape_kept = raw.samples.data == block.data() && raw.samples.capacity_bytes == capacity_bytes &&
                          raw.samples.format == RFBENCH_SAMPLES_CF32 && raw.samples.channels == 1;
  if(!shape_kept) {
    return std::unexpected{internal_error("the driver changed the sample buffer it was given")};
  }
  if(static_cast<std::size_t>(raw.count) * sizeof(std::complex<float>) > capacity_bytes) {
    return std::unexpected{internal_error("the driver wrote more samples than the buffer holds")};
  }
  sanitize_timestamp_source(raw.time, *enums, address, "iq.block.time.source");
  raw.calibration = sanitize(raw.calibration, highest_calibration, RFBENCH_CALIBRATION_UNKNOWN, *enums, address, "iq.block.calibration");
  return make_iq_result(RFBENCH_IQ_V1, instance, raw, std::move(block));
}

void Iq::stop() const noexcept { table->stop(self); }

Waveform::Waveform(void *self, RfbenchWaveformV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)}, instance{index} {}

std::uint32_t Waveform::index() const noexcept { return instance; }

std::expected<RfbenchWaveformLimits, Error> Waveform::limits() const {
  RfbenchWaveformLimits limits{};
  limits.struct_size = sizeof(limits);
  limits.sample_rate_hz = limits.record_samples = limits.segments = nan_range;
  limits.trigger_level = limits.position = limits.holdoff_s = nan_range;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &limits, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return limits;
}

std::vector<WaveformChannelInfo> Waveform::copy_channels(RfbenchWaveformChannel const *const *channels, std::uint32_t count) {
  std::vector<WaveformChannelInfo> copied;
  for(std::uint32_t index = 0; index < count; ++index) {
    if(channels == nullptr || channels[index] == nullptr) {
      copied.push_back({}); // an entry the driver left out keeps its position with the default description: the index names the channel
      continue;
    }
    RfbenchWaveformChannel const channel = rfbench::driver::import_struct(*channels[index]);
    copied.push_back({.name = copy(channel.name),
                      .unit = copy(channel.unit),
                      .scale = std::isnan(channel.scale) ? 1.0 : channel.scale,
                      .offset = std::isnan(channel.offset) ? 0.0 : channel.offset});
  }
  return copied;
}

std::expected<WaveformSettings, Error> Waveform::configure(RfbenchWaveformSettings const &requested) const {
  RfbenchWaveformSettings applied = make_waveform_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  applied.format = sanitize(applied.format, highest_sample_format, RFBENCH_SAMPLES_UNKNOWN, *enums, address, "waveform.applied.format");
  sanitize_trigger(applied.trigger, *enums, address, "waveform.applied.trigger");
  if(applied.channel_count > 64U) { // the ABI bounds it to the popcount of the 64-bit mask; a driver above it is broken or hostile
    return std::unexpected{internal_error("the driver applied more waveform channels than the mask can name")};
  }
  if(applied.enabled_channels != 0 && static_cast<std::uint32_t>(std::popcount(applied.enabled_channels)) != applied.channel_count) {
    return std::unexpected{internal_error("the driver applied a channel mask that does not name as many inputs as its channel count")};
  }
  WaveformSettings copy{.settings = applied, .channels = copy_channels(applied.channels, applied.channel_count)};
  copy.settings.channels = nullptr;
  return copy;
}

std::expected<WaveformSettings, Error> Waveform::settings() const { return configure(make_waveform_settings()); }

std::expected<void, Error> Waveform::arm() const {
  return checked([&](RfbenchError *error) { return table->arm(self, error); });
}

std::expected<PooledRecord, Error> Waveform::acquire_into(std::chrono::nanoseconds timeout, ResultBlock block) const {
  // the record's shape comes from the settings: channels × segments × record_samples of the format, laid out by the engine
  auto wanted = settings();
  if(!wanted.has_value()) {
    return std::unexpected{wanted.error()};
  }
  RfbenchWaveformSettings const &shape = wanted->settings;
  std::size_t const bytes_per_sample = sample_bytes(shape.format);
  std::size_t const needed = waveform_record_bytes(shape, bytes_per_sample);
  if(needed == 0) {
    return std::unexpected{internal_error("the waveform settings name no record to take")};
  }
  std::size_t const capacity_bytes = block.capacity();
  if(capacity_bytes < needed) {
    return std::unexpected{
        Error{.status = RFBENCH_ERROR_BUFFER_TOO_SMALL, .field = 0, .message = "the record needs " + std::to_string(needed) + " bytes"}};
  }
  std::size_t const stride = shape.channel_count == 1 ? 0 : (capacity_bytes / shape.channel_count) & ~static_cast<std::size_t>(7U);
  std::size_t const per_channel = stride == 0 ? capacity_bytes : stride;
  PooledRecord pooled{.block = std::move(block),
                      .record = {},
                      .applied = WaveformSettings{.settings = shape, .channels = std::move(wanted->channels)},
                      .channel_of_position = {},
                      .segment_flags = {},
                      .segment_times = {}};
  RfbenchWaveformBlock &raw = pooled.record;
  raw.struct_size = sizeof(raw);
  raw.data.data = pooled.block.data();
  raw.data.capacity_bytes = capacity_bytes;
  raw.data.channels = shape.channel_count;
  raw.data.format = shape.format;
  raw.data.channel_stride_bytes = stride;
  raw.data.scale = 1.0;
  raw.data.offset = 0.0;
  std::size_t const segment_stride = shape.segments == 1 ? 0 : (per_channel / shape.segments) & ~static_cast<std::size_t>(7U);
  raw.segment_stride_bytes = segment_stride; // rounded to 8 bytes so that every segment's first sample is aligned
  raw.x_origin_s = raw.x_increment_s = nan;
  RfbenchError error{};
  RfbenchStatus const status = table->acquire(self, timeout.count(), &raw, &pooled.applied.settings, &error);
  if(status != RFBENCH_OK) {
    return std::unexpected{make_error(status, error)};
  }
  // a waveform scales per channel: the host keeps the block scale at 1 and its offset at 0, and a driver that changes them is broken
  bool const shape_kept = raw.data.data == pooled.block.data() && raw.data.capacity_bytes == capacity_bytes && raw.data.format == shape.format &&
                          raw.data.channel_stride_bytes == stride && raw.segment_stride_bytes == segment_stride && raw.data.scale == 1.0 &&
                          raw.data.offset == 0.0;
  std::size_t const channel_room = raw.segment_stride_bytes == 0 ? per_channel : raw.segment_stride_bytes;
  std::size_t record_bytes_taken = 0;
  bool const samples_fit =
      raw.samples != 0 && ckd_mul(static_cast<std::size_t>(raw.samples), bytes_per_sample, record_bytes_taken) && record_bytes_taken <= channel_room;
  if(!shape_kept || raw.data.channels != shape.channel_count || raw.channels == 0 || raw.channels > shape.channel_count || raw.segments == 0 ||
     raw.segments > shape.segments || !samples_fit) {
    return std::unexpected{internal_error("the driver filled the record past the shape of its buffer")};
  }
  if(raw.segments > 1 && raw.segment_times == nullptr) {
    return std::unexpected{internal_error("the driver filled segments without their times")};
  }
  // the host checks that the map's numbers fit the 64-bit enabled_channels mask, not that the named inputs exist: only the driver knows their count
  if(raw.channel_of_position != nullptr) {
    for(std::uint32_t position = 0; position < raw.channels; ++position) {
      if(raw.channel_of_position[position] >= 64U) {
        return std::unexpected{internal_error("the driver mapped a waveform position to a number the mask cannot name")};
      }
      pooled.channel_of_position.push_back(raw.channel_of_position[position]);
    }
  }
  if(raw.segment_flags != nullptr) {
    for(std::uint32_t segment = 0; segment < raw.segments; ++segment) {
      pooled.segment_flags.push_back(raw.segment_flags[segment]);
    }
  }
  pooled.applied.settings.format =
      sanitize(pooled.applied.settings.format, highest_sample_format, RFBENCH_SAMPLES_UNKNOWN, *enums, address, "waveform.applied.format");
  sanitize_trigger(pooled.applied.settings.trigger, *enums, address, "waveform.applied.trigger");
  for(std::uint32_t segment = 0; segment < raw.segments; ++segment) { // the driver's times are copied out while they stay valid
    RfbenchTimestamp const time = raw.segment_times == nullptr ? RfbenchTimestamp{} : raw.segment_times[segment];
    RfbenchTimestamp sanitized = time;
    sanitize_timestamp_source(sanitized, *enums, address, "waveform.segment_time.source");
    pooled.segment_times.push_back(sanitized);
  }
  pooled.applied.channels = copy_channels(raw.channel_info, raw.channels);
  pooled.applied.settings.channels = nullptr; // the driver's array does not outlive the call; the copy in .channels does
  return pooled;
}

std::expected<Result, Error> Waveform::acquire(std::chrono::nanoseconds timeout) const {
  constexpr std::size_t max_record_bytes = static_cast<std::size_t>(1U) << 30U; // what a driver may ask for with BUFFER_TOO_SMALL
  std::size_t capacity_bytes = 64U * 1024U;
  for(int attempt = 0;; ++attempt) {
    auto pooled = acquire_into(timeout, own_block(capacity_bytes));
    if(!pooled.has_value()) {
      Error failure = std::move(pooled).error();
      if(failure.status == RFBENCH_ERROR_BUFFER_TOO_SMALL && attempt == 0) {
        auto const wanted = settings();
        if(wanted.has_value()) {
          std::size_t const needed = waveform_record_bytes(wanted->settings, sample_bytes(wanted->settings.format));
          if(needed > capacity_bytes && needed <= max_record_bytes) {
            capacity_bytes = needed;
            continue;
          }
        }
      }
      return std::unexpected{std::move(failure)};
    }
    return make_waveform_result(RFBENCH_WAVEFORM_V1, instance, pooled->record, std::move(pooled->applied.channels),
                                std::move(pooled->channel_of_position), std::move(pooled->segment_flags), std::move(pooled->segment_times),
                                std::move(pooled->block));
  }
}

PowerSensor::PowerSensor(void *self, RfbenchPowerSensorV1 const *table, std::shared_ptr<EnumLog> enums, std::string address,
                         std::uint32_t index) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)}, instance{index} {}

std::uint32_t PowerSensor::index() const noexcept { return instance; }

std::expected<RfbenchPowerSensorLimits, Error> PowerSensor::limits() const {
  RfbenchPowerSensorLimits limits{};
  limits.struct_size = sizeof(limits);
  limits.frequency_hz = limits.level_dbm = limits.averaging_count = nan_range;
  limits.calibration_uncertainty_db = nan;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &limits, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return limits;
}

std::expected<RfbenchPowerSensorSettings, Error> PowerSensor::configure(RfbenchPowerSensorSettings const &requested) const {
  RfbenchPowerSensorSettings applied = make_power_sensor_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  applied.unit = sanitize(applied.unit, highest_level_unit, RFBENCH_UNIT_UNKNOWN, *enums, address, "power.applied.unit");
  return applied;
}

std::expected<RfbenchPowerSensorSettings, Error> PowerSensor::settings() const { return configure(make_power_sensor_settings()); }

std::expected<Result, Error> PowerSensor::read(std::chrono::nanoseconds timeout) const {
  RfbenchPowerReading reading{};
  reading.struct_size = sizeof(reading);
  reading.value = reading.accuracy_db = nan;
  RfbenchPowerSensorSettings applied = make_power_sensor_settings();
  auto const result = checked([&](RfbenchError *error) { return table->read(self, timeout.count(), &reading, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  sanitize_timestamp_source(reading.time, *enums, address, "power.reading.time.source");
  reading.unit = sanitize(reading.unit, highest_level_unit, RFBENCH_UNIT_UNKNOWN, *enums, address, "power.reading.unit");
  reading.calibration = sanitize(reading.calibration, highest_calibration, RFBENCH_CALIBRATION_UNKNOWN, *enums, address, "power.reading.calibration");
  return make_power_result(RFBENCH_POWER_SENSOR_V1, instance, reading);
}

SParameters::SParameters(void *self, RfbenchSParametersV1 const *table, std::shared_ptr<EnumLog> enums, std::string address,
                         std::uint32_t index) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)}, instance{index} {}

std::uint32_t SParameters::index() const noexcept { return instance; }

std::expected<RfbenchSParametersLimits, Error> SParameters::limits() const {
  RfbenchSParametersLimits limits{};
  limits.struct_size = sizeof(limits);
  limits.frequency_hz = limits.points = limits.if_bandwidth_hz = limits.stimulus_level_dbm = limits.average_count = nan_range;
  limits.reference_impedance_ohm = nan;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &limits, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  if(limits.ports < 1U || limits.ports > 4U) { // the ABI bounds the test ports to 1 to 4
    return std::unexpected{internal_error("the driver reported a number of test ports outside 1 to 4")};
  }
  return limits;
}

std::expected<RfbenchSParametersSettings, Error> SParameters::configure(RfbenchSParametersSettings const &requested) const {
  RfbenchSParametersSettings applied = make_s_parameters_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return applied;
}

std::expected<RfbenchSParametersSettings, Error> SParameters::settings() const { return configure(make_s_parameters_settings()); }

std::expected<Result, AcquireFailure> SParameters::acquire_into(std::chrono::nanoseconds timeout, RfbenchSParametersSettings const &shape,
                                                                ResultBlock block) const {
  constexpr std::size_t value_bytes = sizeof(std::complex<float>);
  std::size_t const channels = static_cast<std::size_t>(std::popcount(shape.parameters));
  std::size_t stride = 0;
  std::size_t needed = 0;
  if(shape.points == 0 || channels == 0 || !ckd_mul(shape.points, value_bytes, stride) || !ckd_mul(stride, channels, needed)) {
    return std::unexpected{AcquireFailure{.error = internal_error("the S-parameter settings name no sweep to take"), .points_needed = 0}};
  }
  std::size_t const capacity_bytes = block.capacity();
  if(capacity_bytes < needed) {
    return std::unexpected{AcquireFailure{
        .error = {.status = RFBENCH_ERROR_BUFFER_TOO_SMALL, .field = 0, .message = "the sweep needs " + std::to_string(needed) + " bytes"},
        .points_needed = shape.points}};
  }
  RfbenchSParametersSweep raw{};
  raw.struct_size = sizeof(raw);
  raw.data.data = block.data();
  raw.data.capacity_bytes = capacity_bytes;
  raw.data.channels = static_cast<std::uint32_t>(channels);
  raw.data.format = RFBENCH_SAMPLES_CF32;
  raw.data.channel_stride_bytes = channels == 1 ? 0 : stride;
  raw.data.scale = 1.0;
  raw.data.offset = 0.0;
  raw.start_hz = raw.stop_hz = raw.reference_impedance_ohm = nan;
  RfbenchSParametersSettings applied = make_s_parameters_settings();
  RfbenchError error{};
  RfbenchStatus const status = table->acquire(self, timeout.count(), &raw, &applied, &error);
  if(status != RFBENCH_OK) {
    return std::unexpected{
        AcquireFailure{.error = make_error(status, error), .points_needed = status == RFBENCH_ERROR_BUFFER_TOO_SMALL ? raw.points : 0U}};
  }
  bool const shape_kept = raw.data.data == block.data() && raw.data.capacity_bytes == capacity_bytes && raw.data.format == RFBENCH_SAMPLES_CF32 &&
                          raw.data.channel_stride_bytes == (channels == 1 ? 0 : stride);
  // the driver delivers some of the parameters of the shape and at most its points; a sweep of other settings is out of the block's layout
  if(!shape_kept || raw.points == 0 || raw.points > shape.points || raw.parameters == 0 || (raw.parameters & ~shape.parameters) != 0 ||
     raw.data.channels != static_cast<std::uint32_t>(std::popcount(raw.parameters))) {
    return std::unexpected{AcquireFailure{.error = internal_error("the driver filled the sweep past the shape of its buffer"), .points_needed = 0}};
  }
  // a driver that delivers fewer parameters than the shape leaves the channel numbers of the shape's layout: only the full set is laid out
  if(raw.parameters != shape.parameters) {
    return std::unexpected{
        AcquireFailure{.error = internal_error("the driver delivered other parameters than the settings name"), .points_needed = 0}};
  }
  sanitize_timestamp_source(raw.start, *enums, address, "s_parameters.sweep.start.source");
  sanitize_timestamp_source(raw.end, *enums, address, "s_parameters.sweep.end.source");
  raw.calibration = sanitize(raw.calibration, highest_calibration, RFBENCH_CALIBRATION_UNKNOWN, *enums, address, "s_parameters.sweep.calibration");
  return make_s_parameters_result(RFBENCH_S_PARAMETERS_V1, instance, raw, applied, std::move(block));
}

std::expected<Result, Error> SParameters::acquire(std::chrono::nanoseconds timeout) const {
  for(int attempt = 0;; ++attempt) {
    auto const shape = settings();
    if(!shape.has_value()) {
      return std::unexpected{shape.error()};
    }
    std::size_t needed = 0;
    if(!ckd_mul(shape->points, sizeof(std::complex<float>) * static_cast<std::size_t>(std::popcount(shape->parameters)), needed) || needed == 0 ||
       needed > max_sweep_bytes) {
      return std::unexpected{internal_error("the S-parameter settings name no sweep the engine can take")};
    }
    auto taken = acquire_into(timeout, *shape, own_block(needed));
    if(!taken.has_value()) {
      if(taken.error().error.status == RFBENCH_ERROR_BUFFER_TOO_SMALL && attempt == 0) {
        continue; // the settings moved on since they were read: the sweep is sized from the fresh ones
      }
      return std::unexpected{std::move(taken.error().error)};
    }
    return std::move(*taken);
  }
}

SignalSource::SignalSource(void *self, RfbenchSignalSourceV1 const *table, std::shared_ptr<EnumLog> enums, std::string address) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)} {}

std::expected<RfbenchSignalSourceLimits, Error> SignalSource::limits() const {
  RfbenchSignalSourceLimits limits{};
  limits.struct_size = sizeof(limits);
  limits.frequency_hz = limits.level_dbm = nan_range;
  auto const result = checked([&](RfbenchError *error) { return table->limits(self, &limits, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return limits;
}

std::expected<RfbenchSignalSourceSettings, Error> SignalSource::configure(RfbenchSignalSourceSettings const &requested) const {
  RfbenchSignalSourceSettings applied = make_source_settings();
  auto const result = checked([&](RfbenchError *error) { return table->configure(self, &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return applied;
}

std::expected<RfbenchSignalSourceSettings, Error> SignalSource::settings() const { return configure(make_source_settings()); }

DeviceSettings::DeviceSettings(void *self, RfbenchDeviceSettingsV1 const *table, std::shared_ptr<EnumLog> enums, std::string address) noexcept
    : self{self}, table{table}, enums{std::move(enums)}, address{std::move(address)} {}

namespace {

/**
 * Makes an empty C value of a type, ready for a driver to fill.
 *
 * @param type the value's type
 *
 * @return the value
 */
[[nodiscard]] RfbenchValue make_value(RfbenchValueType type) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(RfbenchValue);
  value.type = type;
  return value;
}

/**
 * The C value of a request; its text points into value, which the caller keeps alive across the call. Only the member the type
 * carries is filled, so the request the driver sees is canonical.
 *
 * @param value the owning request value
 *
 * @return the value for the driver
 */
[[nodiscard]] RfbenchValue request_value(Value const &value) {
  RfbenchValue raw = make_value(value.type);
  switch(value.type) {
  case RFBENCH_VALUE_BOOL:
    raw.boolean = value.boolean;
    break;
  case RFBENCH_VALUE_INTEGER:
    raw.integer = value.integer;
    break;
  case RFBENCH_VALUE_NUMBER:
    raw.number = value.number;
    break;
  case RFBENCH_VALUE_CHOICE:
  case RFBENCH_VALUE_TEXT:
    raw.text = value.text.c_str();
    break;
  case RFBENCH_VALUE_UNKNOWN:
  case RFBENCH_VALUE_ACTION:
    break; // the driver refuses the type it does not know, and a request never names an action
  }
  return raw;
}

/**
 * Copies a C value a driver filled into an owning one; call it right after the ABI call, while the driver's text is still valid.
 *
 * @param raw the value the driver filled
 *
 * @return the owning copy
 */
[[nodiscard]] Value owned(RfbenchValue const &raw) {
  return {.type = raw.type,
          .integer = raw.integer,
          .number = raw.number,
          .boolean = raw.boolean,
          .text = raw.text == nullptr ? std::string{} : std::string{raw.text}};
}

} // namespace

std::expected<std::vector<SettingDescriptor>, Error> DeviceSettings::describe() const {
  std::uint32_t const count = table->describe(self, 0, nullptr);
  if(count == UINT32_MAX) {
    return std::unexpected{Error{.status = RFBENCH_ERROR_DISCONNECTED, .field = 0, .message = "the instrument cannot describe its settings"}};
  }
  std::vector<SettingDescriptor> descriptors;
  for(std::uint32_t index = 0; index < count; ++index) {
    RfbenchSettingDescriptor raw{};
    raw.struct_size = sizeof(raw);
    raw.range = nan_range;
    if(table->describe(self, index, &raw) != count || raw.name == nullptr) {
      return std::unexpected{internal_error("the driver described its settings inconsistently")};
    }
    if(std::ranges::any_of(descriptors, [name = std::string_view{raw.name}](SettingDescriptor const &seen) { return seen.name == name; })) {
      return std::unexpected{internal_error("the driver described the setting " + copy(raw.name) + " twice")}; // get and set could not name one
    }
    descriptors.push_back({.type = sanitize(raw.type, highest_value_type, RFBENCH_VALUE_UNKNOWN, *enums, address, "device_settings.descriptor.type"),
                           .flags = raw.flags,
                           .name = copy(raw.name),
                           .label = copy(raw.label),
                           .help = copy(raw.help),
                           .unit = copy(raw.unit),
                           .range = raw.range,
                           .choices = copy_list(raw.choices)});
  }
  return descriptors;
}

std::expected<Value, Error> DeviceSettings::get(std::string const &name) const {
  RfbenchValue value = make_value(RFBENCH_VALUE_BOOL);
  auto const result = checked([&](RfbenchError *error) { return table->get(self, name.c_str(), &value, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  value.type = sanitize(value.type, highest_value_type, RFBENCH_VALUE_UNKNOWN, *enums, address, "device_settings.value.type");
  return owned(value);
}

std::expected<Value, Error> DeviceSettings::set(std::string const &name, Value const &requested) const {
  RfbenchValue const request = request_value(requested); // its text lives in requested, which outlives the call
  RfbenchValue applied = make_value(request.type);
  auto const result = checked([&](RfbenchError *error) { return table->set(self, name.c_str(), &request, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  applied.type = sanitize(applied.type, highest_value_type, RFBENCH_VALUE_UNKNOWN, *enums, address, "device_settings.value.type");
  return owned(applied);
}

std::expected<void, Error> DeviceSettings::run(std::string const &name) const {
  if(table->struct_size < device_run_size || table->run == nullptr) {
    return std::unexpected{Error{.status = RFBENCH_ERROR_UNSUPPORTED, .field = 0, .message = "the instrument has no actions"}};
  }
  return checked([&](RfbenchError *error) { return table->run(self, name.c_str(), error); });
}

// The instrument's host and handle; it lives on the heap so that the host's context stays valid when the Instrument moves.
struct Instrument::Impl {
  InstrumentHost context;
  std::shared_ptr<EnumLog> enums = std::make_shared<EnumLog>(); // the unknown enumeration values logged for this instrument
  std::vector<CapabilityEntry> capabilities;                    // the instances the driver enumerated, in its order
  RfbenchHost host{};
  RfbenchInstrument handle{.self = nullptr, .ops = nullptr};
  std::unique_ptr<IqSpectrum> derived; // the spectrum from IQ of an instrument without a spectrum of its own

  Impl() = default;
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  ~Impl();

  /**
   * The cached entry of the instance of a class with this number, or nullptr when the instrument has no such instance or its table
   * is too small for this core.
   *
   * @param id the capability class ID
   * @param index the instance's number within the class
   * @param known_size the fields of the table this core calls
   *
   * @return the entry, or nullptr
   */
  [[nodiscard]] CapabilityEntry const *instance(std::string_view id, std::uint32_t index, std::size_t known_size) const;
};

Instrument::Impl::~Impl() {
  derived.reset(); // it stops the stream before the driver closes
  if(handle.ops != nullptr) {
    handle.ops->close(handle.self);
  }
}

CapabilityEntry const *Instrument::Impl::instance(std::string_view id, std::uint32_t index, std::size_t known_size) const {
  for(CapabilityEntry const &entry : capabilities) {
    if(entry.id != id || entry.index != index) {
      continue;
    }
    if(entry.self == nullptr || entry.table == nullptr) {
      log(RFBENCH_LOG_WARNING, context.prefix + ": the driver gave the " + std::string{id} + " instance no self or no table");
      return nullptr;
    }
    if(*static_cast<std::uint32_t const *>(entry.table) < known_size) {
      log(RFBENCH_LOG_WARNING, context.prefix + ": the " + std::string{id} + " table is too small");
      return nullptr;
    }
    return &entry;
  }
  return nullptr;
}

Instrument::Instrument(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
Instrument::Instrument(Instrument &&other) noexcept = default;
Instrument &Instrument::operator=(Instrument &&other) noexcept = default;
Instrument::~Instrument() = default;

std::expected<Instrument, Error> Instrument::open(std::string_view address) {
  auto refuse = [&](std::string message) {
    return std::unexpected{Error{.status = RFBENCH_ERROR_INVALID_ARGUMENT, .field = 0, .message = std::move(message)}};
  };
  std::string_view const name = address.substr(0, address.find(':'));
  if(name.size() == address.size()) {
    return refuse("the address '" + std::string{address} + "' has no driver name before a ':'");
  }
  auto const all = drivers();
  auto const driver = std::ranges::find(all, name, &DriverInfo::name);
  if(driver == all.end()) {
    return refuse("no driver named '" + std::string{name} + "'");
  }
  auto impl = std::make_unique<Impl>();
  impl->context.prefix = address;
  impl->host = {.struct_size = sizeof(RfbenchHost),
                .revision = RFBENCH_PLUGIN_ABI_REVISION,
                .context = &impl->context,
                .log = instrument_log,
                .event = instrument_event};
  std::string const text{address};
  RfbenchInstrument handle{.self = nullptr, .ops = nullptr};
  auto const opened = checked([&](RfbenchError *error) { return driver->driver->open(&impl->host, text.c_str(), &handle, error); });
  if(!opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  if(handle.self == nullptr || handle.ops == nullptr || handle.ops->struct_size < known_ops_size) {
    return std::unexpected{internal_error("the driver returned no usable instrument")}; // there is nothing to close without a table
  }
  RfbenchInstrumentOps const &ops = *handle.ops;
  if(ops.identity == nullptr || ops.capability_count == nullptr || ops.capability_info == nullptr || ops.capability_ops == nullptr ||
     ops.abort == nullptr || ops.close == nullptr) {
    if(ops.close != nullptr) {
      ops.close(handle.self); // the device is claimed: hand it back before refusing
    }
    return std::unexpected{internal_error("the driver left one of the instrument's functions out")}; // plugin.h: only outputs_off may be null
  }
  impl->handle = handle; // from here the Impl closes it
  if(constexpr std::uint32_t known_flags = RFBENCH_INSTRUMENT_CONCURRENT_READ; (handle.ops->flags & ~known_flags) != 0) {
    return std::unexpected{internal_error("the instrument has flags this core does not know")};
  }
  for(std::uint32_t i = 0, count = handle.ops->capability_count(handle.self); i < count; ++i) {
    RfbenchCapabilityInfo info{};
    info.struct_size = sizeof(info);
    RfbenchError error{};
    if(handle.ops->capability_info(handle.self, i, &info, &error) != RFBENCH_OK || info.id == nullptr || info.name == nullptr ||
       *info.name == '\0') { // plugin.h: the name is never empty
      return std::unexpected{internal_error("the driver enumerated its capabilities inconsistently")};
    }
    if(constexpr std::uint32_t known_flags = RFBENCH_CAPABILITY_ACTIVE; (info.flags & ~known_flags) != 0) {
      return std::unexpected{internal_error("the capability instance " + copy(info.id) + " has flags this core does not know")};
    }
    bool const twice = std::ranges::any_of(
        impl->capabilities, [&](CapabilityEntry const &entry) { return entry.index == info.index && entry.id == std::string_view{info.id}; });
    if(twice) {
      return std::unexpected{
          internal_error("the driver enumerated the capability instance " + copy(info.id) + "#" + std::to_string(info.index) + " twice")};
    }
    RfbenchCapability const capability = handle.ops->capability_ops(handle.self, i);
    impl->capabilities.push_back({.id = copy(info.id), .index = info.index, .self = capability.self, .table = capability.ops});
  }
  Instrument instrument{std::move(impl)};
  if(!instrument.spectrum().has_value()) {
    if(std::optional<Iq> const iq = instrument.iq(); iq.has_value()) {
      instrument.impl->derived = std::make_unique<IqSpectrum>(*iq);
    }
  }
  return instrument;
}

std::expected<Identity, Error> Instrument::identity() const {
  RfbenchIdentity raw{};
  raw.struct_size = sizeof(raw);
  auto const result = checked([&](RfbenchError *error) { return impl->handle.ops->identity(impl->handle.self, &raw, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  Identity identity{.vendor = copy(raw.vendor),
                    .model = copy(raw.model),
                    .serial = copy(raw.serial),
                    .firmware = copy(raw.firmware),
                    .options = copy(raw.options),
                    .capabilities = copy_list(raw.capabilities),
                    .active_capabilities = copy_list(raw.active_capabilities)};
  if(impl->derived != nullptr && !has_own_spectrum()) {
    identity.capabilities.emplace_back(RFBENCH_SPECTRUM_V1);
    identity.active_capabilities.emplace_back(RFBENCH_SPECTRUM_V1);
  }
  return identity;
}

std::expected<std::vector<CapabilityInstance>, Error> Instrument::capabilities() const {
  // read from the driver every time: the active flags of an instance follow the instrument's mode
  std::vector<CapabilityInstance> instances;
  for(std::uint32_t i = 0, count = impl->handle.ops->capability_count(impl->handle.self); i < count; ++i) {
    RfbenchCapabilityInfo info{};
    info.struct_size = sizeof(info);
    auto const result = checked([&](RfbenchError *error) { return impl->handle.ops->capability_info(impl->handle.self, i, &info, error); });
    if(!result.has_value()) {
      return std::unexpected{result.error()};
    }
    if(info.id == nullptr || info.name == nullptr || *info.name == '\0') {
      return std::unexpected{internal_error("the driver enumerated its capabilities inconsistently")};
    }
    if(constexpr std::uint32_t known_flags = RFBENCH_CAPABILITY_ACTIVE; (info.flags & ~known_flags) != 0) {
      return std::unexpected{internal_error("the capability instance " + copy(info.id) + " has flags this core does not know")};
    }
    instances.push_back({.id = copy(info.id), .index = info.index, .name = copy(info.name), .flags = info.flags});
  }
  if(impl->derived != nullptr && !has_own_spectrum()) {
    auto const iq = std::ranges::find_if(instances, [](CapabilityInstance const &entry) { return entry.id == RFBENCH_IQ_V1; });
    instances.push_back({.id = RFBENCH_SPECTRUM_V1, // the derived spectrum is the IQ stream, so its instance
                         .index = 0,                // carries that instance's flags
                         .name = "spectrum from IQ",
                         .flags = iq != instances.end() ? iq->flags : RFBENCH_CAPABILITY_ACTIVE});
  }
  return instances;
}

bool Instrument::has_own_spectrum() const {
  return std::ranges::any_of(impl->capabilities, [&](CapabilityEntry const &entry) { return entry.id == RFBENCH_SPECTRUM_V1; });
}

std::optional<Spectrum> Instrument::spectrum(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_SPECTRUM_V1, index, known_spectrum_size); entry != nullptr) {
    return Spectrum{entry->self, static_cast<RfbenchSpectrumV1 const *>(entry->table), impl->enums, impl->context.prefix, index};
  }
  if(index == 0 && impl->derived != nullptr) {
    return Spectrum{impl->derived.get(), &driver::spectrum_v1<IqSpectrum>, impl->enums, impl->context.prefix, 0};
  }
  return std::nullopt;
}

std::optional<Iq> Instrument::iq(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_IQ_V1, index, known_iq_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return Iq{entry->self, static_cast<RfbenchIqV1 const *>(entry->table), impl->enums, impl->context.prefix, index};
  }
}

std::optional<DeviceSettings> Instrument::device_settings(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_DEVICE_SETTINGS_V1, index, known_settings_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return DeviceSettings{entry->self, static_cast<RfbenchDeviceSettingsV1 const *>(entry->table), impl->enums, impl->context.prefix};
  }
}

std::optional<SignalSource> Instrument::signal_source(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_SIGNAL_SOURCE_V1, index, known_source_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return SignalSource{entry->self, static_cast<RfbenchSignalSourceV1 const *>(entry->table), impl->enums, impl->context.prefix};
  }
}

std::optional<Waveform> Instrument::waveform(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_WAVEFORM_V1, index, known_waveform_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return Waveform{entry->self, static_cast<RfbenchWaveformV1 const *>(entry->table), impl->enums, impl->context.prefix, index};
  }
}

std::optional<PowerSensor> Instrument::power_sensor(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_POWER_SENSOR_V1, index, known_power_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return PowerSensor{entry->self, static_cast<RfbenchPowerSensorV1 const *>(entry->table), impl->enums, impl->context.prefix, index};
  }
}

std::optional<SParameters> Instrument::s_parameters(std::uint32_t index) const {
  if(CapabilityEntry const *const entry = impl->instance(RFBENCH_S_PARAMETERS_V1, index, known_s_parameters_size); entry == nullptr) {
    return std::nullopt;
  } else {
    return SParameters{entry->self, static_cast<RfbenchSParametersV1 const *>(entry->table), impl->enums, impl->context.prefix, index};
  }
}

std::expected<void, Error> Instrument::outputs_off() const {
  RfbenchInstrumentOps const &ops = *impl->handle.ops;
  if(ops.struct_size < outputs_off_size || ops.outputs_off == nullptr) {
    return {};
  }
  return checked([&](RfbenchError *error) { return ops.outputs_off(impl->handle.self, error); });
}

bool Instrument::has_outputs() const noexcept {
  RfbenchInstrumentOps const &ops = *impl->handle.ops;
  return ops.struct_size >= outputs_off_size && ops.outputs_off != nullptr;
}

bool Instrument::take_mode_change() const noexcept { return impl->context.mode_changed.exchange(false); }

std::optional<Event> Instrument::take_event() const {
  std::scoped_lock const lock{impl->context.events_mutex};
  std::optional<Event> event = impl->context.last_event;
  impl->context.last_event = std::nullopt;
  return event;
}

std::string const &Instrument::address() const noexcept { return impl->context.prefix; }

void Instrument::abort() const noexcept { impl->handle.ops->abort(impl->handle.self); }

} // namespace rfbench
