#ifndef RFBENCH_MEASURE_MEASURE_HPP
#define RFBENCH_MEASURE_MEASURE_HPP

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/spectrum.hpp"

// Layer 2: trace processing and markers on the frames of one trace stream, for one client.

namespace rfbench::measure {

// The layer-2 trace mode; the names but `blank` are the device model's spectrum.trace_mode tag_values.
enum class TraceMode : std::uint8_t { clear_write, average, max_hold, min_hold, view, blank };

// One layer-2 trace; its number is its position in Settings::traces plus one.
struct TraceSpec {
  device::Id source;                 // "" = the stream's first channel
  TraceMode mode = TraceMode::clear_write;
  std::uint32_t count = 10;          // the average count, 2–10000
  std::string math;                  // "" none, "T<n>" Ta − Tb, "+T<n>" Ta + Tb in power, "MEM1"–"MEM4" Ta − MEMn

  /**
   * Whether two traces are the same rule.
   *
   * @param other the other trace
   *
   * @return true when every field is equal
   */
  bool operator==(TraceSpec const &other) const = default;
};

/**
 * The default traces: trace 1 clear_write on the stream's first channel, traces 2–6 blank.
 *
 * @return the six traces
 */
[[nodiscard]] constexpr std::array<TraceSpec, 6> default_traces() {
  std::array<TraceSpec, 6> traces{};
  for (std::size_t index = 1; index < traces.size(); ++index) {
    traces[index].mode = TraceMode::blank;
  }
  return traces;
}

// Where a marker is placed.
enum class MarkerKind : std::uint8_t { x, peak, min, next_peak, peak_left, peak_right, ndb, noise };

// One marker rule; it refers only to markers before it in the list.
struct MarkerSpec {
  std::string id;
  device::Id channel;                     // "" = the trace's channel
  std::string trace;                      // "" = the live processed trace, or a memory slot MEM1–MEM4
  MarkerKind kind = MarkerKind::peak;
  std::uint8_t trace_no = 1;              // the layer-2 trace the live marker sits on, 1–6
  double x = 0;                           // kind x: the position in the frame's x unit
  std::string of;                         // next_peak, ndb: an earlier marker
  double db = 3;                          // ndb: how far below `of`, dB
  std::string reference;                  // "" or an earlier marker: the readout adds dx and dy to it
  bool track = true;                      // peak, next_peak: search every frame, or once and then stay at that x
  bool enabled = true;                    // false: not evaluated, no readout, not drawn

  /**
   * Whether two markers are the same rule.
   *
   * @param other the other marker
   *
   * @return true when every field is equal
   */
  bool operator==(MarkerSpec const &other) const = default;
};

// One adjacent channel of an ACLR setting: the distance in Hz from the main channel's centre to the adjacent channel's
// centre, and the adjacent channel's bandwidth.
struct AclrBandSpec {
  double offset = 0;
  double bandwidth = 0;

  /**
   * Whether two adjacent channels are the same rule.
   *
   * @param other the other band
   *
   * @return true when offset and bandwidth are equal
   */
  bool operator==(AclrBandSpec const &other) const = default;
};

// The measurement of one client and stream; each kind reads the fields its id names.
struct MeasurementSpec {
  std::string id;                         // "channel_power", "aclr", "obw", "cnr", "harmonics", "toi", "peak_table", "burst", "gate", "am", "cable_loss"
  double start = 0;                      // the window's low edge, in the frame's x unit (channel_power, aclr, cnr)
  double stop = 0;                       // the window's high edge, in the frame's x unit
  std::optional<double> gate_start = std::nullopt; // gate: the gate's low edge in s; the window's low edge when absent
  std::optional<double> gate_stop = std::nullopt;  // gate: the gate's high edge in s; the window's high edge when absent
  std::vector<AclrBandSpec> adjacent = {}; // aclr: the adjacent channels, up to 4 pairs
  std::string mode = "percent";            // obw: "percent" or "db_down"
  double percent = 99;                     // obw: the x % power mode's share, within 0-100
  double db_down = 3;                      // obw: the x dB down mode's drop below the peak, dB
  double db = 3;                           // burst: the on/off threshold's drop below the peak, dB
  double noise_offset = 0;                 // cnr: the noise band's centre offset from the carrier's centre, x unit
  double noise_bandwidth = 0;              // cnr: the noise band's width, x unit
  std::optional<double> fundamental = std::nullopt; // harmonics: the given fundamental, x unit; nullopt: the highest point
  std::uint32_t count = 5;                 // harmonics: the number of harmonics, 2-10
  double window = 0;                       // harmonics, toi: the search half-width around each expected frequency
  std::optional<double> tone1 = std::nullopt; // toi: the given first tone, x unit; nullopt with tone2: the two highest peaks
  std::optional<double> tone2 = std::nullopt; // toi: the given second tone, x unit
  std::uint32_t peaks = 10;                // peak_table: the number of peaks, 1-100
  std::optional<double> threshold = std::nullopt; // peak_table: the level threshold in the channel's unit; burst: the absolute on/off threshold; nullopt: none, or the level `db` below the peak
  std::optional<double> length = std::nullopt; // cable_loss: the cable's length in m; nullopt: no per-metre result

