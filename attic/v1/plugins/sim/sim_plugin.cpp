// The simulated instruments: the spectrum analyzer (sim:spectrum), the IQ source (sim:iq) and the two-source sim:dual that tests
// and demos use without hardware, and the instruments a scenario drives (sim:scenario, sim:{...}, sim:<file>.json) with every
// capability class and injectable faults, in scenario.cpp.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <numbers>
#include <random>
#include <string>
#include <string_view>
#include <thread>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"
#include "scenario.hpp"

namespace {

using rfbench::driver::fail;
using rfbench::driver::Result;
using rfbench::sim::outputs_off_count;
using namespace std::chrono_literals;

constexpr std::string_view address = "sim:spectrum";
constexpr std::string_view iq_address = "sim:iq";
constexpr std::string_view dual_address = "sim:dual"; // the two-source instrument, for tests; discover leaves it out
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double max_frequency_hz = 6e9;
constexpr double noise_floor_dbm_at_1khz = -100.0; // per bin, scales with 10 log10 of the RBW
constexpr double tone_hz = 1e9;
constexpr double tone_dbm = -30.0;
constexpr double rbw_enbw_ratio = 1.065; // of a Gaussian filter
constexpr int detector_samples = 8;      // noise samples per point that the detectors combine
constexpr std::array<double, 7> rbw_values{1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6};
constexpr std::array<char const *, 4> capabilities{RFBENCH_SPECTRUM_V1, RFBENCH_DEVICE_SETTINGS_V1, RFBENCH_SIGNAL_SOURCE_V1, nullptr};
constexpr RfbenchRange source_frequency_range{.min = 1e6, .max = 6e9};
constexpr RfbenchRange source_level_range{.min = -100.0, .max = 20.0}; // above the engine's default limit, which the tests rely on
constexpr std::uint64_t supported_fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR |
                                           RFBENCH_SPECTRUM_TRACE_MODE | RFBENCH_SPECTRUM_REFERENCE_LEVEL;
constexpr RfbenchRange frequency_range{.min = 0.0, .max = max_frequency_hz};
constexpr RfbenchRange span_range{.min = 1.0, .max = max_frequency_hz};
constexpr RfbenchRange points_range{.min = 11.0, .max = 10001.0};
constexpr RfbenchRange reference_level_range{.min = -150.0, .max = 30.0};
constexpr std::uint32_t detectors = 1U << RFBENCH_DETECTOR_PEAK | 1U << RFBENCH_DETECTOR_SAMPLE | 1U << RFBENCH_DETECTOR_RMS;
constexpr RfbenchSpectrumSettings initial{.struct_size = sizeof(RfbenchSpectrumSettings),
                                          .points = 1001,
                                          .fields = supported_fields,
                                          .center_hz = 3e9,
                                          .span_hz = 6e9,
                                          .rbw_hz = 1e6,
                                          .vbw_hz = nan,
                                          .reference_level_dbm = 0.0,
                                          .reference_level_offset_db = nan,
                                          .attenuation_db = nan,
                                          .sweep_time_s = nan,
                                          .input_impedance_ohm = nan,
                                          .external_reference_hz = nan,
                                          .detector = RFBENCH_DETECTOR_PEAK,
                                          .trace_mode = RFBENCH_TRACE_CLEAR_WRITE,
                                          .average_count = 0,
                                          .frequency_reference = RFBENCH_REFERENCE_INTERNAL,
                                          .rbw_auto = true,
                                          .vbw_auto = false,
                                          .attenuation_auto = false,
                                          .sweep_time_auto = false,
                                          .preamp = false,
                                          .reserved0 = {},
                                          .trigger =
                                              RfbenchTrigger{.struct_size = sizeof(RfbenchTrigger), // free-running sweep: AUTO on its own input
                                                             .source = RFBENCH_TRIGGER_SOURCE_CHANNEL,
                                                             .type = RFBENCH_TRIGGER_TYPE_EDGE,
                                                             .level = nan,
                                                             .holdoff_s = nan,
                                                             .period_s = nan},
                                          .settings_generation = 1};

constexpr std::array<char const *, 3> iq_capabilities{RFBENCH_IQ_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::uint64_t iq_fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_REFERENCE_LEVEL | RFBENCH_IQ_FORMAT;
constexpr RfbenchRange sample_rate_range{.min = 1.0, .max = 100e6}; // 1 Hz lets a test wait for a sample as long as it likes
constexpr double iq_buffer_s = 1.0;                                 // what the source keeps for a late reader before it drops samples
constexpr std::chrono::milliseconds read_slice = 1ms;               // how long a read sleeps before it looks at the clock and abort again
constexpr RfbenchIqSettings iq_initial{.struct_size = sizeof(RfbenchIqSettings),
                                       .format = RFBENCH_SAMPLES_CF32,
                                       .fields = iq_fields,
                                       .center_hz = tone_hz - 100e3,
                                       .sample_rate_hz = 1e6,
                                       .bandwidth_hz = nan,
                                       .gain_db = nan,
                                       .reference_level_dbm = 0.0,
                                       .external_reference_hz = nan,
                                       .frequency_reference = RFBENCH_REFERENCE_INTERNAL,
                                       .reserved0 = 0,
                                       .settings_generation = 1};

/**
 * Rounds a bandwidth to the nearest RBW of the set, on a logarithmic scale.
 *
 * @param target_hz the wanted bandwidth
 *
 * @return the RBW the instrument has
 */
[[nodiscard]] double nearest_rbw_hz(double target_hz) {
  return *std::ranges::min_element(rbw_values, {}, [&](double value) { return std::abs(std::log(value / target_hz)); });
}

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// outputs_off_count lives in rfbench::sim (scenario.hpp): the engine calls outputs_off at release, takeover and close, and
// sim.outputs_off_count reads the counter every sim instrument shares.

// The device settings of both instruments: one of each type, a read-only one, and an output that is only stored, never RF. Two of them
// change what the instrument produces.
class SimSettings {
public:
  /**
   * Describes a setting.
   *
   * @param index the setting's number
   * @param descriptor the structure to fill, nullptr to only count
   *
   * @return the number of settings
   */
  [[nodiscard]] static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept;

  /**
   * Reads a setting.
   *
   * @param name the setting's name
   * @param value the structure to fill
   *
   * @return success, or UNSUPPORTED for an unknown name
   */
  Result get(std::string_view name, RfbenchValue &value) const;

  /**
   * Sets a setting after checking the value against the descriptor.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the structure to fill with the value now
   *
   * @return success, or why the value was refused
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Tells whether the last successful set changed a value.
   *
   * @return true when it did
   */
  [[nodiscard]] bool changed() const noexcept { return was_changed; }

  /**
   * Tells the noise figure.
   *
   * @return the figure in dB, which raises the noise floor
   */
  [[nodiscard]] double noise_figure_db() const noexcept { return values[noise_figure_index].number; }

  /**
   * Tells whether the tone is on.
   *
   * @return true when the instrument produces the tone
   */
  [[nodiscard]] bool is_tone_on() const noexcept { return values[tone_index].boolean; }

  /**
   * Tells whether the simulated output is on.
   *
   * @return the value of sim.output_on
   */
  [[nodiscard]] bool is_output_on() const noexcept { return values[output_index].boolean; }

  /**
   * Switches the simulated output.
   *
   * @param on the new state of sim.output_on
   */
  void switch_output(bool on) noexcept { values[output_index].boolean = on; }

private:
  struct Entry {
    char const *name;
    char const *label;
    char const *help;
    char const *unit;
    RfbenchValueType type;
    RfbenchRange range;
    std::array<char const *, 4> choices; // ends with nullptr
    std::uint32_t flags;
  };

  static constexpr std::size_t noise_figure_index = 0;
  static constexpr std::size_t tone_index = 1;
  static constexpr std::size_t output_index = 6;
  static constexpr std::size_t count_index = 7;
  static constexpr std::array<Entry, 8> entries{{
      {"sim.noise_figure_db",
       "Noise figure",
       "Raises the noise floor by this many decibels.",
       "dB",
       RFBENCH_VALUE_NUMBER,
       {.min = 0.0, .max = 40.0},
       {},
       0},
      {"sim.tone_on", "Tone", "Switches the tone at 1 GHz on and off.", "", RFBENCH_VALUE_BOOL, {.min = nan, .max = nan}, {}, 0},
      {"sim.averages", "Averages", "Stored only.", "", RFBENCH_VALUE_INTEGER, {.min = 1.0, .max = 64.0}, {}, 0},
      {"sim.window", "Window", "Stored only.", "", RFBENCH_VALUE_CHOICE, {.min = nan, .max = nan}, {"hann", "flat_top", "rectangular", nullptr}, 0},
      {"sim.note", "Note", "Stored only.", "", RFBENCH_VALUE_TEXT, {.min = nan, .max = nan}, {}, 0},
      {"sim.temperature_c", "Temperature", "A fixed reading.", "degC", RFBENCH_VALUE_NUMBER, {.min = nan, .max = nan}, {}, RFBENCH_SETTING_READ_ONLY},
      {"sim.output_on",
       "Output",
       "Simulates an output: it is stored and puts no power anywhere.",
       "",
       RFBENCH_VALUE_BOOL,
       {.min = nan, .max = nan},
       {},
       RFBENCH_SETTING_OUTPUT},
      {"sim.outputs_off_count",
       "Outputs switched off",
       "How often the engine switched the simulated outputs off in this process, at a release, a takeover or a close.",
       "",
       RFBENCH_VALUE_INTEGER,
       {.min = nan, .max = nan},
       {},
       RFBENCH_SETTING_READ_ONLY},
  }};

  /**
   * Makes the values at power-on; text values point into texts, which this call fills too.
   *
   * @param texts the text storage, filled once here
   *
   * @return one value per entry
   */
  [[nodiscard]] static std::array<RfbenchValue, entries.size()> initial_values(std::array<std::string, entries.size()> &texts);

  std::array<std::string, entries.size()> texts; // the choice and text values, pointed at by values
  std::array<RfbenchValue, entries.size()> values = initial_values(texts);
  bool was_changed = false;
};

std::array<RfbenchValue, SimSettings::entries.size()> SimSettings::initial_values(std::array<std::string, entries.size()> &texts) {
  std::array<RfbenchValue, entries.size()> initial{};
  texts[3] = "hann";
  for(std::size_t index = 0; index < initial.size(); ++index) {
    initial[index] = rfbench::driver::bool_value(false);
    initial[index].type = entries[index].type;
    initial[index].text = texts[index].empty() ? nullptr : texts[index].c_str();
  }
  initial[tone_index].boolean = true;
  initial[2].integer = 1;
  initial[5].number = 25.0;
  return initial;
}

std::uint32_t SimSettings::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept {
  if(descriptor != nullptr && index < entries.size()) {
    Entry const &entry = entries[index];
    descriptor->type = entry.type;
    descriptor->name = entry.name;
    descriptor->label = entry.label;
    descriptor->help = entry.help;
    descriptor->unit = entry.unit;
    descriptor->range = entry.range;
    descriptor->choices = entry.type == RFBENCH_VALUE_CHOICE ? entry.choices.data() : nullptr;
    descriptor->flags = entry.flags;
  }
  return static_cast<std::uint32_t>(entries.size());
}

Result SimSettings::get(std::string_view name, RfbenchValue &value) const {
  auto const found = std::ranges::find(entries, name, &Entry::name);
  if(found == entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no setting " + std::string{name});
  }
  value = values[static_cast<std::size_t>(found - entries.begin())];
  if(found - entries.begin() == count_index) {
    value.integer = outputs_off_count;
  }
  return {};
}

Result SimSettings::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  was_changed = false;
  auto const found = std::ranges::find(entries, name, &Entry::name);
  if(found == entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no setting " + std::string{name});
  }
  auto const index = static_cast<std::size_t>(found - entries.begin());
  applied = values[index];
  if((found->flags & RFBENCH_SETTING_READ_ONLY) != 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is read-only");
  }
  if(requested.type != found->type) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " has another type");
  }
  RfbenchValue next = values[index];
  bool text_changed = false; // next.text would alias the old one, so the comparison must see the old text first
  switch(found->type) {
  case RFBENCH_VALUE_BOOL:
    next.boolean = requested.boolean;
    break;
  case RFBENCH_VALUE_INTEGER:
    next.integer = requested.integer;
    if(!(found->range.min <= static_cast<double>(next.integer) && static_cast<double>(next.integer) <= found->range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must be {:g} to {:g}", name, found->range.min, found->range.max));
    }
    break;
  case RFBENCH_VALUE_NUMBER:
    next.number = requested.number;
    if(!(found->range.min <= next.number && next.number <= found->range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must be {:g} to {:g}", name, found->range.min, found->range.max));
    }
    break;
  case RFBENCH_VALUE_CHOICE:
    if(std::ranges::none_of(found->choices, [&](char const *choice) {
         return choice != nullptr && requested.text != nullptr && std::string_view{choice} == requested.text;
       })) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " takes one of its choices");
    }
    [[fallthrough]];
  case RFBENCH_VALUE_TEXT: {
    std::string_view const stored{values[index].text == nullptr ? "" : values[index].text};
    std::string_view const incoming{requested.text == nullptr ? "" : requested.text};
    text_changed = stored != incoming;
    texts[index].assign(incoming);
    next.text = texts[index].c_str();
    break;
  }
  case RFBENCH_VALUE_UNKNOWN:
  case RFBENCH_VALUE_ACTION:
    break; // the old sim has no actions and no unknown types
  }
  was_changed = text_changed || !rfbench::driver::value_equals(next, values[index]);
  values[index] = next;
  applied = next;
  return {};
}

