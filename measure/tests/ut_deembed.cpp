// The expected S-parameters of the mismatched networks come from a separate script that cascades them by the signal-flow
// formulas.

#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <numbers>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/measure.hpp"

namespace {

using rfbench::device::Frame;
using rfbench::measure::apply_deembed;
using rfbench::measure::auto_extension;
using rfbench::measure::ExtensionSpec;
using rfbench::measure::FixtureMode;
using rfbench::measure::FixtureSpec;
using rfbench::measure::parse_touchstone;
using rfbench::measure::Processor;
using rfbench::measure::Settings;
namespace device = rfbench::device;

using Complex = std::complex<double>;
// s11, s21, s12, s22
using Four = std::array<Complex, 4>;

constexpr Four net_a{{{0.2, 0.1}, {0.7, -0.4}, {0.65, -0.35}, {-0.15, 0.25}}}; // file port 1 at the VNA
constexpr Four net_b{{{0.1, -0.3}, {0.5, 0.6}, {0.55, 0.55}, {0.3, 0.05}}};    // file port 1 at the DUT
constexpr Four dut{{{0.4, 0.3}, {0.25, -0.5}, {0.2, -0.45}, {-0.35, -0.2}}};
// DUT between A and B.
constexpr Four measured{{{0.436061136, 0.051907156}, {0.226888410, -0.170305604}, {0.166005273, -0.156136334}, {0.436966144, -0.086857660}}};
// The DUT's reflection behind A.
constexpr Complex measured_one_port{0.448499516, 0.017328170};

constexpr std::array<char const *, 4> ids{"s11", "s21", "s12", "s22"};

// At every point of 1-3 GHz.
std::shared_ptr<Frame const> s_frame(Four const &values, std::vector<std::size_t> const &which = {0, 1, 2, 3}, std::uint32_t count = 3,
                                     double start = 1e9, double stop = 3e9) {
  auto out = std::make_shared<Frame>();
  out->stream = "s_parameters";
  out->sequence = 1;
  out->settings_sequence = 1;
  out->x = device::Axis{.points = device::Grid{.start = start, .stop = stop, .count = count}, .unit = "Hz"};
  for(auto const index : which) {
    out->channels.push_back(
        device::Channel{.id = ids[index], .unit = "", .data = std::vector<std::complex<float>>(count, std::complex<float>(values[index]))});
  }
  return out;
}

Complex at(Frame const &frame, std::size_t channel, std::size_t point = 1) {
  return std::get<std::vector<std::complex<float>>>(frame.channels[channel].data)[point];
}

FixtureSpec fixture(Four const &values, std::uint8_t port, std::uint8_t vna_side = 1, FixtureMode mode = FixtureMode::deembed, double low = 0.5e9,
                    double high = 4e9) {
  return {.name = "f" + std::to_string(port),
          .port = port,
          .mode = mode,
          .vna_side = vna_side,
          .enabled = true,
          .points = {{.f = low, .s = values}, {.f = high, .s = values}}};
}

void expect_near(Complex got, Complex want, double tolerance = 1e-6) {
  EXPECT_NEAR(got.real(), want.real(), tolerance);
  EXPECT_NEAR(got.imag(), want.imag(), tolerance);
}

TEST(Deembed, AMismatchedDutBetweenMismatchedFixturesMatchesTheReference) {
  // Port 2's file has its port 1 at the DUT: its port 2 faces the VNA.
  std::vector<FixtureSpec> const fixtures{fixture(net_a, 1), fixture(net_b, 2, 2)};
  auto const out = apply_deembed(s_frame(measured), {}, {}, fixtures);
  ASSERT_TRUE(out.applied);
  EXPECT_TRUE(out.warnings.empty());
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*out.frame, index), dut[index]);
  }
  // Embedding the same networks around the DUT gives the measurement.
  std::vector<FixtureSpec> const embed{fixture(net_a, 1, 1, FixtureMode::embed), fixture(net_b, 2, 2, FixtureMode::embed)};
  auto const back = apply_deembed(s_frame(dut), {}, {}, embed);
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*back.frame, index), measured[index]);
  }
}

