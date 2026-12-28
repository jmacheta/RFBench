#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

using Complex = std::complex<double>;

constexpr std::size_t max_fixtures = 8;
constexpr std::size_t max_fixture_points = 2001;
// The rounding a grid's computed x may carry past a file's edge.
constexpr double edge_tolerance = 1e-9;
constexpr std::size_t min_auto_points = 3;
// The weakest one the auto extension takes for an open or a short.
constexpr double min_total_reflection_db = -10;
// In the order of FixturePoint::s.
constexpr std::array<std::string_view, 4> s_ids{"s11", "s21", "s12", "s22"};

// [b1, a1] = T [a2, b2]
struct S2 {
  Complex s11, s21, s12, s22;
};
struct T2 {
  Complex t11, t12, t21, t22;
};

/** Not finite for S21 = 0. */
T2 to_t(S2 const &net) {
  return {.t11 = ((net.s12 * net.s21) - (net.s11 * net.s22)) / net.s21, .t12 = net.s11 / net.s21, .t21 = -net.s22 / net.s21, .t22 = 1.0 / net.s21};
}

S2 to_s(T2 const &wave) {
  return {.s11 = wave.t12 / wave.t22, .s21 = 1.0 / wave.t22, .s12 = wave.t11 - ((wave.t12 * wave.t21) / wave.t22), .s22 = -wave.t21 / wave.t22};
}

/** `left` is nearer port 1. */
T2 cascade(T2 const &left, T2 const &right) {
  return {.t11 = (left.t11 * right.t11) + (left.t12 * right.t21),
          .t12 = (left.t11 * right.t12) + (left.t12 * right.t22),
          .t21 = (left.t21 * right.t11) + (left.t22 * right.t21),
          .t22 = (left.t21 * right.t12) + (left.t22 * right.t22)};
}

/** Not finite when singular. */
T2 inverse(T2 const &wave) {
  Complex const det = (wave.t11 * wave.t22) - (wave.t12 * wave.t21);
  return {.t11 = wave.t22 / det, .t12 = -wave.t12 / det, .t21 = -wave.t21 / det, .t22 = wave.t11 / det};
}

bool covers(std::vector<FixturePoint> const &points, double freq) RFBENCH_PRE(!points.empty()) {
  return freq >= points.front().f * (1 - edge_tolerance) && freq <= points.back().f * (1 + edge_tolerance);
}

/** Linear in real and imaginary part between the file's points; NaN outside them. */
std::array<Complex, 4> at(std::vector<FixturePoint> const &points, double freq) {
  if(!covers(points, freq)) {
    Complex const none{std::numeric_limits<double>::quiet_NaN(), 0};
    return {none, none, none, none};
  }
  double const inside = std::clamp(freq, points.front().f, points.back().f);
  auto const found = std::ranges::lower_bound(points, inside, {}, &FixturePoint::f);
  if(found == points.begin() || found->f == inside) {
    return found->s;
  }
  FixturePoint const &left = *(found - 1);
  double const share = (inside - left.f) / (found->f - left.f);
  std::array<Complex, 4> out{};
  for(auto [index, value] : enumerate(out)) {
    auto const which = static_cast<std::size_t>(index);
    value = left.s[which] + ((found->s[which] - left.s[which]) * share);
  }
  return out;
}

/** `s11` looks into the VNA side, `s22` into the DUT side. */
S2 oriented(FixtureSpec const &fixture, double freq) RFBENCH_PRE(fixture.vna_side == 1 || fixture.vna_side == 2) {
  auto const values = at(fixture.points, freq);
  S2 const file{.s11 = values[0], .s21 = values[1], .s12 = values[2], .s22 = values[3]};
  return fixture.vna_side == 1 ? file : S2{.s11 = file.s22, .s21 = file.s12, .s12 = file.s21, .s22 = file.s11};
}

bool finite(Complex const &value) { return std::isfinite(value.real()) && std::isfinite(value.imag()); }

/** Port 1's fixtures go on the left of the cascade, port 2's, mirrored, on the right. */
S2 two_port(S2 const &measured, std::vector<FixtureSpec> const &fixtures, double freq) {
  T2 chain = to_t(measured);
  for(auto const &fixture : fixtures) {
    if(!fixture.enabled) {
      continue;
    }
    S2 const net = oriented(fixture, freq);
    bool const remove = fixture.mode == FixtureMode::deembed;
    if(fixture.port == 1) {
      chain = cascade(remove ? inverse(to_t(net)) : to_t(net), chain);
    } else {
      T2 const mirrored = to_t(S2{.s11 = net.s22, .s21 = net.s12, .s12 = net.s21, .s22 = net.s11});
      chain = cascade(chain, remove ? inverse(mirrored) : mirrored);
    }
  }
  return to_s(chain);
}

