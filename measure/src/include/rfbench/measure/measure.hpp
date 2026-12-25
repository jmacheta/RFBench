#ifndef RFBENCH_MEASURE_MEASURE_HPP
#define RFBENCH_MEASURE_MEASURE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/deembed.hpp"
#include "rfbench/measure/formats.hpp"
#include "rfbench/measure/iq_view.hpp"
#include "rfbench/measure/limits.hpp"
#include "rfbench/measure/markers.hpp"
#include "rfbench/measure/measurements.hpp"
#include "rfbench/measure/ripple.hpp"
#include "rfbench/measure/spectrum.hpp"
#include "rfbench/measure/time_domain.hpp"
#include "rfbench/measure/traces.hpp"
#include "rfbench/measure/transducers.hpp"

// Layer 2: trace processing and markers on the frames of one trace stream, for one client.

namespace rfbench::measure {

// What one client asked for on one stream.
struct Settings {
  std::array<TraceSpec, 6> traces = default_traces(); // the layer-2 traces 1–6
  std::vector<MarkerSpec> markers;
  double excursion = 6;                                     // next_peak: dB a peak rises above the lowest points beside it
  std::string memory_math;                                  // "" = none, or a memory slot MEM1–MEM4: the trace math
  std::optional<MeasurementSpec> measurement;               // the measurement of the stream, none when absent
  std::vector<LimitSpec> limits;                            // the stream's limit lines, up to 8
  double smoothing = 0;                                     // the moving average's aperture in % of the span, 0 = off
  DelayAperture delay_aperture = {};                        // the group delay aperture, ±2 points by default
  std::vector<RippleTableSpec> ripple;                      // the stream's ripple tables, up to 8
  bool stop_on_fail = false;                                // a failing frame stops the device's continuous run
  std::optional<TimeDomainSpec> time_domain = std::nullopt; // the time domain transform; nullopt: off
  std::vector<TransducerSpec> transducers = {};             // the transducer chain, up to 8 factors
  std::optional<SpectrumSpec> spectrum = std::nullopt;      // a computed spectrum stream's settings; nullopt: the defaults
  std::optional<IqViewSpec> iq_view = std::nullopt;         // a computed IQ view stream's settings; nullopt: the defaults
  ExtensionSpec extension = {};                             // the port extension of an S-parameter stream
  std::vector<FixtureSpec> fixtures = {};                   // the fixtures of an S-parameter stream, up to 8

  /**
   * Whether two settings are the same rule.
   *
   * @param other the other settings
   *
   * @return true when every field is equal
   */
  bool operator==(Settings const &other) const = default;
};

// The memory of one client and trace stream: the slots MEM1–MEM4 and the last frame layer 2 processed for the client.
// The server holds one per (client, stream) and drops it with the client's processors on unwatch or disconnect.
struct Memory {
  static constexpr std::size_t slot_count = 4;

  // One slot: the stored frame, the layer-2 trace mode it was processed under and the trace number it was stored
  // from; a null frame is an empty slot. The delay is the server's group delay of the stored frame, which the memory
  // file's header carries beside the mode and the trace number.
  struct Slot {
    // A stored slot of a real trace holds that trace's channel alone; a complex frame stays whole.
    std::shared_ptr<device::Frame const> frame;
    TraceMode mode = TraceMode::clear_write;
    std::uint32_t trace = 1;
    bool processed = false; // last: whether its frame is one layer 2 processed, not the device's own
    std::optional<std::array<std::optional<std::size_t>, 6>> places = std::nullopt; // last: each trace's channel, when layer 2 ran
    std::map<device::Id, std::vector<double>> delay = {};                           // the server's group delay of the frame, for the file's header
  };

  std::array<Slot, slot_count> slots;
  Slot last; // the last frame for a store: the one layer 2 processed, or the device's when it processed none; a null frame: none yet

