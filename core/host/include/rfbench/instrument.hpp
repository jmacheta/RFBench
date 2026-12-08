#ifndef RFBENCH_INSTRUMENT_HPP
#define RFBENCH_INSTRUMENT_HPP

#include <chrono>
#include <complex>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/plugin.h"
#include "rfbench/result.hpp"

// The engine's side of the instrument interface: C++ objects over the C tables of the drivers. Calls on one instrument come from one thread
// at a time, as plugin.h requires.

namespace rfbench {

// Why a call failed.
struct Error {
  RfbenchStatus status;
  std::uint64_t field; // the fields bit of the setting that failed, 0 when none
  std::string message;
};

// A device that a driver found.
struct DeviceInfo {
  std::string address;
  std::string driver;
  std::string vendor;
  std::string model;
  std::string serial;
  std::string label;
};

// An instrument's identity as a copy.
struct Identity {
  std::string vendor;
  std::string model;
  std::string serial;
  std::string firmware;
  std::string options;
  std::vector<std::string> capabilities;
  std::vector<std::string> active_capabilities;
};

// One capability instance of an instrument: {id, index, name}, e.g. {"iq.v1", 1, "rx1"}.
struct CapabilityInstance {
  std::string id;
  std::uint32_t index; // the instance's number within its class
  std::string name;    // the name the driver gives it, for people
  std::uint32_t flags; // RfbenchCapabilityFlags the engine knows
};

// The limits as a copy; the pointers of limits are nullptr, the lists are in the vectors.
struct SpectrumLimits {
  RfbenchSpectrumLimits limits;
  std::vector<double> rbw_values;
  std::vector<std::uint32_t> points_values;
};

// A trace the driver wrote into the block the caller passed, before it closes into a Result. The members of trace point into block,
// which the holder may change until it publishes the result.
struct PooledTrace {
  ResultBlock block;               // the memory the driver wrote, owned by the instrument's BufferPool
  RfbenchTrace trace{};            // what the driver filled, sanitized
  RfbenchSpectrumSettings applied; // the settings the trace was taken with
};

// Applied waveform settings as a copy: the fields of settings and the per-channel descriptions; settings.channels is nullptr.
struct WaveformSettings {
  RfbenchWaveformSettings settings;
  std::vector<WaveformChannelInfo> channels;
};

// A waveform record the driver wrote into the block the caller passed, before it closes into a Result. The data of record point into block.
struct PooledRecord {
  ResultBlock block;                              // the memory the driver wrote
  RfbenchWaveformBlock record{};                  // what the driver filled, sanitized
  WaveformSettings applied;                       // the settings the record was taken with, with the per-channel descriptions
  std::vector<std::uint32_t> channel_of_position; // the input channel behind each position, empty when the position is the input's number
  std::vector<std::uint32_t> segment_flags;       // the driver's per-segment RfbenchResultFlags, empty when no segment carries any
  std::vector<RfbenchTimestamp> segment_times;    // the driver's times, copied and sanitized
};

// Something the device reported happened by itself, as the host of an instrument keeps the last one.
struct Event {
  RfbenchEventKind kind;
  std::string capability;  // the class ID of the instance the event concerns, empty for the whole instrument
  std::uint32_t index = 0; // the instance's number within that class
  std::string message;
};

// Why an acquire into a block failed; points_needed is the points the trace has for BUFFER_TOO_SMALL, 0 for every other failure.
struct AcquireFailure {
  Error error;
  std::uint32_t points_needed = 0;
};

// A device setting's description as a copy; the pointers of its fields are nullptr.
struct SettingDescriptor {
  RfbenchValueType type;
  std::uint32_t flags; // RfbenchSettingFlags
  std::string name;
  std::string label;
  std::string help;
  std::string unit;
  RfbenchRange range; // NaN for what the setting does not have
  std::vector<std::string> choices;
};

// A device setting's value; it owns its text, so it stays valid as long as the caller keeps it.
struct Value {
  RfbenchValueType type = RFBENCH_VALUE_BOOL;
  std::int64_t integer = 0;
  double number = 0;
  bool boolean = false;
  std::string text{}; // the choice or the text, empty when the type carries none
};

// What came with a block of IQ samples; the samples are in the caller's buffer.
struct IqBlock {
  std::uint32_t count;               // samples written
  std::uint32_t flags;               // RfbenchResultFlags
  std::uint64_t first_sample;        // index since start; a jump shows lost samples
  std::uint64_t settings_generation; // the generation every sample was taken in
  double full_scale;                 // the sample magnitude of 0 dBFS
  double level_accuracy_db;          // NaN when unknown
  RfbenchTimestamp time;             // the time of the first sample
  RfbenchCalibration calibration;
  std::vector<std::uint64_t> trigger_samples; // the checked trigger positions of the block, the same list the Result carries
};

/**
 * Asks every registered driver for its devices. A driver that fails is logged and skipped.
 *
 * @return the devices, driver by driver
 */
[[nodiscard]] std::vector<DeviceInfo> discover();

/**
 * Makes spectrum settings that request nothing: struct_size is set, the doubles are NaN, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings make_spectrum_settings() noexcept;

/**
 * Makes IQ settings that request nothing: struct_size is set, the doubles are NaN, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchIqSettings make_iq_settings() noexcept;

/**
 * Makes signal source settings that request nothing: struct_size is set, the doubles are NaN, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSignalSourceSettings make_source_settings() noexcept;

/**
 * Makes waveform settings that request nothing: struct_size is set, the doubles are NaN, the trigger requests no level and no
 * holdoff, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchWaveformSettings make_waveform_settings() noexcept;

/**
 * Makes power sensor settings that request nothing: struct_size is set, the doubles are NaN, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchPowerSensorSettings make_power_sensor_settings() noexcept;

/**
 * Makes S-parameter settings that request nothing: struct_size is set, the doubles are NaN, everything else is zero.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSParametersSettings make_s_parameters_settings() noexcept;

/**
 * Tells the least block size that holds a waveform record of these settings: the room of every channel is rounded so that the strides
 * derived from it still fit every segment, the way Waveform::acquire_into lays the block out.
 *
 * @param shape the applied settings naming the record
 * @param bytes_per_sample the bytes of one sample of the format
 *
 * @return the bytes, 0 when the settings name no usable record
 */
[[nodiscard]] std::size_t waveform_record_bytes(RfbenchWaveformSettings const &shape, std::size_t bytes_per_sample);

// Records which unknown enumeration values of an instrument were already logged; one per instrument, shared with its capability handles.
struct EnumLog {
  std::mutex mutex;
  std::set<std::string> seen;
};

// The spectrum.v1 capability of an open instrument; it stays valid while the instrument is open, also after the Instrument object moved.
class Spectrum {
public:
  /**
   * Reads the limits for the current settings.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<SpectrumLimits, Error> limits() const;

  /**
   * Applies the requested groups.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSpectrumSettings, Error> configure(RfbenchSpectrumSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSpectrumSettings, Error> settings() const;

  /**
   * Takes one trace into a block the caller owns. The driver writes into the block as into its own memory and the trace is not yet
   * a Result: the holder may still fold trace modes into it before publishing.
   *
   * @param timeout how long to wait for the trace
   * @param block the memory to write into, at least two channels of F32 samples; the result keeps its ownership
   *
   * @return the trace, its block and what it was taken with, or why the driver failed, with the points needed when the block was too small
   */
  [[nodiscard]] std::expected<PooledTrace, AcquireFailure> acquire_into(std::chrono::nanoseconds timeout, ResultBlock block) const;

