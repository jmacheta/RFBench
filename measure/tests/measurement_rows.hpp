#pragma once

// The signals the measurement tests put in, and one row per measurement.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/measure.hpp"

namespace measurement_test {

using rfbench::device::Frame;
using rfbench::measure::Bound;
using rfbench::measure::MeasurementResult;
using rfbench::measure::MeasurementSpec;
using rfbench::measure::Method;
using rfbench::measure::Processor;
using rfbench::measure::Settings;
using rfbench::measure::TraceMode;
namespace device = rfbench::device;
namespace measure = rfbench::measure;

using Levels = std::function<double(double)>;   // dBm at x
using Response = std::function<double(double)>; // S in dB at x

enum class Domain : std::uint8_t { spectrum, zero_span, s21, s11, power_sweep };

inline constexpr std::size_t points = 1001; // one per Hz over 0-1000 Hz, one per ms over 0-1 s, at an RBW and ENBW of 1
inline constexpr double floor_dbm = -100;

inline device::Schema tags() {
  device::Schema out;
  for(auto const &[id, tag] : {std::pair{"rbw", "spectrum.rbw"}, std::pair{"enbw", "spectrum.enbw_ratio"}, std::pair{"det", "spectrum.detector"}}) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = tag;
    parameter.type = std::string{id} == "det" ? device::Type::choice : device::Type::real;
    if(parameter.type == device::Type::choice) {
      parameter.choices = {{.id = "rms", .label = "RMS", .tag_value = "rms"}};
    }
    out.parameters.push_back(std::move(parameter));
  }
  return out;
}

inline double dbm_at(double at_x) { return floor_dbm + (0 * at_x); }

inline std::pair<double, double> axis_of(Domain domain) {
  switch(domain) {
  case Domain::zero_span:
    return {0, 1};
  case Domain::power_sweep:
    return {-30, 0};
  default:
    return {0, 1000};
  }
}

inline std::size_t count_of(Domain domain) { return domain == Domain::power_sweep ? 31 : points; }

inline double x_at(Domain domain, std::size_t point) {
  auto const [low, high] = axis_of(domain);
  return low + ((high - low) * static_cast<double>(point) / static_cast<double>(count_of(domain) - 1));
}

inline std::shared_ptr<Frame> empty_frame(Domain domain, std::uint64_t sequence) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const [low, high] = axis_of(domain);
  std::string const x_unit = domain == Domain::zero_span ? "s" : "Hz";
  out->x = device::Axis{.points = device::Grid{.start = low, .stop = high, .count = static_cast<std::uint32_t>(count_of(domain))},
                        .unit = domain == Domain::power_sweep ? "dBm" : x_unit};
  out->provenance = {{"rbw", 1.0}, {"enbw", 1.0}, {"det", std::string{"rms"}}};
  return out;
}

inline double in_unit(double dbm, std::string const &unit) {
  double const watt = std::pow(10.0, (dbm - 30) / 10);
  if(unit == "W") {
    return watt;
  }
  return unit == "V" ? std::sqrt(watt * 50) : dbm;
}

inline std::shared_ptr<Frame const> real_frame(Domain domain, std::vector<double> const &dbm, std::string const &unit = "dBm",
                                               std::uint64_t sequence = 1) {
  auto out = empty_frame(domain, sequence);
  std::vector<float> values;
  values.reserve(dbm.size());
  for(double const level : dbm) {
    values.push_back(static_cast<float>(in_unit(level, unit)));
  }
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = unit, .data = std::move(values)});
  return out;
}

inline std::shared_ptr<Frame const> complex_frame(Domain domain, std::vector<std::complex<float>> values, std::uint64_t sequence = 1) {
  auto out = empty_frame(domain, sequence);
  out->channels.push_back(device::Channel{.id = domain == Domain::s11 ? "s11" : "s21", .unit = "", .data = std::move(values)});
  return out;
}

inline bool is_vna(Domain domain) { return domain == Domain::s21 || domain == Domain::s11 || domain == Domain::power_sweep; }

inline std::vector<double> sampled(Domain domain, Levels const &levels) {
  std::vector<double> out(count_of(domain));
  for(std::size_t point = 0; point < out.size(); ++point) {
    out[point] = levels(x_at(domain, point));
  }
  return out;
}