  /**
   * Whether two measurements are the same rule.
   *
   * @param other the other measurement
   *
   * @return true when every field is equal
   */
  bool operator==(MeasurementSpec const &other) const = default;
};

// One adjacent channel's result of an ACLR measurement.
struct AclrBandResult {
  double offset = 0;                     // from the main channel's centre, in the frame's x unit
  double bandwidth = 0;
  std::optional<double> lower_power = std::nullopt; // the lower side's power, in the channel's unit; nullopt: it holds no point
  std::optional<double> lower_ratio = std::nullopt; // the lower side's power against the main channel's, dBc
  std::optional<double> upper_power = std::nullopt;
  std::optional<double> upper_ratio = std::nullopt; // dBc

  /**
   * Whether two adjacent results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(AclrBandResult const &other) const = default;
};

// One harmonic of a harmonics result.
struct HarmonicResult {
  std::uint32_t n = 0;
  std::optional<double> x = std::nullopt; // the point the level was read at; nullopt: outside the span
  std::optional<double> level = std::nullopt; // against the fundamental, dBc; nullopt: outside the span
  std::string reason = {};                // "outside span" when it was not searched, "" otherwise

  /**
   * Whether two harmonics are the same.
   *
   * @param other the other harmonic
   *
   * @return true when every field is equal
   */
  bool operator==(HarmonicResult const &other) const = default;
};

// One IM3 product and its TOI of a TOI result.
struct ToiSide {
  std::optional<double> x = std::nullopt; // the point the product was read at; nullopt: outside the span
  std::optional<double> power = std::nullopt; // the product's level, in the channel's unit; nullopt: outside the span
  std::optional<double> toi = std::nullopt; // the side's third-order intercept, in the channel's unit
  std::string reason = {};                // "outside span" when it was not searched, "" otherwise

  /**
   * Whether two sides are the same.
   *
   * @param other the other side
   *
   * @return true when every field is equal
   */
  bool operator==(ToiSide const &other) const = default;
};

// One peak of a peak table result.
struct PeakEntry {
  double x = 0;                          // in the frame's x unit
  double y = 0;                          // the level, in the channel's unit

  /**
   * Whether two peaks are the same.
   *
   * @param other the other peak
   *
   * @return true when x and y are equal
   */
  bool operator==(PeakEntry const &other) const = default;
};

// One on-period of a burst measurement: the x range where the level stands at or above the on/off threshold.
struct BurstPeriod {
  double start = 0; // the first on-point's x, in the frame's x unit (s)
  double end = 0;   // the last on-point's x

  /**
   * Whether two on-periods are the same.
   *
   * @param other the other on-period
   *
   * @return true when start and end are equal
   */
  bool operator==(BurstPeriod const &other) const = default;
};

// One 10 % or 90 % point of a burst's rise or fall.
struct BurstPoint {
  double x = 0;     // in the frame's x unit (s)
  double level = 0; // the level at the crossing, in the channel's unit