  /**
   * Tells whether this driver starts its sweep in a call of its own: one whose healthy start outlives an acquire slice.
   *
   * @return true when the table has a start
   */
  [[nodiscard]] bool has_start() const noexcept;

  /**
   * Starts the sweep, as a call of its own for the room its start needs; starting a running sweep does nothing.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> start() const;

  /**
   * Stops the driver stream this instance started in its acquire; stopping a stream that does not run, or a driver that has none,
   * does nothing.
   */
  void stop() const noexcept;

  /**
   * Takes one trace into a block of its own. The block starts with the points of the last trace (1001 before the first) and grows
   * once when the driver says it is too small.
   *
   * @param timeout how long to wait for the trace
   *
   * @return the result, which shares its block with the memory it was read into, or why the driver failed
   */
  [[nodiscard]] std::expected<Result, Error> acquire(std::chrono::nanoseconds timeout) const;

  /**
   * Tells the instance's number within spectrum.v1 this handle reads.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

private:
  friend class Instrument;
  Spectrum(void *self, RfbenchSpectrumV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept;

  void *self;
  RfbenchSpectrumV1 const *table;
  std::shared_ptr<EnumLog> enums;        // the unknown enumeration values logged for this instrument
  std::string address;                   // the instrument's address, the prefix of the log line
  std::uint32_t instance;                // the instance's number within the class
  mutable std::uint32_t last_points = 0; // the points of the last trace, 0 before the first
};

// The iq.v1 capability of an open instrument, valid like Spectrum. read runs on an acquisition thread, which may be another one than the
// thread of the other calls only when the instrument has RFBENCH_INSTRUMENT_CONCURRENT_READ.
class Iq {
public:
  /**
   * Reads the limits for the current settings.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchIqLimits, Error> limits() const;

  /**
   * Applies the requested groups.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchIqSettings, Error> configure(RfbenchIqSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchIqSettings, Error> settings() const;

  /**
   * Starts streaming with the applied settings.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> start() const;

  /**
   * Reads the next samples as soon as at least one is there.
   *
   * @param timeout how long to wait for the first sample
   * @param samples the buffer to fill; the applied format must be RFBENCH_SAMPLES_CF32
   *
   * @return what came with the samples, or why the driver failed
   */
  [[nodiscard]] std::expected<IqBlock, Error> read(std::chrono::nanoseconds timeout, std::span<std::complex<float>> samples) const;