  /**
   * The slot index of a name.
   *
   * @param name "MEM1".."MEM4"
   *
   * @return the index 0..3, or nullopt for any other name
   */
  [[nodiscard]] static std::optional<std::size_t> slot_of(std::string const &name);
};

// One non-blank trace's entry in the result.
struct TraceResult {
  std::uint32_t id = 0; // the trace's number, 1–6
  device::Id source;    // the resolved source channel's id
  TraceMode mode = TraceMode::clear_write;
  std::uint32_t average_count = 10; // the trace's count setting
  std::uint64_t count = 1;          // frames in the result since the restart
  std::uint64_t sweeps = 1;         // sweeps since the restart by the sweep counter
  std::string math_reason;          // why the trace's math did not apply to this frame, "" when it did or is off
};

// The result of one used frame.
struct Result {
  std::shared_ptr<device::Frame const> frame;   // the processed frame; the input itself when no trace delivers
  std::vector<TraceResult> traces;              // one entry per non-blank trace the frame delivers a channel of
  std::string device_trace_mode;                // the device's trace mode when both it and layer 2 process, else ""
  std::string memory_math;                      // the slot the setting names, "" when none
  std::string memory_math_reason;               // why the math did not apply to this frame, "" when it did or is off
  std::optional<MeasurementResult> measurement; // the measurement's result, when the settings name one
  std::vector<Readout> markers;
  std::optional<LimitsReport> limits;               // the limit lines' result, when the settings carry lines
  std::optional<RippleReport> ripple;               // the ripple tables' result, when the settings carry tables
  std::map<device::Id, std::vector<double>> delay;  // the group delay of each complex channel id, in s
  std::map<device::Id, std::vector<double>> unwrap; // the unwrapped phase of each complex channel id, in °
  std::optional<TimeDomainResult> time_domain;      // the time domain's result, when the settings turn it on
  bool corrected = false;                           // whether a correction applies to the frame
  std::vector<std::string> correction_warnings;     // why points of the corrected trace have no value
};

// The state of an input level warning.
enum class InputState : std::uint8_t { near, over };

// One input level warning: the frame's highest level against the device's maximum safe input, both in dBm.
struct InputWarning {
  InputState state = InputState::near;
  double level = 0; // the frame's highest level, dBm
  double max = 0;   // the device's maximum safe input, dBm
};

/**
 * The input level warning of one frame: the maximum of the frame's `dBm` real channels against the value of the schema
 * parameter tagged `device.max_input_level`; `over` at or above the maximum, `near` within 10 dB below it. Channels in
 * any other unit are skipped, not converted.
 *
 * @param frame the device's raw frame
 * @param schema the device's schema, for the tag
 * @param values the device's current values, for the parameter's value
 *
 * @return the warning, or nullopt when no maximum is known, no `dBm` real channel takes part, or the level stands
 * below the near band
 */
[[nodiscard]] std::optional<InputWarning> input_warning(device::Frame const &frame, device::Schema const &schema, device::Values const &values);

/**
 * Checks settings against the layer-2 rules.
 *
 * @param settings the settings
 * @param channels the channel ids of the stream
 * @param window the device's last frame's x range (first, last); nullopt when it is unknown and the span rules of the
 * delay aperture and the ripple bands are not checked
 *
 * @return why they are refused, or nullopt when they are valid
 */
/**
 * The measurement's result on one frame: the ten kinds read the processed frame's first channel, before the trace math.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the tags of the provenance
 * @param spec the measurement, already checked
 * @param mode the layer-2 trace mode of the trace whose channel is the frame's first
 * @param excursion the stream's peak excursion, dB, for the peak table
 *
 * @return the result, carrying the warnings when the frame gives none
 */
[[nodiscard]] MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema, MeasurementSpec const &spec,
                                                     TraceMode mode, double excursion);

[[nodiscard]] std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels,
                                               std::optional<std::pair<double, double>> const &window = std::nullopt);

/**
 * Applies the peak chain rule: on one trace, the first marker of the tracking peak chain stays as it is and each
 * further tracking `peak` or `next_peak` marker becomes a `next_peak` of the marker before it in the chain.
 *
 * @param settings the settings, changed in place
 */
