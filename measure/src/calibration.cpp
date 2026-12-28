#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/calibration.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::size_t max_ports = 4;
// The grids carry rounding of their unit conversion.
constexpr double edge_tolerance_hz = 1.0;
// The standards' S-parameters and the raw ratios are of order 1.
constexpr double singular = 1e-9;
constexpr double detection_threshold = 0.25;

// `weight` is the upper point's.
struct Place {
  std::size_t low;
  std::size_t high;
  double weight;
};

std::optional<Place> locate(std::vector<double> const &grid, double frequency) {
  if(grid.empty() || std::isnan(frequency) || frequency < grid.front() - edge_tolerance_hz || frequency > grid.back() + edge_tolerance_hz) {
    return std::nullopt;
  }
  auto const above = std::ranges::upper_bound(grid, frequency);
  if(above == grid.begin()) {
    return Place{.low = 0, .high = 0, .weight = 0};
  }
  auto const low = static_cast<std::size_t>(above - grid.begin()) - 1;
  if(above == grid.end()) {
    return Place{.low = low, .high = low, .weight = 0};
  }
  return Place{.low = low, .high = low + 1, .weight = (frequency - grid[low]) / (grid[low + 1] - grid[low])};
}

bool ascending(std::vector<double> const &grid) { return !grid.empty() && std::ranges::adjacent_find(grid, std::greater_equal{}) == grid.end(); }

// Real and imaginary parts linear.
template <std::size_t Width>
std::array<Complex, Width> at(Coefficient const &coefficient, double frequency)
    RFBENCH_PRE(coefficient.values.size() == coefficient.frequencies_hz.size() * Width && locate(coefficient.frequencies_hz, frequency).has_value()) {
  Place const place = locate(coefficient.frequencies_hz, frequency).value_or(Place{});
  std::array<Complex, Width> out;
  for(auto index : iota(std::size_t{0}, Width)) {
    Complex const low = coefficient.values[(place.low * Width) + index];
    Complex const high = coefficient.values[(place.high * Width) + index];
    out[index] = low + (place.weight * (high - low));
  }
  return out;
}

// Magnitude and the phase taken the short way round, linear.
Complex between(Complex const &low, Complex const &high, double weight) RFBENCH_PRE(weight >= 0 && weight <= 1) {
  if(weight == 0) {
    return low;
  }
  double const phase = std::arg(low);
  double const step = std::remainder(std::arg(high) - phase, 2 * std::numbers::pi);
  return std::polar(std::abs(low) + (weight * (std::abs(high) - std::abs(low))), phase + (weight * step));
}

bool usable(Complex const &divisor) { return std::isfinite(divisor.real()) && std::isfinite(divisor.imag()) && std::abs(divisor) > singular; }

struct OnePort {
  Complex directivity;
  Complex source_match;
  Complex tracking;
};

// D + (Γa·Γm)·S − Γa·Δ = Γm for three standards, with Δ = D·S − R; the first equation is subtracted from the others.
std::optional<OnePort> one_port(std::array<Complex, 3> const &actual, std::array<Complex, 3> const &measured) {
  std::array<Complex, 3> const product{actual[0] * measured[0], actual[1] * measured[1], actual[2] * measured[2]};
  Complex const a11 = product[1] - product[0];
  Complex const a12 = actual[0] - actual[1];
  Complex const right1 = measured[1] - measured[0];
  Complex const a21 = product[2] - product[0];
  Complex const a22 = actual[0] - actual[2];
  Complex const right2 = measured[2] - measured[0];
  Complex const determinant = (a11 * a22) - (a12 * a21);
  if(!usable(determinant)) {
    return std::nullopt;
  }
  Complex const source_match = ((right1 * a22) - (a12 * right2)) / determinant;
  Complex const delta = ((a11 * right2) - (right1 * a21)) / determinant;
  Complex const directivity = measured[0] - (product[0] * source_match) + (actual[0] * delta);
  Complex const tracking = (directivity * source_match) - delta;
  if(!usable(tracking)) {
    return std::nullopt;
  }
  return OnePort{.directivity = directivity, .source_match = source_match, .tracking = tracking};
}

// Seen by the driven port.
struct RawThrough {
  Complex reflected;
  Complex transmitted;
};