  /**
   * Reads the next samples into a block the caller owns and closes the block into a result; the applied format must be
   * RFBENCH_SAMPLES_CF32. The result owns the block: what the driver wrote is what the result views.
   *
   * @param timeout how long to wait for the first sample
   * @param block the memory to write into
   *
   * @return the result, or why the driver failed
   */
  [[nodiscard]] std::expected<Result, Error> read(std::chrono::nanoseconds timeout, ResultBlock block) const;

  /** Stops streaming. */
  void stop() const noexcept;

  /**
   * Tells the instance's number within iq.v1 this handle reads.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

private:
  friend class Instrument;
  Iq(void *self, RfbenchIqV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept;

  void *self;
  RfbenchIqV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
  std::uint32_t instance;         // the instance's number within the class
};

// The signal_source.v1 capability of an open instrument, valid like Spectrum.
class SignalSource {
public:
  /**
   * Reads the limits.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSignalSourceLimits, Error> limits() const;

  /**
   * Applies the requested groups.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSignalSourceSettings, Error> configure(RfbenchSignalSourceSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSignalSourceSettings, Error> settings() const;

private:
  friend class Instrument;
  SignalSource(void *self, RfbenchSignalSourceV1 const *table, std::shared_ptr<EnumLog> enums, std::string address) noexcept;

  void *self;
  RfbenchSignalSourceV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
};

// The waveform.v1 capability of an open instrument, valid like Spectrum.
class Waveform {
public:
  /**
   * Reads the limits for the current settings.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchWaveformLimits, Error> limits() const;

  /**
   * Applies the requested groups and copies out the per-channel descriptions the driver answered with.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<WaveformSettings, Error> configure(RfbenchWaveformSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<WaveformSettings, Error> settings() const;

  /**
   * Arms the trigger: the next acquire waits for it per the trigger settings.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> arm() const;

  /**
   * Takes one record into a block the caller owns. The driver writes into the block as into its own memory.
   *
   * @param timeout how long to wait for the record
   * @param block the memory to write into; the result keeps its ownership
   *
   * @return the record, its block and what it was taken with, or why the driver failed
   */
  [[nodiscard]] std::expected<PooledRecord, Error> acquire_into(std::chrono::nanoseconds timeout, ResultBlock block) const;

  /**
   * Takes one record into a block of its own, sized from the settings the driver answers a too-small first try with.
   *
   * @param timeout how long to wait for the record
   *
   * @return the result, which shares its block with the memory it was read into, or why the driver failed
   */
  [[nodiscard]] std::expected<Result, Error> acquire(std::chrono::nanoseconds timeout) const;

  /**
   * Tells the instance's number within waveform.v1 this handle reads.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

private:
  friend class Instrument;
  Waveform(void *self, RfbenchWaveformV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept;

  /**
   * Copies out the driver's per-channel array while its texts stay valid.
   *
   * @param channels the array of pointers the driver filled, count entries
   * @param count the entries
   *
   * @return the owned copies
   */
  [[nodiscard]] static std::vector<WaveformChannelInfo> copy_channels(RfbenchWaveformChannel const *const *channels, std::uint32_t count);