TEST(Deembed, DeembedAfterEmbedIsTheIdentityOverAList) {
  // Two entries per port: each works at the VNA side, so undoing them goes in reverse order.
  std::vector<FixtureSpec> fixtures{fixture(net_b, 1, 2, FixtureMode::embed), fixture(net_a, 1, 1, FixtureMode::embed),
                                    fixture(net_a, 2, 1, FixtureMode::embed)};
  fixtures.push_back(fixture(net_a, 1));
  fixtures.back().name = "undo a";
  fixtures.push_back(fixture(net_b, 1, 2));
  fixtures.back().name = "undo b";
  fixtures.push_back(fixture(net_a, 2));
  fixtures.back().name = "undo 2";
  auto const out = apply_deembed(s_frame(dut), {}, {}, fixtures);
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*out.frame, index), dut[index], 1e-5);
  }
}

TEST(Deembed, AReflectionAloneIsAOnePort) {
  auto const out = apply_deembed(s_frame({measured_one_port}, {0}), {}, {}, {fixture(net_a, 1), fixture(net_b, 2)});
  expect_near(at(*out.frame, 0), dut[0]);
  EXPECT_TRUE(out.warnings.empty());
  // Port 2 alone, its file turned round.
  std::vector<FixtureSpec> const port_2{fixture({net_a[3], net_a[2], net_a[1], net_a[0]}, 2, 2)};
  Four values{};
  values[3] = measured_one_port;
  auto const other = apply_deembed(s_frame(values, {3}), {}, {}, port_2);
  expect_near(at(*other.frame, 0), dut[0]);
}

TEST(Deembed, AnotherIncompleteSetStaysRawAndSaysWhy) {
  auto const frame = s_frame(measured, {0, 1});
  auto const out = apply_deembed(frame, {}, {}, {fixture(net_a, 1)});
  ASSERT_TRUE(out.applied);
  ASSERT_EQ(out.warnings.size(), 1U);
  EXPECT_EQ(out.warnings[0], "fixtures not applied: they need all four S-parameters, or s11 or s22 alone");
  expect_near(at(*out.frame, 0), measured[0]);
  EXPECT_TRUE(out.frame->provenance.empty());
}

TEST(Deembed, NoTransmissionAndPointsOutsideTheFileHaveNoValue) {
  Four open_through = measured;
  open_through[1] = 0;
  auto const singular = apply_deembed(s_frame(open_through), {}, {}, {fixture(net_a, 1)});
  EXPECT_TRUE(std::isnan(at(*singular.frame, 0).real()));
  ASSERT_EQ(singular.warnings.size(), 1U);
  EXPECT_EQ(singular.warnings[0], "points with a singular matrix (no transmission) have no value");
  // The file ends at 2.5 GHz: 1 and 2 GHz are covered, 3 GHz is not.
  auto const outside = apply_deembed(s_frame(measured), {}, {}, {fixture(net_a, 1, 1, FixtureMode::deembed, 1e9, 2.5e9)});
  EXPECT_FALSE(std::isnan(at(*outside.frame, 0, 0).real()));
  EXPECT_TRUE(std::isnan(at(*outside.frame, 0, 2).real()));
  ASSERT_EQ(outside.warnings.size(), 1U);
  EXPECT_EQ(outside.warnings[0], "points outside the fixture files' frequencies have no value");
}

TEST(Deembed, AFileIsInterpolatedInRealAndImaginaryPart) {
  // The transmission goes from 1 to j: halfway it is (0.5, 0.5).
  FixtureSpec line{.name = "l", .points = {{.f = 1e9, .s = {{{0, 0}, {1, 0}, {1, 0}, {0, 0}}}}, {.f = 3e9, .s = {{{0, 0}, {0, 1}, {0, 1}, {0, 0}}}}}};
  line.mode = FixtureMode::embed;
  auto const out = apply_deembed(s_frame({Complex{0.5, 0}}, {0}), {}, {}, {line});
  expect_near(at(*out.frame, 0), Complex{0.5, 0.5} * Complex{0.5, 0.5} * 0.5);
}

