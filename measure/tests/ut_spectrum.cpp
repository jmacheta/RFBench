// The spectrum of IQ: levels and frequencies of synthetic tones and noise, the restarts and the computed stream.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <random>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/spectrum.hpp"

namespace {

using namespace rfbench;
using measure::IqSpectrum;
using measure::SpectrumDetector;
using measure::SpectrumSpec;
using measure::SpectrumWindow;
using Samples = std::vector<std::complex<float>>;
using Frames = std::vector<std::shared_ptr<device::Frame const>>;

constexpr double rate = 1.024e6; // 4096 points: 250 Hz bins
constexpr double center = 100e6;

device::Schema iq_schema() {
  device::Schema schema;
  for(auto const *id : {"iq.center", "iq.sample_rate"}) {
    device::Parameter parameter{};
    parameter.id = id;
    parameter.tag = id;
    parameter.type = device::Type::real;
    schema.parameters.push_back(parameter);
  }
  device::Parameter rbw{};
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  schema.parameters.push_back(rbw);
  schema.streams.push_back(
      device::Stream{.id = "rx", .label = "RX", .kind = device::StreamKind::iq, .channels = {"rx[1]"}, .group = "", .source = ""});
  return schema;
}

// A tone of the amplitude at `offset` Hz from the center, sample n counted from `first`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the amplitude and the offset, in the order of the comment
Samples tone(double amplitude, double offset, std::size_t count, std::size_t first = 0) {
  Samples samples(count);
  for(std::size_t n = 0; n < count; ++n) {
    double const phase = 2 * std::numbers::pi * offset * static_cast<double>(first + n) / rate;
    samples[n] = std::complex<float>(std::polar(amplitude, phase));
  }
  return samples;
}

// The IQ source of a test: consecutive blocks with their sequence numbers and stream time.
struct Source {
  std::uint64_t sequence = 0;
  double time = 0;
  double tuned = center;
  double sample_rate = rate;
  std::string unit;