  void *self;
  RfbenchWaveformV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
  std::uint32_t instance;         // the instance's number within the class
};

// The power_sensor.v1 capability of an open instrument, valid like Spectrum.
class PowerSensor {
public:
  /**
   * Reads the limits.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchPowerSensorLimits, Error> limits() const;

  /**
   * Applies the requested groups.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchPowerSensorSettings, Error> configure(RfbenchPowerSensorSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchPowerSensorSettings, Error> settings() const;

  /**
   * Takes one reading and closes it into a result without a data block.
   *
   * @param timeout how long to wait for a reading
   *
   * @return the result, or why the driver failed
   */
  [[nodiscard]] std::expected<Result, Error> read(std::chrono::nanoseconds timeout) const;

  /**
   * Tells the instance's number within power_sensor.v1 this handle reads.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

private:
  friend class Instrument;
  PowerSensor(void *self, RfbenchPowerSensorV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept;

  void *self;
  RfbenchPowerSensorV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
  std::uint32_t instance;         // the instance's number within the class
};

// The s_parameters.v1 capability of an open instrument, valid like Spectrum.
class SParameters {
public:
  /**
   * Reads the limits for the current settings.
   *
   * @return the limits, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSParametersLimits, Error> limits() const;

  /**
   * Applies the requested groups. The host does not check the stimulus level against the engine's safety limit: InstrumentControl does.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the settings as the instrument has them now, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSParametersSettings, Error> configure(RfbenchSParametersSettings const &requested) const;

  /**
   * Reads the settings back.
   *
   * @return the settings as the instrument has them, or why the driver failed
   */
  [[nodiscard]] std::expected<RfbenchSParametersSettings, Error> settings() const;

  /**
   * Takes one sweep into a block the caller owns and closes it into a result. The block holds the sweep of shape: its points of every
   * parameter in the CF32 format, one channel per parameter bit.
   *
   * @param timeout how long to wait for the sweep
   * @param shape the applied settings that name the sweep to take: points and parameters
   * @param block the memory to write into; the result keeps its ownership
   *
   * @return the result, or why the driver failed, with the points needed when the block was too small
   */
  [[nodiscard]] std::expected<Result, AcquireFailure> acquire_into(std::chrono::nanoseconds timeout, RfbenchSParametersSettings const &shape,
                                                                   ResultBlock block) const;

  /**
   * Takes one sweep into a block of its own, sized from the settings the driver answers.
   *
   * @param timeout how long to wait for the sweep
   *
   * @return the result, or why the driver failed
   */
  [[nodiscard]] std::expected<Result, Error> acquire(std::chrono::nanoseconds timeout) const;

  /**
   * Tells the instance's number within s_parameters.v1 this handle reads.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

private:
  friend class Instrument;
  SParameters(void *self, RfbenchSParametersV1 const *table, std::shared_ptr<EnumLog> enums, std::string address, std::uint32_t index) noexcept;

  void *self;
  RfbenchSParametersV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
  std::uint32_t instance;         // the instance's number within the class
};

// The device_settings.v1 capability of an open instrument, valid like Spectrum. The values its get and set return own their text.
class DeviceSettings {
public:
  /**
   * Reads the descriptions of all settings.
   *
   * @return the descriptors, or why the driver failed
   */
  [[nodiscard]] std::expected<std::vector<SettingDescriptor>, Error> describe() const;

  /**
   * Reads a setting.
   *
   * @param name the setting's name
   *
   * @return its value, or why the driver failed
   */
  [[nodiscard]] std::expected<Value, Error> get(std::string const &name) const;

  /**
   * Sets a setting.
   *
   * @param name the setting's name
   * @param value the new value, of the setting's type
   *
   * @return the value the device took, or why the driver failed
   */
  [[nodiscard]] std::expected<Value, Error> set(std::string const &name, Value const &value) const;

  /**
   * Runs an action (a zero, an autoset), as pressing the device's button does.
   *
   * @param name the action's name
   *
   * @return nothing, why the driver failed, or RFBENCH_ERROR_UNSUPPORTED when the instrument has no actions
   */
  [[nodiscard]] std::expected<void, Error> run(std::string const &name) const;

private:
  friend class Instrument;
  DeviceSettings(void *self, RfbenchDeviceSettingsV1 const *table, std::shared_ptr<EnumLog> enums, std::string address) noexcept;

