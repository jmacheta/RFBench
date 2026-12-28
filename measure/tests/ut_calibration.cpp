#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <iostream>
#include <map>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/calibration.hpp"
#include "rfbench/measure/kit.hpp"

namespace {

using rfbench::device::Frame;
using rfbench::measure::Calibration;
using rfbench::measure::CalibrationInput;
using rfbench::measure::check_assignment;
using rfbench::measure::Coefficient;
using rfbench::measure::Complex;
using rfbench::measure::Corrected;
using rfbench::measure::detect_ports;
using rfbench::measure::find_throughs;
using rfbench::measure::PortStandards;
using rfbench::measure::solve_trl;
using rfbench::measure::standard_coefficient;
using rfbench::measure::StandardKind;
using rfbench::measure::ThroughStandard;
using rfbench::measure::TrlInput;
namespace device = rfbench::device;
using std::views::iota;

using Matrix = std::vector<Complex>; // n × n row-major, [j * n + i] = S_ji

// Factory coefficients of one LibreCAL at five of its frequencies.
constexpr std::array factory_hz{1e6, 100e6, 1e9, 3e9, 6e9};

Coefficient table(std::vector<Complex> values) { return {.frequencies_hz = {factory_hz.begin(), factory_hz.end()}, .values = std::move(values)}; }

struct Standards {
  Coefficient open;
  Coefficient shorted;
  Coefficient load;
};

Standards box_port1() {
  return {.open = table({{0.979262, -0.019387}, {0.918896, -0.228463}, {-0.657549, -0.594039}, {0.348911, -0.750279}, {-0.321706, -0.616223}}),
          .shorted = table({{-0.711469, 0.002429}, {-0.674151, 0.193515}, {0.588277, 0.400845}, {-0.393684, 0.494727}, {0.101545, 0.611326}}),
          .load = table({{0.064287, -0.004377}, {0.059356, -0.003384}, {0.048623, -0.044902}, {0.074461, -0.081696}, {-0.002850, -0.180124}})};
}

Standards box_port3() {
  return {.open = table({{0.978471, -0.019065}, {0.918001, -0.228304}, {-0.658440, -0.590993}, {0.326896, -0.759109}, {-0.337294, -0.611061}}),
          .shorted = table({{-0.715126, 0.002482}, {-0.677323, 0.195312}, {0.595718, 0.396530}, {-0.391832, 0.502255}, {0.130299, 0.600177}}),
          .load = table({{0.063033, -0.004228}, {0.058457, -0.002975}, {0.052138, -0.044981}, {0.064926, -0.080856}, {-0.012912, -0.192892}})};
}

// S11, S21, S12, S22; port 1 is box port 1.
Coefficient thru13() {
  return table({{0.133618, -0.008503},  {0.845682, -0.011927},  {0.845821, -0.012144}, {0.133666, -0.008427},  {0.123395, -0.015070},
                {0.784579, -0.247261},  {0.784977, -0.246801},  {0.123608, -0.015753}, {-0.031899, -0.073521}, {-0.769329, -0.177162},
                {-0.769743, -0.176428}, {-0.048854, -0.073690}, {0.085371, -0.004623}, {-0.515498, -0.496034}, {-0.517366, -0.494909},
                {0.027453, -0.061542},  {-0.082015, 0.033199},  {-0.016364, 0.618857}, {-0.014073, 0.618740},  {-0.095534, -0.106739}});
}

// Linear in real and imaginary part.
Complex value_at(Coefficient const &coefficient, double freq, std::size_t width = 1, std::size_t which = 0) {
  auto const &grid = coefficient.frequencies_hz;
  std::size_t low = 0;
  while(low + 2 < grid.size() && grid[low + 1] <= freq) {
    ++low;
  }
  double const weight = (freq - grid[low]) / (grid[low + 1] - grid[low]);
  Complex const from = coefficient.values[(low * width) + which];
  return from + (weight * (coefficient.values[((low + 1) * width) + which] - from));
}

// Different at every frequency.
struct Box {
  double turn = 1;         // radians per GHz of the tracking terms
  bool same_match = false; // a port matches alike driving and receiving, and each direction's tracking is its two ports' paths

  static Complex term(double scale, double seed, double freq) { return std::polar(scale, seed + (freq / 2e9)); }
  [[nodiscard]] static Complex directivity(std::size_t port, double freq) { return term(0.1, 1.0 + static_cast<double>(port), freq); }
  [[nodiscard]] static Complex source(std::size_t port, double freq) { return term(0.2, 2.0 + static_cast<double>(port), freq); }
  [[nodiscard]] Complex reflection(std::size_t port, double freq) const {
    return std::polar(0.7 + (0.05 * static_cast<double>(port)), -turn * freq / 1e9);
  }
  [[nodiscard]] Complex load(std::size_t from, std::size_t into, double freq) const {
    if(same_match) {
      return source(into, freq);
    }
    return term(0.15, static_cast<double>((3 * from) + into), freq);
  }
  static Complex sending(std::size_t port, double freq) { return term(0.9, static_cast<double>(port), freq); }
  [[nodiscard]] Complex tracking(std::size_t from, std::size_t into, double freq) const {
    if(same_match) {
      return sending(from, freq) * reflection(into, freq) / sending(into, freq);
    }
    return std::polar(0.5 + (0.02 * static_cast<double>(from + (2 * into))), -turn * freq / 1e9);
  }