  device::Frame block(Samples samples) {
    device::Frame frame{};
    frame.stream = "rx";
    frame.sequence = ++sequence;
    frame.settings_sequence = 1;
    double const length = static_cast<double>(samples.size()) / sample_rate;
    frame.x =
        device::Axis{.points = device::Grid{.start = time, .stop = time + length, .count = static_cast<std::uint32_t>(samples.size())}, .unit = "s"};
    time += length;
    frame.provenance = {{"iq.center", tuned}, {"iq.sample_rate", sample_rate}, {"rbw", 1000.0}};
    frame.channels.push_back(device::Channel{.id = "rx[1]", .unit = unit, .data = std::move(samples)});
    return frame;
  }
};

std::vector<float> const &levels(device::Frame const &frame) { return std::get<std::vector<float>>(frame.channels.at(0).data); }

double frequency(device::Frame const &frame, std::size_t index) {
  auto const &grid = std::get<device::Grid>(frame.x.points);
  return grid.start + ((grid.stop - grid.start) * static_cast<double>(index) / (grid.count - 1));
}

std::size_t peak(device::Frame const &frame) { return static_cast<std::size_t>(std::ranges::max_element(levels(frame)) - levels(frame).begin()); }

template <class T> T provenance(device::Frame const &frame, std::string const &id) {
  for(auto const &[key, value] : frame.provenance) {
    if(key == id) {
      return std::get<T>(value);
    }
  }
  ADD_FAILURE() << "no " << id;
  return {};
}

Frames run(IqSpectrum &spectrum, Source &source, Samples samples) { return spectrum.add(source.block(std::move(samples)), iq_schema()); }

constexpr std::size_t one_update = std::size_t{9} * 4096; // nine FFTs reach 1/30 s at 1.024 MS/s

std::shared_ptr<device::Frame const> one(SpectrumSpec spec, Samples samples, std::string unit = "") {
  IqSpectrum spectrum{spec};
  Source source{.unit = std::move(unit)};
  auto frames = run(spectrum, source, std::move(samples));
  EXPECT_EQ(frames.size(), 1U);
  return frames.empty() ? std::make_shared<device::Frame const>() : frames.front();
}

constexpr std::array all_windows = {SpectrumWindow::rectangle, SpectrumWindow::hann, SpectrumWindow::blackman_harris, SpectrumWindow::flat_top};

TEST(IqSpectrumLevels, AToneOnABinReadsItsAmplitudeAtItsFrequencyOnItsSide) {
  for(auto const window : all_windows) {
    for(double const offset : {100e3, -100e3, 0.0}) {
      auto const frame = one({.window = window}, tone(0.1, offset, one_update));
      ASSERT_EQ(levels(*frame).size(), 4096U);
      EXPECT_NEAR(frequency(*frame, peak(*frame)), center + offset, 1.0) << static_cast<int>(window);
      EXPECT_NEAR(levels(*frame)[peak(*frame)], -20.0, 0.01) << static_cast<int>(window);
      EXPECT_EQ(frame->channels[0].unit, "dBFS");
      EXPECT_EQ(frame->stream, "rx.spectrum");
      EXPECT_EQ(frame->x.unit, "Hz");
      if(offset != 0.0) { // the image position stays empty
        auto const image = static_cast<std::size_t>(std::llround(2048 - (offset / 250)));
        EXPECT_LT(levels(*frame)[image], -80.0);
      }
    }
  }
}

TEST(IqSpectrumLevels, AToneBetweenBinsLosesTheWindowsScalloping) {
  auto const between = tone(1.0, 100e3 + 125, one_update);
  EXPECT_NEAR(levels(*one({.window = SpectrumWindow::flat_top}, between))[2448], 0.0, 0.02);
  auto const harris = one({.window = SpectrumWindow::blackman_harris}, between);
  EXPECT_NEAR(levels(*harris)[peak(*harris)], -0.83, 0.05);
  auto const rectangle = one({.window = SpectrumWindow::rectangle}, between);
  EXPECT_NEAR(levels(*rectangle)[peak(*rectangle)], -3.92, 0.05);
}

TEST(IqSpectrumLevels, VoltsAreDbmAtFiftyOhm) {
  // a complex amplitude of 0.1 V carries 0.1^2 / 100 W = -10 dBm
  auto const frame = one({.window = SpectrumWindow::flat_top}, tone(0.1, 50e3, one_update), "V");
  EXPECT_EQ(frame->channels[0].unit, "dBm");
  EXPECT_NEAR(levels(*frame)[peak(*frame)], -10.0, 0.01);
}

TEST(IqSpectrumLevels, NoiseReadsItsPowerInTheReportedRbw) {
  std::mt19937 random{1}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same noise in every run
  std::normal_distribution<float> normal{0.0F, 0.01F};
  double const power = 2 * 0.01 * 0.01;
  for(auto const window : all_windows) {
    IqSpectrum spectrum{{.window = window}};
    Source source;
    double sum = 0;
    std::size_t bins = 0;
    double rbw = 0;
    for(int update = 0; update < 10; ++update) {
      Samples noise(one_update);
      std::ranges::generate(noise, [&] { return std::complex<float>(normal(random), normal(random)); });
      for(auto const &frame : run(spectrum, source, std::move(noise))) {
        rbw = provenance<double>(*frame, "fft.rbw");
        EXPECT_EQ(provenance<double>(*frame, "fft.enbw_ratio"), 1.0);
        for(float const level : levels(*frame)) {
          sum += std::pow(10.0, level / 10.0);
          ++bins;
        }
      }
    }
    ASSERT_GT(bins, 0U);
    EXPECT_NEAR(10 * std::log10(sum / static_cast<double>(bins)), 10 * std::log10(power * rbw / rate), 0.1) << static_cast<int>(window);
  }
}

TEST(IqSpectrumSettings, TheRbwSetsTheFftSizeAndTheFrameSaysWhatRan) {
  auto const frame = one({.rbw = 1000, .window = SpectrumWindow::hann}, tone(1.0, 0, one_update));
  auto const rbw = provenance<double>(*frame, "fft.rbw");
  EXPECT_NEAR(rbw, 1000, 30);
  auto const size = provenance<std::int64_t>(*frame, "fft.size");
  EXPECT_DOUBLE_EQ(rbw, 1.5 * rate / static_cast<double>(size));
  EXPECT_EQ(levels(*frame).size(), static_cast<std::size_t>(size));
  EXPECT_EQ(provenance<std::string>(*frame, "fft.window"), "hann");
  EXPECT_EQ(provenance<std::string>(*frame, "fft.detector"), "average");
  EXPECT_GE(provenance<std::int64_t>(*frame, "fft.averages"), 1);
  EXPECT_DOUBLE_EQ(provenance<double>(*frame, "iq.center"), center);
  for(auto const &entry : frame->provenance) {
    EXPECT_NE(entry.first, "rbw") << "the device's own trace RBW does not describe this spectrum";
  }
}

TEST(IqSpectrumSettings, AnRbwOutOfReachIsClampedToTheSizeLimits) {
  IqSpectrum narrow{{.rbw = 0.001}};
  Source source;
  auto const fine = run(narrow, source, tone(1.0, 0, 65536));
  ASSERT_EQ(fine.size(), 1U);
  EXPECT_EQ(provenance<std::int64_t>(*fine[0], "fft.size"), 65536);
  auto const coarse = one({.rbw = 1e9}, tone(1.0, 0, std::size_t{64} * 534));
  EXPECT_EQ(provenance<std::int64_t>(*coarse, "fft.size"), 64);
}

TEST(IqSpectrumSettings, PeakKeepsTheLoudestFftOfTheUpdate) {
  auto samples = tone(0.001, 100e3, one_update);
  auto const loud = tone(1.0, 100e3, 4096, 4096);
  std::ranges::copy(loud, samples.begin() + 4096);
  EXPECT_NEAR(levels(*one({.detector = SpectrumDetector::peak}, samples))[2448], 0.0, 0.01);
  EXPECT_NEAR(levels(*one({}, samples))[2448], 10 * std::log10(1.0 / 9), 0.05);
}

TEST(IqSpectrumStream, BlocksSmallerAndLargerThanTheFftGiveTheSameFrames) {
  auto const all = tone(0.5, 12345, 4 * one_update);
  IqSpectrum whole{{}};
  Source first;
  auto const expected = run(whole, first, all);
  ASSERT_EQ(expected.size(), 4U);
  IqSpectrum small{{}};
  Source second;
  Frames got;
  for(std::size_t offset = 0; offset < all.size(); offset += 1000) {
    auto const length = std::min<std::size_t>(1000, all.size() - offset);
    auto const begin = all.begin() + static_cast<long>(offset);
    for(auto &frame : run(small, second, Samples(begin, begin + static_cast<long>(length)))) {
      got.push_back(std::move(frame));
    }
  }
  ASSERT_EQ(got.size(), expected.size());
  for(std::size_t index = 0; index < got.size(); ++index) {
    EXPECT_EQ(levels(*got[index]), levels(*expected[index]));
    EXPECT_EQ(got[index]->sequence, index + 1);
  }
}

TEST(IqSpectrumStream, AtMostThirtyUpdatesPerSecondOfStreamTime) {
  IqSpectrum spectrum{{.rbw = 4000}};
  Source source;
  auto const frames = run(spectrum, source, tone(1.0, 0.0, static_cast<std::size_t>(rate)));
  EXPECT_LE(frames.size(), 30U);
  EXPECT_GE(frames.size(), 27U);
}

// Half an FFT of a tone at +100 kHz, then a change, then a tone at -100 kHz: the old samples never reach a frame.
TEST(IqSpectrumStream, NoFftMixesSamplesAcrossAChange) {
  struct Change {
    char const *name;
    void (*apply)(Source &, device::Frame &);
    bool gap;
  };
  std::array<Change, 6> const changes = {{
      {.name = "gap", .apply = [](Source &, device::Frame &frame) { frame.gap = true; }, .gap = true},
      {.name = "sequence jump", .apply = [](Source &, device::Frame &frame) { ++frame.sequence; }, .gap = false},
      {.name = "settings", .apply = [](Source &, device::Frame &frame) { ++frame.settings_sequence; }, .gap = false},
      {.name = "center", .apply = [](Source &, device::Frame &frame) { frame.provenance[0].second = center + 1e6; }, .gap = false},
      {.name = "stream time", .apply = [](Source &, device::Frame &frame) { std::get<device::Grid>(frame.x.points).start += 1.0; }, .gap = false},
      {.name = "rate", .apply = [](Source &, device::Frame &frame) { frame.provenance[1].second = 2 * rate; }, .gap = false},
  }};
  for(auto const &change : changes) {
    IqSpectrum spectrum{{}};
    Source source;
    EXPECT_TRUE(run(spectrum, source, tone(1.0, 100e3, 2048)).empty());
    auto block = source.block(tone(1.0, -100e3, 2 * one_update));
    change.apply(source, block);
    auto const frames = spectrum.add(block, iq_schema());
    ASSERT_FALSE(frames.empty()) << change.name;
    double const bin = provenance<std::int64_t>(*frames[0], "fft.size") == 4096 ? 250 : 0;
    ASSERT_GT(bin, 0) << change.name;
    auto const &first = levels(*frames[0]);
    double const spacing = (frequency(*frames[0], 1) - frequency(*frames[0], 0));
    auto const old_tone = static_cast<std::size_t>(std::llround(2048 + (100e3 / spacing)));
    EXPECT_LT(first[old_tone], -80.0) << change.name;
    EXPECT_EQ(frames[0]->gap, change.gap) << change.name;
  }
}

TEST(IqSpectrumStream, DroppedBlocksRestartAndMarkTheNextFrameOnce) {
  IqSpectrum spectrum{{}};
  Source source;
  EXPECT_TRUE(run(spectrum, source, tone(1.0, 100e3, 2048)).empty());
  spectrum.drop();
  auto const frames = run(spectrum, source, tone(1.0, -100e3, 2 * one_update));
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_TRUE(frames[0]->gap);
  EXPECT_FALSE(frames[1]->gap);
  EXPECT_LT(levels(*frames[0])[2448], -80.0);
}

TEST(IqSpectrumSchema, AnIqStreamGetsAComputedTraceStreamWhenItsTuningIsTagged) {
  auto schema = iq_schema();
  measure::add_spectrum_streams(schema);
  ASSERT_EQ(schema.streams.size(), 2U);
  EXPECT_EQ(schema.streams[1].id, "rx.spectrum");
  EXPECT_EQ(schema.streams[1].source, "rx");
  EXPECT_EQ(schema.streams[1].kind, device::StreamKind::trace);
  EXPECT_EQ(schema.streams[1].channels, schema.streams[0].channels);
  EXPECT_EQ(measure::spectrum_schema(schema).parameters.front().tag, "spectrum.rbw");

  auto untagged = iq_schema();
  untagged.parameters.erase(untagged.parameters.begin());
  measure::add_spectrum_streams(untagged);
  EXPECT_EQ(untagged.streams.size(), 1U);
}

} // namespace