  void *self;
  RfbenchDeviceSettingsV1 const *table;
  std::shared_ptr<EnumLog> enums; // the unknown enumeration values logged for this instrument
  std::string address;            // the instrument's address, the prefix of the log line
};

// An open instrument; it is closed when the object is destroyed.
class Instrument {
public:
  /**
   * Opens the instrument at an address with the driver that the address names before its first ':'.
   *
   * @param address a device's address, e.g. "sim:spectrum"
   *
   * @return the instrument, or why it could not be opened
   */
  [[nodiscard]] static std::expected<Instrument, Error> open(std::string_view address);

  Instrument(Instrument &&other) noexcept;
  Instrument &operator=(Instrument &&other) noexcept;
  Instrument(Instrument const &) = delete;
  Instrument &operator=(Instrument const &) = delete;
  ~Instrument();

  /**
   * Reads the identity; the capabilities include the spectrum.v1 that the engine derives from iq.v1.
   *
   * @return a copy of it, or why the driver failed
   */
  [[nodiscard]] std::expected<Identity, Error> identity() const;

  /**
   * Lists the instrument's capability instances, in the order the driver enumerates them; a spectrum derived from IQ has its own entry.
   *
   * @return the instances, or why the driver failed
   */
  [[nodiscard]] std::expected<std::vector<CapabilityInstance>, Error> capabilities() const;

  /**
   * Gets a spectrum.v1 instance: the instrument's own, or for instance 0 the engine's spectrum from its first iq.v1, which reads the IQ
   * stream itself.
   *
   * @param index the instance's number within spectrum.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<Spectrum> spectrum(std::uint32_t index = 0) const;

  /**
   * Gets an iq.v1 instance.
   *
   * @param index the instance's number within iq.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<Iq> iq(std::uint32_t index = 0) const;

  /**
   * Gets a device_settings.v1 instance.
   *
   * @param index the instance's number within device_settings.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<DeviceSettings> device_settings(std::uint32_t index = 0) const;

  /**
   * Gets a signal_source.v1 instance.
   *
   * @param index the instance's number within signal_source.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<SignalSource> signal_source(std::uint32_t index = 0) const;

  /**
   * Gets a waveform.v1 instance.
   *
   * @param index the instance's number within waveform.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<Waveform> waveform(std::uint32_t index = 0) const;

  /**
   * Gets a power_sensor.v1 instance.
   *
   * @param index the instance's number within power_sensor.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<PowerSensor> power_sensor(std::uint32_t index = 0) const;

  /**
   * Gets an s_parameters.v1 instance.
   *
   * @param index the instance's number within s_parameters.v1
   *
   * @return the capability, or nothing when the instrument has no such instance
   */
  [[nodiscard]] std::optional<SParameters> s_parameters(std::uint32_t index = 0) const;

  /**
   * Switches every output off; an instrument without outputs has nothing to do.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> outputs_off() const;

  /**
   * Tells whether the instrument has outputs: its driver switches them off.
   *
   * @return true when the driver has outputs_off
   */
  [[nodiscard]] bool has_outputs() const noexcept;

  /**
   * Tells whether the driver reported a mode switch since the last call, and forgets it.
   *
   * @return true once after each RFBENCH_EVENT_MODE_CHANGED
   */
  [[nodiscard]] bool take_mode_change() const noexcept;

  /**
   * Takes the last event the driver reported, with the capability instance it concerns, and forgets it.
   *
   * @return the event, nothing when the driver reported none since the last take
   */
  [[nodiscard]] std::optional<Event> take_event() const;

  /**
   * Tells the address it was opened with.
   *
   * @return the address
   */
  [[nodiscard]] std::string const &address() const noexcept;

  /** Makes the call that runs on the instrument return RFBENCH_ERROR_ABORTED; unlike every other function it may be called from another thread. */
  void abort() const noexcept;

  /**
   * Tells whether the driver declared a spectrum.v1 instance of its own, one with an unusable table included.
   *
   * @return true when the instrument's spectrum is not the derived one
   */
  [[nodiscard]] bool has_own_spectrum() const;

private:
  struct Impl;
  explicit Instrument(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench

#endif