struct Transmission {
  Complex load_match;
  Complex tracking;
};

// thru = {T11, T21, T12, T22} with port 1 on the driven side.
std::optional<Transmission> transmission(OnePort const &driven, std::array<Complex, 4> const &thru, RawThrough const &raw) {
  auto const &[t11, t21, t12, t22] = thru;
  Complex const delta = (t11 * t22) - (t21 * t12);
  Complex const excess = raw.reflected - driven.directivity;
  Complex const divisor = (excess * (t22 - (driven.source_match * delta))) - (delta * driven.tracking);
  if(!usable(divisor) || !usable(t21)) {
    return std::nullopt;
  }
  Complex const load_match = ((excess * (1.0 - (driven.source_match * t11))) - (t11 * driven.tracking)) / divisor;
  Complex const tracking =
      raw.transmitted * (1.0 - (driven.source_match * t11) - (load_match * t22) + (driven.source_match * load_match * delta)) / t21;
  if(!usable(tracking)) {
    return std::nullopt;
  }
  return Transmission{.load_match = load_match, .tracking = tracking};
}

using System = std::array<std::array<Complex, 2 * max_ports>, max_ports>; // row i: column i of A, then column i of B

System system_of(std::span<Complex const> terms, std::size_t ports, std::span<Complex const> raw)
    RFBENCH_PRE(ports <= max_ports && terms.size() == ((2 * ports) + 1) * ports && raw.size() >= ports * ports) {
  System system{};
  for(auto driven : iota(std::size_t{0}, ports)) {
    for(auto receiving : iota(std::size_t{0}, ports)) {
      bool const reflection = driven == receiving;
      Complex const match = terms[(driven * ports) + receiving];
      Complex const tracking = terms[(ports * ports) + (driven * ports) + receiving];
      Complex measured = raw[(receiving * ports) + driven];
      if(reflection) {
        measured -= terms[(2 * ports * ports) + driven];
      }
      Complex const outgoing = measured / tracking;
      system[driven][receiving] = (reflection ? 1.0 : 0.0) + (match * outgoing);
      system[driven][ports + receiving] = outgoing;
    }
  }
  return system;
}

// S = B·A⁻¹, solved as Aᵀ·Sᵀ = Bᵀ; false when A is singular or the result is not finite.
bool correct(std::span<Complex const> terms, std::size_t ports, std::span<Complex const> raw, std::span<Complex> out)
    RFBENCH_PRE(out.size() >= ports * ports) {
  System system = system_of(terms, ports, raw);
  for(auto column : iota(std::size_t{0}, ports)) {
    std::size_t pivot = column;
    for(auto row : iota(column + 1, ports)) {
      if(std::norm(system[row][column]) > std::norm(system[pivot][column])) {
        pivot = row;
      }
    }
    std::swap(system[column], system[pivot]);
    if(!(std::norm(system[column][column]) > singular * singular)) {
      return false;
    }
    Complex const inverse = 1.0 / system[column][column];
    for(auto &value : system[column]) {
      value *= inverse;
    }
    for(auto row : iota(std::size_t{0}, ports)) {
      if(row == column) {
        continue;
      }
      Complex const factor = system[row][column];
      for(auto index : iota(column, 2 * ports)) {
        system[row][index] -= factor * system[column][index];
      }
    }
  }
  // Row r of the reduced right side is row r of Sᵀ: S_jr at column j.
  for(auto row : iota(std::size_t{0}, ports)) {
    for(auto column : iota(std::size_t{0}, ports)) {
      Complex const value = system[row][ports + column];
      if(!std::isfinite(value.real()) || !std::isfinite(value.imag())) {
        return false;
      }
      out[(column * ports) + row] = value;
    }
  }
  return true;
}

bool consistent(Coefficient const &coefficient, std::size_t width) {
  return ascending(coefficient.frequencies_hz) && coefficient.values.size() == coefficient.frequencies_hz.size() * width;
}

