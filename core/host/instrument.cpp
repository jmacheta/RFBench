#include "rfbench/instrument.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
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
constexpr std::uint32_t max_points = 1U << 24U; // what a driver may ask for with BUFFER_TOO_SMALL

// The fields of the C tables this core calls: a table's struct_size must cover them.
constexpr std::size_t known_ops_size = offsetof(RfbenchInstrumentOps, close) + sizeof(RfbenchInstrumentOps::close);
constexpr std::size_t known_spectrum_size = offsetof(RfbenchSpectrumV1, acquire) + sizeof(RfbenchSpectrumV1::acquire);
constexpr std::size_t known_iq_size = offsetof(RfbenchIqV1, stop) + sizeof(RfbenchIqV1::stop);
constexpr std::size_t known_settings_size = offsetof(RfbenchDeviceSettingsV1, set) + sizeof(RfbenchDeviceSettingsV1::set);
constexpr std::size_t known_source_size = offsetof(RfbenchSignalSourceV1, configure) + sizeof(RfbenchSignalSourceV1::configure);
constexpr std::size_t outputs_off_size = offsetof(RfbenchInstrumentOps, outputs_off) + sizeof(RfbenchInstrumentOps::outputs_off);
constexpr std::size_t max_iq_samples = std::numeric_limits<std::uint32_t>::max(); // a block's capacity is a uint32_t

/**
 * Makes an Error of a failed call. A status this core does not know is RFBENCH_ERROR_INTERNAL.
 *
 * @param status what the driver returned
 * @param error what it filled
 *
 * @return the error
 */
[[nodiscard]] Error make_error(RfbenchStatus status, RfbenchError const &error) {
  return {.status = status > RFBENCH_ERROR_WRONG_MODE ? RFBENCH_ERROR_INTERNAL : status,
          .field = error.field,
          .message = std::string{error.message, strnlen(error.message, sizeof(error.message))}};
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
  return {.struct_size = sizeof(RfbenchHost), .reserved0 = 0, .context = &prefix, .log = host_log, .event = event};
}

// The context of an instrument's host.
struct InstrumentHost {
  std::string prefix;                     // the address, which every message starts with
  std::atomic<bool> mode_changed = false; // set by the driver's event from any thread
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
 * The event function of an instrument's host: a mode switch is noted for take_mode_change, and every event is logged.
 *
 * @param context the InstrumentHost
 * @param kind what happened
 * @param message the text
 */
void instrument_event(void *context, RfbenchEventKind kind, char const *message) noexcept {
  auto &host = *static_cast<InstrumentHost *>(context);
  if(kind == RFBENCH_EVENT_MODE_CHANGED) {
    host.mode_changed = true;
  }
  try { // a C caller must not see an exception
    host_log(&host.prefix, kind == RFBENCH_EVENT_MODE_CHANGED ? RFBENCH_LOG_INFO : RFBENCH_LOG_WARNING,
             ("event " + std::to_string(static_cast<std::uint32_t>(kind)) + ": " + (message == nullptr ? "" : message)).c_str());
  } catch(...) {
  }
}

} // namespace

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
  settings.trigger_level_dbm = settings.input_impedance_ohm = settings.external_reference_hz = nan;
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

RfbenchValue make_value(RfbenchValueType type) noexcept {
  RfbenchValue value{};
  value.struct_size = sizeof(RfbenchValue);
  value.type = type;
  return value;
}

Spectrum::Spectrum(void *self, RfbenchSpectrumV1 const *table) noexcept : self{self}, table{table} {}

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
  return applied;
}

std::expected<RfbenchSpectrumSettings, Error> Spectrum::settings() const { return configure(make_spectrum_settings()); }

