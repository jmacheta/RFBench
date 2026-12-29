#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {

void run_filter(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  device::Frame const &frame = input.frame;
  double const down = number_of_field(spec, "db_down");
  out.unit = "Hz";
  constexpr std::array<std::string_view, 2> transmissions{"s21", "s12"};
  auto const channel = std::ranges::find_if(frame.channels, [&](auto const &one) { return std::ranges::contains(transmissions, one.id); });
  auto const *const values = channel == frame.channels.end() ? nullptr : std::get_if<std::vector<std::complex<float>>>(&channel->data);
  if(values == nullptr) {
    out.warnings.emplace_back("no trace of S21 or S12");
    return;
  }
  if(frame.x.unit != "Hz") {
    out.warnings.emplace_back("not a frequency sweep");
    return;
  }
  std::vector<std::pair<double, double>> points; // Hz, dB
  for(auto const &[index, frequency] : enumerate(x_values(frame.x, values->size()))) {
    double const level = 20 * std::log10(static_cast<double>(std::abs((*values)[static_cast<std::size_t>(index)])));
    if(!std::isnan(level)) {
      points.emplace_back(frequency, level);
    }
  }
  if(points.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return;
  }
  auto const top = std::ranges::max_element(points, {}, &std::pair<double, double>::second);
  if(!std::isfinite(top->second)) {
    out.warnings.emplace_back("nothing passes");
    return;
  }
  double const wanted = top->second - down;
  auto const low = [&](auto const &point) { return point.second <= wanted; };
  auto const edge = [&](auto const &inside, auto const &outside) {
    double const fall = inside.second - outside.second;
    double const share = std::isfinite(fall) ? (inside.second - wanted) / fall : 0;
    return inside.first + ((outside.first - inside.first) * share);
  };
  std::optional<double> lower;
  std::optional<double> upper;
  if(auto const after = std::find_if(top, points.end(), low); after != points.end()) {
    upper = edge(*(after - 1), *after);
  }
  if(auto const before = std::find_if(std::reverse_iterator{top}, points.rend(), low); before != points.rend()) {
    lower = edge(*(before - 1), *before);
  }
  row_of(out, "loss").value = -top->second;
  row_of(out, "lower").value = lower;
  row_of(out, "upper").value = upper;
  for(auto const &found : {lower, upper}) {
    if(found.has_value()) {
      out.art.lines.push_back(*found);
    }
  }
  if(lower.has_value() && upper.has_value()) {
    out.label = "Bandpass bandwidth";
    out.value = *upper - *lower;
    row_of(out, "centre").value = (*lower + *upper) / 2;
    row_of(out, "quality").value = (*lower + *upper) / 2 / *out.value;
    return;
  }
  for(auto const *id : {"lower", "upper", "centre", "quality"}) {
    Row &row = row_of(out, id);
    if(!row.value.has_value()) {
      row.reason = "no edge";
    }
  }
  if(upper.has_value()) {
    out.label = "Lowpass cutoff";
    out.value = upper;
  } else if(lower.has_value()) {
    out.label = "Highpass cutoff";
    out.value = lower;
  } else {
    out.warnings.emplace_back(std::format("the level does not fall {:g} dB in the span", down));
  }
}

} // namespace rfbench::measure