// The simulated spectrum analyzer, with a simulated signal source whose output is sim.output_on: it puts no power anywhere.
class SimInstrument {
public:
  SimInstrument() = default;
  SimInstrument(SimInstrument const &) = delete;
  SimInstrument &operator=(SimInstrument const &) = delete;
  SimInstrument(SimInstrument &&) = delete;
  SimInstrument &operator=(SimInstrument &&) = delete;

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument.
   *
   * @return 3
   */
  [[nodiscard]] static std::uint32_t capability_count() noexcept { return 3; }

  /**
   * Fills the info of one instance.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info);

  /**
   * Returns one instance: the instrument as its own instance self, with its table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Does nothing: every call returns at once. */
  static void abort() noexcept {}

  /**
   * Fills the limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the requested groups after checking all of them, and reports the settings.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Describes a device setting.
   *
   * @param index the setting's number
   * @param descriptor the structure to fill, nullptr to only count
   *
   * @return the number of settings
   */
  [[nodiscard]] static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept {
    return SimSettings::describe(index, descriptor);
  }

  /**
   * Reads a device setting.
   *
   * @param name the setting's name
   * @param value the structure to fill
   *
   * @return success, or why it failed
   */
  Result get(std::string_view name, RfbenchValue &value) const { return device.get(name, value); }