std::optional<std::string> shape_error(CalibrationInput const &input) {
  std::size_t const points = input.frequencies_hz.size();
  std::size_t const ports = input.ports.size();
  if(ports == 0 || ports > max_ports) {
    return std::format("{} ports to calibrate, expected 1 to {}", ports, max_ports);
  }
  if(!ascending(input.frequencies_hz)) {
    return "the calibration sweep's frequencies do not ascend";
  }
  for(auto [index, port] : enumerate(input.ports)) {
    if(index > 0 && port.vna_port <= input.ports[static_cast<std::size_t>(index) - 1].vna_port) {
      return "the VNA ports do not ascend";
    }
    if(!consistent(port.open, 1) || !consistent(port.shorted, 1) || !consistent(port.load, 1)) {
      return std::format("port {}: a coefficient table is empty, unordered or of the wrong size", port.vna_port);
    }
    if(port.raw_open.size() != points || port.raw_short.size() != points || port.raw_load.size() != points) {
      return std::format("port {}: a raw sweep does not have {} points", port.vna_port, points);
    }
  }
  for(auto const &thru : input.throughs) {
    if(!consistent(thru.through, 4)) {
      return std::format("through {}-{}: the coefficient table is empty, unordered or of the wrong size", thru.first, thru.second);
    }
    if(thru.raw_s11.size() != points || thru.raw_s21.size() != points || thru.raw_s12.size() != points || thru.raw_s22.size() != points) {
      return std::format("through {}-{}: a raw sweep does not have {} points", thru.first, thru.second, points);
    }
  }
  return std::nullopt;
}

std::optional<OnePort> port_terms(PortStandards const &port, double frequency, std::size_t index) {
  auto const actual = [&](Coefficient const &coefficient) { return at<1>(coefficient, frequency)[0]; };
  return one_port({actual(port.open), actual(port.shorted), actual(port.load)}, {port.raw_open[index], port.raw_short[index], port.raw_load[index]});
}

bool covers(PortStandards const &port, double frequency) {
  return std::ranges::all_of(std::array{&port.open, &port.shorted, &port.load},
                             [&](Coefficient const *table) { return locate(table->frequencies_hz, frequency).has_value(); });
}

// S11, S21², S22: the raw product S21·S12 holds the squared transmission of a reciprocal through.
std::array<Complex, 3> reciprocal(OnePort const &first, OnePort const &second, ThroughStandard const &thru, std::size_t index) {
  Complex const b11 = (thru.raw_s11[index] - first.directivity) / first.tracking;
  Complex const b22 = (thru.raw_s22[index] - second.directivity) / second.tracking;
  Complex const a11 = 1.0 + (first.source_match * b11);
  Complex const a22 = 1.0 + (second.source_match * b22);
  Complex const both = thru.raw_s21[index] * thru.raw_s12[index] / (first.tracking * second.tracking);
  Complex const determinant = (a11 * a22) - (first.source_match * second.source_match * both);
  return {((b11 * a22) - (both * second.source_match)) / determinant,
          both * (a22 - (b22 * second.source_match)) * (a11 - (b11 * first.source_match)) / (determinant * determinant),
          ((b22 * a11) - (both * first.source_match)) / determinant};
}

// The phase a straight line through the points has at 0 Hz.
double phase_at_zero(std::vector<double> const &frequencies, std::vector<double> const &phases)
    RFBENCH_PRE(!frequencies.empty() && frequencies.size() == phases.size()) {
  auto const count = static_cast<double>(frequencies.size());
  double const middle = std::ranges::fold_left(frequencies, 0.0, std::plus{}) / count;
  double const mean = std::ranges::fold_left(phases, 0.0, std::plus{}) / count;
  double slope = 0;
  double spread = 0;
  for(auto const &[frequency, phase] : std::views::zip(frequencies, phases)) {
    slope += (frequency - middle) * (phase - mean);
    spread += (frequency - middle) * (frequency - middle);
  }
  return spread > 0 ? mean - (slope / spread * middle) : mean;
}

// A root's sign is lost where it turns by 90° between two points.
constexpr double max_turn = std::numbers::pi / 3;