  /**
   * Whether two points are the same.
   *
   * @param other the other point
   *
   * @return true when x and level are equal
   */
  bool operator==(BurstPoint const &other) const = default;
};

// One measurement's result on one frame; each kind fills the fields its id names.
struct MeasurementResult {
  std::string id = {};
  std::optional<double> value = std::nullopt; // the headline result; nullopt when the frame gives none
  std::string unit = {};                  // the unit of value: the channel's unit, the frame's x unit (obw), dB (cnr) or % (am)
  std::vector<std::string> warnings = {};
  std::optional<double> density = std::nullopt; // channel_power: the power per Hz; cnr: the noise density, unit per Hz
  std::vector<AclrBandResult> adjacent = {}; // aclr: one entry per adjacent channel, in the settings' order
  std::optional<double> lower = std::nullopt; // obw: the lower edge, in the frame's x unit
  std::optional<double> upper = std::nullopt; // obw: the upper edge
  std::optional<double> centre = std::nullopt; // obw: the middle of the edges
  std::optional<double> offset = std::nullopt; // obw: the centre's offset from the span's centre
  std::optional<double> carrier = std::nullopt; // cnr: the carrier power, in the channel's unit
  std::optional<double> noise = std::nullopt; // cnr: the noise band's power, in the channel's unit
  std::optional<double> cn0 = std::nullopt;   // cnr: C/N0, dB
  std::optional<double> fundamental_x = std::nullopt; // harmonics: the fundamental's x, in the frame's x unit
  std::vector<HarmonicResult> harmonics = {}; // harmonics: one entry per harmonic, n = 2..count in order
  std::optional<double> thd_percent = std::nullopt; // harmonics: THD in %; absent with no harmonic in the span
  std::optional<double> thd_db = std::nullopt; // harmonics: THD in dB
  std::optional<double> tone1_x = std::nullopt; // toi: the first tone's x, in the frame's x unit
  std::optional<double> tone1_power = std::nullopt; // toi: the first tone's level, in the channel's unit
  std::optional<double> tone2_x = std::nullopt;
  std::optional<double> tone2_power = std::nullopt;
  ToiSide im3_lower = {};                // toi: the lower product 2·f_low − f_high and its TOI
  ToiSide im3_upper = {};                // toi: the upper product 2·f_high − f_low and its TOI
  std::vector<PeakEntry> peaks = {};     // peak_table: the peaks, highest first
  std::optional<double> off_level = std::nullopt; // burst: the off level, in the channel's unit
  std::optional<double> threshold = std::nullopt; // burst: the on/off threshold level used, in the channel's unit
  std::optional<double> rise_time = std::nullopt; // burst: the first burst's rise time (10–90 % of the power step), s
  std::optional<double> fall_time = std::nullopt; // burst: the first burst's fall time (10–90 % of the power step), s
  std::optional<double> width = std::nullopt; // burst: the first burst's width, s
  std::optional<double> period = std::nullopt; // burst: the burst period, s; needs two bursts
  std::optional<double> frequency = std::nullopt; // burst: the repetition frequency, Hz; am: the modulation frequency, Hz
  std::optional<double> duty_cycle = std::nullopt; // burst: the duty cycle (width over period), %; needs two bursts
  std::vector<BurstPeriod> on_periods = {}; // burst: the on-periods, in time order
  std::vector<BurstPoint> rise_points = {}; // burst: the first burst's rise 10 % and 90 % points
  std::vector<BurstPoint> fall_points = {}; // burst: the first burst's fall 90 % and 10 % points
  std::optional<double> peak = std::nullopt; // gate: the highest level inside the gate, in the channel's unit
  std::optional<double> min = std::nullopt; // gate: the lowest level inside the gate, in the channel's unit
  std::optional<double> vmax = std::nullopt; // am: the envelope's highest level, in the channel's unit
  std::optional<double> vmin = std::nullopt; // am: the envelope's lowest level, in the channel's unit
  std::optional<double> start_loss = std::nullopt; // cable_loss: the loss at the window's low edge, dB
  std::optional<double> stop_loss = std::nullopt;  // cable_loss: the loss at the window's high edge, dB
  std::optional<double> per_metre = std::nullopt;  // cable_loss: the mean loss per metre, dB/m; absent without `length`

  /**
   * Whether two results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(MeasurementResult const &other) const = default;
};

// The display formats a complex S point or a line can be evaluated in; the names are the protocol's. `unwrap` is the
// phase unwrapped over the trace, `phase` the wrapped one.
enum class SFormat : std::uint8_t { logmag, phase, delay, swr, mag, re, im, unwrap };

// Every format of one complex point: with Γ the point's value and Z0 the reference impedance in ohms. The non-finite
// values are the formats' own (−inf at Γ = 0, inf in SWR at |Γ| ≥ 1).
struct PointFormats {
  double logmag = 0;  // 20·log10|Γ|, dB
  double mag = 0;     // |Γ|
  double phase = 0;   // arg(Γ) wrapped to −180…180, °
  double unwrap = NAN; // arg(Γ) unwrapped over the trace, °; NaN without a trace to unwrap
  double re = 0;      // the real part of Γ
  double im = 0;      // the imaginary part of Γ
  double swr = 0;     // (1 + |Γ|) / (1 − |Γ|), infinite at |Γ| ≥ 1
  double rl = 0;      // −20·log10|Γ|, the return loss, dB
  double z_r = 0;     // the resistance of Z = Z0·(1 + Γ) / (1 − Γ), Ω
  double z_x = 0;     // its reactance, Ω
  double z_mag = 0;   // |Z|, Ω
  double g = 0;       // the conductance of Y = 1/Z, S
  double b = 0;       // its susceptance, S
  double y_mag = 0;   // |Y|, S
  double delay = 0;   // the group delay at the point, s; NaN without a frequency step

  /**
   * Whether two sets of formats are the same.
   *
   * @param other the other formats
   *
   * @return true when every field is equal
   */
  bool operator==(PointFormats const &other) const = default;
};

// The group delay aperture of a stream: points either side of each point, or a frequency span in Hz centered on it.
struct DelayAperture {
  double value = 2; // above 0
  bool hz = false;  // false: `value` points either side; true: `value` Hz of span

  /**
   * Whether two apertures are the same rule.
   *
   * @param other the other aperture
   *
   * @return true when value and hz are equal
   */
  bool operator==(DelayAperture const &other) const = default;
};

// One band of a ripple table: the edges in the frame's x unit and the limit in the format's unit.
struct RippleBandSpec {
  double f1 = 0;
  double f2 = 0;
  double max = 0; // the peak-to-peak the band allows, in the format's unit

