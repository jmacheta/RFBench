// The fixtures the web UI draws measurements from: the descriptions, and one result of each shape.

#include <gtest/gtest.h>

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

namespace device = rfbench::device;
namespace measure = rfbench::measure;
using nlohmann::json;

device::Schema tags() {
  device::Schema out;
  for(auto const &[id, tag] : {std::pair{"rbw", "spectrum.rbw"}, std::pair{"enbw", "spectrum.enbw_ratio"}, std::pair{"det", "spectrum.detector"}}) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = tag;
    parameter.type = std::string{id} == "det" ? device::Type::choice : device::Type::real;
    if(parameter.type == device::Type::choice) {
      parameter.choices = {{.id = "rms", .label = "RMS", .tag_value = "rms"}};
    }
    out.parameters.push_back(std::move(parameter));
  }
  return out;
}

struct Sweep {
  double start = 0;
  double stop = 0;
  std::size_t points = 0;
  std::string x_unit;
  std::function<double(double)> level; // dB at x
  std::string channel = "trace[1]";    // "s…": complex, with the level as its magnitude
  double rbw = 0;
};

std::shared_ptr<device::Frame const> frame_of(Sweep const &sweep) {
  auto out = std::make_shared<device::Frame>();
  out->stream = "spectrum";
  out->sequence = 1;
  out->settings_sequence = 1;
  out->x = device::Axis{.points = device::Grid{.start = sweep.start, .stop = sweep.stop, .count = static_cast<std::uint32_t>(sweep.points)},
                        .unit = sweep.x_unit};
  out->provenance = {{"rbw", sweep.rbw}, {"enbw", 1.0}, {"det", std::string{"rms"}}};
  std::vector<float> values;
  std::vector<std::complex<float>> waves;
  for(std::size_t point = 0; point < sweep.points; ++point) {
    double const level = sweep.level(sweep.start + ((sweep.stop - sweep.start) * static_cast<double>(point) / static_cast<double>(sweep.points - 1)));
    values.push_back(static_cast<float>(level));
    waves.emplace_back(static_cast<float>(std::pow(10.0, level / 20)), 0.0F);
  }
  if(sweep.channel.starts_with("s")) {
    out->channels.push_back(device::Channel{.id = sweep.channel, .unit = "", .data = std::move(waves)});
  } else {
    out->channels.push_back(device::Channel{.id = sweep.channel, .unit = "dBm", .data = std::move(values)});
  }
  return out;
}

/** -100 dBm with single points at the given levels. */
std::function<double(double)> tones(std::map<double, double> spots, double half) {
  return [spots = std::move(spots), half](double at_x) {
    for(auto const &[where, level] : spots) {
      if(std::abs(at_x - where) < half) {
        return level;
      }
    }
    return -100.0;
  };
}

json result_of(std::string const &id, json fields, Sweep const &sweep) {
  measure::Settings settings;
  settings.measurement = measure::MeasurementSpec{.id = id, .fields = std::move(fields)};
  EXPECT_EQ(measure::check_measurement(*settings.measurement), std::nullopt) << id;
  measure::Processor processor{settings};
  auto const result = processor.process(frame_of(sweep), tags(), 1);
  if(!result.has_value()) {
    return {};
  }
  return rfbench::server::measure_result_json(*result).at("measure").at("measurement");
}

TEST(MethodsGolden, TheDescriptionsAreTheOnesTheWebUiDrawsFrom) {
  rfbench::conformance::expect_golden("methods.json", rfbench::server::methods_json());
}

