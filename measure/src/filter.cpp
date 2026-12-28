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

void run_filter(MeasurementResult &out, device::Frame const &frame, MeasurementSpec const &spec) {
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
  double const wanted = top->second - spec.db_down;
  auto const low = [&](auto const &point) { return point.second <= wanted; };
  auto const edge = [&](auto const &inside, auto const &outside) {
    double const fall = inside.second - outside.second;
    double const share = std::isfinite(fall) ? (inside.second - wanted) / fall : 0;
    return inside.first + ((outside.first - inside.first) * share);
  };
  if(auto const after = std::find_if(top, points.end(), low); after != points.end()) {
    out.upper = edge(*(after - 1), *after);
  }
  if(auto const before = std::find_if(std::reverse_iterator{top}, points.rend(), low); before != points.rend()) {
    out.lower = edge(*(before - 1), *before);
  }
  out.loss = -top->second;
  if(out.lower.has_value() && out.upper.has_value()) {
    out.shape = "bandpass";
    out.value = *out.upper - *out.lower;
    out.centre = (*out.lower + *out.upper) / 2;
    out.quality = *out.centre / *out.value;
  } else if(out.upper.has_value()) {
    out.shape = "lowpass";
    out.value = out.upper;
  } else if(out.lower.has_value()) {
    out.shape = "highpass";
    out.value = out.lower;
  } else {
    out.warnings.emplace_back(std::format("the level does not fall {:g} dB in the span", spec.db_down));
  }
}

} // namespace rfbench::measure
