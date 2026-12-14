#ifndef RFBENCH_MEASURE_MEASURE_HPP
#define RFBENCH_MEASURE_MEASURE_HPP

#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// Layer 2 of doc/measurement.md: trace processing and markers on the frames of one trace stream, for one client.

namespace rfbench::measure {

// The layer-2 trace mode; the names are the device model's spectrum.trace_mode tag_values.
enum class TraceMode : std::uint8_t { clear_write, average, max_hold, min_hold };

// Where a marker is placed (doc/measurement.md#markers).
enum class MarkerKind : std::uint8_t { x, peak, min, next_peak, peak_left, peak_right, ndb, noise };

// One marker rule; it refers only to markers before it in the list.
struct MarkerSpec {
  std::string id;
  device::Id channel;                     // "" = the stream's first channel
  std::string trace;                      // "" = the live processed trace, or a memory slot MEM1–MEM4
  MarkerKind kind = MarkerKind::peak;
  double x = 0;                           // kind x: the position in the frame's x unit
  std::string of;                         // next_peak, ndb: an earlier marker
  double db = 3;                          // ndb: how far below `of`, dB
  std::string reference;                  // "" or an earlier marker: the readout adds dx and dy to it
  bool track = true;                      // peak, next_peak: search every frame, or once and then stay at that x

  /**
   * Whether two markers are the same rule.
   *
   * @param other the other marker
   *
   * @return true when every field is equal
   */
  bool operator==(MarkerSpec const &other) const = default;
};

// What one client asked for on one stream.
struct Settings {
  TraceMode trace_mode = TraceMode::clear_write;
  std::uint32_t average_count = 10;
  std::vector<MarkerSpec> markers;
  double excursion = 6;                   // next_peak: dB a peak rises above the lowest points beside it
  std::string memory_math;                // "" = none, or a memory slot MEM1–MEM4: the trace math
};

// One marker's result on one frame.
struct Readout {
  std::string id;
  device::Id channel;
  std::string trace;                       // "" = the live processed trace, or the memory slot the marker sits on
  std::string unit;                            // the channel's unit
  bool found = false;
  double x = 0;
  std::optional<double> y;                     // the level in the channel's unit (real channels)
  std::optional<std::complex<double>> value;   // the value of its point (complex channels)
  std::optional<double> dx;
  std::optional<double> dy;                    // dB, or the plain difference for a unit without a power scale
  std::optional<double> left;
  std::optional<double> right;
  std::optional<double> noise;                 // a noise marker: the noise power density N, in the unit per Hz
  std::vector<std::string> warnings;
};

// What the noise density reads from a frame's provenance and the layer-2 mode (doc/measurement.md#noise-marker).
struct Provenance {
  std::optional<double> rbw = std::nullopt;    // the parameter tagged spectrum.rbw, Hz
  std::optional<double> enbw_ratio = std::nullopt; // the parameter tagged spectrum.enbw_ratio; nullopt when absent
  std::string detector;                        // the spectrum.detector tag_value, "" when absent
  std::string device_trace_mode;               // the spectrum.trace_mode tag_value, "" when absent
  std::string average_domain;                  // the spectrum.average_domain tag_value, "" when absent
};

// The memory of one client and trace stream (doc/measurement.md#memory-traces): the slots MEM1–MEM4 and the last
// frame layer 2 processed for the client. The server holds one per (client, stream) and drops it with the client's
// processors on unwatch or disconnect.
struct Memory {
  static constexpr std::size_t slot_count = 4;

  // One slot: the stored frame and the layer-2 trace mode it was processed under; a null frame is an empty slot.
  struct Slot {
    std::shared_ptr<device::Frame const> frame;
    TraceMode mode = TraceMode::clear_write;
  };

  std::array<Slot, slot_count> slots;
  Slot last; // the last frame layer 2 processed for the client; a null frame: none yet