TEST(Deembed, AKnownLineIsRemovedByThePortExtension) {
  // Port 1: 100 ps, 0.2 dB DC and 0.5 dB at 1 GHz; port 2: 250 ps and no loss. At 2 GHz.
  ExtensionSpec extension{.on = true};
  extension.ports[0] = {.delay = 100e-12, .loss = 0.5, .loss_hz = 1e9, .dc_loss = 0.2};
  extension.ports[1] = {.delay = 250e-12};
  double const loss_1 = 0.2 + (0.5 * std::numbers::sqrt2);
  auto const line = [](double loss_db, double delay) { return std::polar(std::pow(10.0, -loss_db / 20), -2 * std::numbers::pi * 2e9 * delay); };
  Complex const port_1 = line(loss_1, 100e-12);
  Complex const port_2 = line(0, 250e-12);
  Four const seen{dut[0] * port_1 * port_1, dut[1] * port_1 * port_2, dut[2] * port_1 * port_2, dut[3] * port_2 * port_2};
  auto const out = apply_deembed(s_frame(seen), {}, extension, {});
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*out.frame, index), dut[index]);
  }
  ASSERT_EQ(out.frame->provenance.size(), 1U);
  EXPECT_EQ(out.frame->provenance[0].first, "port_extension");
}

TEST(Deembed, AnotherReferenceImpedanceKeepsTheNetwork) {
  // 100 ohm in series between the ports: S11 = 100 / (100 + 2 Z0), S21 = 2 Z0 / (100 + 2 Z0).
  auto const series = [](double ohm) {
    Complex const reflected = 100 / (100 + (2 * ohm));
    return Four{reflected, 1.0 - reflected, 1.0 - reflected, reflected};
  };
  auto const out = apply_deembed(s_frame(series(50)), {}, {}, {}, 75);
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*out.frame, index), series(75)[index]);
  }
  EXPECT_EQ(out.frame->provenance.at(0).first, "reference_ohm");
  // An asymmetric network, there and back.
  auto there = apply_deembed(s_frame(dut), {}, {}, {}, 20);
  Four moved{};
  for(std::size_t index = 0; index < 4; ++index) {
    moved[index] = at(*there.frame, index);
  }
  auto const back = apply_deembed(s_frame(moved), {}, {}, {}, 125); // as 50 is to 20
  for(std::size_t index = 0; index < 4; ++index) {
    expect_near(at(*back.frame, index), dut[index]);
  }
  Four const load{0.0, 0.0, 0.0, 0.2}; // 75 ohm
  // Port 2 alone, on a power sweep as well.
  auto alone = std::make_shared<Frame>(*s_frame(load, {3}));
  alone->x.unit = "dBm";
  auto const matched = apply_deembed(alone, {}, {}, {}, 75);
  expect_near(at(*matched.frame, 0), 0);
  EXPECT_TRUE(matched.warnings.empty());
  auto const some = apply_deembed(s_frame(dut, {0, 1}), {}, {}, {}, 75);
  expect_near(at(*some.frame, 0), dut[0]);
  EXPECT_EQ(some.warnings, std::vector<std::string>{"reference impedance not changed: it needs all four S-parameters, or s11 or s22 alone"});
  EXPECT_TRUE(some.frame->provenance.empty());

  Settings settings;
  settings.reference_ohm = 0;
  EXPECT_EQ(rfbench::measure::check(settings, {"s11"}), "reference_ohm is not above 0");
  settings.reference_ohm = 75;
  auto &marker = settings.markers.emplace_back();
  marker.id = "M1";
  marker.kind = rfbench::measure::MarkerKind::x;
  marker.x = 2e9;
  settings.traces = rfbench::measure::default_traces({"s22"});
  Processor processor{std::move(settings)};
  auto const read = processor.process(s_frame(load, {3}), {}, 1);
  ASSERT_TRUE(read.has_value() && read->markers.front().formats.has_value());
  EXPECT_NEAR(read->markers.front().formats->z_r, 75, 1e-4);
}

// An open (+1) or short (-1) behind a line of the given delay and losses, 0.1-3 GHz.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the line is described by its numbers, in one helper of one test
std::shared_ptr<Frame const> terminated(double gamma, double delay, double dc_db, double root_db, std::uint32_t count) {
  auto out = std::make_shared<Frame>(*s_frame({}, {0}, count, 0.1e9, 3e9));
  auto &values = std::get<std::vector<std::complex<float>>>(out->channels[0].data);
  for(std::size_t index = 0; index < count; ++index) {
    double const freq = 0.1e9 + (2.9e9 * static_cast<double>(index) / (count - 1));
    double const loss = dc_db + (root_db * std::sqrt(freq / 3e9));
    values[index] = std::complex<float>(gamma * std::polar(std::pow(10.0, -2 * loss / 20), -4 * std::numbers::pi * freq * delay));
  }
  return out;
}

