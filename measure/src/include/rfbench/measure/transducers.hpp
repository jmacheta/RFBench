#ifndef RFBENCH_MEASURE_TRANSDUCERS_HPP
#define RFBENCH_MEASURE_TRANSDUCERS_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// The transducer chain, and what a corrected frame is.

namespace rfbench::measure {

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
 * @param level_offset dB added to every dB, W or V channel, with or without a chain and whatever the x axis; the corrected
 * provenance carries it as `level_offset`
 *
 * @return the corrected frame, or the input itself when nothing applies
 */
[[nodiscard]] CorrectedFrame apply_transducers(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema,
                                               std::vector<TransducerSpec> const &chain, TransducerSum *sum = nullptr, double level_offset = 0);

} // namespace rfbench::measure

#endif
