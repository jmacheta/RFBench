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
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t max_factors = 8;
constexpr std::size_t max_factor_points = 1024;
// The rounding a grid's computed x may carry past a table's edge.
constexpr double edge_tolerance = 1e-9;
// dBµV across 50 Ω
constexpr double dbuv_per_dbm = 106.99;
constexpr double dbuv_per_dbmv = 60;
constexpr double dbuv_per_dbv = 120;
constexpr double dbuv_per_dbw = dbuv_per_dbm + 30;

/** Linear in dB over log f; NaN outside the table, whose points ascend in f. */
double factor_at(std::vector<TransducerPoint> const &points, double freq) RFBENCH_PRE(!points.empty()) {
  if(freq < points.front().f * (1 - edge_tolerance) || freq > points.back().f * (1 + edge_tolerance)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  double const inside = std::clamp(freq, points.front().f, points.back().f);
  auto const found = std::ranges::lower_bound(points, inside, {}, &TransducerPoint::f);
  if(found == points.begin() || found->f == inside) {
    return found->db;
  }
  TransducerPoint const &left = *(found - 1);
  return left.db + ((found->db - left.db) * (std::log(inside / left.f) / std::log(found->f / left.f)));
}

/** dB; nullopt for a unit that is no voltage or power. */
std::optional<double> to_dbuv(std::string const &unit) {
  if(unit == "dBm") {
    return dbuv_per_dbm;
  }
  if(unit == "dBµV") {
    return 0;
  }
  if(unit == "dBmV") {
    return dbuv_per_dbmv;
  }
  if(unit == "dBV" || unit == "V") {
    return dbuv_per_dbv;
  }
  if(unit == "W") {
    return dbuv_per_dbw;
  }
  return std::nullopt;
}

/** The conversion to dBµV under an antenna factor, else nothing; nullopt when the chain does not apply to the unit. */
std::optional<double> offset_of(std::string const &unit, bool antenna) {
  if(antenna) {
    return to_dbuv(unit);
  }
  return scale_of(unit) == Scale::plain ? std::nullopt : std::optional<double>{0};
}

/** dB, a gain subtracted; NaN where a table has no value. */
std::vector<double> summed(std::vector<double> const &coords, std::vector<TransducerSpec> const &chain) {
  std::vector<double> total(coords.size(), 0.0);
  for(auto const &factor : chain) {
    if(!factor.enabled) {
      continue;
    }
    double const sign = factor.kind == TransducerKind::gain ? -1 : 1;
    for(auto [index, freq] : enumerate(coords)) {
      total[static_cast<std::size_t>(index)] += sign * factor_at(factor.points, freq);
    }
  }
  return total;
}

/** With `antenna` the result is in dB whatever the scale; returns whether a point got no value. */
bool correct(std::vector<float> &values, Scale scale, std::vector<double> const &total, double offset, bool antenna) {
  bool missing = false;
  for(auto [index, value] : enumerate(values)) {
    double const added = total[static_cast<std::size_t>(index)] + offset;
    missing = missing || std::isnan(added);
    double const level = to_db(value, scale) + added;
    value = static_cast<float>(antenna ? level : from_db(level, scale));
  }
  return missing;
}

std::string kind_text(TransducerKind kind) {
  switch(kind) {
  case TransducerKind::loss:
    return "loss";
  case TransducerKind::gain:
    return "gain";
  case TransducerKind::antenna:
    break;
  }
  return "antenna";
}

/** `name (kind), …` */
std::string names_of(std::vector<TransducerSpec> const &chain) {
  std::string names;
  for(auto const &factor : chain) {
    if(factor.enabled) {
      names += (names.empty() ? "" : ", ") + factor.name + " (" + kind_text(factor.kind) + ")";
    }
  }
  return names;
}

// What is added to the levels of one frame.
struct Added {
  std::vector<TransducerSpec> const *chain = nullptr;
  bool chained = false; // the chain applies to the frame
  bool antenna = false;
  std::optional<double> centre; // of a zero span
  bool zero_span = false;
  double level_offset = 0;
};

struct Corrected {
  bool outside = false;  // a point got no value
  bool levelled = false; // a channel has a level
};

Corrected correct_channels(device::Frame &frame, Added const &added, TransducerSum &kept, std::vector<std::string> &warnings) {
  Corrected out;
  for(auto &channel : frame.channels) {
    auto *const values = std::get_if<std::vector<float>>(&channel.data);
    if(values == nullptr) {
      continue;
    }
    auto const offset = offset_of(channel.unit, added.antenna);
    out.levelled = out.levelled || offset.has_value();
    if(!offset.has_value() && !added.chained) {
      continue;
    }
    if(!offset.has_value()) {
      warnings.push_back("the transducers do not apply to the unit " + channel.unit);
      std::ranges::fill(*values, std::numeric_limits<float>::quiet_NaN());
    } else {
      if(added.chained) {
        auto const coords = added.zero_span ? std::vector<double>(values->size(), added.centre.value_or(0)) : x_values(frame.x, values->size());
        if(coords != kept.coords) {
          kept = TransducerSum{.coords = coords, .db = summed(coords, *added.chain)};
        }
      }
      auto const none = std::vector<double>(added.chained ? 0 : values->size(), 0.0);
      // Without a center frequency every point is NaN and the warning above says why.
      out.outside =
          correct(*values, scale_of(channel.unit), added.chained ? kept.db : none, *offset + added.level_offset, added.antenna) || out.outside;
    }
    if(added.antenna) {
      channel.unit = "dBµV/m";
    }
  }
  return out;
}

} // namespace

