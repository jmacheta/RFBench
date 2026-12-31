#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t linear_points = 3; // the small-signal gain is the median of the lowest quarter, of these at least

} // namespace

double response_gain(ResponseReading const &reading) { return reading.out - reading.in; }

std::optional<double> gain_against(std::span<ResponseReading const> reference, ResponseReading const &reading) {
  auto const after = std::ranges::lower_bound(reference, reading.x, {}, &ResponseReading::x);
  if(after == reference.end() || (after == reference.begin() && after->x != reading.x)) {
    return std::nullopt;
  }
  auto const before = after == reference.begin() ? after : after - 1;
  double const share = after->x == before->x ? 0 : (reading.x - before->x) / (after->x - before->x);
  return response_gain(reading) - std::lerp(response_gain(*before), response_gain(*after), share);
}

std::optional<Compression> compression_point(std::span<std::pair<double, double> const> points, double drop_db) {
  if(points.size() <= linear_points || !std::ranges::is_sorted(points, {}, &std::pair<double, double>::first)) {
    return std::nullopt;
  }
  std::vector<double> gains;
  for(auto const &[level_in, level_out] : points) {
    gains.push_back(level_out - level_in);
  }
  std::vector<double> lowest(gains.begin(), gains.begin() + static_cast<std::ptrdiff_t>(std::max(linear_points, gains.size() / 4)));
  std::ranges::sort(lowest);
  double const gain = lowest[lowest.size() / 2];
  double const wanted = gain - drop_db;
  // from the top down: a single low point further down is noise
  std::size_t above = gains.size();
  while(above > 0 && gains[above - 1] <= wanted) {
    --above;
  }
  if(above == gains.size() || above == 0) {
    return std::nullopt;
  }
  double const share = (gains[above - 1] - wanted) / (gains[above - 1] - gains[above]);
  double const level = points[above - 1].first + ((points[above].first - points[above - 1].first) * share);
  return Compression{.gain_db = gain, .in = level, .out = level + wanted};
}

void run_compression(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  device::Frame const &frame = input.frame;
  out.unit = "dBm";
  auto const *const values = transmission_of(frame);
  if(values == nullptr) {
    out.warnings.emplace_back("no trace of S21 or S12");
    return;
  }
  if(frame.x.unit != "dBm") {
    out.warnings.emplace_back("not a power sweep");
    return;
  }
  std::vector<std::pair<double, double>> points;
  for(auto const &[index, level] : enumerate(x_values(frame.x, values->size()))) {
    double const gain = 20 * std::log10(static_cast<double>(std::abs((*values)[static_cast<std::size_t>(index)])));
    if(std::isfinite(gain)) {
      points.emplace_back(level, level + gain);
    }
  }
  std::ranges::sort(points); // a sweep may run downwards
  auto const found = compression_point(points, number_of_field(spec, "drop"));
  if(!found.has_value()) {
    out.warnings.emplace_back("the gain does not drop that far");
    return;
  }
  out.value = found->in;
  row_of(out, "gain").value = found->gain_db;
  row_of(out, "level_out").value = found->out;
}

} // namespace rfbench::measure
