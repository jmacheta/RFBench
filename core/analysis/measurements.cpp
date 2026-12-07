#include "rfbench/measurements.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rfbench/instrument.hpp"

namespace rfbench {

namespace {

constexpr double near_noise_floor_db = 10.0;
constexpr double noise_floor_fraction = 0.1; // of the points below the noise floor
constexpr double slack = 1e-9;               // of a point, for frequencies that land on one

/**
 * Gives the frequency step between the points of a trace.
 *
 * @param trace the trace, at least two points
 *
 * @return the step
 */
[[nodiscard]] double step_of(Result const &trace) { return (trace.stop_hz - trace.start_hz) / static_cast<double>(trace.levels().size() - 1); }

/**
 * Turns a level into power.
 *
 * @param level the level in a logarithmic unit
 *
 * @return the power in the unit's linear form
 */
[[nodiscard]] double power_of(double level) { return std::pow(10.0, level / 10); }

/**
 * Turns power into a level.
 *
 * @param power the power
 *
 * @return the level
 */
[[nodiscard]] double level_of(double power) { return 10 * std::log10(power); }

// The points of a trace from first to last.
struct Band {
  std::size_t first;
  std::size_t last;
};

/**
 * Finds the points of a trace in a band.
 *
 * @param trace the trace
 * @param center_hz the band's middle
 * @param bandwidth_hz the band's width
 *
 * @return the points, the nearest one for a band narrower than a point, or why there are none
 */
[[nodiscard]] std::expected<Band, std::string> band_of(Result const &trace, double center_hz, double bandwidth_hz) {
  std::size_t const count = trace.levels().size();
  if(count < 2 || !(trace.stop_hz > trace.start_hz)) {
    return std::unexpected{"the trace has fewer than two points"};
  }
  double const step = step_of(trace);
  double const low = (center_hz - bandwidth_hz / 2 - trace.start_hz) / step;
  double const high = (center_hz + bandwidth_hz / 2 - trace.start_hz) / step;
  double const last_point = static_cast<double>(count - 1);
  if(low < -0.5 - slack || high > last_point + 0.5 + slack) {
    return std::unexpected{"the band leaves the trace's span"};
  }
  double const first = std::clamp(std::ceil(low - slack), 0.0, last_point);
  double const last = std::clamp(std::floor(high + slack), 0.0, last_point);
  if(first > last) {
    auto const nearest = static_cast<std::size_t>(std::clamp(std::round((low + high) / 2), 0.0, last_point));
    return Band{.first = nearest, .last = nearest};
  }
  return Band{.first = static_cast<std::size_t>(first), .last = static_cast<std::size_t>(last)};
}

/**
 * Measures the channel power.
 *
 * @param measurement the measurement
 * @param trace the trace
 * @param enbw_hz the ENBW
 * @param value receives the result
 */
void channel_power(Measurement const &measurement, Result const &trace, double enbw_hz, MeasurementValue &value) {
  std::expected<double, std::string> const power = band_power(trace, measurement.center_hz, measurement.bandwidth_hz, enbw_hz);
  if(!power.has_value()) {
    value.error = power.error();
    return;
  }
  value.power = *power;
  value.density = *power - level_of(measurement.bandwidth_hz);
  value.noise_floor = noise_floor(trace) + level_of(measurement.bandwidth_hz / enbw_hz);
  value.is_near_noise_floor = value.power < value.noise_floor + near_noise_floor_db;
}

/**
 * Measures the occupied bandwidth.
 *
 * @param measurement the measurement
 * @param trace the trace
 * @param enbw_hz the ENBW, NaN when unknown; the power is left out then
 * @param value receives the result
 */
void occupied_bandwidth(Measurement const &measurement, Result const &trace, double enbw_hz, MeasurementValue &value) {
  std::expected<Band, std::string> band = Band{.first = 0, .last = trace.levels().size() - 1};
  if(!std::isnan(measurement.center_hz)) {
    band = band_of(trace, measurement.center_hz, measurement.bandwidth_hz);
  } else if(trace.levels().size() < 2) {
    band = std::unexpected{"the trace has fewer than two points"};
  }
  if(!band.has_value()) {
    value.error = band.error();
    return;
  }
  auto const [first, last] = *band;
  double const step = step_of(trace);
  auto const frequency = [&](std::size_t index) { return trace.start_hz + step * static_cast<double>(index); };
  double total = 0;
  for(std::size_t index = first; index <= last; ++index) {
    total += power_of(trace.levels()[index]);
  }
  if(!(total > 0)) {
    value.error = "the band holds no power";
    return;
  }
  // each point holds its power evenly over its step; the edges are where the power outside reaches its share on each side
  double const outside = total * (100 - measurement.percent) / 200;
  double below = 0;
  std::size_t low = first;
  while(below + power_of(trace.levels()[low]) < outside) {
    below += power_of(trace.levels()[low++]);
  }
  double above = 0;
  std::size_t high = last;
  while(above + power_of(trace.levels()[high]) < outside) {
    above += power_of(trace.levels()[high--]);
  }
  value.start_hz = frequency(low) - step / 2 + step * (outside - below) / power_of(trace.levels()[low]);
  value.stop_hz = frequency(high) + step / 2 - step * (outside - above) / power_of(trace.levels()[high]);
  value.bandwidth_hz = value.stop_hz - value.start_hz;
  if(enbw_hz > 0) {
    value.power = level_of(total * step / enbw_hz);
  }
  if(std::isnan(measurement.x_db)) {
    return;
  }
  auto const levels = trace.levels().begin();
  auto const peak = static_cast<std::size_t>(
      std::max_element(levels + static_cast<std::ptrdiff_t>(first), levels + static_cast<std::ptrdiff_t>(last) + 1) - levels);
  double const threshold = trace.levels()[peak] - measurement.x_db;
  // the crossing between a point below the threshold and its neighbor toward the peak, interpolated in frequency
  auto const crossing = [&](std::size_t outer, std::size_t inner) {
    double const outer_level = trace.levels()[outer];
    double const fraction = (threshold - outer_level) / (trace.levels()[inner] - outer_level);
    return frequency(outer) + (frequency(inner) - frequency(outer)) * fraction;
  };
  std::optional<double> start_hz;
  for(std::size_t index = peak; index > first; --index) {
    if(trace.levels()[index - 1] < threshold) {
      start_hz = crossing(index - 1, index);
      break;
    }
  }
  std::optional<double> stop_hz;
  for(std::size_t index = peak; index < last; ++index) {
    if(trace.levels()[index + 1] < threshold) {
      stop_hz = crossing(index + 1, index);
      break;
    }
  }
  if(start_hz.has_value() && stop_hz.has_value()) {
    value.x_db_start_hz = *start_hz;
    value.x_db_stop_hz = *stop_hz;
    value.x_db_bandwidth_hz = *stop_hz - *start_hz;
  }
}

/**
 * Measures the signal to noise ratio.
 *
 * @param measurement the measurement
 * @param trace the trace
 * @param enbw_hz the ENBW
 * @param value receives the result
 */
void signal_to_noise(Measurement const &measurement, Result const &trace, double enbw_hz, MeasurementValue &value) {
  if(trace.levels().size() < 2) {
    value.error = "the trace has fewer than two points";
    return;
  }
  double const step = step_of(trace);
  value.signal_hz = measurement.center_hz;
  if(std::isnan(value.signal_hz)) {
    auto const highest = std::ranges::max_element(trace.levels());
    value.signal_hz = trace.start_hz + step * static_cast<double>(highest - trace.levels().begin());
  }
  bool const has_band = !std::isnan(measurement.bandwidth_hz);
  if(has_band) {
    std::expected<double, std::string> const signal = band_power(trace, value.signal_hz, measurement.bandwidth_hz, enbw_hz);
    if(!signal.has_value()) {
      value.error = signal.error();
      return;
    }
    value.signal = *signal;
  } else {
    std::expected<Band, std::string> const point = band_of(trace, value.signal_hz, 0);
    if(!point.has_value()) {
      value.error = point.error();
      return;
    }
    value.signal = trace.levels()[point->first];
  }
  double const noise_bandwidth_hz =
      !std::isnan(measurement.noise_bandwidth_hz) ? measurement.noise_bandwidth_hz : (has_band ? measurement.bandwidth_hz : enbw_hz);
  std::expected<double, std::string> const noise = band_power(trace, measurement.noise_hz, noise_bandwidth_hz, enbw_hz);
  if(!noise.has_value()) {
    value.error = noise.error();
    return;
  }
  value.noise = *noise;
  value.snr_db = value.signal - value.noise;
}

/**
 * Gives a limit line's level at a frequency, the stricter one at a step.
 *
 * @param line the line
 * @param frequency_hz the frequency
 *
 * @return the level, or nothing outside the line's frequencies
 */
[[nodiscard]] std::optional<double> limit_at(LimitLine const &line, double frequency_hz) {
  std::optional<double> limit;
  for(std::size_t index = 0; index + 1 < line.points.size(); ++index) {
    LimitPoint const &left = line.points[index];
    LimitPoint const &right = line.points[index + 1];
    if(frequency_hz < left.frequency_hz || frequency_hz > right.frequency_hz) {
      continue;
    }
    double const level =
        right.frequency_hz == left.frequency_hz
            ? (line.is_upper ? std::min(left.level, right.level) : std::max(left.level, right.level))
            : left.level + (right.level - left.level) * (frequency_hz - left.frequency_hz) / (right.frequency_hz - left.frequency_hz);
    limit = !limit.has_value() ? level : (line.is_upper ? std::min(*limit, level) : std::max(*limit, level));
  }
  return limit;
}

} // namespace

std::expected<double, std::string> band_power(Result const &trace, double center_hz, double bandwidth_hz, double enbw_hz) {
  if(!(enbw_hz > 0)) {
    return std::unexpected{"the trace has no ENBW"};
  }
  std::expected<Band, std::string> const band = band_of(trace, center_hz, bandwidth_hz);
  if(!band.has_value()) {
    return std::unexpected{band.error()};
  }
  double power = 0;
  for(std::size_t index = band->first; index <= band->last; ++index) {
    power += power_of(trace.levels()[index]);
  }
  return level_of(power / static_cast<double>(band->last - band->first + 1) * bandwidth_hz / enbw_hz);
}

double noise_floor(Result const &trace) {
  if(trace.levels().empty()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  // ponytail: a percentile of the trace, which a signal filling most of the span lifts; a noise marker in an empty band is the alternative
  auto const points = trace.levels();
  std::vector<float> levels(points.begin(), points.end());
  auto const nth = levels.begin() + static_cast<std::ptrdiff_t>(static_cast<double>(levels.size() - 1) * noise_floor_fraction);
  std::ranges::nth_element(levels, nth);
  return *nth;
}

std::expected<void, Error> validate(std::vector<Measurement> const &measurements) {
  auto const refuse = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  auto const is_absent_or_positive = [](double value) { return std::isnan(value) || (value > 0 && std::isfinite(value)); };
  for(auto measurement = measurements.begin(); measurement != measurements.end(); ++measurement) {
    std::string const &name = measurement->name;
    if(name.empty()) {
      return refuse("a measurement needs a name");
    }
    if(std::any_of(measurements.begin(), measurement, [&](Measurement const &other) { return other.name == name; })) {
      return refuse("measurement " + name + " is defined twice");
    }
    bool const has_center = std::isfinite(measurement->center_hz);
    bool const has_bandwidth = measurement->bandwidth_hz > 0 && std::isfinite(measurement->bandwidth_hz);
    if(!std::isnan(measurement->center_hz) && !has_center) {
      return refuse("measurement " + name + " needs a finite center_hz");
    }
    if(!is_absent_or_positive(measurement->bandwidth_hz)) {
      return refuse("measurement " + name + " needs a positive bandwidth_hz");
    }
    switch(measurement->type) {
    case MeasurementType::channel_power:
      if(!has_center || !has_bandwidth) {
        return refuse("measurement " + name + " needs center_hz and bandwidth_hz");
      }
      break;
    case MeasurementType::obw:
      if(has_center != has_bandwidth) {
        return refuse("measurement " + name + " needs center_hz and bandwidth_hz together");
      }
      if(!(measurement->percent > 0 && measurement->percent < 100)) {
        return refuse("measurement " + name + " needs a percent above 0 and below 100");
      }
      if(!is_absent_or_positive(measurement->x_db)) {
        return refuse("measurement " + name + " needs a positive x_db");
      }
      break;
    case MeasurementType::snr:
      if(!std::isfinite(measurement->noise_hz)) {
        return refuse("measurement " + name + " needs a noise_hz");
      }
      if(!is_absent_or_positive(measurement->noise_bandwidth_hz)) {
        return refuse("measurement " + name + " needs a positive noise_bandwidth_hz");
      }
      break;
    }
  }
  return {};
}

std::vector<MeasurementValue> evaluate(std::vector<Measurement> const &measurements, Result const &trace, double enbw_hz) {
  std::vector<MeasurementValue> values;
  values.reserve(measurements.size());
  for(Measurement const &measurement : measurements) {
    MeasurementValue &value = values.emplace_back(MeasurementValue{.name = measurement.name});
    switch(measurement.type) {
    case MeasurementType::channel_power:
      channel_power(measurement, trace, enbw_hz, value);
      break;
    case MeasurementType::obw:
      occupied_bandwidth(measurement, trace, enbw_hz, value);
      break;
    case MeasurementType::snr:
      signal_to_noise(measurement, trace, enbw_hz, value);
      break;
    }
  }
  return values;
}

std::expected<void, Error> validate(std::vector<LimitLine> const &lines) {
  auto const refuse = [](std::string message) { return std::unexpected{Error{RFBENCH_ERROR_INVALID_ARGUMENT, 0, std::move(message)}}; };
  for(auto line = lines.begin(); line != lines.end(); ++line) {
    if(line->name.empty()) {
      return refuse("a limit line needs a name");
    }
    if(std::any_of(lines.begin(), line, [&](LimitLine const &other) { return other.name == line->name; })) {
      return refuse("limit line " + line->name + " is defined twice");
    }
    if(line->points.size() < 2) {
      return refuse("limit line " + line->name + " needs at least two points");
    }
    for(std::size_t index = 0; index < line->points.size(); ++index) {
      LimitPoint const &point = line->points[index];
      if(!std::isfinite(point.frequency_hz) || !std::isfinite(point.level)) {
        return refuse("limit line " + line->name + " needs finite frequencies and levels");
      }
      if(index > 0 && point.frequency_hz < line->points[index - 1].frequency_hz) {
        return refuse("the frequencies of limit line " + line->name + " must not fall");
      }
    }
  }
  return {};
}

std::vector<LimitValue> evaluate(std::vector<LimitLine> const &lines, Result const &trace) {
  std::vector<LimitValue> values;
  values.reserve(lines.size());
  std::size_t const count = trace.levels().size();
  double const step = count < 2 ? 0.0 : step_of(trace);
  for(LimitLine const &line : lines) {
    LimitValue &value = values.emplace_back(LimitValue{.name = line.name});
    bool was_failing = false;
    bool is_recording = false; // the run of failing points has its span in failures
    for(std::size_t index = 0; index < count; ++index) {
      double const frequency_hz = trace.start_hz + step * static_cast<double>(index);
      std::optional<double> const limit = limit_at(line, frequency_hz);
      bool is_failing = false;
      if(limit.has_value()) {
        double const level = trace.levels()[index];
        double const margin = line.is_upper ? *limit - level : level - *limit;
        if(std::isnan(value.margin_db) || margin < value.margin_db) {
          value.margin_db = margin;
          value.margin_hz = frequency_hz;
        }
        is_failing = margin < 0;
      }
      if(is_failing) {
        ++value.failed_points;
        if(!was_failing) {
          is_recording = value.failures.size() < max_limit_failures;
          if(is_recording) {
            value.failures.push_back({.start_hz = frequency_hz, .stop_hz = frequency_hz});
          }
        } else if(is_recording) {
          value.failures.back().stop_hz = frequency_hz;
        }
      }
      was_failing = is_failing;
    }
    value.is_pass = value.failed_points == 0;
  }
  return values;
}

std::optional<Result> apply_math(Result const &trace, Result const *reference, double offset_db) {
  std::size_t const count = trace.levels().size();
  if(reference != nullptr) {
    double const tolerance = count < 2 ? slack : step_of(trace) * 1e-6;
    if(reference->levels().size() != count || std::abs(reference->start_hz - trace.start_hz) > tolerance ||
       std::abs(reference->stop_hz - trace.stop_hz) > tolerance) {
      return std::nullopt;
    }
  }
  // the negative peaks survive the math only when the reference has them too; against a peaks-only reference they would subtract noise
  bool const negative = trace.data.channels > 1 && trace.negative_levels().size() == count &&
                        (reference == nullptr || (reference->data.channels > 1 && reference->negative_levels().size() == count));
  std::size_t const channel_bytes = count * sizeof(float);
  std::size_t const block_bytes = (negative ? 2 : 1) * channel_bytes;
  ResultBlock block{static_cast<std::byte *>(::operator new(block_bytes, std::align_val_t{64})), block_bytes, [](void *, std::byte *memory) noexcept {
                      ::operator delete(memory, std::align_val_t{64});
                    }}; // the math's own memory, there is no pool here
  Result result; // the math's result carries the header of the trace it started from; Result is move-only, so every metadata field is
                 // copied by name here — a field added to Result must be added to this list too
  result.header = trace.header;
  result.start_hz = trace.start_hz;
  result.stop_hz = trace.stop_hz;
  result.level_accuracy_db = trace.level_accuracy_db;
  result.end = trace.end;
  result.calibration = trace.calibration;
  result.applied = trace.applied;
  result.first_sample = trace.first_sample;
  result.full_scale = trace.full_scale;
  auto const shift = [&](std::span<float const> source, float *target, std::span<float const> minus) {
    for(std::size_t index = 0; index < source.size(); ++index) {
      double const subtracted = reference == nullptr ? 0.0 : static_cast<double>(minus[index]);
      target[index] = static_cast<float>(static_cast<double>(source[index]) - subtracted + offset_db);
    }
  };
  auto *const levels = reinterpret_cast<float *>(block.data());
  shift(trace.levels(), levels, reference == nullptr ? std::span<float const>{} : reference->levels());
  if(negative) {
    shift(trace.negative_levels(), levels + count, reference == nullptr ? std::span<float const>{} : reference->negative_levels());
  }
  result.data = {.block = std::move(block),
                 .count = static_cast<std::uint32_t>(count),
                 .channels = negative ? 2U : 1U,
                 .format = RFBENCH_SAMPLES_F32,
                 .channel_stride_bytes = channel_bytes,
                 .scale = 1.0,
                 .offset = 0.0};
  return result;
}

} // namespace rfbench
