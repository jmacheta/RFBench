#ifndef RFBENCH_MEASURE_KIT_HPP
#define RFBENCH_MEASURE_KIT_HPP

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "rfbench/measure/calibration.hpp"
#include "rfbench/transport/contract.hpp"

// The standards of a mechanical calibration kit: the offset-line model with a terminating polynomial that kit data
// sheets give, or a measured table. Pure functions, no I/O.

namespace rfbench::measure {

enum class StandardKind : std::uint8_t { open, shorted, load, through, line }; // a line is in no kit

// One standard of a kit, in SI units. The defaults are the ideal standard of its kind.
struct KitStandard {
  double delay_s = 0;    // the offset line's one-way delay
  double loss_ohm_s = 0; // the offset line's loss at 1 GHz, in Ω/s
  double z0_ohm = 50;    // the offset line's characteristic impedance, without loss
  // The termination: C(f) = c[0] + c[1]·f + c[2]·f² + c[3]·f³ in F of an open, L(f) in H of a short; c[0] in H is the
  // series inductance of a load. A through has none.
  std::array<double, 4> polynomial{};
  double resistance_ohm = 50;            // of a load
  std::optional<Coefficient> measured{}; // a table that replaces the model
};

struct Kit {
  KitStandard open;
  KitStandard shorted;
  KitStandard load;
  KitStandard through;
};

/**
 * What a standard is, referred to 50 Ω.
 *
 * @param standard     the standard
 * @param kind         which it is
 * @param frequencies  where the model is evaluated, in Hz
 *
 * @return the measured table when the standard has one, else the model's values at `frequencies`: Γ per frequency, or
 *         S11, S21, S12, S22 of a through
 */
[[nodiscard]] Coefficient standard_coefficient(KitStandard const &standard, StandardKind kind, std::vector<double> const &frequencies)
    RFBENCH_PRE(std::ranges::all_of(frequencies, [](double hertz) { return hertz >= 0; }))
        RFBENCH_PRE(standard.measured.has_value() || (kind != StandardKind::line && standard.z0_ohm > 0));

} // namespace rfbench::measure

#endif