std::expected<Coefficient, std::string> found_through(ThroughStandard const &thru, PortStandards const &first, PortStandards const &second,
                                                      std::vector<double> const &sweep) {
  Coefficient out;
  std::vector<double> phases; // of S21 beside the approximate one
  for(auto [point, frequency] : enumerate(sweep)) {
    if(!covers(first, frequency) || !covers(second, frequency) || !locate(thru.through.frequencies_hz, frequency).has_value()) {
      continue;
    }
    auto const index = static_cast<std::size_t>(point);
    auto const near = port_terms(first, frequency, index);
    auto const far = port_terms(second, frequency, index);
    if(!near.has_value() || !far.has_value()) {
      return std::unexpected(std::format("port {}: the standards give no solution at {:.0f} Hz", near ? second.vna_port : first.vna_port, frequency));
    }
    auto const [s11, squared, s22] = reciprocal(*near, *far, thru, index);
    double const approximate = std::arg(at<4>(thru.through, frequency)[1]);
    double phase = std::arg(squared * std::polar(1.0, -2 * approximate)) / 2;
    if(!phases.empty()) {
      double const turn = std::remainder(phase - phases.back(), std::numbers::pi);
      if(std::abs(turn) > max_turn) {
        return std::unexpected(std::format("through {}-{}: its phase turns too far before {:.0f} Hz; use more points or a kit with its delay",
                                           thru.first, thru.second, frequency));
      }
      phase = phases.back() + turn;
    }
    phases.push_back(phase);
    out.frequencies_hz.push_back(frequency);
    Complex const s21 = std::polar(std::sqrt(std::abs(squared)), phase + approximate);
    // Port 1 of the table is the lower box port.
    bool const turned = first.ecal_port > second.ecal_port;
    out.values.insert(out.values.end(), {turned ? s22 : s11, s21, s21, turned ? s11 : s22});
  }
  if(phases.empty()) {
    return std::unexpected("no sweep point lies inside the frequency range of the standards");
  }
  if(std::cos(phase_at_zero(out.frequencies_hz, phases)) < 0) {
    for(std::size_t entry = 0; entry < out.values.size(); entry += 4) {
      out.values[entry + 1] *= -1.0;
      out.values[entry + 2] *= -1.0;
    }
  }
  return out;
}

// Row-major like the raw matrix, all of one size.
struct Parameters {
  std::array<std::vector<std::complex<float>> *, max_ports * max_ports> channels{};
  std::size_t points = 0;
};

std::optional<Parameters> parameters_of(device::Frame &frame, std::vector<unsigned> const &ports) {
  Parameters out;
  for(auto receiving : iota(std::size_t{0}, ports.size())) {
    for(auto driven : iota(std::size_t{0}, ports.size())) {
      std::string const id = std::format("s{}{}", ports[receiving], ports[driven]);
      auto const found = std::ranges::find(frame.channels, id, &device::Channel::id);
      if(found == frame.channels.end()) {
        return std::nullopt;
      }
      auto *const data = std::get_if<std::vector<std::complex<float>>>(&found->data);
      if(data == nullptr || (out.points != 0 && data->size() != out.points)) {
        return std::nullopt;
      }
      out.points = data->size();
      out.channels[(receiving * ports.size()) + driven] = data;
    }
  }
  return out;
}

bool same_axis(device::Axis const &left, device::Axis const &right) {
  if(left.unit != right.unit || left.points.index() != right.points.index()) {
    return false;
  }
  if(auto const *grid = std::get_if<device::Grid>(&left.points); grid != nullptr) {
    auto const &other = std::get<device::Grid>(right.points);
    return grid->start == other.start && grid->stop == other.stop && grid->count == other.count;
  }
  return std::get<std::vector<double>>(left.points) == std::get<std::vector<double>>(right.points);
}

} // namespace