std::expected<Trace, Error> Spectrum::acquire(std::chrono::nanoseconds timeout) const {
  std::uint32_t capacity = last_points != 0 ? last_points : default_points;
  for(int attempt = 0;; ++attempt) {
    Trace trace{.levels = std::vector<float>(capacity),
                .flags = 0,
                .start_hz = nan,
                .stop_hz = nan,
                .level_accuracy_db = nan,
                .start_ns = 0,
                .end_ns = 0,
                .unit = RFBENCH_UNIT_DBM,
                .calibration = RFBENCH_CALIBRATION_INSTRUMENT,
                .time_source = RFBENCH_TIME_HOST,
                .settings_generation = 0,
                .applied = make_spectrum_settings(),
                .negative_levels = std::vector<float>(capacity, static_cast<float>(nan))};
    RfbenchTrace raw{};
    raw.struct_size = sizeof(raw);
    raw.capacity = capacity;
    raw.levels = trace.levels.data();
    raw.negative_levels = trace.negative_levels.data();
    raw.start_hz = raw.stop_hz = raw.level_accuracy_db = nan;
    RfbenchError error{};
    RfbenchStatus const status = table->acquire(self, timeout.count(), &raw, &trace.applied, &error);
    if(status == RFBENCH_ERROR_BUFFER_TOO_SMALL && attempt == 0 && raw.points > capacity && raw.points <= max_points) {
      capacity = raw.points; // the next call delivers the same trace
      continue;
    }
    if(status != RFBENCH_OK) {
      return std::unexpected{make_error(status, error)};
    }
    if(raw.points > capacity) {
      return std::unexpected{internal_error("the driver wrote more points than the buffer holds")};
    }
    last_points = raw.points;
    trace.levels.resize(raw.points);
    bool const negative = trace.applied.detector == RFBENCH_DETECTOR_AUTO_PEAK && raw.points > 0 && !std::isnan(trace.negative_levels.front());
    trace.negative_levels.resize(negative ? raw.points : 0);
    trace.flags = raw.flags;
    trace.start_hz = raw.start_hz;
    trace.stop_hz = raw.stop_hz;
    trace.level_accuracy_db = raw.level_accuracy_db;
    trace.start_ns = raw.start_ns;
    trace.end_ns = raw.end_ns;
    trace.unit = raw.unit;
    trace.calibration = raw.calibration;
    trace.time_source = raw.time_source;
    trace.settings_generation = raw.settings_generation;
    return trace;
  }
}

Iq::Iq(void *self, RfbenchIqV1 const *table) noexcept : self{self}, table{table} {}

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
  return applied;
}

std::expected<RfbenchIqSettings, Error> Iq::settings() const { return configure(make_iq_settings()); }

std::expected<void, Error> Iq::start() const {
  return checked([&](RfbenchError *error) { return table->start(self, error); });
}

