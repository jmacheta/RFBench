#ifndef RFBENCH_MEASURE_FORMATS_HPP
#define RFBENCH_MEASURE_FORMATS_HPP

#include <cmath>
#include <complex>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// The display formats of complex points and the group delay.

namespace rfbench::measure {

// The display formats a complex S point or a line can be evaluated in; the names are the protocol's. `unwrap` is the
// phase unwrapped over the trace, `phase` the wrapped one.
enum class SFormat : std::uint8_t { logmag, phase, delay, swr, mag, re, im, unwrap };

// Every format of one complex point: with Γ the point's value and Z0 the reference impedance in ohms. The non-finite
// values are the formats' own (−inf at Γ = 0, inf in SWR at |Γ| ≥ 1).
struct PointFormats {
  double logmag = 0;   // 20·log10|Γ|, dB
  double mag = 0;      // |Γ|
  double phase = 0;    // arg(Γ) wrapped to −180…180, °
  double unwrap = NAN; // arg(Γ) unwrapped over the trace, °; NaN without a trace to unwrap
  double re = 0;       // the real part of Γ
  double im = 0;       // the imaginary part of Γ
  double swr = 0;      // (1 + |Γ|) / (1 − |Γ|), infinite at |Γ| ≥ 1
  double rl = 0;       // −20·log10|Γ|, the return loss, dB
  double z_r = 0;      // the resistance of Z = Z0·(1 + Γ) / (1 − Γ), Ω
  double z_x = 0;      // its reactance, Ω
  double z_mag = 0;    // |Z|, Ω
  double g = 0;        // the conductance of Y = 1/Z, S
  double b = 0;        // its susceptance, S
  double y_mag = 0;    // |Y|, S
  double delay = 0;    // the group delay at the point, s; NaN without a frequency step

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
[[nodiscard]] PointFormats point_formats(std::complex<double> const &gamma, double reference_ohm, double delay = NAN, double unwrap = NAN)
    RFBENCH_PRE(reference_ohm > 0);

/** °, continuous from the first finite value; a non-finite point is NaN there only. */
[[nodiscard]] std::vector<double> unwrapped_phase(device::Channel const &channel);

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
[[nodiscard]] std::vector<double> group_delay(device::Channel const &channel, std::vector<double> const &freqs, DelayAperture const &aperture)
    RFBENCH_PRE(aperture.value > 0);

} // namespace rfbench::measure

#endif