  /**
   * Whether two bands are the same rule.
   *
   * @param other the other band
   *
   * @return true when f1, f2 and max are equal
   */
  bool operator==(RippleBandSpec const &other) const = default;
};

// One ripple table of a stream.
struct RippleTableSpec {
  std::string id;
  std::string name;                  // the display name
  std::uint8_t trace_no = 1;         // the layer-2 trace the bands read, 1–6
  SFormat format = SFormat::logmag; // what the bands measure
  std::vector<RippleBandSpec> bands;

  /**
   * Whether two tables are the same rule.
   *
   * @param other the other table
   *
   * @return true when every field is equal
   */
  bool operator==(RippleTableSpec const &other) const = default;
};

// One band's result of a ripple table.
struct RippleBandResult {
  double f1 = 0;
  double f2 = 0;
  double max = 0;
  std::optional<double> measured = std::nullopt; // the peak-to-peak in the format's unit; nullopt: the band holds no point
  bool passed = true;
  std::string reason = {}; // why the band holds no verdict, "" when it does

  /**
   * Whether two band results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(RippleBandResult const &other) const = default;
};

// One ripple table's result on one frame.
struct RippleTableResult {
  std::string id;
  std::string name;
  bool evaluated = false;     // false: skipped, carries the reason and no verdict
  std::string reason = {};    // why the table was skipped, "" when evaluated
  bool passed = true;
  std::string unit = {};      // the unit the measured ripples are in
  std::vector<RippleBandResult> bands;

  /**
   * Whether two table results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(RippleTableResult const &other) const = default;
};

// The ripple tables' result of one frame.
struct RippleReport {
  bool passed = true; // every evaluated band passed
  std::vector<RippleTableResult> tables;

  /**
   * Whether two reports are the same.
   *
   * @param other the other report
   *
   * @return true when every field is equal
   */
  bool operator==(RippleReport const &other) const = default;
};

// The time gate of a stream's time domain: a window in the time domain on the transformed response; `type` `bandpass`
// keeps the interval, `notch` removes it.
struct TimeGateSpec {
  bool on = false;                  // false: the gate does not apply
  double start = 0;                 // the gate's low edge, s
  double stop = 0;                  // the gate's high edge, s
  std::string shape = "rect";       // `rect`, `normal` (a Kaiser-edged window, β = 6) or `wide`
  std::string type = "bandpass";    // `bandpass` (keeps the interval) or `notch` (removes it)

  /**
   * Whether two gates are the same rule.
   *
   * @param other the other gate
   *
   * @return true when every field is equal
   */
  bool operator==(TimeGateSpec const &other) const = default;
};

// The time grid's point count limit: the settings check and the server's parser both refuse a count above it.
constexpr std::uint32_t max_time_domain_points = 10001;

// The time domain of a stream: the low-pass or band-pass transform of the S-parameter channels, with its window, time
// grid, velocity factor, distance-to-fault threshold and gate.
struct TimeDomainSpec {
  std::string mode = "off";              // `off`, `lowpass_impulse`, `lowpass_step` or `bandpass`
  std::string window = "rect";           // `rect`, `hamming`, `hann` or `kaiser`
  double kaiser_beta = 6;                // the Kaiser window's β, used by `kaiser`
  std::optional<double> start = std::nullopt; // the time grid's low edge, s; nullopt: 0
  std::optional<double> stop = std::nullopt;  // the time grid's high edge, s; nullopt: the alias-free range's edge
  std::uint32_t points = 1001;           // the time grid's point count, 2–10001
  double velocity_factor = 1;            // 0 < vf ≤ 1, for the distance
  double dtf_threshold = -30;            // the distance-to-fault threshold, dB re full reflection
  std::optional<TimeGateSpec> gate = std::nullopt; // the time gate; nullopt: none

  /**
   * Whether two time domains are the same rule.
   *
   * @param other the other time domain
   *
   * @return true when every field is equal
   */
  bool operator==(TimeDomainSpec const &other) const = default;
};

// One distance-to-fault of a reflection channel's band-pass transform.
struct TimeDomainFault {
  double distance = 0; // the fault's distance, m
  double level_db = 0; // the fault's impulse magnitude, dB re full reflection

  /**
   * Whether two faults are the same.
   *
   * @param other the other fault
   *
   * @return true when distance and level are equal
   */
  bool operator==(TimeDomainFault const &other) const = default;
};

// The time domain's result of one frame: the time grid, the distance grid per channel kind, one response array per
// complex channel id and the distance-to-fault list per reflection channel.
struct TimeDomainResult {
  std::string mode;                                      // the mode that produced it
  std::string reason = {};                               // why the transform refused, "" when it computed
  std::vector<std::string> warnings = {};                // the reasons it carried, e.g. a NaN point treated as 0
  std::vector<double> time = {};                         // the time grid, s, one per output point
  std::map<std::string, std::vector<double>> distance = {}; // the distance grid in m, keyed `reflection` and `transmission`
  std::map<device::Id, std::vector<double>> values = {}; // one response array per complex channel id
  std::map<device::Id, std::vector<TimeDomainFault>> faults = {}; // the distance-to-fault list per reflection channel
  std::optional<TimeGateSpec> gate = std::nullopt;       // the gate when it is on