  /**
   * Sets a device setting; a change starts a new settings generation.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the structure to fill with the value now
   *
   * @return success, or why it failed
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Fills the signal source's limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  static Result limits(RfbenchSignalSourceLimits &limits);

  /**
   * Applies the signal source's requested groups after checking all of them.
   *
   * @param requested the groups to change
   * @param applied the source's settings now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

  /**
   * Switches the simulated output off.
   *
   * @return success
   */
  Result outputs_off();

  /**
   * Takes one new sweep.
   *
   * @param timeout_ns the time allowed, which a sweep that needs no time does not use
   * @param trace the trace to fill
   * @param applied the settings of the sweep
   *
   * @return success, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

private:
  RfbenchSpectrumSettings settings = initial;
  SimSettings device;
  std::uint64_t sweeps = 0;
  double source_frequency_hz = 1e9;
  double source_level_dbm = -40.0;

  /**
   * Copies the supported settings.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /**
   * Computes the level of one point of a sweep.
   *
   * @param frequency_hz the point's frequency
   * @param random the generator of the sweep
   *
   * @return the level in dBm
   */
  [[nodiscard]] double level_dbm(double frequency_hz, std::mt19937_64 &random) const;
};

Result SimInstrument::identity(RfbenchIdentity &identity) const {
  identity.vendor = "RFBench";
  identity.model = "Simulated spectrum analyzer";
  identity.serial = "0";
  identity.firmware = "0.0.1";
  identity.options = "";
  identity.capabilities = capabilities.data();
  identity.active_capabilities = capabilities.data();
  return {};
}