Complex one_port(Complex gamma, std::vector<FixtureSpec> const &fixtures, unsigned port, double freq) {
  Complex const none{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
  for(auto const &fixture : fixtures) {
    if(!fixture.enabled || fixture.port != port) {
      continue;
    }
    S2 const net = oriented(fixture, freq);
    Complex const through = net.s12 * net.s21;
    if(through == Complex{}) {
      return none;
    }
    if(fixture.mode == FixtureMode::embed) {
      gamma = net.s11 + (through * gamma / (1.0 - (net.s22 * gamma)));
    } else {
      Complex const rest = gamma - net.s11;
      gamma = rest / (through + (net.s22 * rest));
    }
  }
  return gamma;
}

// In s_ids order; nullptr where the frame carries none of its length.
using SChannels = std::array<std::vector<std::complex<float>> *, 4>;

void s_channels(device::Frame &frame, SChannels &out) {
  for(auto &channel : frame.channels) {
    auto const id = std::ranges::find(s_ids, std::string_view{channel.id}); // NOLINT(readability-qualified-auto): an iterator, a class with MSVC
    auto *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
    if(id != s_ids.end() && values != nullptr && values->size() == axis_points(frame.x)) {
      out[static_cast<std::size_t>(id - s_ids.begin())] = values;
    }
  }
}

/** S_ij gets the factors of ports i and j. */
void extend(SChannels const &channels, std::vector<double> const &coords, ExtensionSpec const &extension) {
  std::array<std::vector<Complex>, 2> factors;
  for(auto [port, factor] : enumerate(factors)) {
    PortExtension const &ext = extension.ports[static_cast<std::size_t>(port)];
    factor.resize(coords.size());
    for(auto [index, value] : enumerate(factor)) {
      double const freq = coords[static_cast<std::size_t>(index)];
      double const loss = ext.dc_loss + (ext.loss * std::sqrt(std::max(freq, 0.0) / ext.loss_hz));
      value = std::polar(std::pow(10.0, loss / 20.0), 2 * std::numbers::pi * freq * ext.delay);
    }
  }
  // The ports of s11, s21, s12, s22.
  constexpr std::array<std::pair<std::size_t, std::size_t>, 4> ports{{{0, 0}, {1, 0}, {0, 1}, {1, 1}}};
  for(auto [which, values] : enumerate(channels)) {
    if(values == nullptr) {
      continue;
    }
    auto const [sink, source] = ports[static_cast<std::size_t>(which)];
    for(auto [index, value] : enumerate(*values)) {
      auto const point = static_cast<std::size_t>(index);
      value = std::complex<float>(Complex(value) * factors[sink][point] * factors[source][point]);
    }
  }
}

bool embed(SChannels const &channels, std::vector<double> const &coords, std::vector<FixtureSpec> const &fixtures,
           std::vector<std::string> &warnings) {
  auto const present = std::ranges::count_if(channels, [](auto const *values) { return values != nullptr; });
  bool const full = present == 4;
  unsigned const port = channels[0] != nullptr ? 1 : 2;
  bool const reflection = present == 1 && (channels[0] != nullptr || channels[3] != nullptr);
  if(!full && !reflection) {
    warnings.emplace_back("fixtures not applied: they need all four S-parameters, or s11 or s22 alone");
    return false;
  }
  if(!full && std::ranges::none_of(fixtures, [port](FixtureSpec const &fixture) { return fixture.enabled && fixture.port == port; })) {
    warnings.emplace_back(std::format("the fixtures of port {} do not apply to s{}{} alone", 3 - port, port, port));
    return false;
  }
  bool outside = false;
  bool singular = false;
  std::complex<float> const none{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
  // ponytail: the files are interpolated anew on every sweep (about 5 ms at 10001 points and two fixtures); keep the values per axis,
  // as TransducerSum does, if long chains on large traces need it.
  for(auto [index, freq] : enumerate(coords)) {
    auto const point = static_cast<std::size_t>(index);
    bool const covered = std::ranges::all_of(fixtures, [freq = freq, full, port](FixtureSpec const &fixture) {
      return !fixture.enabled || (!full && fixture.port != port) || covers(fixture.points, freq);
    });
    outside = outside || !covered;
    std::array<Complex, 4> result{};
    bool good = true;
    if(full) {
      S2 const dut = two_port(S2{.s11 = Complex((*channels[0])[point]),
                                 .s21 = Complex((*channels[1])[point]),
                                 .s12 = Complex((*channels[2])[point]),
                                 .s22 = Complex((*channels[3])[point])},
                              fixtures, freq);
      result = {dut.s11, dut.s21, dut.s12, dut.s22};
      good = std::ranges::all_of(result, finite);
    } else {
      std::size_t const which = port == 1 ? 0 : 3;
      result[which] = one_port(Complex((*channels[which])[point]), fixtures, port, freq);
      good = finite(result[which]);
    }
    singular = singular || (covered && !good);
    for(auto [which, values] : enumerate(channels)) {
      if(values != nullptr) {
        (*values)[point] = good ? std::complex<float>(result[static_cast<std::size_t>(which)]) : none;
      }
    }
  }
  if(outside) {
    warnings.emplace_back("points outside the fixture files' frequencies have no value");
  }
  if(singular) {
    warnings.emplace_back("points with a singular matrix (no transmission) have no value");
  }
  return true;
}

/** S' = (S − ρ)(1 − ρS)⁻¹ with ρ the new impedance's reflection in the old one. */
bool renormalize(SChannels const &channels, double reference_ohm, std::vector<std::string> &warnings) {
  double const rho = (reference_ohm - device_ohm) / (reference_ohm + device_ohm);
  auto const present = std::ranges::count_if(channels, [](auto const *values) { return values != nullptr; });
  if(present == 4) {
    for(auto const index : iota(std::size_t{0}, channels[0]->size())) {
      Complex const s11{(*channels[0])[index]};
      Complex const s21{(*channels[1])[index]};
      Complex const s12{(*channels[2])[index]};
      Complex const s22{(*channels[3])[index]};
      Complex const det = ((1.0 - (rho * s11)) * (1.0 - (rho * s22))) - (rho * rho * s12 * s21);
      double const passed = 1 - (rho * rho);
      (*channels[0])[index] = std::complex<float>((((s11 - rho) * (1.0 - (rho * s22))) + (rho * s12 * s21)) / det);
      (*channels[1])[index] = std::complex<float>(s21 * passed / det);
      (*channels[2])[index] = std::complex<float>(s12 * passed / det);
      (*channels[3])[index] = std::complex<float>((((s22 - rho) * (1.0 - (rho * s11))) + (rho * s12 * s21)) / det);
    }
    return true;
  }
  if(present == 1 && (channels[0] != nullptr || channels[3] != nullptr)) {
    for(auto &value : *(channels[0] != nullptr ? channels[0] : channels[3])) {
      Complex const gamma{value};
      value = std::complex<float>((gamma - rho) / (1.0 - (rho * gamma)));
    }
    return true;
  }
  warnings.emplace_back("reference impedance not changed: it needs all four S-parameters, or s11 or s22 alone");
  return false;
}

std::string fixtures_text(std::vector<FixtureSpec> const &fixtures) {
  std::string text;
  for(auto const &fixture : fixtures) {
    if(fixture.enabled) {
      text += std::format("{}port {}: {} {}", text.empty() ? "" : "; ", fixture.port, fixture.mode == FixtureMode::deembed ? "de-embed" : "embed",
                          fixture.name);
    }
  }
  return text;
}

/** The frequency of every point; nothing on an axis that says none. */
std::optional<std::vector<double>> frequencies_of(device::Frame const &frame, device::Schema const &schema) {
  if(frame.x.unit == "Hz") {
    return x_values(frame.x, axis_points(frame.x));
  }
  if(auto const centre = number_of(frame, schema, "spectrum.center"); frame.x.unit == "s" && centre.has_value()) {
    return std::vector<double>(axis_points(frame.x), *centre);
  }
  return std::nullopt;
}

} // namespace

std::optional<std::string> check_deembed(ExtensionSpec const &extension, std::vector<FixtureSpec> const &fixtures) {
  for(auto const &port : extension.ports) {
    if(!std::isfinite(port.delay) || !std::isfinite(port.loss) || !std::isfinite(port.dc_loss) || !std::isfinite(port.loss_hz) || port.loss_hz <= 0) {
      return "port_extension: delay, loss and dc_loss are numbers and loss_hz is above 0";
    }
  }
  if(fixtures.size() > max_fixtures) {
    return "more than 8 fixtures";
  }
  std::set<std::pair<unsigned, std::string>> names;
  for(auto const &fixture : fixtures) {
    if(fixture.port < 1 || fixture.port > 2 || fixture.vna_side < 1 || fixture.vna_side > 2) {
      return "a fixture's port and vna_side are 1 or 2";
    }
    if(fixture.name.empty() || !names.emplace(fixture.port, fixture.name).second) {
      return "a fixture name is empty or used twice on a port";
    }
    std::string const prefix = "fixture " + fixture.name + ": ";
    if(fixture.points.size() < 2 || fixture.points.size() > max_fixture_points) {
      return prefix + "a fixture holds 2-2001 points";
    }
    double last = -1;
    for(auto const &point : fixture.points) {
      if(!std::isfinite(point.f) || point.f <= last || point.f < 0 || !std::ranges::all_of(point.s, finite)) {
        return prefix + "the points are not ascending frequencies from 0 with numbers";
      }
      last = point.f;
    }
  }
  return std::nullopt;
}

CorrectedFrame apply_deembed(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema, ExtensionSpec const &extension,
                             std::vector<FixtureSpec> const &fixtures, double reference_ohm) {
  RFBENCH_ASSERT(reference_ohm > 0); // not a precondition: GCC 16 fails on one here
  CorrectedFrame out{.frame = frame, .applied = false, .warnings = {}};
  bool const embedding = std::ranges::any_of(fixtures, &FixtureSpec::enabled);
  bool const renormalizing = reference_ohm != device_ohm;
  if((!extension.on && !embedding && !renormalizing) || frame->y.has_value()) {
    return out;
  }
  auto corrected = std::make_shared<device::Frame>(*frame);
  SChannels channels{};
  s_channels(*corrected, channels);
  if(std::ranges::all_of(channels, [](auto const *values) { return values == nullptr; })) {
    return out;
  }
  out.applied = true;
  auto const coords = frequencies_of(*frame, schema);
  if(!coords.has_value() && (extension.on || embedding)) {
    out.warnings.emplace_back("port extension and fixtures not applied: the frame has no frequency");
  }
  if(extension.on && coords.has_value()) {
    extend(channels, *coords, extension);
    std::string text;
    for(auto [index, port] : enumerate(extension.ports)) {
      text += std::format("{}port {}: {} s, {} dB at {} Hz, DC {} dB", text.empty() ? "" : "; ", index + 1, port.delay, port.loss, port.loss_hz,
                          port.dc_loss);
    }
    corrected->provenance.emplace_back("port_extension", device::Value{std::move(text)});
  }
  if(embedding && coords.has_value() && embed(channels, *coords, fixtures, out.warnings)) {
    corrected->provenance.emplace_back("fixtures", device::Value{fixtures_text(fixtures)});
  }
  if(renormalizing && renormalize(channels, reference_ohm, out.warnings)) {
    corrected->provenance.emplace_back("reference_ohm", device::Value{reference_ohm});
  }
  out.frame = std::move(corrected);
  return out;
}

std::expected<AutoExtension, std::string> auto_extension(device::Frame const &frame, unsigned port) {
  std::string const id = port == 2 ? "s22" : "s11";
  auto const channel = std::ranges::find(frame.channels, id, &device::Channel::id);
  auto const *const values = channel == frame.channels.end() ? nullptr : std::get_if<std::vector<std::complex<float>>>(&channel->data);
  if(values == nullptr || frame.y.has_value()) {
    return std::unexpected("the frame has no " + id);
  }
  if(values->size() < min_auto_points || values->size() != axis_points(frame.x)) {
    return std::unexpected("too few points for a fit");
  }
  auto const coords = x_values(frame.x, values->size());
  if(frame.x.unit != "Hz" || !(coords.back() > coords.front()) || coords.front() < 0) {
    return std::unexpected("the sweep has no frequency span");
  }
  std::size_t const count = values->size();
  std::vector<double> phase(count);
  std::vector<double> loss(count);
  std::vector<double> root(count);
  double step = 0;
  for(auto const index : iota(std::size_t{0}, count)) {
    Complex const value{(*values)[index]};
    double const level = 20 * std::log10(std::abs(value));
    if(!std::isfinite(level) || level < min_total_reflection_db) {
      return std::unexpected(std::format("the reflection is not close to total ({} is {:.1f} dB at a point): connect an "
                                         "open or a short",
                                         id, level));
    }
    loss[index] = -level / 2; // a reflection passes the extension twice
    root[index] = std::sqrt(coords[index] / coords.back());
    if(index > 0) {
      phase[index] = phase[index - 1] + std::arg(value * std::conj(Complex((*values)[index - 1])));
      step = std::max(step, coords[index] - coords[index - 1]);
    }
  }
  // The slope of the least-squares line through (x, y), and its value at x = 0.
  auto const line = [count](std::vector<double> const &across, std::vector<double> const &upward) {
    double mean_x = 0;
    double mean_y = 0;
    for(auto const index : iota(std::size_t{0}, count)) {
      mean_x += across[index] / static_cast<double>(count);
      mean_y += upward[index] / static_cast<double>(count);
    }
    double over = 0;
    double under = 0;
    for(auto const index : iota(std::size_t{0}, count)) {
      over += (across[index] - mean_x) * (upward[index] - mean_y);
      under += (across[index] - mean_x) * (across[index] - mean_x);
    }
    double const slope = over / under;
    return std::pair{slope, mean_y - (slope * mean_x)};
  };
  auto const [slope, unused] = line(coords, phase);
  auto const [rising, at_dc] = line(root, loss);
  return AutoExtension{.extension = {.delay = -slope / (4 * std::numbers::pi), .loss = rising, .loss_hz = coords.back(), .dc_loss = at_dc},
                       .max_delay = 1 / (4 * step)};
}

} // namespace rfbench::measure
