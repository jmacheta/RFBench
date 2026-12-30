#include <cmath>
#include <complex>
#include <cstddef>
#include <ranges>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {

/** −10·log10|S11| dB, half the return loss: the round trip through a cable ended in a short or open loses twice. */
void run_cable_loss(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  device::Frame const &frame = input.frame;
  device::Channel const &channel = frame.channels.front();
  out.unit = "dB";
  auto const *values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr || !is_reflection_id(channel.id)) {
    out.warnings.emplace_back("not a reflection");
    return;
  }
  std::vector<double> const freqs = x_values(frame.x, values->size());
  if(freqs.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return;
  }
  double const x_min = freqs.front();
  double const x_max = freqs.back();
  double const start = number_of_field(spec, "start");
  double const stop = number_of_field(spec, "stop");
  bool const whole_span = start == 0 && stop == 0;
  double const low = whole_span ? x_min : start;
  double const high = whole_span ? x_max : stop;
  if(!whole_span) {
    out.art.bands.push_back({.from = low, .to = high});
  }
  if(high < x_min || low > x_max) {
    out.warnings.emplace_back("the window is outside the span");
    return;
  }
  if(!whole_span) {
    double const spacing = freqs.size() < 2 ? 0.0 : (x_max - x_min) / static_cast<double>(freqs.size() - 1);
    window_covered(out, {.span = {.from = x_min, .to = x_max}, .spacing = spacing}, {.from = low, .to = high});
  }
  std::vector<double> losses;
  for(auto [index, freq] : enumerate(freqs)) {
    if(freq < low || freq > high) {
      continue;
    }
    auto const point = static_cast<std::size_t>(index);
    auto const real_part = static_cast<double>((*values)[point].real());
    auto const imag_part = static_cast<double>((*values)[point].imag());
    double const magnitude = std::hypot(real_part, imag_part);
    if(magnitude <= 0 || !std::isfinite(magnitude)) {
      continue; // a zero or non-finite point carries no loss
    }
    losses.push_back(-10.0 * std::log10(magnitude));
  }
  if(losses.empty()) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  double sum = 0;
  for(double const loss : losses) {
    sum += loss;
  }
  double const mean = sum / static_cast<double>(losses.size());
  out.value = mean;
  row_of(out, "start_loss").value = losses.front();
  row_of(out, "stop_loss").value = losses.back();
  if(auto const length = optional_field(spec, "length"); length.has_value()) {
    row_of(out, "per_metre").value = mean / *length;
  }
}

} // namespace rfbench::measure