Result SimInstrument::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
  struct Instance {
    char const *id;
    char const *name;
  };
  constexpr std::array<Instance, 3> instances{Instance{RFBENCH_SPECTRUM_V1, "analyzer"}, Instance{RFBENCH_DEVICE_SETTINGS_V1, "settings"},
                                              Instance{RFBENCH_SIGNAL_SOURCE_V1, "output"}};
  if(index >= instances.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the simulated analyzer has " + std::to_string(instances.size()) + " capability instances");
  }
  info.index = 0;
  info.id = instances[index].id;
  info.name = instances[index].name;
  info.flags = RFBENCH_CAPABILITY_ACTIVE; // the simulated analyzer has no modes
  return {};
}

RfbenchCapability SimInstrument::capability_ops(std::uint32_t index) noexcept {
  switch(index) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::spectrum_v1<SimInstrument>};
  case 1:
    return {.self = this, .ops = &rfbench::driver::device_settings_v1<SimInstrument>};
  case 2:
    return {.self = this, .ops = &rfbench::driver::signal_source_v1<SimInstrument>};
  default:
    return {};
  }
}

Result SimInstrument::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  Result result = device.set(name, requested, applied);
  if(device.changed()) {
    ++settings.settings_generation;
  }
  return result;
}

Result SimInstrument::limits(RfbenchSpectrumLimits &limits) const {
  limits.fields = supported_fields;
  limits.frequency_hz = frequency_range;
  limits.span_hz = span_range;
  limits.points = points_range;
  limits.rbw_hz = {.min = rbw_values.front(), .max = rbw_values.back()};
  limits.reference_level_dbm = reference_level_range;
  limits.rbw_enbw_ratio = rbw_enbw_ratio;
  limits.rbw_value_count = static_cast<std::uint32_t>(rbw_values.size());
  limits.rbw_values = rbw_values.data();
  limits.detectors = detectors;
  limits.trace_modes = 1U << RFBENCH_TRACE_CLEAR_WRITE;
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL; // free-running sweep; its only source is its own input
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL;
  return {};
}

void SimInstrument::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = supported_fields;
  applied.points = settings.points;
  applied.center_hz = settings.center_hz;
  applied.span_hz = settings.span_hz;
  applied.rbw_hz = settings.rbw_hz;
  applied.rbw_auto = settings.rbw_auto;
  applied.detector = settings.detector;
  applied.trace_mode = settings.trace_mode;
  applied.reference_level_dbm = settings.reference_level_dbm;
  applied.settings_generation = settings.settings_generation;
}

Result SimInstrument::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~supported_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated analyzer does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  RfbenchSpectrumSettings next = settings;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    next.center_hz = requested.center_hz;
    next.span_hz = requested.span_hz;
    // the comparisons are written so that NaN fails them
    if(!(span_range.min <= next.span_hz && next.span_hz <= span_range.max && next.center_hz - next.span_hz / 2 >= frequency_range.min &&
         next.center_hz + next.span_hz / 2 <= frequency_range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency range must lie within 0 to 6 GHz, with a span of at least 1 Hz",
                  RFBENCH_SPECTRUM_FREQUENCY);
    }
  }
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    next.points = requested.points;
    if(next.points < points_range.min || next.points > points_range.max) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the points must be 11 to 10001", RFBENCH_SPECTRUM_POINTS);
    }
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    next.rbw_auto = requested.rbw_auto;
    if(!next.rbw_auto) {
      if(!(requested.rbw_hz > 0.0 && std::isfinite(requested.rbw_hz))) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW must be a positive number", RFBENCH_SPECTRUM_RBW);
      }
      next.rbw_hz = nearest_rbw_hz(requested.rbw_hz);
    }
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    if(requested.detector >= 32 || ((detectors >> requested.detector) & 1U) == 0) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is peak, sample or rms", RFBENCH_SPECTRUM_DETECTOR);
    }
    next.detector = requested.detector;
  }
  if(has(RFBENCH_SPECTRUM_TRACE_MODE) && requested.trace_mode != RFBENCH_TRACE_CLEAR_WRITE) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the trace mode is clear write", RFBENCH_SPECTRUM_TRACE_MODE);
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL)) {
    next.reference_level_dbm = requested.reference_level_dbm;
    if(!(reference_level_range.min <= next.reference_level_dbm && next.reference_level_dbm <= reference_level_range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level must be -150 to 30 dBm", RFBENCH_SPECTRUM_REFERENCE_LEVEL);
    }
  }
  if(next.rbw_auto) {
    next.rbw_hz = nearest_rbw_hz(next.span_hz / next.points);
  }
  // the structure has no padding, so equal settings are equal bytes
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    next.settings_generation = settings.settings_generation + 1;
  }
  settings = next;
  report(applied);
  return {};
}

Result SimInstrument::limits(RfbenchSignalSourceLimits &limits) {
  limits.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  limits.frequency_hz = source_frequency_range;
  limits.level_dbm = source_level_range;
  return {};
}