  // For each driven port i the waves obey a = e_i + M·b and b = S·a, with M the source match of i and the load matches of the
  // others.
  [[nodiscard]] Matrix measure(Matrix const &actual, double freq) const {
    auto const ports = static_cast<std::size_t>(std::lround(std::sqrt(static_cast<double>(actual.size()))));
    Matrix out(actual.size());
    for(auto driven : iota(std::size_t{0}, ports)) {
      Matrix outgoing(ports);
      // b = S·e_i + S·M·b, by fixed-point iteration: every match is far below 1.
      for([[maybe_unused]] auto pass : iota(0, 200)) {
        Matrix next(ports);
        for(auto row : iota(std::size_t{0}, ports)) {
          next[row] = actual[(row * ports) + driven];
          for(auto column : iota(std::size_t{0}, ports)) {
            Complex const match = column == driven ? source(driven, freq) : load(driven, column, freq);
            next[row] += actual[(row * ports) + column] * match * outgoing[column];
          }
        }
        outgoing = next;
      }
      for(auto row : iota(std::size_t{0}, ports)) {
        out[(row * ports) + driven] =
            row == driven ? directivity(driven, freq) + (reflection(driven, freq) * outgoing[row]) : tracking(driven, row, freq) * outgoing[row];
      }
    }
    return out;
  }