  /**
   * Whether two results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(TimeDomainResult const &other) const = default;
};

// How a limit line fails.
enum class LimitKind : std::uint8_t { upper, lower };

// How a limit line interpolates between its points, in x.
enum class LimitInterp : std::uint8_t { lin, log };

// One point of a limit line: x in the frame's x unit, y in the line's unit.
struct LimitPoint {
  double x = 0;
  double y = 0;

  /**
   * Whether two points are the same.
   *
   * @param other the other point
   *
   * @return true when x and y are equal
   */
  bool operator==(LimitPoint const &other) const = default;
};

// One limit line.
struct LimitSpec {
  std::string id;
  std::string name;                       // the display name
  LimitKind kind = LimitKind::upper;
  LimitInterp interp = LimitInterp::lin;
  SFormat format = SFormat::logmag;      // what an absolute line on a complex channel is evaluated in
  std::string unit;                      // the unit of y: the channel's unit (absolute), "dB" (relative)
  device::Id channel;                    // "" = the trace's channel
  std::uint8_t trace_no = 1;             // the layer-2 trace the line applies to, 1–6
  bool relative = false;                 // the y values are offsets from the reference
  std::string reference;                 // "" none, "ref_level" or the id of a marker of the stream
  std::vector<LimitPoint> points;

  /**
   * Whether two lines are the same rule.
   *
   * @param other the other line
   *
   * @return true when every field is equal
   */
  bool operator==(LimitSpec const &other) const = default;
};

// One failing x range of a limit line.
struct LimitRange {
  double start = 0;
  double end = 0;

  /**
   * Whether two ranges are the same.
   *
   * @param other the other range
   *
   * @return true when start and end are equal
   */
  bool operator==(LimitRange const &other) const = default;
};

// One limit line's result on one frame.
struct LimitResult {
  std::string id;
  std::string name;
  bool evaluated = false;                // false: skipped, carries the reason and no verdict
  std::string reason;                    // why the line was skipped or holds no trace point, "" when evaluated
  bool passed = true;
  std::optional<double> worst_margin;   // the smallest margin of the evaluated points
  double worst_x = 0;                   // the x of the worst margin
  std::vector<LimitRange> ranges;       // the failing x ranges, merged, capped
  std::string unit;                     // the unit the margins are in

  /**
   * Whether two results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(LimitResult const &other) const = default;
};

// The limit lines' result of one frame.
struct LimitsReport {
  bool passed = true;                    // every evaluated line passed
  std::vector<LimitResult> lines;

  /**
   * Whether two reports are the same.
   *
   * @param other the other report
   *
   * @return true when every field is equal
   */
  bool operator==(LimitsReport const &other) const = default;
};

// What a transducer factor is: a loss (cable, LISN, attenuator) is added, a gain (preamplifier) subtracted, an antenna
// factor in dB(1/m) added, the level becoming dBµV/m.
enum class TransducerKind : std::uint8_t { loss, gain, antenna };

// One point of a transducer table.
struct TransducerPoint {
  double f = 0;  // Hz, above 0
  double db = 0; // the factor at f, dB

  /**
   * Whether two points are the same.
   *
   * @param other the other point
   *
   * @return true when f and db are equal
   */
  bool operator==(TransducerPoint const &other) const = default;
};

// One transducer factor of a stream's chain.
struct TransducerSpec {
  std::string name;
  bool enabled = true;
  TransducerKind kind = TransducerKind::loss;
  std::vector<TransducerPoint> points; // ascending in f

  /**
   * Whether two factors are the same.
   *
   * @param other the other factor
   *
   * @return true when every field is equal
   */
  bool operator==(TransducerSpec const &other) const = default;
};

// What the port extension removes from one port: a delay and a loss of the one-way path, so a reflection gets both twice.
struct PortExtension {
  double delay = 0;     // s
  double loss = 0;      // the loss at `loss_hz` that grows with the square root of the frequency, dB
  double loss_hz = 1e9; // Hz, above 0
  double dc_loss = 0;   // the loss that does not depend on the frequency, dB

  /**
   * Whether two extensions are the same.
   *
   * @param other the other extension
   *
   * @return true when every field is equal
   */
  bool operator==(PortExtension const &other) const = default;
};

// The port extension of a stream's two ports.
struct ExtensionSpec {
  bool on = false;
  std::array<PortExtension, 2> ports = {}; // port 1, port 2

  /**
   * Whether two settings are the same.
   *
   * @param other the other settings
   *
   * @return true when every field is equal
   */
  bool operator==(ExtensionSpec const &other) const = default;
};

// One frequency of a two-port file: S11, S21, S12, S22 (the Touchstone column order).
struct FixturePoint {
  double f = 0; // Hz
  std::array<std::complex<double>, 4> s = {};