TEST(MethodsGolden, AResultOfEveryMeasurementHasTheShapeTheWebUiReads) {
  // 99-101 MHz in 1 kHz steps: two tones 100 kHz apart and their products.
  Sweep const two{.start = 99e6,
                  .stop = 101e6,
                  .points = 2001,
                  .x_unit = "Hz",
                  .level = tones({{100e6, -20}, {100.1e6, -23}, {99.9e6, -75}, {100.2e6, -78}}, 500),
                  .rbw = 1e3};
  Sweep const wide{
      .start = 0, .stop = 1e9, .points = 1001, .x_unit = "Hz", .level = tones({{100e6, -10}, {200e6, -40}, {300e6, -60}}, 5e5), .rbw = 1e6};
  Sweep const bursts{.start = 0,
                     .stop = 1,
                     .points = 1001,
                     .x_unit = "s",
                     .level = [](double at_x) { return std::lround(at_x * 1000) % 100 >= 40 && std::lround(at_x * 1000) % 100 < 60 ? -20 : -60; },
                     .rbw = 1e3};
  Sweep const modulated{.start = 0,
                        .stop = 1,
                        .points = 1001,
                        .x_unit = "s",
                        .level = [](double at_x) { return 20 * std::log10(1 + (0.5 * std::sin(2 * std::numbers::pi * 10 * at_x))); },
                        .rbw = 1e3};
  Sweep const passband{.start = 0,
                       .stop = 1e9,
                       .points = 101,
                       .x_unit = "Hz",
                       .level = [](double at_x) { return at_x >= 300e6 && at_x <= 600e6 ? -1.0 : -40.0; },
                       .channel = "s21"};
  Sweep const cable{
      .start = 0, .stop = 1e9, .points = 101, .x_unit = "Hz", .level = [](double at_x) { return -1 - (at_x * 2e-9); }, .channel = "s11"};
  Sweep const power{.start = -30,
                    .stop = 0,
                    .points = 31,
                    .x_unit = "dBm",
                    .level = [](double at_x) { return at_x < -10 ? 10 : 10 - ((at_x + 10) / 5); },
                    .channel = "s21"};
  json const window{{"start", 99.95e6}, {"stop", 100.05e6}};
  auto const with = [&window](json more) {
    more.update(window);
    return more;
  };
  json const range{{"start", 99e6}, {"stop", 101e6}, {"level", -40}};
  json const adjacent{{"offset", 100e3}, {"bandwidth", 100e3}};
  json limited = adjacent;
  limited["limit"] = -30; // the second tone stands in the upper channel
  json results{
      {"channel_power", result_of("channel_power", with({{"limit", -10}}), two)},
      {"aclr", result_of("aclr", with({{"adjacent", json::array({adjacent})}}), two)},
      {"obw", result_of("obw", {{"limit", 200e3}}, two)},
      {"cnr", result_of("cnr", with({{"noise_offset", 500e3}, {"noise_bandwidth", 100e3}}), two)},
      {"harmonics", result_of("harmonics", {{"count", 4}}, wide)},
      {"toi", result_of("toi", json::object(), two)},
      {"peak_table", result_of("peak_table", {{"peaks", 5}}, two)},
      {"phase_noise", result_of("phase_noise", {{"offsets", {{{"offset", 10e3}, {"limit", -100}}, {{"offset", 100e3}}}}}, two)},
      {"noise_figure", result_of("noise_figure", {{"start", 99e6}, {"stop", 99.5e6}}, two)},
      {"sem", result_of("sem",
                        with({{"segments",
                               {{{"start", 60e3}, {"stop", 400e3}, {"level", -30}, {"from", "carrier"}, {"unit", "dBc"}},
                                {{"start", 400e3}, {"stop", 900e3}, {"level", -70}, {"level_stop", -90}, {"from", "carrier"}, {"unit", "abs"}}}}}),
                        two)},
      {"spurious", result_of("spurious", {{"ranges", json::array({range})}, {"peaks", 4}, {"exclude", 50e3}}, two)},
      {"filter", result_of("filter", json::object(), passband)},
      {"compression", result_of("compression", json::object(), power)},
      {"cable_loss", result_of("cable_loss", {{"length", 10}}, cable)},
      {"burst", result_of("burst", json::object(), bursts)},
      {"gate", result_of("gate", {{"gate_start", 0.04}, {"gate_stop", 0.059}}, bursts)},
      {"am", result_of("am", json::object(), modulated)},
  };
  results["refusal"] = result_of("channel_power", {{"start", 200e6}, {"stop", 201e6}}, two);
  results["bound"] = result_of("harmonics", {{"count", 5}, {"fundamental", 100e6}}, wide);
  results["failing"] = result_of("aclr", with({{"adjacent", json::array({limited})}}), two);
  EXPECT_EQ(results.size(), measure::measurement_methods().size() + 3);
  rfbench::conformance::expect_golden("results.json", results);
}

} // namespace