  [[nodiscard]] Complex measure(std::size_t port, Complex gamma, double freq) const {
    return directivity(port, freq) + (reflection(port, freq) * gamma / (1.0 - (source(port, freq) * gamma)));
  }
};

// VNA ports 1..n on the given box ports; box ports 1 and 2 use the factory standards of port 1, 3 and 4 those of port 3.
CalibrationInput record(Box const &box, std::vector<double> const &freq, std::vector<unsigned> const &ecal) {
  CalibrationInput input;
  input.frequencies_hz = freq;
  for(auto port : iota(std::size_t{0}, ecal.size())) {
    Standards const &standards = ecal[port] <= 2 ? box_port1() : box_port3();
    PortStandards out{.vna_port = static_cast<unsigned>(port + 1),
                      .ecal_port = ecal[port],
                      .open = standards.open,
                      .shorted = standards.shorted,
                      .load = standards.load,
                      .raw_open = {},
                      .raw_short = {},
                      .raw_load = {}};
    for(double const frequency : freq) {
      out.raw_open.push_back(box.measure(port, value_at(out.open, frequency), frequency));
      out.raw_short.push_back(box.measure(port, value_at(out.shorted, frequency), frequency));
      out.raw_load.push_back(box.measure(port, value_at(out.load, frequency), frequency));
    }
    input.ports.push_back(std::move(out));
  }
  for(auto first : iota(std::size_t{0}, ecal.size())) {
    for(auto second : iota(first + 1, ecal.size())) {
      ThroughStandard thru{.first = static_cast<unsigned>(first + 1),
                           .second = static_cast<unsigned>(second + 1),
                           .through = thru13(),
                           .raw_s11 = {},
                           .raw_s21 = {},
                           .raw_s12 = {},
                           .raw_s22 = {}};
      bool const reversed = ecal[first] > ecal[second];
      Coefficient const through = thru13();
      for(double const frequency : freq) {
        auto const entry = [&](std::size_t which) { return value_at(through, frequency, 4, reversed ? 3 - which : which); };
        // The through alone, seen through the two ports' boxes.
        std::size_t const size = ecal.size();
        Matrix actual(size * size);
        actual[(first * size) + first] = entry(0);
        actual[(second * size) + first] = entry(1);
        actual[(first * size) + second] = entry(2);
        actual[(second * size) + second] = entry(3);
        Matrix const raw = box.measure(actual, frequency);
        thru.raw_s11.push_back(raw[(first * size) + first]);
        thru.raw_s21.push_back(raw[(second * size) + first]);
        thru.raw_s12.push_back(raw[(first * size) + second]);
        thru.raw_s22.push_back(raw[(second * size) + second]);
      }
      input.throughs.push_back(std::move(thru));
    }
  }
  return input;
}

// Asymmetric and non-reciprocal.
Matrix dut(std::size_t ports, double freq) {
  Matrix out(ports * ports);
  for(auto index : iota(std::size_t{0}, out.size())) {
    out[index] = std::polar(0.15 + (0.5 / static_cast<double>(ports + index)), static_cast<double>(index) + (freq / 7e8));
  }
  return out;
}

// Neither a coefficient frequency nor the first or last of the range.
constexpr std::array sweep_points{1e6, 37e6, 640e6, 1.7e9, 2.4e9, 5.5e9, 6e9};

std::vector<double> sweep() { return {sweep_points.begin(), sweep_points.end()}; }

void expect_round_trip(std::vector<unsigned> const &ecal) {
  Box const box;
  auto const calibration = Calibration::solve(record(box, sweep(), ecal));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  for(double const freq : sweep()) {
    Matrix const actual = dut(ecal.size(), freq);
    auto const corrected = calibration->correct_at(freq, box.measure(actual, freq));
    ASSERT_TRUE(corrected.has_value());
    for(auto index : iota(std::size_t{0}, actual.size())) {
      EXPECT_LT(std::abs((*corrected)[index] - actual[index]), 1e-9) << freq << " Hz, entry " << index;
    }
  }
}

TEST(Calibration, AOnePortSolReturnsTheActualReflection) { expect_round_trip({1}); }

TEST(Calibration, ATwoPortSoltReturnsTheActualMatrix) { expect_round_trip({1, 3}); }

TEST(Calibration, ASwappedPortPairTurnsTheThroughAround) { expect_round_trip({3, 1}); }

TEST(Calibration, FourPortsReturnTheActualMatrix) { expect_round_trip({2, 4, 1, 3}); }

void forget_throughs(CalibrationInput &input, double delay_s = 0) {
  for(auto &thru : input.throughs) {
    thru.through = standard_coefficient({.delay_s = delay_s}, StandardKind::through, input.frequencies_hz);
  }
}

Coefficient line(std::vector<double> const &freq, double delay_s) {
  Coefficient out{.frequencies_hz = freq, .values = {}};
  for(double const frequency : freq) {
    Complex const through = std::polar(0.8, -2 * std::numbers::pi * frequency * delay_s);
    out.values.insert(out.values.end(), {{0.1, 0.02}, through, through, {-0.05, 0.08}});
  }
  return out;
}

CalibrationInput record_line(Box const &box, std::vector<double> const &freq, std::vector<unsigned> const &ecal, double delay_s) {
  CalibrationInput input = record(box, freq, ecal);
  auto &thru = input.throughs.at(0);
  thru.through = line(freq, delay_s);
  bool const reversed = ecal[0] > ecal[1];
  for(auto point : iota(std::size_t{0}, freq.size())) {
    auto const entry = [&](std::size_t which) { return thru.through.values[(point * 4) + (reversed ? 3 - which : which)]; };
    Matrix const raw = box.measure({entry(0), entry(2), entry(1), entry(3)}, freq[point]);
    thru.raw_s11[point] = raw[0];
    thru.raw_s12[point] = raw[1];
    thru.raw_s21[point] = raw[2];
    thru.raw_s22[point] = raw[3];
  }
  return input;
}

std::vector<double> even_sweep(double start, std::size_t points) {
  std::vector<double> out;
  for(auto point : iota(std::size_t{0}, points)) {
    out.push_back(start + ((6e9 - start) * static_cast<double>(point) / static_cast<double>(points - 1)));
  }
  return out;
}

TEST(UnknownThrough, AReciprocalThroughIsFoundWithItsSign) {
  Box const box{.same_match = true};
  for(std::vector<unsigned> const &ecal : {std::vector<unsigned>{1, 3}, std::vector<unsigned>{3, 1}}) {
    for(double const start : {1e6, 2e9}) { // 300 ps turn by 216° up to 2 GHz
      CalibrationInput input = record_line(box, even_sweep(start, 41), ecal, 300e-12);
      Coefficient const actual = input.throughs[0].through;
      forget_throughs(input);
      auto const found = find_throughs(input);
      ASSERT_TRUE(found.has_value()) << found.error();
      ASSERT_EQ(input.throughs[0].through.frequencies_hz, actual.frequencies_hz);
      for(auto index : iota(std::size_t{0}, actual.values.size())) {
        EXPECT_LT(std::abs(input.throughs[0].through.values[index] - actual.values[index]), 1e-9) << start << " Hz, entry " << index;
      }
      auto const calibration = Calibration::solve(input);
      ASSERT_TRUE(calibration.has_value()) << calibration.error();
      Matrix const device = dut(2, 3e9);
      auto const corrected = calibration->correct_at(actual.frequencies_hz[20], box.measure(device, actual.frequencies_hz[20]));
      ASSERT_TRUE(corrected.has_value());
      for(auto index : iota(std::size_t{0}, device.size())) {
        EXPECT_LT(std::abs((*corrected)[index] - device[index]), 1e-9);
      }
    }
  }
}

TEST(UnknownThrough, ALongCableNeedsItsApproximateDelay) {
  Box const box{.same_match = true};
  CalibrationInput input = record_line(box, even_sweep(1e6, 41), {1, 3}, 1.5e-9); // 81° per point
  Coefficient const actual = input.throughs[0].through;
  forget_throughs(input);
  auto const lost = find_throughs(input);
  ASSERT_FALSE(lost.has_value());
  EXPECT_TRUE(lost.error().starts_with("through 1-2: its phase turns too far before 150975000 Hz")) << lost.error();
  forget_throughs(input, 1.3e-9);
  ASSERT_TRUE(find_throughs(input).has_value());
  for(auto index : iota(std::size_t{0}, actual.values.size())) {
    EXPECT_LT(std::abs(input.throughs[0].through.values[index] - actual.values[index]), 1e-9) << "entry " << index;
  }
}

TEST(UnknownThrough, WhatCannotBeFoundIsReported) {
  CalibrationInput const good = record_line({.same_match = true}, even_sweep(1e6, 41), {1, 3}, 300e-12);
  auto const error_of = [&](auto const &change) {
    CalibrationInput input = good;
    change(input);
    auto const found = find_throughs(input);
    return found.has_value() ? std::string{} : found.error();
  };
  EXPECT_EQ(error_of([](CalibrationInput & /*input*/) {}), "");
  EXPECT_EQ(error_of([](CalibrationInput &input) { input.throughs[0].second = 4; }), "through 1-4: a port without standards");
  EXPECT_EQ(error_of([](CalibrationInput &input) { input.throughs[0].raw_s21.pop_back(); }), "through 1-2: a raw sweep does not have 41 points");
  EXPECT_EQ(error_of([](CalibrationInput &input) { input.ports[1].raw_short = input.ports[1].raw_open; }),
            "port 2: the standards give no solution at 1000000 Hz");
  EXPECT_EQ(error_of([](CalibrationInput &input) {
              for(double &frequency : input.frequencies_hz) {
                frequency += 7e9;
              }
            }),
            "no sweep point lies inside the frequency range of the standards");
}

constexpr double trl_line_s = 60e-12; // 20° at 0.93 GHz, 160° at 7.4 GHz

TrlInput record_trl(Box const &box, std::vector<double> const &freq, double line_s) {
  TrlInput input;
  input.frequencies_hz = freq;
  input.line_delay_s = line_s;
  auto const two_port = [&](double delay_s) {
    ThroughStandard out;
    for(double const frequency : freq) {
      Complex const passed = std::polar(delay_s == 0 ? 1.0 : 0.97, -2 * std::numbers::pi * frequency * delay_s);
      Matrix const raw = box.measure({0.0, passed, passed, 0.0}, frequency);
      out.raw_s11.push_back(raw[0]);
      out.raw_s12.push_back(raw[1]);
      out.raw_s21.push_back(raw[2]);
      out.raw_s22.push_back(raw[3]);
    }
    return out;
  };
  input.through = two_port(0);
  input.line = two_port(line_s);
  input.reflect = standard_coefficient({}, StandardKind::shorted, freq);
  for(double const frequency : freq) {
    Complex const gamma = std::polar(0.9, 3.0 - (frequency / 9e9)); // not known to the calibration
    input.raw_first.push_back(box.measure(0, gamma, frequency));
    input.raw_second.push_back(box.measure(1, gamma, frequency));
  }
  return input;
}

TEST(Trl, AThroughAnUnknownReflectionAndALineGiveTheActualMatrix) {
  Box const box{.same_match = true};
  std::vector<double> const freq = even_sweep(1e6, 61);
  for(double const line_s : {trl_line_s, 200e-12}) { // the second is a half wave long at 2.5 and 5 GHz
    auto const input = solve_trl(record_trl(box, freq, line_s));
    ASSERT_TRUE(input.has_value()) << input.error();
    auto const calibration = Calibration::solve(*input);
    ASSERT_TRUE(calibration.has_value()) << calibration.error();
    double const quarter_turn = line_s * calibration->start_hz() * 360;
    EXPECT_GE(quarter_turn, 20);
    EXPECT_LE((line_s * calibration->stop_hz() * 360) - (180 * std::floor(quarter_turn / 180)), 160);
    EXPECT_GT(calibration->stop_hz() / calibration->start_hz(), 1.5);
    for(double const frequency : input->frequencies_hz) {
      Matrix const actual = dut(2, frequency);
      auto const corrected = calibration->correct_at(frequency, box.measure(actual, frequency));
      ASSERT_TRUE(corrected.has_value());
      for(auto index : iota(std::size_t{0}, actual.size())) {
        EXPECT_LT(std::abs((*corrected)[index] - actual[index]), 1e-9) << frequency << " Hz, entry " << index;
      }
    }
  }
}

TEST(Trl, WhatHasNoSolutionIsReported) {
  TrlInput const good = record_trl({.same_match = true}, even_sweep(1e6, 11), trl_line_s);
  auto const error_of = [&](auto const &change) {
    TrlInput input = good;
    change(input);
    auto const solved = solve_trl(input);
    return solved.has_value() ? std::string{} : solved.error();
  };
  EXPECT_EQ(error_of([](TrlInput & /*input*/) {}), "");
  EXPECT_EQ(error_of([](TrlInput &input) { input.line = input.through; }), "the line is nowhere 20° to 160° longer than the through");
  EXPECT_EQ(error_of([](TrlInput &input) { input.raw_second.pop_back(); }),
            "the sweeps of the through, the reflection and the line differ in their points");
  EXPECT_TRUE(error_of([](TrlInput &input) { input.through.raw_s21.assign(input.frequencies_hz.size(), 0.0); }).starts_with("the line is nowhere"));
}

Frame frame(std::vector<std::string> const &ids, std::vector<std::vector<Complex>> const &data, double start, double stop) {
  Frame out;
  out.uncalibrated = true;
  auto const count = static_cast<std::uint32_t>(data.front().size());
  out.x = device::Axis{.points = device::Grid{.start = start, .stop = stop, .count = count}, .unit = "Hz"};
  for(auto index : iota(std::size_t{0}, ids.size())) {
    std::vector<std::complex<float>> values;
    for(Complex const &value : data[index]) {
      values.emplace_back(value);
    }
    out.channels.push_back({.id = ids[index], .unit = "", .data = std::move(values)});
  }
  return out;
}

Complex value_of(Frame const &source, std::size_t channel, std::size_t point) {
  return {std::get<std::vector<std::complex<float>>>(source.channels[channel].data)[point]};
}

std::vector<std::string> two_port_ids() { return {"s11", "s21", "s12", "s22"}; }

// The raw frame and the actual values per channel.
std::pair<Frame, std::vector<std::vector<Complex>>> dut_frame(Box const &box, double start, double stop, std::size_t points) {
  std::vector<std::vector<Complex>> raw(4);
  std::vector<std::vector<Complex>> actual(4);
  std::array<std::size_t, 4> const entry{0, 2, 1, 3}; // s11, s21, s12, s22 in the row-major matrix
  for(auto point : iota(std::size_t{0}, points)) {
    double const freq = start + (static_cast<double>(point) * (stop - start) / static_cast<double>(points - 1));
    Matrix const truth = dut(2, freq);
    Matrix const read = box.measure(truth, freq);
    for(auto channel : iota(std::size_t{0}, std::size_t{4})) {
      actual[channel].push_back(truth[entry[channel]]);
      raw[channel].push_back(read[entry[channel]]);
    }
  }
  return {frame(two_port_ids(), raw, start, stop), actual};
}

// The box's terms interpolate exactly: constant magnitudes, phases linear in frequency.
std::vector<double> grid(double start, double stop, std::size_t points) {
  std::vector<double> out;
  for(auto point : iota(std::size_t{0}, points)) {
    out.push_back(start + (static_cast<double>(point) * (stop - start) / static_cast<double>(points - 1)));
  }
  return out;
}

TEST(Calibration, AFrameOnAnotherGridIsCorrectedFromInterpolatedTerms) {
  Box const box;
  auto calibration = Calibration::solve(record(box, grid(100e6, 3e9, 30), {1, 3}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  // The tables are linear between their points, so the terms solved on the 100 MHz grid are the box's own. Twice the first
  // grid, then another one: the cache follows the grid.
  for(auto const &[start, stop, points] : {std::tuple{150e6, 2.95e9, std::size_t{13}}, {150e6, 2.95e9, 13}, {300e6, 1.9e9, 7}}) {
    auto [raw, actual] = dut_frame(box, start, stop, points);
    ASSERT_EQ(calibration->apply(raw), Corrected::all);
    EXPECT_FALSE(raw.uncalibrated);
    for(auto channel : iota(std::size_t{0}, std::size_t{4})) {
      for(auto point : iota(std::size_t{0}, points)) {
        EXPECT_LT(std::abs(value_of(raw, channel, point) - actual[channel][point]), 1e-5) << channel << " " << point;
      }
    }
  }
}

TEST(Calibration, PointsOutsideTheSpanStayRawAndTheFrameUncalibrated) {
  Box const box;
  auto calibration = Calibration::solve(record(box, grid(1e9, 2e9, 11), {1, 3}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  auto [raw, actual] = dut_frame(box, 0.5e9, 2.5e9, 5);
  Frame const before = raw;
  EXPECT_EQ(calibration->apply(raw), Corrected::partly);
  EXPECT_TRUE(raw.uncalibrated);
  for(auto channel : iota(std::size_t{0}, std::size_t{4})) {
    EXPECT_EQ(value_of(raw, channel, 0), value_of(before, channel, 0));
    EXPECT_EQ(value_of(raw, channel, 4), value_of(before, channel, 4));
    EXPECT_LT(std::abs(value_of(raw, channel, 2) - actual[channel][2]), 1e-5);
  }
}

TEST(Calibration, TheSweepBeyondTheStandardsIsNotCalibrated) {
  Box const box;
  CalibrationInput input = record(box, grid(1e9, 2e9, 11), {1});
  input.frequencies_hz = grid(5e9, 7e9, 11); // the standards end at 6 GHz
  auto const calibration = Calibration::solve(input);
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  EXPECT_DOUBLE_EQ(calibration->start_hz(), 5e9);
  EXPECT_DOUBLE_EQ(calibration->stop_hz(), 6e9);
  EXPECT_FALSE(calibration->correct_at(6.2e9, Matrix{0.1}).has_value());
  input.frequencies_hz = grid(6.5e9, 7e9, 11);
  EXPECT_FALSE(Calibration::solve(input).has_value());
}

TEST(Calibration, AnUnusedPortIsLeftAlone) {
  Box const box;
  CalibrationInput input = record(box, grid(1e9, 2e9, 11), {1, 3});
  input.ports.erase(input.ports.begin()); // only VNA port 2, on box port 3
  input.throughs.clear();
  auto calibration = Calibration::solve(input);
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  EXPECT_EQ(calibration->ports(), std::vector<unsigned>{2});
  std::vector<double> const freq = grid(1.1e9, 1.9e9, 3);
  std::vector<std::vector<Complex>> raw(4, std::vector<Complex>(3, Complex{0.3, -0.2}));
  for(auto point : iota(std::size_t{0}, std::size_t{3})) {
    raw[3][point] = box.measure(1, Complex{0.4, 0.1}, freq[point]); // the port's box is the second of the record
  }
  Frame out = frame(two_port_ids(), raw, 1.1e9, 1.9e9);
  Frame const before = out;
  EXPECT_EQ(calibration->apply(out), Corrected::all);
  for(auto point : iota(std::size_t{0}, std::size_t{3})) {
    EXPECT_LT(std::abs(value_of(out, 3, point) - Complex{0.4, 0.1}), 1e-5);
    for(auto channel : iota(std::size_t{0}, std::size_t{3})) {
      EXPECT_EQ(value_of(out, channel, point), value_of(before, channel, point));
    }
  }
}

TEST(Calibration, ARawParameterBesideTheCorrectedOnesKeepsTheFrameUncalibrated) {
  Box const box;
  auto calibration = Calibration::solve(record(box, grid(1e9, 2e9, 11), {1}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  Frame alone = frame({"s11"}, {{Complex{0.3}}}, 1.5e9, 1.5e9);
  EXPECT_EQ(calibration->apply(alone), Corrected::all);
  EXPECT_FALSE(alone.uncalibrated);
  Frame beside = frame({"s11", "s21"}, {{Complex{0.3}}, {Complex{0.4}}}, 1.5e9, 1.5e9);
  EXPECT_EQ(calibration->apply(beside), Corrected::all);
  EXPECT_TRUE(beside.uncalibrated);
}

TEST(Calibration, AFrameWithoutTheNeededParameterOrFrequencyIsUnchanged) {
  Box const box;
  auto calibration = Calibration::solve(record(box, grid(1e9, 2e9, 11), {1, 3}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  Frame forward = frame({"s11", "s21"}, {{Complex{0.3}}, {Complex{0.4}}}, 1.5e9, 1.5e9);
  EXPECT_EQ(calibration->apply(forward), Corrected::missing_parameter);
  EXPECT_TRUE(forward.uncalibrated);
  EXPECT_EQ(value_of(forward, 0, 0), Complex{static_cast<float>(0.3)});

  // A power sweep: the frequency comes from the caller.
  auto [raw, actual] = dut_frame(box, 1.5e9, 1.5e9 + 1e-3, 2);
  raw.x = device::Axis{.points = device::Grid{.start = -30, .stop = -20, .count = 2}, .unit = "dBm"};
  Frame swept = raw;
  EXPECT_EQ(calibration->apply(swept), Corrected::no_frequency);
  EXPECT_EQ(calibration->apply(swept, 1.5e9), Corrected::all);
  EXPECT_LT(std::abs(value_of(swept, 1, 0) - actual[1][0]), 1e-5);
  Frame outside = raw;
  EXPECT_EQ(calibration->apply(outside, 3e9), Corrected::partly);
}

TEST(Calibration, ARotatingTermKeepsItsMagnitudeBetweenTwoPoints) {
  Box const box{.turn = 6}; // the tracking turns by 1.2 rad between two calibration points
  auto const calibration = Calibration::solve(record(box, grid(1e9, 2e9, 6), {1}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  auto const corrected = calibration->correct_at(1.1e9, Matrix{box.measure(0, Complex{0.4, 0.1}, 1.1e9)});
  ASSERT_TRUE(corrected.has_value());
  EXPECT_LT(std::abs(corrected->front() - Complex{0.4, 0.1}), 1e-3);
}

TEST(Calibration, SingularAndInconsistentInputsAreReported) {
  Box const box;
  CalibrationInput const good = record(box, sweep(), {1, 3});
  auto const error_of = [](CalibrationInput const &input) {
    auto const result = Calibration::solve(input);
    return result.has_value() ? std::string{} : result.error();
  };

  CalibrationInput input = good;
  input.ports[1].shorted = input.ports[1].open;
  input.ports[1].raw_short = input.ports[1].raw_open;
  EXPECT_EQ(error_of(input), "port 2: the standards give no solution at 1000000 Hz");

  input = good; // a port with nothing connected reads the same for every standard
  input.ports[0].raw_short = input.ports[0].raw_open;
  input.ports[0].raw_load = input.ports[0].raw_open;
  EXPECT_EQ(error_of(input), "port 1: the standards give no solution at 1000000 Hz");

  input = good; // no transmission through the through
  input.throughs[0].raw_s21.assign(sweep_points.size(), 0.0);
  EXPECT_EQ(error_of(input), "through 1-2: no solution at 1000000 Hz");

  input = good;
  input.throughs.clear();
  EXPECT_EQ(error_of(input), "no through between ports 1 and 2");

  input = good;
  input.ports[0].raw_load.pop_back();
  EXPECT_EQ(error_of(input), "port 1: a raw sweep does not have 7 points");

  input = good;
  input.ports[0].load.values.pop_back();
  EXPECT_NE(error_of(input), "");

  input = good;
  input.frequencies_hz[1] = input.frequencies_hz[0];
  EXPECT_NE(error_of(input), "");

  input = good;
  input.ports.clear();
  EXPECT_NE(error_of(input), "");
}

TEST(Calibration, APointWithoutASolutionStaysRaw) {
  Box const box;
  auto calibration = Calibration::solve(record(box, grid(1e9, 2e9, 11), {1}));
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  // A = 1 + S·(M − D)/R vanishes at M = D − R/S; a NaN reading has no solution either.
  Complex const pole = Box::directivity(0, 1e9) - (box.reflection(0, 1e9) / Box::source(0, 1e9));
  EXPECT_FALSE(calibration->correct_at(1e9, Matrix{Complex{NAN, 0}}).has_value());
  auto const near = calibration->correct_at(1e9, Matrix{pole});
  EXPECT_TRUE(!near.has_value() || std::abs(near->front()) > 1e6);
  Frame out = frame({"s11"}, {{Complex{NAN, 0}, Complex{0.2, 0}}}, 1e9, 2e9);
  EXPECT_EQ(calibration->apply(out), Corrected::partly);
  EXPECT_TRUE(out.uncalibrated);
  EXPECT_NE(value_of(out, 0, 1), Complex{static_cast<float>(0.2)});
}

using Sweep = std::vector<std::optional<Complex>>;

// Open everywhere, then box port k shorted: VNA port p sees its own box port k = box_ports[p] move by `moved`.
std::vector<Sweep> detection(std::vector<unsigned> const &box_ports, Complex moved = {-1.5, 0.2}) {
  std::vector<Sweep> out(5, Sweep(box_ports.size(), Complex{0.9, 0.0}));
  for(auto step : iota(1U, 5U)) {
    for(auto port : iota(std::size_t{0}, box_ports.size())) {
      if(box_ports[port] == step) {
        out[step][port] = Complex{0.9, 0.0} + moved;
      }
    }
  }
  return out;
}

TEST(PortDetection, EachVnaPortGetsTheBoxPortWhoseShortMovedIt) {
  auto const found = detect_ports(detection({3, 0, 1}));
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].ecal_port, 3U);
  EXPECT_FALSE(found[1].ecal_port.has_value());
  EXPECT_EQ(found[2].ecal_port, 1U);
  EXPECT_EQ(found[0].deviations.size(), 4U);
}

TEST(PortDetection, APortThatIsNotExcitedInEveryMeasurementIsUnused) {
  auto measurements = detection({1, 2});
  measurements[3][1].reset();
  auto const found = detect_ports(measurements);
  EXPECT_EQ(found[0].ecal_port, 1U);
  EXPECT_FALSE(found[1].ecal_port.has_value());
  EXPECT_TRUE(detect_ports({}).empty());
}

TEST(PortDetection, TheThresholdIsStrictAndATieGoesToTheLowestPort) {
  std::vector<Sweep> measurements(5, Sweep{Complex{0, 0}});
  measurements[2][0] = Complex{0.25, 0};
  EXPECT_FALSE(detect_ports(measurements)[0].ecal_port.has_value());
  measurements[2][0] = Complex{0, 0.2500001};
  measurements[4][0] = Complex{0.2500001, 0};
  EXPECT_EQ(detect_ports(measurements)[0].ecal_port, 2U);
}

TEST(PortDetection, TwoVnaPortsOnOneBoxPortAreRefused) {
  auto const found = detect_ports(detection({2, 2}));
  std::vector<std::optional<unsigned>> const assigned{found[0].ecal_port, found[1].ecal_port};
  EXPECT_EQ(check_assignment(assigned), "calibration module port 2 is assigned to multiple VNA ports");
  std::vector<std::optional<unsigned>> const nothing{std::nullopt, std::nullopt};
  EXPECT_EQ(check_assignment(nothing), "at least one port must be assigned");
  std::vector<std::optional<unsigned>> const good{std::nullopt, 2U, 1U};
  EXPECT_FALSE(check_assignment(good).has_value());
}

} // namespace

namespace {

using rfbench::measure::Kit;
using rfbench::measure::KitStandard;

Kit parasitic_kit() {
  return {.open = {.delay_s = 29.243e-12, .loss_ohm_s = 2.2e9, .polynomial = {50e-15, -300e-27, 22e-36, -0.15e-45}},
          .shorted = {.delay_s = 31.785e-12, .loss_ohm_s = 2.36e9, .polynomial = {2.0765e-12, -108.54e-24, 2.1705e-33, -0.01e-42}},
          .load = {.delay_s = 40e-12, .loss_ohm_s = 2.3e9, .z0_ohm = 49.8, .polynomial = {30e-12}, .resistance_ohm = 50.5},
          .through = {.delay_s = 115e-12, .loss_ohm_s = 2.5e9, .z0_ohm = 50.4}};
}

TEST(CalibrationKit, AtZeroHertzTheStandardsAreFinite) {
  for(KitStandard const &standard : {Kit{}.open, parasitic_kit().open}) {
    EXPECT_LT(std::abs(standard_coefficient(standard, StandardKind::open, {0.0}).values.at(0) - 1.0), 1e-3);
  }
}

void expect_near(Complex actual, Complex wanted, double within = 1e-12) {
  EXPECT_NEAR(actual.real(), wanted.real(), within);
  EXPECT_NEAR(actual.imag(), wanted.imag(), within);
}

Complex at_hz(KitStandard const &standard, StandardKind kind, double hertz, std::size_t which = 0) {
  return standard_coefficient(standard, kind, {hertz}).values.at(which);
}

} // namespace

TEST(Kit, TheDefaultKitIsIdeal) {
  Kit const ideal;
  expect_near(at_hz(ideal.open, StandardKind::open, 3e9), 1.0);
  expect_near(at_hz(ideal.shorted, StandardKind::shorted, 3e9), -1.0);
  expect_near(at_hz(ideal.load, StandardKind::load, 3e9), 0.0);
  for(auto const &[which, wanted] : {std::pair{0U, 0.0}, std::pair{1U, 1.0}, std::pair{2U, 1.0}, std::pair{3U, 0.0}}) {
    expect_near(at_hz(ideal.through, StandardKind::through, 3e9, which), wanted);
  }
}

TEST(Kit, AStandardHasTheHandComputedReflection) {
  // 50 fF on 50 ohm at 1 GHz: x = ωCZ = 0.015707963, Γ = (1 - x² - 2jx) / (1 + x²).
  double const phase = 2 * std::numbers::pi * 1e9 * 50e-15 * 50;
  expect_near(at_hz({.polynomial = {50e-15}}, StandardKind::open, 1e9), Complex{1 - (phase * phase), -2 * phase} / (1 + (phase * phase)));
  // 30 ps of lossless offset turn the reflection by -2·360°·1 GHz·30 ps = -21.6°.
  expect_near(at_hz({.delay_s = 30e-12}, StandardKind::open, 1e9), std::polar(1.0, -21.6 * std::numbers::pi / 180));
  // (75 - 50) / (75 + 50)
  expect_near(at_hz({.resistance_ohm = 75}, StandardKind::load, 1e9), 0.2);
  // 100 ps at 2.5 GHz is a quarter turn.
  expect_near(at_hz({.delay_s = 100e-12}, StandardKind::through, 2.5e9, 1), {0.0, -1.0});
  // Against Zin = Zc·(ZT + Zc·tanh γl) / (Zc + ZT·tanh γl), computed apart.
  Kit const kit = parasitic_kit();
  expect_near(at_hz(kit.open, StandardKind::open, 3e9), {0.36605329202057196, -0.9300169902527746});
  expect_near(at_hz(kit.shorted, StandardKind::shorted, 3e9), {-0.3567724226348168, 0.9292579976691117});
  expect_near(at_hz(kit.load, StandardKind::load, 3e9), {0.0060346392816971175, -0.006583508216940507});
}

TEST(Kit, AMeasuredStandardIsItsTable) {
  Coefficient const table_of{.frequencies_hz = {1e9, 2e9}, .values = {{0.1, 0.2}, {0.3, 0.4}}};
  auto const read = standard_coefficient({.delay_s = 1e-9, .measured = table_of}, StandardKind::load, {5e9});
  EXPECT_EQ(read.frequencies_hz, table_of.frequencies_hz);
  EXPECT_EQ(read.values, table_of.values);
}

TEST(Kit, ACalibrationWithAParasiticKitReturnsTheActualMatrix) {
  Box const box;
  Kit const kit = parasitic_kit();
  std::vector<double> const freq = sweep();
  std::size_t const ports = 2;
  CalibrationInput input;
  input.frequencies_hz = freq;
  for(auto port : iota(std::size_t{0}, ports)) {
    PortStandards out{.vna_port = static_cast<unsigned>(port + 1),
                      .ecal_port = static_cast<unsigned>(port + 1),
                      .open = standard_coefficient(kit.open, StandardKind::open, freq),
                      .shorted = standard_coefficient(kit.shorted, StandardKind::shorted, freq),
                      .load = standard_coefficient(kit.load, StandardKind::load, freq),
                      .raw_open = {},
                      .raw_short = {},
                      .raw_load = {}};
    for(auto point : iota(std::size_t{0}, freq.size())) {
      out.raw_open.push_back(box.measure(port, out.open.values[point], freq[point]));
      out.raw_short.push_back(box.measure(port, out.shorted.values[point], freq[point]));
      out.raw_load.push_back(box.measure(port, out.load.values[point], freq[point]));
    }
    input.ports.push_back(std::move(out));
  }
  ThroughStandard thru{.first = 1,
                       .second = 2,
                       .through = standard_coefficient(kit.through, StandardKind::through, freq),
                       .raw_s11 = {},
                       .raw_s21 = {},
                       .raw_s12 = {},
                       .raw_s22 = {}};
  for(auto point : iota(std::size_t{0}, freq.size())) {
    auto const &values = thru.through.values;
    std::size_t const first = 4 * point;
    Matrix const raw = box.measure({values[first], values[first + 2], values[first + 1], values[first + 3]}, freq[point]);
    thru.raw_s11.push_back(raw[0]);
    thru.raw_s12.push_back(raw[1]);
    thru.raw_s21.push_back(raw[2]);
    thru.raw_s22.push_back(raw[3]);
  }
  input.throughs.push_back(std::move(thru));
  auto calibration = Calibration::solve(input);
  ASSERT_TRUE(calibration.has_value()) << calibration.error();
  for(double const frequency : freq) {
    Matrix const actual = dut(ports, frequency);
    auto const corrected = calibration->correct_at(frequency, box.measure(actual, frequency));
    ASSERT_TRUE(corrected.has_value());
    for(auto index : iota(std::size_t{0}, actual.size())) {
      expect_near((*corrected)[index], actual[index], 1e-9);
    }
  }
}