  /**
   * Whether two points are the same.
   *
   * @param other the other point
   *
   * @return true when f and s are equal
   */
  bool operator==(FixturePoint const &other) const = default;
};

// What a fixture's network does: taken off the measurement, or added in front of it.
enum class FixtureMode : std::uint8_t { deembed, embed };

// One two-port network of a port's fixture list.
struct FixtureSpec {
  std::string name;
  std::uint8_t port = 1;     // the VNA port it sits at, 1 or 2
  FixtureMode mode = FixtureMode::deembed;
  std::uint8_t vna_side = 1; // the file's port that faces the VNA, 1 or 2; the other faces the DUT
  bool enabled = true;
  std::vector<FixturePoint> points; // ascending in f

  /**
   * Whether two fixtures are the same.
   *
   * @param other the other fixture
   *
   * @return true when every field is equal
   */
  bool operator==(FixtureSpec const &other) const = default;
};

// What an auto port extension found at one port.
struct AutoExtension {
  PortExtension extension;
  double max_delay = 0; // the alias-free limit of the delay for the sweep's point spacing, s
};

// A frame with the stream's corrections applied: the transducer chain or the port extension and the fixtures.
struct CorrectedFrame {
  std::shared_ptr<device::Frame const> frame; // the input itself when nothing applies
  bool applied = false;                       // whether a correction applies to the frame
  std::vector<std::string> warnings;          // why points have no value or channels stay as they were
};

// The summed factors of a chain at each point of one axis, kept between frames; cleared when the chain changes.
struct TransducerSum {
  std::vector<double> coords; // the points' frequencies the sum holds for, Hz
  std::vector<double> db;     // the sum at each, NaN where a table has no value
};

/**
 * Applies the enabled factors of a transducer chain to the real channels of a 1-D frame: each factor is interpolated
 * linearly in dB over log f, at each point of a Hz axis or, on a zero-span frame (x in s), at the provenance's center
 * frequency. A point outside a factor's table has no value (NaN). With an antenna factor the level becomes dBµV (50 Ω)
 * first and the unit dBµV/m. The corrected frame's provenance carries a `transducers` entry naming the factors.
 *
 * @param frame the device's frame
 * @param schema the device's schema, for the tag of the center frequency
 * @param chain the factors
 * @param sum the chain's sum kept from the frame before, refreshed when the axis differs; nullptr: not kept
 *
 * @return the corrected frame, or the input itself when no factor is enabled or the frame has no frequency
 */
[[nodiscard]] CorrectedFrame apply_transducers(std::shared_ptr<device::Frame const> const &frame,
                                          device::Schema const &schema, std::vector<TransducerSpec> const &chain,
                                          TransducerSum *sum = nullptr);

/**
 * Applies the port extension, then the fixtures, to the complex S-parameter channels (s11, s21, s12, s22) of a 1-D
 * frame. The extension applies to each channel by itself. The fixtures need all four channels, or s11 or s22 alone (a
 * one-port at that port); with any other set the channels keep the extension only and a warning says why. A point
 * outside a fixture file's frequencies, or with a singular matrix, has no value (NaN). On a zero-span frame the
 * frequency is the provenance's center frequency. The provenance names what applied in `port_extension` and
 * `fixtures`.
 *
 * @param frame the device's frame
 * @param schema the device's schema, for the tag of the center frequency
 * @param extension the port extension
 * @param fixtures the fixtures of both ports, each port's in the order they apply
 *
 * @return the corrected frame, or the input itself when nothing is on or the frame has no S-parameter channel
 */
[[nodiscard]] CorrectedFrame apply_deembed(std::shared_ptr<device::Frame const> const &frame,
                                           device::Schema const &schema, ExtensionSpec const &extension,
                                           std::vector<FixtureSpec> const &fixtures);

/**
 * Fits the delay and the loss of a port's extension to a reflection measured with an open or a short at the port's end:
 * the delay from the slope of the unwrapped phase over frequency (an open and a short differ only in the phase at DC,
 * which the fit leaves free), the losses by least squares from the magnitude.
 *
 * @param frame the device's frame, without any extension
 * @param port 1 or 2
 *
 * @return the fit, or why there is none
 */
[[nodiscard]] std::expected<AutoExtension, std::string> auto_extension(device::Frame const &frame, unsigned port);

/**
 * Parses a Touchstone 1.1 two-port file of S-parameters with a 50 ohm reference; noise data after the network data
 * is ignored.
 *
 * @param text the file
 *
 * @return the points, or why the file is refused, with the line number
 */
[[nodiscard]] std::expected<std::vector<FixturePoint>, std::string> parse_s2p(std::string_view text);

// What one client asked for on one stream.
struct Settings {
  std::array<TraceSpec, 6> traces = default_traces(); // the layer-2 traces 1–6
  std::vector<MarkerSpec> markers;
  double excursion = 6;                   // next_peak: dB a peak rises above the lowest points beside it
  std::string memory_math;                // "" = none, or a memory slot MEM1–MEM4: the trace math
  std::optional<MeasurementSpec> measurement; // the measurement of the stream, none when absent
  std::vector<LimitSpec> limits;          // the stream's limit lines, up to 8
  double smoothing = 0;                   // the moving average's aperture in % of the span, 0 = off
  DelayAperture delay_aperture = {};      // the group delay aperture, ±2 points by default
  std::vector<RippleTableSpec> ripple;    // the stream's ripple tables, up to 8
  bool stop_on_fail = false;              // a failing frame stops the device's continuous run
  std::optional<TimeDomainSpec> time_domain = std::nullopt; // the time domain transform; nullopt: off
  std::vector<TransducerSpec> transducers = {}; // the transducer chain, up to 8 factors
  std::optional<SpectrumSpec> spectrum = std::nullopt; // a computed spectrum stream's settings; nullopt: the defaults
  ExtensionSpec extension = {};           // the port extension of an S-parameter stream
  std::vector<FixtureSpec> fixtures = {}; // the fixtures of an S-parameter stream, up to 8