Result SimInstrument::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  auto const report = [&] {
    applied.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
    applied.frequency_hz = source_frequency_hz;
    applied.level_dbm = source_level_dbm;
    applied.output_on = device.is_output_on();
  };
  report();
  if(std::uint64_t const unknown = requested.fields & ~applied.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated source does not have this setting", unknown & -unknown);
  }
  // the comparisons are written so that NaN fails them
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0 &&
     !(source_frequency_range.min <= requested.frequency_hz && requested.frequency_hz <= source_frequency_range.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency must be 1 MHz to 6 GHz", RFBENCH_SOURCE_FREQUENCY);
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0 &&
     !(source_level_range.min <= requested.level_dbm && requested.level_dbm <= source_level_range.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the level must be -100 to 20 dBm", RFBENCH_SOURCE_LEVEL);
  }
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0) {
    source_frequency_hz = requested.frequency_hz;
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0) {
    source_level_dbm = requested.level_dbm;
  }
  if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0) {
    device.switch_output(requested.output_on);
  }
  report();
  return {};
}

Result SimInstrument::outputs_off() {
  device.switch_output(false);
  ++outputs_off_count;
  return {};
}

double SimInstrument::level_dbm(double frequency_hz, std::mt19937_64 &random) const {
  double const noise_mw = std::pow(10.0, (noise_floor_dbm_at_1khz + device.noise_figure_db()) / 10.0) * settings.rbw_hz / 1e3;
  std::uniform_real_distribution<double> uniform;
  double noise_sum = 0.0;
  double noise_max = 0.0;
  double noise_first = 0.0;
  for(int sample = 0; sample < detector_samples; ++sample) {
    double const power = -std::log(1.0 - uniform(random)); // noise power in a bin is exponentially distributed
    if(sample == 0) {
      noise_first = power;
    }
    noise_sum += power;
    noise_max = std::max(noise_max, power);
  }
  double const noise_factor = settings.detector == RFBENCH_DETECTOR_PEAK     ? noise_max
                              : settings.detector == RFBENCH_DETECTOR_SAMPLE ? noise_first
                                                                             : noise_sum / detector_samples;
  // a Gaussian filter is 3 dB down at half the RBW from its center
  double const offset = 2.0 * (frequency_hz - tone_hz) / settings.rbw_hz;
  double const tone_mw = device.is_tone_on() ? std::pow(10.0, tone_dbm / 10.0) * std::exp2(-offset * offset) : 0.0;
  return 10.0 * std::log10(noise_mw * noise_factor + tone_mw);
}

Result SimInstrument::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  trace.points = settings.points;
  if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < settings.points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has " + std::to_string(settings.points) + " points");
  }
  trace.start = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  std::mt19937_64 random{++sweeps};
  trace.start_hz = settings.center_hz - settings.span_hz / 2;
  trace.stop_hz = settings.center_hz + settings.span_hz / 2;
  double const step_hz = (trace.stop_hz - trace.start_hz) / (settings.points - 1);
  auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
  for(std::uint32_t point = 0; point < settings.points; ++point) {
    levels[point] = static_cast<float>(level_dbm(trace.start_hz + point * step_hz, random));
  }
  trace.levels.channels = 1; // the simulated analyzer has no negative peaks
  trace.end = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.flags = 0;
  trace.level_accuracy_db = 1.0;
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  trace.settings_generation = settings.settings_generation;
  return {};
}

// One signal source of the simulated dual-output instrument: an instance object of its own, so that the two instances of
// signal_source.v1 share one class table and differ only in the self their functions receive.
class SimSource {
public:
  /**
   * Fills the limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  [[nodiscard]] static Result limits(RfbenchSignalSourceLimits &limits);

  /**
   * Applies the requested groups after checking all of them, and reports the settings.
   *
   * @param requested the groups to change
   * @param applied the source's settings now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

  /**
   * Tells whether this output is on.
   *
   * @return true when on
   */
  [[nodiscard]] bool is_output_on() const noexcept { return output_on; }

  /** Switches this output off. */
  void switch_off() noexcept {
    output_on = false;
    ++generation;
  }

private:
  double frequency_hz = 1e9;
  double level_dbm = -40.0;
  bool output_on = false;
  std::uint64_t generation = 1; // grows whenever the settings change

  /**
   * Copies the settings.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;
};

Result SimSource::limits(RfbenchSignalSourceLimits &limits) {
  limits.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  limits.frequency_hz = source_frequency_range;
  limits.level_dbm = source_level_range;
  return {};
}

void SimSource::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  applied.frequency_hz = frequency_hz;
  applied.level_dbm = level_dbm;
  applied.output_on = output_on;
  applied.settings_generation = generation;
}

Result SimSource::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~applied.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated source does not have this setting", unknown & -unknown);
  }
  // the comparisons are written so that NaN fails them
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0 &&
     !(source_frequency_range.min <= requested.frequency_hz && requested.frequency_hz <= source_frequency_range.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency must be 1 MHz to 6 GHz", RFBENCH_SOURCE_FREQUENCY);
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0 &&
     !(source_level_range.min <= requested.level_dbm && requested.level_dbm <= source_level_range.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the level must be -100 to 20 dBm", RFBENCH_SOURCE_LEVEL);
  }
  bool changed = false;
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0) {
    changed = changed || frequency_hz != requested.frequency_hz; // the comparisons are written so that NaN counts as a change
    frequency_hz = requested.frequency_hz;
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0) {
    changed = changed || level_dbm != requested.level_dbm;
    level_dbm = requested.level_dbm;
  }
  if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0) {
    changed = changed || output_on != requested.output_on;
    output_on = requested.output_on;
  }
  if(changed) {
    ++generation;
  }
  report(applied);
  return {};
}

// The simulated dual output: two instances of one class, "port1" and "port2", each a SimSource of its own, so that tests can give
// the instances different settings and read different answers back. It is not discovered; open "sim:dual" reaches it.
class SimDual {
public:
  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument.
   *
   * @return 2
   */
  [[nodiscard]] static std::uint32_t capability_count() noexcept { return 2; }