  /**
   * The slot index of a name.
   *
   * @param name "MEM1".."MEM4"
   *
   * @return the index 0..3, or nullopt for any other name
   */
  [[nodiscard]] static std::optional<std::size_t> slot_of(std::string const &name);
};

// The result of one used frame.
struct Result {
  std::shared_ptr<device::Frame const> frame; // the processed frame; the input itself under clear_write
  std::uint64_t count = 1;                    // frames in the result since the restart
  std::uint64_t sweeps = 1;                   // sweeps since the restart by the sweep counter
  std::string device_trace_mode;              // the device's trace mode when both it and layer 2 process, else ""
  std::string memory_math;                    // the slot the setting names, "" when none
  std::string memory_math_reason;             // why the math did not apply to this frame, "" when it did or is off
  std::vector<Readout> markers;
};

/**
 * Checks settings against the rules of doc/protocol.md#layer-2.
 *
 * @param settings the settings
 * @param channels the channel ids of the stream
 *
 * @return why they are refused, or nullopt when they are valid
 */
[[nodiscard]] std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels);

/**
 * Whether settings ask layer 2 for anything: a trace mode other than clear_write or a marker.
 *
 * @param settings the settings
 *
 * @return true when a processor is needed
 */
[[nodiscard]] bool active(Settings const &settings);

/**
 * The marker readouts of one frame (doc/measurement.md#markers).
 *
 * @param frame the (processed) frame
 * @param markers the marker rules, already checked
 * @param prov the frame's provenance the noise density reads (RBW, ENBW ratio, detector, trace mode, domain)
 * @param excursion the peak excursion of next_peak, peak_left and peak_right, dB
 * @param trace_mode the layer-2 trace mode the frame was processed under
 *
 * @return one readout per marker, in order
 */
[[nodiscard]] std::vector<Readout> evaluate_markers(device::Frame const &frame, std::vector<MarkerSpec> const &markers,
                                                    Provenance const &prov, double excursion, TraceMode trace_mode);

// The trace processing and markers of one client on one stream; not thread safe, the server holds its mutex around it.
class Processor {
public:
  /**
   * @param settings checked settings
   */
  explicit Processor(Settings settings);

  /**
   * Replaces the settings; a change of the trace mode or the average count restarts the average or hold. A marker
   * that does not track keeps its place when the new settings hold it unchanged.
   *
   * @param settings checked settings
   */
  void configure(Settings settings);

  /** Restarts the average or hold: the next used frame is the first. */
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
   * @param frame the device's frame
   * @param schema the device's schema, for the tags of the provenance
   * @param settings_sequence the device's current settings sequence; older frames are not used
   * @param memory the client's memory of the stream, for the trace math and the markers on a memory; nullptr: none
   *
   * @return the result, or nullopt when the frame is not used (incomplete, 2-D or older than the settings)
   */
  [[nodiscard]] std::optional<Result> process(std::shared_ptr<device::Frame const> const &frame,
                                              device::Schema const &schema, std::uint64_t settings_sequence,
                                              Memory const *memory = nullptr);

  /**
   * The last frame layer 2 processed for the client, before the trace math, and the mode it was processed under.
   *
   * @return the slot holding them; a null frame: no frame processed yet
   */
  [[nodiscard]] Memory::Slot const &last_processed() const { return processed; }

private:
  /**
   * Counts a used frame: restarts when what the result depends on changed, then adds the frame and its sweeps.
   *
   * @param frame the frame
   */
  void advance(device::Frame const &frame);

  Settings current;
  std::vector<std::optional<double>> pinned; // per marker: the x a marker that does not track stays at, once found
  std::uint64_t count = 0;                 // 0: restarted, no frame yet
  std::uint64_t sweeps = 0;
  std::uint64_t last_sequence = 0;
  std::optional<std::uint64_t> last_sweep_count;
  device::Axis held_x;                     // what the result depends on, of the last used frame
  std::string held_channels;
  std::string held_provenance;
  std::vector<std::vector<double>> held;   // per channel: the power average or the hold; empty for complex channels
  Memory::Slot processed;                  // the last frame processed for the client, before the math, and its mode
};

} // namespace rfbench::measure

#endif