void chain_markers(Settings &settings);

/**
 * Whether settings ask layer 2 for anything: a trace that processes, a marker, a trace math, a measurement, a memory
 * math or a limit line.
 *
 * @param settings the settings
 *
 * @return true when a processor is needed
 */
[[nodiscard]] bool active(Settings const &settings);

// The trace processing and markers of one client on one stream; not thread safe, the server holds its mutex around it.
class Processor {
public:
  /**
   * @param settings checked settings
   */
  explicit Processor(Settings settings);

  /**
   * Replaces the settings; a change of a trace's mode, source or count restarts that trace's average or hold, a switch
   * to `view` freezes its last result. A marker that does not track keeps its place when the new settings hold it
   * unchanged.
   *
   * @param settings checked settings
   */
  void configure(Settings settings);

  /** Restarts every trace: the next used frame is the first. */
  void reset();

  /**
   * The settings in force.
   *
   * @return the settings
   */
  [[nodiscard]] Settings const &settings() const { return current; }

  /**
   * Processes one frame of the stream.
   *
   * @param raw the device's frame
   * @param schema the device's schema, for the tags of the provenance
   * @param settings_sequence the device's current settings sequence; older frames are not used
   * @param memory the client's memory of the stream, for the trace math and the markers on a memory; nullptr: none
   *
   * @return the result, or nullopt when the frame is not used (incomplete, 2-D or older than the settings)
   */
  [[nodiscard]] std::optional<Result> process(std::shared_ptr<device::Frame const> const &raw, device::Schema const &schema,
                                              std::uint64_t settings_sequence, Memory const *memory = nullptr);

  /**
   * Applies the stream's corrections to a frame, as process() does before anything else: the transducer chain, or the
   * port extension and the fixtures.
   *
   * @param raw the device's frame
   * @param schema the device's schema
   *
   * @return the corrected frame
   */
  [[nodiscard]] CorrectedFrame correct(std::shared_ptr<device::Frame const> const &raw, device::Schema const &schema) {
    if(current.extension.on || !current.fixtures.empty()) {
      return apply_deembed(raw, schema, current.extension, current.fixtures);
    }
    return apply_transducers(raw, schema, current.transducers, &transducer_sum);
  }

  /**
   * The last frame layer 2 delivered for the client, before the trace math.
   *
   * @return the frame; a null frame: none delivered yet
   */
  [[nodiscard]] std::shared_ptr<device::Frame const> const &last_processed() const { return processed; }

  // The delivered channel index of each trace; nullopt: it delivers none.
  using Positions = std::array<std::optional<std::size_t>, 6>;

  /**
   * Where each trace's channel stands on the last processed frame.
   *
   * @return the channel index of each trace
   */
  [[nodiscard]] Positions const &last_places() const { return processed_places; }

private:
  // The processing state of one trace.
  struct TraceState {
    std::uint64_t count = 0; // frames since the restart; 0: no frame yet
    std::uint64_t sweeps = 0;
    std::uint64_t last_sequence = 0;
    std::optional<std::uint64_t> last_sweep_count;
    device::Axis held_x;     // what the result depends on, of the last used frame
    std::string held_source; // its source channel's id, unit and complex flag
    std::string held_provenance;
    std::vector<double> held;                      // the power average or the hold of the source channel
    std::optional<device::Channel> last_delivered; // the last delivered channel, for a switch to view
    std::optional<device::Channel> frozen;         // the view trace's frozen result
    std::uint64_t frozen_count = 0;
    std::uint64_t frozen_sweeps = 0;
  };

  /**
   * Counts one used frame of a processing trace: restarts when what its result depends on changed, then adds the frame
   * and its sweeps.
   *
   * @param state the trace's state
   * @param frame the frame
   * @param source the trace's source channel of the frame
   * @param provenance the frame's provenance as one text
   */
  static void advance(TraceState &state, device::Frame const &frame, device::Channel const &source, std::string const &provenance);