  /**
   * Fills the info of one instance; the instance's number within its class is its index.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const;

  /**
   * Returns one instance: its own SimSource self with the shared class table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Does nothing: every call returns at once. */
  static void abort() noexcept {}

  /**
   * Switches both simulated outputs off.
   *
   * @return success
   */
  Result outputs_off();

private:
  std::array<SimSource, 2> ports;
};

constexpr std::array<char const *, 2> dual_capabilities{RFBENCH_SIGNAL_SOURCE_V1, nullptr};
constexpr std::array<char const *, 2> port_names{"port1", "port2"};

Result SimDual::identity(RfbenchIdentity &identity) const {
  identity.vendor = "RFBench";
  identity.model = "Simulated dual output";
  identity.serial = "0";
  identity.firmware = "0.0.1";
  identity.options = "";
  identity.capabilities = dual_capabilities.data();
  identity.active_capabilities = dual_capabilities.data();
  return {};
}

Result SimDual::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const {
  if(index >= ports.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the simulated dual output has " + std::to_string(ports.size()) + " capability instances");
  }
  info.index = index; // the instance's number within signal_source.v1
  info.id = RFBENCH_SIGNAL_SOURCE_V1;
  info.name = port_names[index];
  info.flags = RFBENCH_CAPABILITY_ACTIVE;
  return {};
}

RfbenchCapability SimDual::capability_ops(std::uint32_t index) noexcept {
  if(index >= ports.size()) {
    return {};
  }
  return {.self = &ports[index], .ops = &rfbench::driver::signal_source_v1<SimSource>};
}

Result SimDual::outputs_off() {
  for(SimSource &port : ports) {
    port.switch_off();
  }
  ++outputs_off_count;
  return {};
}

// The simulated IQ source: the tone at 1 GHz and complex Gaussian noise of the spectrum analyzer's density, produced at the sample rate in
// real time. A tone outside the sampled band is filtered out. At sim:iq?backlog=<s> the samples reach the reader seconds later, as through a
// buffered stream. Reads run on another thread than the control calls, so the state is locked.
class SimIq {
public:
  /**
   * Makes the source.
   *
   * @param backlog_s the seconds a sample waits in the stream before it can be read, from the address
   */
  explicit SimIq(double backlog_s) noexcept : backlog_s{backlog_s} {}

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument.
   *
   * @return 2
   */
  [[nodiscard]] static std::uint32_t capability_count() noexcept { return 2; }

  /**
   * Fills the info of one instance.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info);

  /**
   * Returns one instance: the instrument as its own instance self, with its table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Ends a blocking read; control calls return at once anyway. */
  void abort() noexcept;

  /**
   * Fills the limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchIqLimits &limits) const;

  /**
   * Applies the requested groups after checking all of them; a running stream continues with the new settings from now on.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied);

  /**
   * Describes a device setting.
   *
   * @param index the setting's number
   * @param descriptor the structure to fill, nullptr to only count
   *
   * @return the number of settings
   */
  [[nodiscard]] static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept {
    return SimSettings::describe(index, descriptor);
  }

  /**
   * Reads a device setting.
   *
   * @param name the setting's name
   * @param value the structure to fill
   *
   * @return success, or why it failed
   */
  Result get(std::string_view name, RfbenchValue &value) const;

  /**
   * Sets a device setting; a change starts a new settings generation, and the samples not read yet are dropped.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the structure to fill with the value now
   *
   * @return success, or why it failed
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Starts producing samples.
   *
   * @return success
   */
  Result start();

  /**
   * Delivers the samples produced since the last read, waiting for the first one.
   *
   * @param timeout_ns how long to wait for a sample
   * @param block the block to fill
   *
   * @return success, TIMEOUT, ABORTED by abort or stop, or INVALID_ARGUMENT when not started
   */
  Result read(std::int64_t timeout_ns, RfbenchIqBlock &block);

  /** Stops producing samples. */
  void stop();

  /**
   * Switches sim.output_on off.
   *
   * @return success
   */
  Result outputs_off();

private:
  using Clock = std::chrono::steady_clock;

  rfbench::driver::AbortGate read_gate;
  mutable std::mutex mutex; // guards everything below
  RfbenchIqSettings settings = iq_initial;
  SimSettings device;
  bool running = false;
  std::uint64_t next_sample = 0;    // the index of the next sample to deliver
  std::uint64_t segment_sample = 0; // the index of the first sample of the current settings
  Clock::time_point segment_start;  // when that sample was taken
  double backlog_s;                 // how long a produced sample waits in the stream before it can be read
  std::mt19937_64 random{1};

  /**
   * Starts a new segment of samples now, at the next sample.
   */
  void restart_segment();
};

Result SimIq::identity(RfbenchIdentity &identity) const {
  identity.vendor = "RFBench";
  identity.model = "Simulated IQ source";
  identity.serial = "0";
  identity.firmware = "0.0.1";
  identity.options = "";
  identity.capabilities = iq_capabilities.data();
  identity.active_capabilities = iq_capabilities.data();
  return {};
}

