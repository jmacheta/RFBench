#ifndef RFBENCH_MEASURE_DEEMBED_HPP
#define RFBENCH_MEASURE_DEEMBED_HPP

#include <array>
#include <complex>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/transducers.hpp"
#include "rfbench/transport/contract.hpp"

// The port extension, the fixtures and their Touchstone files, and the reference impedance.

namespace rfbench::measure {

inline constexpr double device_ohm = 50; // every device's S-parameters are normalised to it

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
  std::uint8_t port = 1; // the VNA port it sits at, 1 or 2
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

/**
 * Applies the port extension, then the fixtures, to the complex S-parameter channels (s11, s21, s12, s22) of a 1-D
 * frame. The extension applies to each channel by itself. The fixtures need all four channels, or s11 or s22 alone (a
 * one-port at that port); with any other set the channels keep the extension only and a warning says why. A point
 * outside a fixture file's frequencies, or with a singular matrix, has no value (NaN). On a zero-span frame the
 * frequency is the provenance's center frequency. Last the parameters are normalised to `reference_ohm`, which needs
 * the same channels as the fixtures. The provenance names what applied in `port_extension`, `fixtures` and
 * `reference_ohm`.
 *
 * @param frame the device's frame
 * @param schema the device's schema, for the tag of the center frequency
 * @param extension the port extension
 * @param fixtures the fixtures of both ports, each port's in the order they apply
 * @param reference_ohm the new reference impedance of both ports, above 0
 *
 * @return the corrected frame, or the input itself when nothing is on or the frame has no S-parameter channel
 */
[[nodiscard]] CorrectedFrame apply_deembed(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema,
                                           ExtensionSpec const &extension, std::vector<FixtureSpec> const &fixtures,
                                           double reference_ohm = device_ohm);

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
[[nodiscard]] std::expected<AutoExtension, std::string> auto_extension(device::Frame const &frame, unsigned port) RFBENCH_PRE(port == 1 || port == 2);

/**
 * Parses a Touchstone 1.1 two-port file of S-parameters with a 50 ohm reference; noise data after the network data
 * is ignored.
 *
 * @param text the file
 *
 * @return the points, or why the file is refused, with the line number
 */
[[nodiscard]] std::expected<std::vector<FixturePoint>, std::string> parse_s2p(std::string_view text);

/**
 * As parse_s2p, of a file of one or two ports; the one value of a one-port point is s[0].
 *
 * @param text  the file
 * @param ports 1 or 2
 *
 * @return the points, or why the file is refused, with the line number
 */
[[nodiscard]] std::expected<std::vector<FixturePoint>, std::string> parse_touchstone(std::string_view text, unsigned ports)
    RFBENCH_PRE(ports == 1 || ports == 2);

} // namespace rfbench::measure

#endif