  /**
   * One non-blank trace on its source channel: the freeze, the average or the hold.
   *
   * @param spec the trace
   * @param state the trace's state
   * @param frame the frame
   * @param source the trace's source channel of the frame
   * @param provenance the frame's provenance as one text
   * @param entry the trace's entry, which takes the counts
   *
   * @return the channel the trace delivers
   */
  static device::Channel run_trace(TraceSpec const &spec, TraceState &state, device::Frame const &frame, device::Channel const &source,
                                   std::string const &provenance, TraceResult &entry);

  /**
   * Runs the traces and assembles the processed frame from what they deliver and the channels no trace sources.
   *
   * @param result the result so far, its frame the processed frame
   * @param positions out: the delivered channel index of each trace
   * @param provenance the frame's provenance as one text
   *
   * @return whether a trace processes: average, hold or view
   */
  [[nodiscard]] bool deliver_traces(Result &result, Positions &positions, std::string const &provenance);

  /**
   * The time domain: the transform's result, and with the gate on the gated response in place of each complex channel.
   *
   * @param result the result so far, its frame the processed frame
   */
  void transform_time_domain(Result &result) const;

  /**
   * The smoothing of every complex channel.
   *
   * @param result the result so far, its frame the processed frame
   */
  void smooth(Result &result) const;

  /**
   * The stream's measurement.
   *
   * @param result the result so far, its frame the processed frame
   * @param schema the device's schema, for the tags of the provenance
   */
  void measure_frame(Result &result, device::Schema const &schema) const;

  /**
   * Each trace's math: the difference or the power sum against another trace or a memory slot.
   *
   * @param result the result so far, its frame the processed frame
   * @param positions the delivered channel index of each trace
   * @param memory the client's memory of the stream, or nullptr
   */
  void apply_trace_math(Result &result, Positions const &positions, Memory const *memory) const;

  /**
   * The memory math: every channel against the slot the settings name.
   *
   * @param result the result so far, its frame the processed frame
   * @param memory the client's memory of the stream, or nullptr
   */
  void apply_memory_math(Result &result, Memory const *memory) const;

  /**
   * The frame channel a marker, a limit line or a ripple table of a trace reads.
   *
   * @param frame the processed frame
   * @param channel the rule's channel id, "" for none
   * @param trace_no the rule's trace, 1–6
   * @param positions the delivered channel index of each trace
   *
   * @return the channel index, or nullopt
   */
  [[nodiscard]] std::optional<std::size_t> place_of(device::Frame const &frame, device::Id const &channel, std::uint8_t trace_no,
                                                    Positions const &positions) const;

  /**
   * The marker readouts; a marker that does not track is pinned once found.
   *
   * @param result the result so far, its frame the processed frame
   * @param positions the delivered channel index of each trace
   * @param schema the device's schema, for the tags of the provenance
   * @param memory the client's memory of the stream, or nullptr
   */
  void place_markers(Result &result, Positions const &positions, device::Schema const &schema, Memory const *memory);

  /**
   * The limit lines.
   *
   * @param result the result so far, its frame the processed frame
   * @param positions the delivered channel index of each trace
   * @param schema the device's schema, for the tags of the provenance
   */
  void check_limit_lines(Result &result, Positions const &positions, device::Schema const &schema) const;

  /**
   * The ripple tables, on the same delivered channels as the limit lines.
   *
   * @param result the result so far, its frame the processed frame
   * @param positions the delivered channel index of each trace
   */
  void check_ripple_tables(Result &result, Positions const &positions) const;

  /**
   * The group delay and the unwrapped phase of every complex channel id of the result.
   *
   * @param result the result so far, its frame the processed frame
   */
  void add_delays(Result &result) const;

  Settings current;
  TransducerSum transducer_sum;
  std::vector<std::optional<double>> pinned; // per marker: the x a marker that does not track stays at, once found
  std::array<TraceState, 6> states;
  std::shared_ptr<device::Frame const> processed; // the last frame delivered for the client, before the math
  Positions processed_places;
};

} // namespace rfbench::measure

#endif