std::optional<std::string> check_transducers(std::vector<TransducerSpec> const &chain) {
  if(chain.size() > max_factors) {
    return "more than 8 transducer factors";
  }
  std::set<std::string> names;
  std::size_t antennas = 0;
  for(auto const &factor : chain) {
    if(factor.name.empty() || !names.insert(factor.name).second) {
      return "a transducer name is empty or used twice";
    }
    std::string const prefix = "transducer " + factor.name + ": ";
    if(factor.points.size() < 2 || factor.points.size() > max_factor_points) {
      return prefix + "a factor holds 2-1024 points";
    }
    double last = 0;
    for(auto const &point : factor.points) {
      if(!std::isfinite(point.f) || !std::isfinite(point.db) || point.f <= last) {
        return prefix + "the points are not ascending frequencies above 0 with a number each";
      }
      last = point.f;
    }
    if(factor.enabled && factor.kind == TransducerKind::antenna && ++antennas > 1) {
      return "more than one antenna factor is enabled";
    }
  }
  return std::nullopt;
}

CorrectedFrame apply_transducers(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema,
                                 std::vector<TransducerSpec> const &chain, TransducerSum *sum, double level_offset) {
  CorrectedFrame out{.frame = frame, .applied = false, .warnings = {}};
  bool const zero_span = frame->x.unit == "s";
  bool const chained = std::ranges::any_of(chain, &TransducerSpec::enabled) && (frame->x.unit == "Hz" || zero_span);
  if((!chained && level_offset == 0) || frame->y.has_value()) {
    return out;
  }
  auto corrected = std::make_shared<device::Frame>(*frame);
  std::optional<double> const centre = zero_span ? number_of(*frame, schema, "spectrum.center") : std::nullopt;
  if(chained && zero_span && !centre.has_value()) {
    out.warnings.emplace_back("no center frequency in the provenance");
  }
  bool const antenna =
      chained && std::ranges::any_of(chain, [](TransducerSpec const &factor) { return factor.enabled && factor.kind == TransducerKind::antenna; });
  TransducerSum local;
  TransducerSum &kept = sum != nullptr ? *sum : local;
  Added const added{.chain = &chain, .chained = chained, .antenna = antenna, .centre = centre, .zero_span = zero_span, .level_offset = level_offset};
  auto const [outside, levelled] = correct_channels(*corrected, added, kept, out.warnings);
  if(outside && (!zero_span || centre.has_value())) {
    out.warnings.emplace_back("points outside the transducer tables have no value");
  }
  if(!chained && !levelled) {
    return out;
  }
  if(chained) {
    corrected->provenance.emplace_back("transducers", device::Value{names_of(chain)});
  }
  if(level_offset != 0) {
    corrected->provenance.emplace_back("level_offset", device::Value{level_offset});
  }
  out.applied = true;
  out.frame = std::move(corrected);
  return out;
}

} // namespace rfbench::measure
