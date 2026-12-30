#include "points.hpp"

#include <algorithm>
#include <limits>
#include <ranges>

namespace rfbench::plugins::soapy {

using std::views::iota;

namespace {

constexpr double nan = std::numeric_limits<double>::quiet_NaN();

} // namespace

Detector detector_of(std::string_view id) {
  if(id == "neg_peak") {
    return Detector::neg_peak;
  }
  if(id == "sample") {
    return Detector::sample;
  }
  return id == "rms" ? Detector::rms : Detector::peak;
}

TraceMode trace_mode_of(std::string_view id) {
  if(id == "max_hold") {
    return TraceMode::max_hold;
  }
  if(id == "min_hold") {
    return TraceMode::min_hold;
  }
  return id == "average" ? TraceMode::average : TraceMode::clear_write;
}

PointAccumulator::PointAccumulator(PointGrid grid, Detector detector)
    : grid(grid), detector(detector), step(grid.count > 1 ? (grid.stop - grid.start) / static_cast<double>(grid.count - 1) : 0), sum(grid.count, 0.0),
      width(grid.count, 0.0), detected(grid.count, nan), sample_offset(grid.count, std::numeric_limits<double>::infinity()) {}

std::size_t PointAccumulator::cell_of(double position) const {
  if(step <= 0) {
    return 0;
  }
  return static_cast<std::size_t>(std::clamp(std::floor(((position - grid.start) / step) + 0.5), 0.0, static_cast<double>(grid.count - 1)));
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two ends of a range
void PointAccumulator::add_shares(double power, double low, double high) {
  std::size_t const last = cell_of(high);
  for(std::size_t cell = cell_of(low); cell <= last; ++cell) {
    double const cell_end = cell == last ? high : grid.start + ((static_cast<double>(cell) + 0.5) * step);
    double const share = std::max(0.0, cell_end - low);
    sum[cell] += power * share;
    width[cell] += share;
    low = std::max(low, cell_end);
  }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a level and where it lies
void PointAccumulator::detect(double power, double position) {
  std::size_t const cell = cell_of(position);
  double &value = detected[cell];
  double const offset = std::abs(position - (grid.start + (static_cast<double>(cell) * step)));
  bool const better = std::isnan(value) || (detector == Detector::peak && power > value) || (detector == Detector::neg_peak && power < value) ||
                      (detector == Detector::sample && offset < sample_offset[cell]);
  if(better) {
    value = power;
    sample_offset[cell] = offset;
  }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two ends of a range
void PointAccumulator::add(Bins const &bins, double from, double until) {
  double const half = bins.spacing / 2;
  auto const index_at = [&bins](double position) {
    return static_cast<std::size_t>(
        std::clamp(std::floor(((position - bins.first) / bins.spacing) + 0.5), 0.0, static_cast<double>(bins.power.size())));
  };
  for(std::size_t const index : iota(index_at(from), std::min(index_at(until) + 1, bins.power.size()))) {
    double const center = bins.first + (static_cast<double>(index) * bins.spacing);
    double const low = std::max(center - half, from);
    double const high = std::min(center + half, until);
    auto const power = static_cast<double>(bins.power[index]);
    if(high > low) {
      add_shares(power, low, high);
    }
    // a bin at the seam of two parts belongs to the second
    if(detector != Detector::rms && center >= from && (center < until || (center == until && until >= grid.stop))) {
      detect(power, center);
    }
  }
}

std::vector<float> PointAccumulator::points() const {
  std::vector<float> out(grid.count);
  for(std::size_t const cell : iota(std::size_t{0}, grid.count)) {
    double const mean = width[cell] > 0 ? sum[cell] / width[cell] : nan;
    out[cell] = static_cast<float>(std::isnan(detected[cell]) ? mean : detected[cell]);
  }
  return out;
}

std::size_t PointAccumulator::whole_until(double until) const {
  if(until >= grid.stop) {
    return grid.count;
  }
  return step > 0 ? std::min(grid.count, static_cast<std::size_t>(std::max(0.0, std::floor(((until - grid.start) / step) + 0.5)))) : 0;
}

std::vector<float> TraceHold::preview(std::span<float const> power, TraceMode mode, std::size_t count) const {
  RFBENCH_ASSERT(count > 0); // GCC 16 fails on it as a precondition
  std::vector<float> out{power.begin(), power.end()};
  if(mode == TraceMode::clear_write || held.size() != power.size()) {
    return out;
  }
  auto const weight = 1.0F / static_cast<float>(std::min(sweeps + 1, count));
  std::ranges::transform(power, held, out.begin(), [mode, weight](float value, float before) {
    if(std::isnan(value)) {
      return value;
    }
    if(mode == TraceMode::average) {
      return before + ((value - before) * weight);
    }
    return mode == TraceMode::max_hold ? std::max(value, before) : std::min(value, before);
  });
  return out;
}

std::vector<float> TraceHold::add(std::span<float const> power, TraceMode mode, std::size_t count) {
  if(held.size() != power.size()) {
    sweeps = 0;
  }
  held = preview(power, mode, count);
  ++sweeps;
  return held;
}

void to_db(std::span<float> power) {
  constexpr float lowest = 1e-30F;
  for(float &value : power) {
    if(!std::isnan(value)) {
      value = 10 * std::log10(std::max(value, lowest));
    }
  }
}

} // namespace rfbench::plugins::soapy