  /**
   * Whether two settings are the same rule.
   *
   * @param other the other settings
   *
   * @return true when every field is equal
   */
  bool operator==(Settings const &other) const = default;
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
  std::optional<PointFormats> formats;         // every format of the point (complex channels)
  std::optional<double> dx;
  std::optional<double> dy;                    // dB, or the plain difference for a unit without a power scale
  std::optional<double> left;
  std::optional<double> right;
  std::optional<double> noise;                 // a noise marker: the noise power density N, in the unit per Hz
  std::vector<std::string> warnings;
};

// What the noise density reads from a frame's provenance and the layer-2 mode.
struct Provenance {
  std::optional<double> rbw = std::nullopt;    // the parameter tagged spectrum.rbw, Hz
  std::optional<double> enbw_ratio = std::nullopt; // the parameter tagged spectrum.enbw_ratio; nullopt when absent
  std::string detector;                        // the spectrum.detector tag_value of the channel the marker reads
  std::string device_trace_mode;               // the spectrum.trace_mode tag_value, "" when absent
  std::string average_domain;                  // the spectrum.average_domain tag_value, "" when absent
};

// Where one marker evaluates on a frame: its channel's index and the mode of the trace it sits on.
struct MarkerPlace {
  std::optional<std::size_t> channel; // the frame's channel index; nullopt: no channel resolves, not found
  TraceMode mode = TraceMode::clear_write;
};

// The memory of one client and trace stream: the slots MEM1–MEM4 and the last frame layer 2 processed for the client.
// The server holds one per (client, stream) and drops it with the client's processors on unwatch or disconnect.
struct Memory {
  static constexpr std::size_t slot_count = 4;