Result SimIq::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
  struct Instance {
    char const *id;
    char const *name;
  };
  constexpr std::array<Instance, 2> instances{Instance{RFBENCH_IQ_V1, "rx0"}, Instance{RFBENCH_DEVICE_SETTINGS_V1, "settings"}};
  if(index >= instances.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the simulated IQ source has " + std::to_string(instances.size()) + " capability instances");
  }
  info.index = 0;
  info.id = instances[index].id;
  info.name = instances[index].name;
  info.flags = RFBENCH_CAPABILITY_ACTIVE; // the simulated IQ source has no modes
  return {};
}

RfbenchCapability SimIq::capability_ops(std::uint32_t index) noexcept {
  switch(index) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::iq_v1<SimIq>};
  case 1:
    return {.self = this, .ops = &rfbench::driver::device_settings_v1<SimIq>};
  default:
    return {};
  }
}

Result SimIq::get(std::string_view name, RfbenchValue &value) const {
  std::scoped_lock const lock{mutex};
  return device.get(name, value);
}

Result SimIq::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  std::scoped_lock const lock{mutex};
  Result result = device.set(name, requested, applied);
  if(device.changed()) {
    ++settings.settings_generation;
    restart_segment(); // the samples of the old settings that were not read are dropped
  }
  return result;
}

void SimIq::abort() noexcept { read_gate.abort(); }

Result SimIq::outputs_off() {
  std::scoped_lock const lock{mutex};
  device.switch_output(false);
  ++outputs_off_count;
  return {};
}

Result SimIq::limits(RfbenchIqLimits &limits) const {
  limits.formats = 1U << RFBENCH_SAMPLES_CF32;
  limits.fields = iq_fields;
  limits.frequency_hz = frequency_range;
  limits.sample_rate_hz = sample_rate_range;
  limits.reference_level_dbm = reference_level_range;
  return {};
}

void SimIq::restart_segment() {
  segment_sample = next_sample;
  segment_start = Clock::now();
}

Result SimIq::configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied) {
  std::scoped_lock const lock{mutex};
  auto report = [&] {
    applied.format = settings.format;
    applied.fields = iq_fields;
    applied.center_hz = settings.center_hz;
    applied.sample_rate_hz = settings.sample_rate_hz;
    applied.reference_level_dbm = settings.reference_level_dbm;
    applied.frequency_reference = settings.frequency_reference;
    applied.settings_generation = settings.settings_generation;
  };
  report();
  if(std::uint64_t const unknown = requested.fields & ~iq_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated IQ source does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchIqField field) { return (requested.fields & field) != 0; };
  RfbenchIqSettings next = settings;
  if(has(RFBENCH_IQ_FREQUENCY)) {
    next.center_hz = requested.center_hz;
    if(!(frequency_range.min <= next.center_hz && next.center_hz <= frequency_range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the center must lie within 0 to 6 GHz", RFBENCH_IQ_FREQUENCY);
    }
  }
  if(has(RFBENCH_IQ_SAMPLE_RATE)) {
    next.sample_rate_hz = requested.sample_rate_hz;
    if(!(sample_rate_range.min <= next.sample_rate_hz && next.sample_rate_hz <= sample_rate_range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the sample rate must be 1 Hz to 100 MHz", RFBENCH_IQ_SAMPLE_RATE);
    }
  }
  if(has(RFBENCH_IQ_REFERENCE_LEVEL)) {
    next.reference_level_dbm = requested.reference_level_dbm;
    if(!(reference_level_range.min <= next.reference_level_dbm && next.reference_level_dbm <= reference_level_range.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level must be -150 to 30 dBm", RFBENCH_IQ_REFERENCE_LEVEL);
    }
  }
  if(has(RFBENCH_IQ_FORMAT) && requested.format != RFBENCH_SAMPLES_CF32) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the format is CF32", RFBENCH_IQ_FORMAT);
  }
  // the structure has no padding, so equal settings are equal bytes
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    next.settings_generation = settings.settings_generation + 1;
    settings = next;
    restart_segment(); // the samples of the old settings that were not read are dropped
  }
  report();
  return {};
}

Result SimIq::start() {
  std::scoped_lock const lock{mutex};
  if(!running) {
    running = true;
    next_sample = 0;
    restart_segment();
  }
  return {};
}

void SimIq::stop() {
  std::scoped_lock const lock{mutex};
  running = false;
}

Result SimIq::read(std::int64_t timeout_ns, RfbenchIqBlock &block) {
  rfbench::driver::AbortGate::Call const call{read_gate};
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  Clock::time_point const deadline = Clock::now() + std::chrono::nanoseconds{timeout_ns};
  for(bool first = true;; first = false) {
    {
      std::scoped_lock const lock{mutex};
      if(!running) {
        return first ? fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stream is not started") : fail(RFBENCH_ERROR_ABORTED, "stopped");
      }
      double const rate = settings.sample_rate_hz;
      double const duration = std::chrono::duration<double>(Clock::now() - segment_start).count();
      double const lag = std::min({backlog_s, duration, iq_buffer_s}); // the backlog grows with the running stream and never outlives the buffer
      auto const produced = segment_sample + static_cast<std::uint64_t>(duration * rate);
      auto const delivered = segment_sample + static_cast<std::uint64_t>(std::max(0.0, duration - lag) * rate);
      auto const kept = static_cast<std::uint64_t>(std::max(1.0, rate * iq_buffer_s));
      block.flags = 0;
      if(produced - next_sample > kept) {
        next_sample = std::min(produced - kept, delivered); // the reader is late: the oldest samples are lost
        block.flags = RFBENCH_RESULT_GAP;
      }
      std::uint64_t const capacity = rfbench::driver::buffer_capacity(block.samples, sizeof(std::complex<float>));
      if(std::uint64_t const count = std::min<std::uint64_t>(delivered - next_sample, capacity); count > 0) {
        double const amplitude = device.is_tone_on() ? std::pow(10.0, (tone_dbm - settings.reference_level_dbm) / 20.0) : 0.0;
        double const offset_hz = tone_hz - settings.center_hz;
        bool const tone_inside = std::abs(offset_hz) < rate / 2;
        double const noise_mw = std::pow(10.0, (noise_floor_dbm_at_1khz + device.noise_figure_db()) / 10.0) * rate / 1e3;
        double const noise_dbfs = 10.0 * std::log10(noise_mw) - settings.reference_level_dbm;
        std::normal_distribution<float> noise{0.0F, static_cast<float>(std::sqrt(std::pow(10.0, noise_dbfs / 10.0) / 2))};
        auto *const samples = rfbench::driver::buffer_channel<std::complex<float>>(block.samples, 0);
        for(std::uint64_t index = 0; index < count; ++index) {
          double const phase = 2.0 * std::numbers::pi * offset_hz * static_cast<double>(next_sample + index - segment_sample) / rate;
          std::complex<float> const tone =
              tone_inside ? std::polar(static_cast<float>(amplitude), static_cast<float>(std::fmod(phase, 2.0 * std::numbers::pi)))
                          : std::complex<float>{};
          samples[index] = tone + std::complex<float>{noise(random), noise(random)};
        }
        block.count = static_cast<std::uint32_t>(count);
        block.samples.channels = 1;
        block.first_sample = next_sample;
        block.settings_generation = settings.settings_generation;
        block.full_scale = 1.0;
        block.level_accuracy_db = 1.0;
        // the first sample was produced unread/rate ago; the backlog only delayed its arrival, not its taking
        block.time = {.ns = now_ns() - static_cast<std::int64_t>(static_cast<double>(produced - next_sample) / rate * 1e9),
                      .fs = 0,
                      .source = RFBENCH_TIME_HOST};
        block.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
        next_sample += count;
        return {};
      }
    }
    if(read_gate.aborted()) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    if(Clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "no sample yet");
    }
    std::this_thread::sleep_for(std::min<Clock::duration>(read_slice, deadline - Clock::now()));
  }
}

