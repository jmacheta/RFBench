// G. F. Engen and C. A. Hoer, "Thru-Reflect-Line", IEEE Trans. MTT 27 (1979): the line and the through give the
// eigenvectors of each error box, the reflection and the through its scale.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/measure/calibration.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// Below it the eigenvalues of the line, e^(∓jβl), are too close to tell the eigenvectors apart.
constexpr double min_separation = 2 * 0.342; // 2·sin 20°

// b1 = m11·a2 + m12·b2, a1 = m21·a2 + m22·b2
struct Cascade {
  Complex m11;
  Complex m12;
  Complex m21;
  Complex m22;
};

struct TwoPort {
  Complex s11;
  Complex s21;
  Complex s12;
  Complex s22;

  [[nodiscard]] TwoPort turned() const { return {.s11 = s22, .s21 = s12, .s12 = s21, .s22 = s11}; }
  [[nodiscard]] Cascade cascade() const { return {.m11 = ((s12 * s21) - (s11 * s22)) / s21, .m12 = s11 / s21, .m21 = -s22 / s21, .m22 = 1.0 / s21}; }
};

TwoPort sweep_at(ThroughStandard const &standard, std::size_t index) {
  return {.s11 = standard.raw_s11[index], .s21 = standard.raw_s21[index], .s12 = standard.raw_s12[index], .s22 = standard.raw_s22[index]};
}

struct Side {
  Complex directivity;
  Complex match; // the source match over the tracking
};

struct Terms {
  Complex directivity;
  Complex source_match;
  Complex tracking;

  [[nodiscard]] Complex raw(double gamma) const { return directivity + (tracking * gamma / (1.0 - (source_match * gamma))); }
};

// Of the first port; nothing where the line is near a multiple of a half wave.
std::optional<Side> side_of(TwoPort const &through, TwoPort const &line, Complex const &expected) {
  auto const [t11, t12, t21, t22] = through.cascade();
  auto const [l11, l12, l21, l22] = line.cascade();
  Complex const determinant = (t11 * t22) - (t12 * t21);
  Complex const q11 = ((l11 * t22) - (l12 * t21)) / determinant;
  Complex const q12 = ((l12 * t11) - (l11 * t12)) / determinant;
  Complex const q21 = ((l21 * t22) - (l22 * t21)) / determinant;
  Complex const q22 = ((l22 * t11) - (l21 * t12)) / determinant;
  Complex const middle = (q11 + q22) / 2.0;
  Complex const apart = std::sqrt((middle * middle) - (q11 * q22) + (q12 * q21));
  if(!(2 * std::abs(apart) >= min_separation)) {
    return std::nullopt;
  }
  Complex forward = middle + apart;
  Complex backward = middle - apart;
  if(std::abs(backward - expected) < std::abs(forward - expected)) {
    std::swap(forward, backward);
  }
  Complex const directivity = q12 / (backward - q11);
  Complex const other = q21 / (forward - q22);
  return Side{.directivity = directivity, .match = other / ((directivity * other) - 1.0)};
}

// tracking · Γ
Complex scaled(Side const &side, Complex const &raw) {
  Complex const excess = raw - side.directivity;
  return excess / (1.0 + (side.match * excess));
}

std::array<Terms, 2> terms_of(std::array<Side, 2> const &sides, TwoPort const &through, std::array<Complex, 2> const &reflected,
                              Complex const &approximate) {
  Complex const first = scaled(sides[0], reflected[0]);
  Complex const second = scaled(sides[1], reflected[1]);
  Complex const matches = sides[0].match * scaled(sides[0], through.s11); // both ports' product
  Complex const both = through.s21 * through.s12 * (1.0 - matches) * (1.0 - matches);
  Complex tracking = std::sqrt(both * first / second);
  if(std::real(first / tracking * std::conj(approximate)) < 0) {
    tracking = -tracking;
  }
  Complex const far = both / tracking;
  return {{{.directivity = sides[0].directivity, .source_match = sides[0].match * tracking, .tracking = tracking},
           {.directivity = sides[1].directivity, .source_match = sides[1].match * far, .tracking = far}}};
}

struct Span {
  std::size_t first = 0;
  std::size_t count = 0;
};