std::expected<IqBlock, Error> Iq::read(std::chrono::nanoseconds timeout, std::span<std::complex<float>> samples) const {
  RfbenchIqBlock raw{};
  raw.struct_size = sizeof(raw);
  raw.capacity = static_cast<std::uint32_t>(std::min(samples.size(), max_iq_samples));
  raw.samples = samples.data();
  raw.full_scale = raw.level_accuracy_db = nan;
  auto const result = checked([&](RfbenchError *error) { return table->read(self, timeout.count(), &raw, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  if(raw.count > raw.capacity) {
    return std::unexpected{internal_error("the driver wrote more samples than the buffer holds")};
  }
  return IqBlock{.count = raw.count,
                 .flags = raw.flags,
                 .first_sample = raw.first_sample,
                 .settings_generation = raw.settings_generation,
                 .full_scale = raw.full_scale,
                 .level_accuracy_db = raw.level_accuracy_db,
                 .time_ns = raw.time_ns,
                 .calibration = raw.calibration,
                 .time_source = raw.time_source};
}

void Iq::stop() const noexcept { table->stop(self); }

SignalSource::SignalSource(void *self, RfbenchSignalSourceV1 const *table) noexcept : self{self}, table{table} {}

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

DeviceSettings::DeviceSettings(void *self, RfbenchDeviceSettingsV1 const *table) noexcept : self{self}, table{table} {}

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
    descriptors.push_back({.type = raw.type,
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

std::expected<RfbenchValue, Error> DeviceSettings::get(std::string const &name) const {
  RfbenchValue value = make_value(RFBENCH_VALUE_BOOL);
  auto const result = checked([&](RfbenchError *error) { return table->get(self, name.c_str(), &value, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return value;
}

std::expected<RfbenchValue, Error> DeviceSettings::set(std::string const &name, RfbenchValue const &requested) const {
  RfbenchValue applied = make_value(requested.type);
  auto const result = checked([&](RfbenchError *error) { return table->set(self, name.c_str(), &requested, &applied, error); });
  if(!result.has_value()) {
    return std::unexpected{result.error()};
  }
  return applied;
}

// The instrument's host and handle; it lives on the heap so that the host's context stays valid when the Instrument moves.
struct Instrument::Impl {
  InstrumentHost context;
  RfbenchHost host{};
  RfbenchInstrument handle{.self = nullptr, .ops = nullptr};
  std::unique_ptr<IqSpectrum> derived; // the spectrum from IQ of an instrument without a spectrum of its own

  Impl() = default;
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  ~Impl();
};

Instrument::Impl::~Impl() {
  derived.reset(); // it stops the stream before the driver closes
  if(handle.ops != nullptr) {
    handle.ops->close(handle.self);
  }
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
  impl->host = {.struct_size = sizeof(RfbenchHost), .reserved0 = 0, .context = &impl->context, .log = instrument_log, .event = instrument_event};
  std::string const text{address};
  RfbenchInstrument handle{.self = nullptr, .ops = nullptr};
  auto const opened = checked([&](RfbenchError *error) { return driver->driver->open(&impl->host, text.c_str(), &handle, error); });
  if(!opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  if(handle.self == nullptr || handle.ops == nullptr || handle.ops->struct_size < known_ops_size) {
    return std::unexpected{internal_error("the driver returned no usable instrument")}; // there is nothing to close without a table
  }
  impl->handle = handle; // from here the Impl closes it
  if(constexpr std::uint32_t known_flags = RFBENCH_INSTRUMENT_CONCURRENT_READ; (handle.ops->flags & ~known_flags) != 0) {
    return std::unexpected{internal_error("the instrument has flags this core does not know")};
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
  if(impl->derived != nullptr) {
    identity.capabilities.emplace_back(RFBENCH_SPECTRUM_V1);
    identity.active_capabilities.emplace_back(RFBENCH_SPECTRUM_V1);
  }
  return identity;
}

std::optional<DeviceSettings> Instrument::device_settings() const {
  auto const *const table = static_cast<RfbenchDeviceSettingsV1 const *>(impl->handle.ops->capability(impl->handle.self, RFBENCH_DEVICE_SETTINGS_V1));
  if(table == nullptr) {
    return std::nullopt;
  }
  if(table->struct_size < known_settings_size) {
    log(RFBENCH_LOG_WARNING, impl->context.prefix + ": the device_settings.v1 table is too small");
    return std::nullopt;
  }
  return DeviceSettings{impl->handle.self, table};
}

std::optional<SignalSource> Instrument::signal_source() const {
  auto const *const table = static_cast<RfbenchSignalSourceV1 const *>(impl->handle.ops->capability(impl->handle.self, RFBENCH_SIGNAL_SOURCE_V1));
  if(table == nullptr) {
    return std::nullopt;
  }
  if(table->struct_size < known_source_size) {
    log(RFBENCH_LOG_WARNING, impl->context.prefix + ": the signal_source.v1 table is too small");
    return std::nullopt;
  }
  return SignalSource{impl->handle.self, table};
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

std::string const &Instrument::address() const noexcept { return impl->context.prefix; }

void Instrument::abort() const noexcept { impl->handle.ops->abort(impl->handle.self); }

std::optional<Spectrum> Instrument::spectrum() const {
  if(impl->derived != nullptr) {
    return Spectrum{impl->derived.get(), &driver::spectrum_v1<IqSpectrum>};
  }
  auto const *const table = static_cast<RfbenchSpectrumV1 const *>(impl->handle.ops->capability(impl->handle.self, RFBENCH_SPECTRUM_V1));
  if(table == nullptr) {
    return std::nullopt;
  }
  if(table->struct_size < known_spectrum_size) {
    log(RFBENCH_LOG_WARNING, impl->context.prefix + ": the spectrum.v1 table is too small");
    return std::nullopt;
  }
  return Spectrum{impl->handle.self, table};
}

std::optional<Iq> Instrument::iq() const {
  auto const *const table = static_cast<RfbenchIqV1 const *>(impl->handle.ops->capability(impl->handle.self, RFBENCH_IQ_V1));
  if(table == nullptr) {
    return std::nullopt;
  }
  if(table->struct_size < known_iq_size) {
    log(RFBENCH_LOG_WARNING, impl->context.prefix + ": the iq.v1 table is too small");
    return std::nullopt;
  }
  return Iq{impl->handle.self, table};
}

} // namespace rfbench