RfbenchStatus discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    RfbenchDeviceInfo const device{.struct_size = sizeof(RfbenchDeviceInfo),
                                   .reserved0 = 0,
                                   .address = address.data(),
                                   .vendor = "RFBench",
                                   .model = "Simulated spectrum analyzer",
                                   .serial = "",
                                   .label = "Simulated spectrum analyzer"};
    found(context, &device);
    RfbenchDeviceInfo const iq{.struct_size = sizeof(RfbenchDeviceInfo),
                               .reserved0 = 0,
                               .address = iq_address.data(),
                               .vendor = "RFBench",
                               .model = "Simulated IQ source",
                               .serial = "",
                               .label = "Simulated IQ source"};
    found(context, &iq);
    return {};
  });
}

RfbenchStatus open(RfbenchHost const *host, char const *name, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    if(std::string_view const text{name}; text.starts_with(iq_address)) {
      double backlog_s = 0.0;
      constexpr std::string_view key = "?backlog=";
      if(std::string_view rest = text.substr(iq_address.size()); !rest.empty()) {
        if(!rest.starts_with(key)) {
          return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                      "the simulated IQ source is " + std::string{iq_address} + " or " + std::string{iq_address} + "?backlog=<seconds>");
        }
        rest.remove_prefix(key.size());
        auto const [end, code] = std::from_chars(rest.data(), rest.data() + rest.size(), backlog_s);
        if(code != std::errc{} || end != rest.data() + rest.size() || !(0.0 <= backlog_s && backlog_s <= iq_buffer_s)) {
          return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the backlog must be 0 to 1 second");
        }
      }
      instrument->self = std::make_unique<SimIq>(backlog_s).release();
      instrument->ops = &rfbench::driver::instrument_ops<SimIq, RFBENCH_INSTRUMENT_CONCURRENT_READ>;
      return {};
    }
    if(std::string_view const text{name}; text == dual_address) {
      instrument->self = std::make_unique<SimDual>().release();
      instrument->ops = &rfbench::driver::instrument_ops<SimDual>;
      return {};
    }
    if(name == address) {
      instrument->self = std::make_unique<SimInstrument>().release();
      instrument->ops = &rfbench::driver::instrument_ops<SimInstrument>;
      return {};
    }
    if(std::string_view const rest = std::string_view{name}.substr(4); rfbench::sim::is_scenario(rest)) {
      auto opened = rfbench::sim::open(*host, rest);
      if(!opened.has_value()) {
        return std::unexpected{opened.error()};
      }
      *instrument = opened.value();
      return {};
    }
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the simulated driver has " + std::string{address} + ", " + std::string{iq_address} + ", " +
                                                    std::string{dual_address} + ", sim:scenario, sim:{...} and sim:<file>.json");
  });
}

constexpr RfbenchDriver driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "sim", .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "sim",
                               .version = "0.0.1",
                               .drivers = drivers.data(),
                               .driver_count = static_cast<std::uint32_t>(drivers.size()),
                               .reserved0 = 0,
                               .shutdown = nullptr};

} // namespace

RFBENCH_PLUGIN_DEFINE_ENTRY {
  RFBENCH_PLUGIN_CHECK_HOST(host);
  return &plugin;
}