TEST(Deembed, TheAutoExtensionFitsDelayAndLoss) {
  for(double const gamma : {1.0, -1.0}) {
    auto const fit = auto_extension(*terminated(gamma, 800e-12, 0.3, 1.2, 201), 1);
    ASSERT_TRUE(fit.has_value()) << fit.error();
    EXPECT_NEAR(fit->extension.delay, 800e-12, 1e-15);
    EXPECT_NEAR(fit->extension.dc_loss, 0.3, 1e-4);
    EXPECT_NEAR(fit->extension.loss, 1.2, 1e-4);
    EXPECT_DOUBLE_EQ(fit->extension.loss_hz, 3e9);
    EXPECT_NEAR(fit->max_delay, 1 / (4 * 2.9e9 / 200), 1e-12);
  }
}

TEST(Deembed, TheAutoExtensionSaysWhyItCannotFit) {
  auto const why = [](Frame const &frame, unsigned port = 1) {
    auto const fit = auto_extension(frame, port);
    return fit.has_value() ? std::string{} : fit.error();
  };
  EXPECT_EQ(why(*terminated(1, 0, 0, 0, 2)), "too few points for a fit");
  EXPECT_EQ(why(*s_frame(dut, {0}, 5, 1e9, 1e9)), "the sweep has no frequency span");
  EXPECT_EQ(why(*terminated(1, 0, 0, 0, 5), 2), "the frame has no s22");
  EXPECT_EQ(why(*s_frame({Complex{0.1, 0}}, {0})), "the reflection is not close to total (s11 is -20.0 dB at a point): connect an open or a short");
}

TEST(Deembed, AChangedExtensionRestartsAHoldAndSettingsAreChecked) {
  Settings settings;
  settings.traces[0].mode = rfbench::measure::TraceMode::max_hold;
  Processor processor{settings};
  std::uint64_t sequence = 0;
  auto const next = [&sequence] {
    auto frame = std::make_shared<rfbench::device::Frame>(*s_frame(measured));
    frame->sequence = ++sequence;
    return std::shared_ptr<rfbench::device::Frame const>(frame);
  };
  EXPECT_EQ(processor.process(next(), {}, 1).value().traces[0].count, 1U);
  EXPECT_EQ(processor.process(next(), {}, 1).value().traces[0].count, 2U);
  processor.configure(settings);
  EXPECT_EQ(processor.process(next(), {}, 1).value().traces[0].count, 3U);
  settings.extension.on = true;
  settings.extension.ports[0].delay = 1e-12;
  EXPECT_TRUE(rfbench::measure::active(settings));
  processor.configure(settings);
  EXPECT_EQ(processor.process(next(), {}, 1).value().traces[0].count, 1U);
  settings.fixtures = {fixture(net_a, 1)};
  processor.configure(settings);
  EXPECT_EQ(processor.process(next(), {}, 1).value().traces[0].count, 1U);

  std::vector<rfbench::device::Id> const channels{"s11"};
  settings.traces[0].source = "s11";
  EXPECT_FALSE(check(settings, channels, {}).has_value());
  settings.fixtures.push_back(fixture(net_a, 1));
  EXPECT_EQ(check(settings, channels, {}), "a fixture name is empty or used twice on a port");
  settings.fixtures.back().port = 2;
  EXPECT_FALSE(check(settings, channels, {}).has_value());
  settings.extension.ports[1].loss_hz = 0;
  EXPECT_TRUE(check(settings, channels, {}).has_value());
}

