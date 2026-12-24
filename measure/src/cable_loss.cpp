// The cable loss measurement on a complex reflection channel.

#include <cmath>
#include <complex>
#include <cstddef>
#include <ranges>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {

/**
 * The cable loss: from the S11 (or S22) of a cable ended in a short or open, the one-way loss loss(f) = −10·log10|S11|
 * dB — half the return loss RL = −20·log10|S11|, the round trip losing twice the cable loss. The result is the mean
 * loss over the window in dB, the loss at the window's first and last points, and the loss per metre when `length` is
 * given. A window of start and stop both 0 reads as the whole span.
 *
 * @param out the result to fill
 * @param frame the processed frame, for the x axis
 * @param channel the frame's first channel
 * @param spec the measurement
 */
void run_cable_loss(MeasurementResult &out, device::Frame const &frame, device::Channel const &channel, MeasurementSpec const &spec) {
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
  bool const whole_span = spec.start == 0 && spec.stop == 0;
  double const low = whole_span ? x_min : spec.start;
  double const high = whole_span ? x_max : spec.stop;
  if(high < x_min || low > x_max) {
    out.warnings.emplace_back("the window is outside the span");
    return;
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
  out.start_loss = losses.front();
  out.stop_loss = losses.back();
  if(spec.length.has_value() && spec.length.value() > 0) {
    out.per_metre = mean / spec.length.value();
  }
}

} // namespace rfbench::measure
