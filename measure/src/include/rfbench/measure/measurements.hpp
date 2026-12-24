#ifndef RFBENCH_MEASURE_MEASUREMENTS_HPP
#define RFBENCH_MEASURE_MEASUREMENTS_HPP

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The measurements of a stream: their settings and results.

namespace rfbench::measure {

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

// The measurement ids of the protocol.
inline constexpr std::array<std::string_view, 11> measurement_ids{"channel_power", "aclr",  "obw",  "cnr", "harmonics", "toi",
                                                                  "peak_table",    "burst", "gate", "am",  "cable_loss"};

// The measurement of one client and stream; each kind reads the fields its id names.
struct MeasurementSpec {
  std::string id;   // "channel_power", "aclr", "obw", "cnr", "harmonics", "toi", "peak_table", "burst", "gate", "am", "cable_loss"
  double start = 0; // the window's low edge, in the frame's x unit (channel_power, aclr, cnr)
  double stop = 0;  // the window's high edge, in the frame's x unit
  std::optional<double> gate_start = std::nullopt;  // gate: the gate's low edge in s; the window's low edge when absent
  std::optional<double> gate_stop = std::nullopt;   // gate: the gate's high edge in s; the window's high edge when absent
  std::vector<AclrBandSpec> adjacent = {};          // aclr: the adjacent channels, up to 4 pairs
  std::string mode = "percent";                     // obw: "percent" or "db_down"
  double percent = 99;                              // obw: the x % power mode's share, within 0-100
  double db_down = 3;                               // obw: the x dB down mode's drop below the peak, dB
  double db = 3;                                    // burst: the on/off threshold's drop below the peak, dB
  double noise_offset = 0;                          // cnr: the noise band's centre offset from the carrier's centre, x unit
  double noise_bandwidth = 0;                       // cnr: the noise band's width, x unit
  std::optional<double> fundamental = std::nullopt; // harmonics: the given fundamental, x unit; nullopt: the highest point
  std::uint32_t count = 5;                          // harmonics: the number of harmonics, 2-10
  double window = 0;                                // harmonics, toi: the search half-width around each expected frequency
  std::optional<double> tone1 = std::nullopt;       // toi: the given first tone, x unit; nullopt with tone2: the two highest peaks
  std::optional<double> tone2 = std::nullopt;       // toi: the given second tone, x unit
  std::uint32_t peaks = 10;                         // peak_table: the number of peaks, 1-100
  std::optional<double> threshold = std::nullopt;   // peak_table: the level threshold in the channel's unit; burst: the absolute on/off threshold;
                                                    // nullopt: none, or the level `db` below the peak
  std::optional<double> length = std::nullopt;      // cable_loss: the cable's length in m; nullopt: no per-metre result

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
  double offset = 0; // from the main channel's centre, in the frame's x unit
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
  std::optional<double> x = std::nullopt;     // the point the level was read at; nullopt: outside the span
  std::optional<double> level = std::nullopt; // against the fundamental, dBc; nullopt: outside the span
  std::string reason = {};                    // "outside span" when it was not searched, "" otherwise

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
  std::optional<double> x = std::nullopt;     // the point the product was read at; nullopt: outside the span
  std::optional<double> power = std::nullopt; // the product's level, in the channel's unit; nullopt: outside the span
  std::optional<double> toi = std::nullopt;   // the side's third-order intercept, in the channel's unit
  std::string reason = {};                    // "outside span" when it was not searched, "" otherwise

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
  double x = 0; // in the frame's x unit
  double y = 0; // the level, in the channel's unit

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
  std::string unit = {};                      // the unit of value: the channel's unit, the frame's x unit (obw), dB (cnr) or % (am)
  std::vector<std::string> warnings = {};
  std::optional<double> density = std::nullopt;       // channel_power: the power per Hz; cnr: the noise density, unit per Hz
  std::vector<AclrBandResult> adjacent = {};          // aclr: one entry per adjacent channel, in the settings' order
  std::optional<double> lower = std::nullopt;         // obw: the lower edge, in the frame's x unit
  std::optional<double> upper = std::nullopt;         // obw: the upper edge
  std::optional<double> centre = std::nullopt;        // obw: the middle of the edges
  std::optional<double> offset = std::nullopt;        // obw: the centre's offset from the span's centre
  std::optional<double> carrier = std::nullopt;       // cnr: the carrier power, in the channel's unit
  std::optional<double> noise = std::nullopt;         // cnr: the noise band's power, in the channel's unit
  std::optional<double> cn0 = std::nullopt;           // cnr: C/N0, dB
  std::optional<double> fundamental_x = std::nullopt; // harmonics: the fundamental's x, in the frame's x unit
  std::vector<HarmonicResult> harmonics = {};         // harmonics: one entry per harmonic, n = 2..count in order
  std::optional<double> thd_percent = std::nullopt;   // harmonics: THD in %; absent with no harmonic in the span
  std::optional<double> thd_db = std::nullopt;        // harmonics: THD in dB
  std::optional<double> tone1_x = std::nullopt;       // toi: the first tone's x, in the frame's x unit
  std::optional<double> tone1_power = std::nullopt;   // toi: the first tone's level, in the channel's unit
  std::optional<double> tone2_x = std::nullopt;
  std::optional<double> tone2_power = std::nullopt;
  ToiSide im3_lower = {};                          // toi: the lower product 2·f_low − f_high and its TOI
  ToiSide im3_upper = {};                          // toi: the upper product 2·f_high − f_low and its TOI
  std::vector<PeakEntry> peaks = {};               // peak_table: the peaks, highest first
  std::optional<double> off_level = std::nullopt;  // burst: the off level, in the channel's unit
  std::optional<double> threshold = std::nullopt;  // burst: the on/off threshold level used, in the channel's unit
  std::optional<double> rise_time = std::nullopt;  // burst: the first burst's rise time (10–90 % of the power step), s
  std::optional<double> fall_time = std::nullopt;  // burst: the first burst's fall time (10–90 % of the power step), s
  std::optional<double> width = std::nullopt;      // burst: the first burst's width, s
  std::optional<double> period = std::nullopt;     // burst: the burst period, s; needs two bursts
  std::optional<double> frequency = std::nullopt;  // burst: the repetition frequency, Hz; am: the modulation frequency, Hz
  std::optional<double> duty_cycle = std::nullopt; // burst: the duty cycle (width over period), %; needs two bursts
  std::vector<BurstPeriod> on_periods = {};        // burst: the on-periods, in time order
  std::vector<BurstPoint> rise_points = {};        // burst: the first burst's rise 10 % and 90 % points
  std::vector<BurstPoint> fall_points = {};        // burst: the first burst's fall 90 % and 10 % points
  std::optional<double> peak = std::nullopt;       // gate: the highest level inside the gate, in the channel's unit
  std::optional<double> min = std::nullopt;        // gate: the lowest level inside the gate, in the channel's unit
  std::optional<double> vmax = std::nullopt;       // am: the envelope's highest level, in the channel's unit
  std::optional<double> vmin = std::nullopt;       // am: the envelope's lowest level, in the channel's unit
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

} // namespace rfbench::measure

#endif