TEST(Touchstone, TheThreeNotationsAndTheUnitsRead) {
  auto const real_imag = parse_touchstone("! c\n# kHz S RI R 50\r\n1 1 2 3 4 5 6 7 8 ! c\r\n2 1 2 3 4 5 6 7 8\n", 2);
  ASSERT_TRUE(real_imag.has_value()) << real_imag.error();
  ASSERT_EQ(real_imag->size(), 2U);
  EXPECT_DOUBLE_EQ((*real_imag)[0].f, 1e3);
  // S11, S21, S12, S22
  expect_near((*real_imag)[0].s[1], {3, 4});
  expect_near((*real_imag)[0].s[2], {5, 6});
  auto const polar = parse_touchstone("# MHz MA\n+1 2 90 1 0 1 0 1 180\n", 2);
  ASSERT_TRUE(polar.has_value()) << polar.error();
  EXPECT_DOUBLE_EQ((*polar)[0].f, 1e6);
  expect_near((*polar)[0].s[0], {0, 2});
  expect_near((*polar)[0].s[3], {-1, 0});
  auto const decibel = parse_touchstone("#dB\n1 20 0 0 0 0 0 -20 0\n", 2);
  ASSERT_TRUE(decibel.has_value()) << decibel.error();
  EXPECT_DOUBLE_EQ((*decibel)[0].f, 1e9);
  expect_near((*decibel)[0].s[0], {10, 0});
  expect_near((*decibel)[0].s[3], {0.1, 0});
  // Noise data after the network data is left out.
  auto const noise = parse_touchstone("# Hz RI\n1 0 0 1 0 1 0 0 0\n2 0 0 1 0 1 0 0 0\n1 1 0.5 30 0.2\n2 1 0.5 30 0.2\n", 2);
  ASSERT_TRUE(noise.has_value()) << noise.error();
  EXPECT_EQ(noise->size(), 2U);
}

TEST(Touchstone, AMalformedFileIsRefusedWithItsLine) {
  auto const why = [](char const *text) {
    auto const parsed = parse_touchstone(text, 2);
    return parsed.has_value() ? std::string{} : parsed.error();
  };
  EXPECT_EQ(why("# S R 75\n"), "line 1: the reference impedance is not 50 ohm");
  EXPECT_EQ(why("! c\n# Z\n"), "line 2: only S-parameters are supported");
  EXPECT_EQ(why("# S XX\n"), "line 1: the option line is not understood");
  EXPECT_EQ(why("[Version] 2.0\n"), "line 1: Touchstone 2 is not supported");
  EXPECT_EQ(why("1 0 0 1 0 1 0 0 0\n"), "line 1: data before the option line");
  EXPECT_EQ(why("# RI\n1 0 0 1 0 1 0 0 x\n"), "line 2: not a number");
  EXPECT_EQ(why("# RI\n1 0 0 1 0 1 0 0 nan\n"), "line 2: not a number");
  EXPECT_EQ(why("# dB\n1 9999999 0 1 0 1 0 0 0\n"), "line 2: not a number");
  EXPECT_EQ(why("# RI\n1 0 0\n"), "line 2: a two-port line holds 9 numbers");
  EXPECT_EQ(why("# RI\n2 0 0 1 0 1 0 0 0\n2 0 0 1 0 1 0 0 0\n"), "line 3: the frequencies are not ascending from 0");
  EXPECT_EQ(why("# RI\n"), "line 2: the file holds no data");
}

TEST(Deembed, AFullCorrectionOfALargeTraceIsTimed) {
  Settings settings;
  settings.extension.on = true;
  settings.extension.ports[0] = {.delay = 1e-10, .loss = 0.5};
  std::vector<FixtureSpec> fixtures{fixture(net_a, 1), fixture(net_b, 2, 2)};
  for(auto &one : fixtures) {
    one.points.clear();
    for(int index = 0; index < 1024; ++index) {
      one.points.push_back({.f = 0.5e9 + (index * 3.5e6), .s = net_a});
    }
  }
  auto const frame = s_frame(measured, {0, 1, 2, 3}, 10001);
  auto const run = [&frame](ExtensionSpec const &extension, std::vector<FixtureSpec> const &list) {
    constexpr int rounds = 50;
    auto const begin = std::chrono::steady_clock::now();
    for(int round = 0; round < rounds; ++round) {
      EXPECT_TRUE(apply_deembed(frame, {}, extension, list).applied);
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / rounds;
  };
  std::cout << "10001 points, four channels: extension " << run(settings.extension, {}) << " ms, two fixtures " << run({}, fixtures) << " ms, both "
            << run(settings.extension, fixtures) << " ms\n";
}

} // namespace