std::expected<void, std::string> find_throughs(CalibrationInput &input) {
  if(auto error = shape_error(input); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  for(auto &thru : input.throughs) {
    auto const first = std::ranges::find(input.ports, thru.first, &PortStandards::vna_port);
    auto const second = std::ranges::find(input.ports, thru.second, &PortStandards::vna_port);
    if(first == input.ports.end() || second == input.ports.end()) {
      return std::unexpected(std::format("through {}-{}: a port without standards", thru.first, thru.second));
    }
    auto found = found_through(thru, *first, *second, input.frequencies_hz);
    if(!found.has_value()) {
      return std::unexpected(std::move(found.error()));
    }
    thru.through = std::move(*found);
  }
  return {};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one loop over the points, the ports and the pairs
std::expected<Calibration, std::string> Calibration::solve(CalibrationInput const &input) {
  if(auto error = shape_error(input); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  std::size_t const ports = input.ports.size();
  // By port position.
  std::array<std::array<ThroughStandard const *, max_ports>, max_ports> throughs{};
  Calibration out;
  for(auto [row, port] : enumerate(input.ports)) {
    out.vna_ports.push_back(port.vna_port);
    for(auto column : iota(static_cast<std::size_t>(row) + 1, ports)) {
      unsigned const other = input.ports[column].vna_port;
      auto const found = std::ranges::find_if(input.throughs, [&](ThroughStandard const &thru) {
        return (thru.first == port.vna_port && thru.second == other) || (thru.first == other && thru.second == port.vna_port);
      });
      if(found == input.throughs.end()) {
        return std::unexpected(std::format("no through between ports {} and {}", port.vna_port, other));
      }
      throughs[static_cast<std::size_t>(row)][column] = &*found;
      throughs[column][static_cast<std::size_t>(row)] = &*found;
    }
  }

  std::size_t const stride = out.stride();
  for(auto [point, frequency] : enumerate(input.frequencies_hz)) {
    auto const index = static_cast<std::size_t>(point);
    // Only points inside the range of every standard are calibrated.
    bool const covered =
        std::ranges::all_of(input.ports, [&](PortStandards const &port) { return covers(port, frequency); }) &&
        std::ranges::all_of(input.throughs, [&](ThroughStandard const &thru) { return locate(thru.through.frequencies_hz, frequency).has_value(); });
    if(!covered) {
      continue;
    }
    out.frequencies.push_back(frequency);
    out.terms.resize(out.terms.size() + stride);
    std::span<Complex> const terms = std::span(out.terms).last(stride);
    for(auto [row, port] : enumerate(input.ports)) {
      auto const driven = static_cast<std::size_t>(row);
      auto const single = port_terms(port, frequency, index);
      if(!single.has_value()) {
        return std::unexpected(std::format("port {}: the standards give no solution at {:.0f} Hz", port.vna_port, frequency));
      }
      terms[(driven * ports) + driven] = single->source_match;
      terms[(ports * ports) + (driven * ports) + driven] = single->tracking;
      terms[(2 * ports * ports) + driven] = single->directivity;

      for(auto receiving : iota(std::size_t{0}, ports)) {
        if(receiving == driven) {
          continue;
        }
        ThroughStandard const &thru = *throughs[driven][receiving];
        auto values = at<4>(thru.through, frequency);
        // The table's port 1 is on the lower box port: turn it so that port 1 is the driven one.
        if(port.ecal_port > input.ports[receiving].ecal_port) {
          values = {values[3], values[2], values[1], values[0]};
        }
        bool const forward = thru.first == port.vna_port;
        RawThrough const seen{.reflected = forward ? thru.raw_s11[index] : thru.raw_s22[index],
                              .transmitted = forward ? thru.raw_s21[index] : thru.raw_s12[index]};
        auto const pair = transmission(*single, values, seen);
        if(!pair.has_value()) {
          return std::unexpected(std::format("through {}-{}: no solution at {:.0f} Hz", port.vna_port, input.ports[receiving].vna_port, frequency));
        }
        terms[(driven * ports) + receiving] = pair->load_match;
        terms[(ports * ports) + (driven * ports) + receiving] = pair->tracking;
      }
    }
  }
  if(out.frequencies.empty()) {
    return std::unexpected("no sweep point lies inside the frequency range of the standards");
  }
  RFBENCH_ASSERT(out.terms.size() == out.frequencies.size() * out.stride() && ascending(out.frequencies));
  return out;
}

bool Calibration::terms_at(double frequency_hz, std::span<Complex> out) const {
  auto const place = locate(frequencies, frequency_hz);
  if(!place.has_value()) {
    return false;
  }
  std::size_t const width = stride();
  for(auto index : iota(std::size_t{0}, width)) {
    out[index] = between(terms[(place->low * width) + index], terms[(place->high * width) + index], place->weight);
  }
  return true;
}

std::optional<std::vector<Complex>> Calibration::correct_at(double frequency_hz, std::span<Complex const> raw) const {
  std::size_t const ports = vna_ports.size();
  std::vector<Complex> here(stride());
  std::vector<Complex> out(ports * ports);
  if(raw.size() != out.size() || !terms_at(frequency_hz, here) || !correct(here, ports, raw, out)) {
    return std::nullopt;
  }
  return out;
}

Corrected Calibration::apply(device::Frame &frame, std::optional<double> fixed_hz) {
  frame.uncalibrated = true;
  std::size_t const ports = vna_ports.size();
  bool const by_frequency = frame.x.unit == "Hz";
  if(!by_frequency && !fixed_hz.has_value()) {
    return Corrected::no_frequency;
  }

  auto const found_channels = parameters_of(frame, vna_ports);
  if(!found_channels.has_value()) {
    return Corrected::missing_parameter;
  }
  auto const &[channels, points] = *found_channels;

  std::size_t const width = stride();
  std::optional<double> const at_hz = by_frequency ? std::nullopt : fixed_hz;
  if(cached_valid.size() != points || cached_fixed_hz != at_hz || !same_axis(cached_axis, frame.x)) {
    std::vector<double> const coords = by_frequency ? x_values(frame.x, points) : std::vector<double>(points, fixed_hz.value_or(0.0));
    cached_terms.assign(points * width, {});
    cached_valid.assign(points, 0);
    for(auto index : iota(std::size_t{0}, points)) {
      cached_valid[index] = terms_at(coords[index], std::span(cached_terms).subspan(index * width, width)) ? 1 : 0;
    }
    cached_axis = frame.x;
    cached_fixed_hz = at_hz;
  }

  Corrected result = Corrected::all;
  std::array<Complex, max_ports * max_ports> raw{};
  std::array<Complex, max_ports * max_ports> out{};
  std::size_t const size = ports * ports;
  for(auto index : iota(std::size_t{0}, points)) {
    for(auto entry : iota(std::size_t{0}, size)) {
      raw[entry] = Complex((*channels[entry])[index]);
    }
    if(cached_valid[index] == 0 || !correct(std::span(cached_terms).subspan(index * width, width), ports, raw, out)) {
      result = Corrected::partly;
      continue;
    }
    for(auto entry : iota(std::size_t{0}, size)) {
      (*channels[entry])[index] = std::complex<float>(out[entry]);
    }
  }
  // A frame with a raw parameter beside the corrected ones, s21 beside a one-port calibration's s11, is not calibrated.
  bool const raw_left = std::cmp_greater(
      std::ranges::count_if(frame.channels,
                            [](device::Channel const &channel) { return std::holds_alternative<std::vector<std::complex<float>>>(channel.data); }),
      size);
  frame.uncalibrated = result != Corrected::all || raw_left;
  return result;
}

std::vector<DetectedPort> detect_ports(std::span<std::vector<std::optional<Complex>> const> measurements) {
  if(measurements.empty()) {
    return {};
  }
  std::vector<DetectedPort> out(measurements.front().size());
  for(auto [port, answer] : enumerate(out)) {
    auto const index = static_cast<std::size_t>(port);
    bool const excited =
        std::ranges::all_of(measurements, [&](auto const &measurement) { return index < measurement.size() && measurement[index].has_value(); });
    if(!excited) {
      continue;
    }
    double largest = detection_threshold;
    for(auto step : iota(std::size_t{1}, measurements.size())) {
      double const deviation = std::abs(measurements[step][index].value_or(0.0) - measurements.front()[index].value_or(0.0));
      answer.deviations.push_back(deviation);
      // Strictly greater: on a tie the lowest box port stays.
      if(deviation > largest) {
        largest = deviation;
        answer.ecal_port = static_cast<unsigned>(step);
      }
    }
  }
  return out;
}

std::optional<std::string> check_assignment(std::span<std::optional<unsigned> const> ecal_ports) {
  bool assigned = false;
  for(auto [index, port] : enumerate(ecal_ports)) {
    if(!port.has_value()) {
      continue;
    }
    assigned = true;
    if(std::ranges::count(ecal_ports.subspan(static_cast<std::size_t>(index)), port) > 1) {
      return std::format("calibration module port {} is assigned to multiple VNA ports", *port);
    }
  }
  if(!assigned) {
    return "at least one port must be assigned";
  }
  return std::nullopt;
}

} // namespace rfbench::measure
