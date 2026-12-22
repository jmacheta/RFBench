// The transducer chain: the settings check and the correction of a frame's levels by the enabled factors.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t max_factors = 8;
constexpr std::size_t max_factor_points = 1024;
// The rounding a grid's computed x may carry past a table's edge.
constexpr double edge_tolerance = 1e-9;
// dB to add to a level in dBm, dBmV, dBV or dBW to read dBµV across 50 Ω.
constexpr double dbuv_per_dbm = 106.99;
constexpr double dbuv_per_dbmv = 60;
constexpr double dbuv_per_dbv = 120;
constexpr double dbuv_per_dbw = dbuv_per_dbm + 30;

/**
 * The factor of one table at a frequency, linear in dB over log f; NaN outside the table.
 *
 * @param points the table, at least two points ascending in f
 * @param freq the frequency, Hz
 *
 * @return the factor, dB
 */
double factor_at(std::vector<TransducerPoint> const &points, double freq) {
  if (freq < points.front().f * (1 - edge_tolerance) || freq > points.back().f * (1 + edge_tolerance)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  double const inside = std::clamp(freq, points.front().f, points.back().f);
  auto const found = std::ranges::lower_bound(points, inside, {}, &TransducerPoint::f);
  if (found == points.begin() || found->f == inside) {
    return found->db;
  }
  TransducerPoint const &left = *(found - 1);
  return left.db + ((found->db - left.db) * (std::log(inside / left.f) / std::log(found->f / left.f)));
}

/**
 * The dB to add to a level of a unit to read it in dBµV, or nullopt for a unit that is no voltage or power.
 *
 * @param unit the channel unit
 *
 * @return the offset
 */
std::optional<double> to_dbuv(std::string const &unit) {
  if (unit == "dBm") {
    return dbuv_per_dbm;
  }
  if (unit == "dBµV") {
    return 0;
  }
  if (unit == "dBmV") {
    return dbuv_per_dbmv;
  }
  if (unit == "dBV" || unit == "V") {
    return dbuv_per_dbv;
  }
  if (unit == "W") {
    return dbuv_per_dbw;
  }
  return std::nullopt;
}

/**
 * What a channel unit adds before the factors: the conversion to dBµV under an antenna factor, else nothing for a unit
 * with a level scale.
 *
 * @param unit the channel unit
 * @param antenna whether an antenna factor is enabled
 *
 * @return the dB to add, or nullopt when the chain does not apply to the unit
 */
std::optional<double> offset_of(std::string const &unit, bool antenna) {
  if (antenna) {
    return to_dbuv(unit);
  }
  return scale_of(unit) == Scale::plain ? std::nullopt : std::optional<double>{0};
}

/**
 * The sum of the enabled factors at each frequency, a gain subtracted; NaN where a table has no value.
 *
 * @param coords the frequencies, Hz
 * @param chain the factors
 *
 * @return the sum, dB
 */
std::vector<double> summed(std::vector<double> const &coords, std::vector<TransducerSpec> const &chain) {
  std::vector<double> total(coords.size(), 0.0);
  for (auto const &factor : chain) {
    if (!factor.enabled) {
      continue;
    }
    double const sign = factor.kind == TransducerKind::gain ? -1 : 1;
    for (auto [index, freq] : enumerate(coords)) {
      total[static_cast<std::size_t>(index)] += sign * factor_at(factor.points, freq);
    }
  }
  return total;
}

/**
 * Adds the offset and the chain's sum to one channel's levels.
 *
 * @param values the levels, corrected in place
 * @param scale the channel unit's scale
 * @param total the chain's sum at each point, dB
 * @param offset the unit conversion, dB
 * @param antenna whether the result is in dB whatever the input's scale
 *
 * @return whether a point got no value
 */
bool correct(std::vector<float> &values, Scale scale, std::vector<double> const &total, double offset, bool antenna) {
  bool missing = false;
  for (auto [index, value] : enumerate(values)) {
    double const added = total[static_cast<std::size_t>(index)] + offset;
    missing = missing || std::isnan(added);
    double const level = to_db(value, scale) + added;
    value = static_cast<float>(antenna ? level : from_db(level, scale));
  }
  return missing;
}

/**
 * The kind's name, as the provenance entry writes it.
 *
 * @param kind the kind
 *
 * @return "loss", "gain" or "antenna"
 */
std::string kind_text(TransducerKind kind) {
  switch (kind) {
  case TransducerKind::loss:
    return "loss";
  case TransducerKind::gain:
    return "gain";
  case TransducerKind::antenna:
    break;
  }
  return "antenna";
}

/**
 * The provenance entry of a chain: the enabled factors as `name (kind), …`.
 *
 * @param chain the factors
 *
 * @return the text
 */
std::string names_of(std::vector<TransducerSpec> const &chain) {
  std::string names;
  for (auto const &factor : chain) {
    if (factor.enabled) {
      names += (names.empty() ? "" : ", ") + factor.name + " (" + kind_text(factor.kind) + ")";
    }
  }
  return names;
}

} // namespace