  // One slot: the stored frame, the layer-2 trace mode it was processed under and the trace number it was stored
  // from; a null frame is an empty slot. The delay is the server's group delay of the stored frame, which the memory
  // file's header carries beside the mode and the trace number.
  struct Slot {
    std::shared_ptr<device::Frame const> frame;
    TraceMode mode = TraceMode::clear_write;
    std::uint32_t trace = 1;
    bool processed = false; // last: whether its frame is one layer 2 processed, not the device's own
    std::map<device::Id, std::vector<double>> delay = {}; // the server's group delay of the frame, for the file's header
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
  std::uint32_t id = 0;              // the trace's number, 1–6
  device::Id source;                 // the resolved source channel's id
  TraceMode mode = TraceMode::clear_write;
  std::uint32_t average_count = 10;  // the trace's count setting
  std::uint64_t count = 1;           // frames in the result since the restart
  std::uint64_t sweeps = 1;          // sweeps since the restart by the sweep counter
  std::string math_reason;           // why the trace's math did not apply to this frame, "" when it did or is off
};

// The result of one used frame.
struct Result {
  std::shared_ptr<device::Frame const> frame; // the processed frame; the input itself when no trace delivers
  std::vector<TraceResult> traces;            // one entry per non-blank trace the frame delivers a channel of
  std::string device_trace_mode;              // the device's trace mode when both it and layer 2 process, else ""
  std::string memory_math;                    // the slot the setting names, "" when none
  std::string memory_math_reason;             // why the math did not apply to this frame, "" when it did or is off
  std::optional<MeasurementResult> measurement; // the measurement's result, when the settings name one
  std::vector<Readout> markers;
  std::optional<LimitsReport> limits;         // the limit lines' result, when the settings carry lines
  std::optional<RippleReport> ripple;         // the ripple tables' result, when the settings carry tables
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
  double level = 0;  // the frame's highest level, dBm
  double max = 0;    // the device's maximum safe input, dBm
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
[[nodiscard]] std::optional<InputWarning> input_warning(device::Frame const &frame, device::Schema const &schema,
                                                        device::Values const &values);

/**
 * The format of a protocol name.
 *
 * @param name the format's name
 *
 * @return the format, or nullopt for a name that is no format
 */
[[nodiscard]] std::optional<SFormat> s_format(std::string_view name);

/**
 * The protocol name of a format.
 *
 * @param format the format
 *
 * @return its name
 */
[[nodiscard]] std::string_view s_format_name(SFormat format);

/**
 * The unit a format's values are in.
 *
 * @param format the format
 *
 * @return "dB", "°", "s" or "" — the unit the format's numbers carry
 */
[[nodiscard]] std::string_view s_format_unit(SFormat format);

/**
 * Every format of one complex S point.
 *
 * @param gamma the point's value
 * @param reference_ohm the reference impedance in ohms, for Z and Y
 * @param delay the group delay at the point in s, NaN without a frequency step
 * @param unwrap the unwrapped phase at the point in °, NaN without a trace to unwrap
 *
 * @return the formats
 */
[[nodiscard]] PointFormats point_formats(std::complex<double> const &gamma, double reference_ohm, double delay = NAN,
                                         double unwrap = NAN);

/**
 * The group delay −dφ/dω of a complex channel over the aperture, from the unwrapped phase: the slope between the points
 * `value` either side of each point, or, for a Hz aperture, between the first and last point within ±value / 2 of it,
 * the window clipped to the trace and, narrower than one point step, widened to ±1 point. A frequency axis that does
 * not ascend has no slope: every delay is NaN.
 *
 * @param channel the complex channel
 * @param freqs the frequency of each point, in Hz; a size other than the channel's gives no delay
 * @param aperture the delay aperture
 *
 * @return the delay in seconds, one per point; NaN where the window holds no frequency step, empty for a real channel
 * or a size that does not match the frequency axis
 */
[[nodiscard]] std::vector<double> group_delay(device::Channel const &channel, std::vector<double> const &freqs,
                                              DelayAperture const &aperture);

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

/**
 * The marker readouts of one frame.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the tags of the provenance
 * @param markers the marker rules, already checked
 * @param places where each marker evaluates, one per marker in order
 * @param excursion the peak excursion of next_peak, peak_left and peak_right, dB
 * @param aperture the group delay aperture, for the `delay` format of a complex readout
 *
 * @return one readout per marker, in order
 */
[[nodiscard]] std::vector<Readout> evaluate_markers(device::Frame const &frame, device::Schema const &schema,
                                                    std::vector<MarkerSpec> const &markers,
                                                    std::vector<MarkerPlace> const &places, double excursion,
                                                    DelayAperture const &aperture = {});

/**
 * The limit lines' results of one frame.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the reference level's tag
 * @param lines the limit lines, already checked
 * @param places where each line evaluates: the frame's channel index, one per line in order
 * @param markers the frame's marker readouts, for a line referenced to a marker
 * @param aperture the group delay aperture, for a line in the `delay` format
 *
 * @return the report, or nullopt when there are no lines
 */
[[nodiscard]] std::optional<LimitsReport> evaluate_limits(device::Frame const &frame, device::Schema const &schema,
                                                          std::vector<LimitSpec> const &lines,
                                                          std::vector<std::optional<std::size_t>> const &places,
                                                          std::vector<Readout> const &markers,
                                                          DelayAperture const &aperture = {});

/**
 * The ripple tables' results of one frame.
 *
 * @param frame the (processed) frame
 * @param tables the ripple tables, already checked
 * @param places where each table evaluates: the frame's channel index, one per table in order
 * @param aperture the group delay aperture, for a table in the `delay` format
 *
 * @return the report, or nullopt when there are no tables
 */
[[nodiscard]] std::optional<RippleReport> evaluate_ripple(device::Frame const &frame,
                                                          std::vector<RippleTableSpec> const &tables,
                                                          std::vector<std::optional<std::size_t>> const &places,
                                                          DelayAperture const &aperture = {});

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
  [[nodiscard]] std::optional<Result> process(std::shared_ptr<device::Frame const> const &raw,
                                              device::Schema const &schema, std::uint64_t settings_sequence,
                                              Memory const *memory = nullptr);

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
    if (current.extension.on || !current.fixtures.empty()) {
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

private:
  // The processing state of one trace.
  struct TraceState {
    std::uint64_t count = 0;         // frames since the restart; 0: no frame yet
    std::uint64_t sweeps = 0;
    std::uint64_t last_sequence = 0;
    std::optional<std::uint64_t> last_sweep_count;
    device::Axis held_x;             // what the result depends on, of the last used frame
    std::string held_source;         // its source channel's id, unit and complex flag
    std::string held_provenance;
    std::vector<double> held;        // the power average or the hold of the source channel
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
  static void advance(TraceState &state, device::Frame const &frame, device::Channel const &source,
                      std::string const &provenance);

  Settings current;
  TransducerSum transducer_sum;
  std::vector<std::optional<double>> pinned; // per marker: the x a marker that does not track stays at, once found
  std::array<TraceState, 6> states;
  std::shared_ptr<device::Frame const> processed; // the last frame delivered for the client, before the math
};

} // namespace rfbench::measure

#endif