inline std::shared_ptr<Frame const> clean_frame(Domain domain, Levels const &levels, std::string const &unit = "dBm") {
  if(!is_vna(domain)) {
    return real_frame(domain, sampled(domain, levels), unit);
  }
  std::vector<std::complex<float>> values;
  for(double const level : sampled(domain, levels)) {
    values.emplace_back(static_cast<float>(std::pow(10.0, level / 20)), 0.0F);
  }
  return complex_frame(domain, std::move(values));
}

inline MeasurementResult run(MeasurementSpec const &spec, std::shared_ptr<Frame const> const &input, double level_offset = 0) {
  Settings settings;
  settings.measurement = spec;
  settings.level_offset = level_offset;
  Processor processor{settings};
  auto const result = processor.process(input, tags(), 1);
  return result.has_value() && result->measurement.has_value() ? *result->measurement : MeasurementResult{};
}

inline double value_of(std::optional<double> const &field) { return field.value_or(std::numeric_limits<double>::quiet_NaN()); }

inline MeasurementSpec of(std::string const &id, char const *fields = "{}") { return {.id = id, .fields = nlohmann::json::parse(fields)}; }

/** The row of that id; a test fails without one. */
inline measure::Row row_of(MeasurementResult const &result, std::string const &id) {
  auto const found = std::ranges::find(result.rows, id, &measure::Row::id);
  if(found == result.rows.end()) {
    ADD_FAILURE() << "no row " << id << " in " << result.id;
    return {};
  }
  return *found;
}

// GCC wants an initializer on every member a designated initialization leaves out.
// NOLINTBEGIN(readability-redundant-member-init)
struct Case {
  std::string id;
  Domain domain = Domain::spectrum;
  MeasurementSpec spec = {};
  Levels levels = {};                                        // the signal put in: dBm, or |S| in dB
  std::function<void(MeasurementResult const &)> truth = {}; // against what follows from `levels`
  // Row ids, "" the result's value.
  std::vector<std::string> levels_out = {};                         // levels in the trace's unit
  std::vector<std::string> densities_out = {};                      // dB of the unit
  std::vector<std::string> ratios_out = {};                         // independent of unit and offset
  bool linear_units = true;                                         // works on W and V traces
  double gap_at = 500;                                              // a NaN point, x
  std::string gap_warning = "the trace has points without a value"; // "" when the point is just skipped
  std::optional<MeasurementSpec> outside = std::nullopt;            // a window the sweep does not hold
  std::string outside_warning = {};                                 // in a warning or a reason
  double scatter = 1.5;                                             // of the value over frames of averaged noise
  std::vector<double> gates = {};                                   // strengths that put a signal of the case at a gate
};
// NOLINTEND(readability-redundant-member-init)

inline Levels flat() { return dbm_at; }

/** The floor with single points at the given levels. */
inline Levels tones(std::vector<std::pair<double, double>> const &spots, double floor = floor_dbm) {
  return [spots, floor](double at_x) {
    for(auto const &[where, level] : spots) {
      if(std::abs(at_x - where) < 0.5) {
        return level;
      }
    }
    return floor;
  };
}

inline Levels block(double from, double upto, double inside, double outside) {
  return [=](double at_x) { return at_x >= from && at_x <= upto ? inside : outside; };
}

/**
 * The row's signal in noise: its strongest point `above` dB over the floor, nullopt: no signal. A VNA row: noise of `above`
 * dB below the response.
 */
inline std::shared_ptr<Frame const> noisy(Case const &row, std::vector<double> const &clean, std::optional<double> above, std::mt19937 &rng,
                                          std::uint64_t sequence) {
  if(is_vna(row.domain)) {
    std::normal_distribution<double> noise(0.0, std::pow(10.0, -above.value_or(60) / 20));
    std::vector<std::complex<float>> values;
    for(double const level : clean) {
      double const magnitude = std::pow(10.0, level / 20);
      values.emplace_back(static_cast<float>(magnitude * (1 + noise(rng))), static_cast<float>(magnitude * noise(rng)));
    }
    return complex_frame(row.domain, std::move(values), sequence);
  }
  double const floor = std::pow(10.0, floor_dbm / 10);
  double const strongest = std::pow(10.0, std::ranges::max(clean) / 10);
  double const scale = above.has_value() ? floor * std::pow(10.0, *above / 10) / strongest : 0;
  std::exponential_distribution<double> sample(1.0);
  std::vector<double> dbm;
  dbm.reserve(clean.size());
  for(double const level : clean) {
    dbm.push_back(10 * std::log10((floor * sample(rng)) + (scale * std::pow(10.0, level / 10))));
  }
  return real_frame(row.domain, dbm, "dBm", sequence);
}

} // namespace measurement_test