std::optional<std::string> check_transducers(std::vector<TransducerSpec> const &chain) {
  if (chain.size() > max_factors) {
    return "more than 8 transducer factors";
  }
  std::set<std::string> names;
  std::size_t antennas = 0;
  for (auto const &factor : chain) {
    if (factor.name.empty() || !names.insert(factor.name).second) {
      return "a transducer name is empty or used twice";
    }
    std::string const prefix = "transducer " + factor.name + ": ";
    if (factor.points.size() < 2 || factor.points.size() > max_factor_points) {
      return prefix + "a factor holds 2-1024 points";
    }
    double last = 0;
    for (auto const &point : factor.points) {
      if (!std::isfinite(point.f) || !std::isfinite(point.db) || point.f <= last) {
        return prefix + "the points are not ascending frequencies above 0 with a number each";
      }
      last = point.f;
    }
    if (factor.enabled && factor.kind == TransducerKind::antenna && ++antennas > 1) {
      return "more than one antenna factor is enabled";
    }
  }
  return std::nullopt;
}

TransducedFrame apply_transducers(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema,
                            std::vector<TransducerSpec> const &chain, TransducerSum *sum) {
  TransducedFrame out{.frame = frame, .applied = false, .warnings = {}};
  bool const zero_span = frame->x.unit == "s";
  if (std::ranges::none_of(chain, &TransducerSpec::enabled) || frame->y.has_value() ||
      (frame->x.unit != "Hz" && !zero_span)) {
    return out;
  }
  auto corrected = std::make_shared<device::Frame>(*frame);
  std::optional<double> const centre = zero_span ? number_of(*frame, schema, "spectrum.center") : std::nullopt;
  if (zero_span && !centre.has_value()) {
    out.warnings.emplace_back("no center frequency in the provenance");
  }
  bool const antenna = std::ranges::any_of(chain, [](TransducerSpec const &factor) {
    return factor.enabled && factor.kind == TransducerKind::antenna;
  });
  TransducerSum local;
  TransducerSum &kept = sum != nullptr ? *sum : local;
  bool outside = false;
  for (auto &channel : corrected->channels) {
    auto *const values = std::get_if<std::vector<float>>(&channel.data);
    if (values == nullptr) {
      continue;
    }
    auto const offset = offset_of(channel.unit, antenna);
    if (!offset.has_value()) {
      out.warnings.push_back("the transducers do not apply to the unit " + channel.unit);
      std::ranges::fill(*values, std::numeric_limits<float>::quiet_NaN());
    } else {
      auto const coords = zero_span ? std::vector<double>(values->size(), centre.value_or(0))
                                    : x_values(frame->x, values->size());
      if (coords != kept.coords) {
        kept = TransducerSum{.coords = coords, .db = summed(coords, chain)};
      }
      // Without a center frequency every point is NaN and the warning above says why.
      outside = correct(*values, scale_of(channel.unit), kept.db, *offset, antenna) || outside;
    }
    if (antenna) {
      channel.unit = "dBµV/m";
    }
  }
  if (outside && (!zero_span || centre.has_value())) {
    out.warnings.emplace_back("points outside the transducer tables have no value");
  }
  corrected->provenance.emplace_back("transducers", device::Value{names_of(chain)});
  out.applied = true;
  out.frame = std::move(corrected);
  return out;
}

} // namespace rfbench::measure