TEST(IqSpectrumStream, ARateChangeForgetsTheUpdateInProgress) {
  IqSpectrum spectrum{{}};
  Source source;
  auto loud = source.block(tone(1.0, 100e3, std::size_t{2} * 4096));
  loud.overload = true;
  EXPECT_TRUE(spectrum.add(loud, iq_schema()).empty());
  source.sample_rate = 2 * rate;
  auto const frames = run(spectrum, source, tone(1.0, 200e3, 3 * one_update));
  ASSERT_FALSE(frames.empty());
  EXPECT_FALSE(frames[0]->overload);
  EXPECT_NEAR(levels(*frames[0])[peak(*frames[0])], 0.0, 0.1);
}

TEST(IqSpectrumStream, AFrameStartsAtItsFirstSampleAndEndsWithItsBlock) {
  IqSpectrum spectrum{{}};
  Source source;
  auto block = source.block(tone(1.0, 100e3, 2 * one_update));
  block.time = std::chrono::system_clock::time_point{std::chrono::seconds{100}};
  auto const frames = spectrum.add(block, iq_schema());
  ASSERT_EQ(frames.size(), 2U);
  for(std::size_t const index : {0U, 1U}) {
    EXPECT_EQ(frames[index]->time, block.time);
    double const before = std::chrono::duration<double>(block.time - frames[index]->time_start).count();
    EXPECT_NEAR(before, static_cast<double>((2 - index) * one_update) / rate, 1e-8) << index;
  }
}

TEST(IqSpectrumStream, ABlockWithoutASampleRateGivesNothing) {
  IqSpectrum spectrum{{}};
  Source source;
  source.sample_rate = 0;
  EXPECT_TRUE(run(spectrum, source, tone(1.0, 0, one_update)).empty());
}