Span widest(std::vector<std::optional<std::array<Terms, 2>>> const &points) {
  Span best;
  Span run;
  for(auto [index, point] : enumerate(points)) {
    run = point.has_value() ? Span{.first = run.count == 0 ? static_cast<std::size_t>(index) : run.first, .count = run.count + 1} : Span{};
    if(run.count > best.count) {
      best = run;
    }
  }
  return best;
}

Coefficient constant(std::vector<double> const &frequencies, std::span<Complex const> value) {
  Coefficient out{.frequencies_hz = frequencies, .values = {}};
  for([[maybe_unused]] double const frequency : frequencies) {
    out.values.append_range(value);
  }
  return out;
}

bool complete(ThroughStandard const &standard, std::size_t points) {
  return standard.raw_s11.size() == points && standard.raw_s21.size() == points && standard.raw_s12.size() == points &&
         standard.raw_s22.size() == points;
}

} // namespace

std::expected<CalibrationInput, std::string> solve_trl(TrlInput const &input) {
  std::size_t const count = input.frequencies_hz.size();
  if(!complete(input.through, count) || !complete(input.line, count) || input.raw_first.size() != count || input.raw_second.size() != count ||
     input.reflect.frequencies_hz != input.frequencies_hz || input.reflect.values.size() != count) {
    return std::unexpected("the sweeps of the through, the reflection and the line differ in their points");
  }
  std::vector<std::optional<std::array<Terms, 2>>> points(count);
  for(auto [point, frequency] : enumerate(input.frequencies_hz)) {
    auto const index = static_cast<std::size_t>(point);
    TwoPort const through = sweep_at(input.through, index);
    TwoPort const line = sweep_at(input.line, index);
    Complex const expected = std::polar(1.0, -2 * std::numbers::pi * frequency * input.line_delay_s);
    auto const near = side_of(through, line, expected);
    auto const far = side_of(through.turned(), line.turned(), expected);
    if(!near.has_value() || !far.has_value()) {
      continue;
    }
    auto const terms = terms_of({*near, *far}, through, {input.raw_first[index], input.raw_second[index]}, input.reflect.values[index]);
    if(!std::ranges::all_of(terms, [](Terms const &port) { return std::isfinite(std::abs(port.tracking)) && std::abs(port.tracking) > 0; })) {
      return std::unexpected(std::format("the standards give no solution at {:.0f} Hz", frequency));
    }
    points[index] = terms;
  }
  Span const span = widest(points);
  if(span.count == 0) {
    return std::unexpected("the line is nowhere 20° to 160° longer than the through");
  }

  CalibrationInput out;
  out.frequencies_hz.assign_range(std::span{input.frequencies_hz}.subspan(span.first, span.count));
  auto const table = [&](Complex const &value) { return constant(out.frequencies_hz, std::span{&value, 1}); };
  for(auto const &[port, number] : {std::pair{std::size_t{0}, input.through.first}, std::pair{std::size_t{1}, input.through.second}}) {
    PortStandards standards{.vna_port = number,
                            .ecal_port = number,
                            .open = table(1.0),
                            .shorted = table(-1.0),
                            .load = table(0.0),
                            .raw_open = {},
                            .raw_short = {},
                            .raw_load = {}};
    for(auto const &point : std::span{points}.subspan(span.first, span.count)) {
      Terms const &terms = point.value()[port]; // NOLINT(bugprone-unchecked-optional-access): widest() counts only points with a solution
      standards.raw_open.push_back(terms.raw(1));
      standards.raw_short.push_back(terms.raw(-1));
      standards.raw_load.push_back(terms.raw(0));
    }
    out.ports.push_back(std::move(standards));
  }
  auto const part = [&](std::vector<Complex> const &raw) {
    auto const inside = std::span{raw}.subspan(span.first, span.count);
    return std::vector<Complex>{inside.begin(), inside.end()};
  };
  out.throughs.push_back({.first = input.through.first,
                          .second = input.through.second,
                          .through = constant(out.frequencies_hz, std::array<Complex, 4>{0.0, 1.0, 1.0, 0.0}),
                          .raw_s11 = part(input.through.raw_s11),
                          .raw_s21 = part(input.through.raw_s21),
                          .raw_s12 = part(input.through.raw_s12),
                          .raw_s22 = part(input.through.raw_s22)});
  return out;
}

} // namespace rfbench::measure
