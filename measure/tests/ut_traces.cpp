#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/run.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace measure_test;

// On a grid from 0 to count − 1.
std::shared_ptr<Frame const> two_channel_frame(std::vector<float> first, std::vector<float> second, std::uint64_t sequence = 1) {
  auto out = std::make_shared<Frame>();
  out->stream = "spectrum";
  out->sequence = sequence;
  out->settings_sequence = 1;
  auto const count = static_cast<std::uint32_t>(first.size());
  out->x = device::Axis{.points = device::Grid{.start = 0, .stop = static_cast<double>(count - 1), .count = count}, .unit = "Hz"};
  out->channels.push_back(device::Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(first)});
  out->channels.push_back(device::Channel{.id = "trace[2]", .unit = "dBm", .data = std::move(second)});
  return out;
}

TEST(Measure, AnAverageOfMinus10AndMinus20DbmIsMinus12Point6Dbm) {
  Processor processor{mode(TraceMode::average)};
  auto const tags = schema();
  ASSERT_TRUE(processor.process(frame({-10}), tags, 1).has_value());
  auto const result = processor.process(frame({-20}, "dBm", 2), tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], -12.596, 1e-3);
  EXPECT_EQ(result->traces.front().count, 2U);
  EXPECT_EQ(result->traces.front().sweeps, 2U);
}

TEST(Measure, ADbMicroVoltTraceAveragesInPowerAsDbmDoes) {
  Processor processor{mode(TraceMode::average)};
  auto const tags = schema();
  std::ignore = processor.process(frame({96.99F}, "dBµV"), tags, 1);
  auto const result = processor.process(frame({86.99F}, "dBµV", 2), tags, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], 96.99 - 2.596, 1e-3);
}

TEST(Measure, WattsAverageAsTheyAreAndVoltsInTheirSquare) {
  auto const tags = schema();
  Processor watts{mode(TraceMode::average)};
  std::ignore = watts.process(frame({1e-3F}, "W"), tags, 1);
  auto const in_watts = watts.process(frame({3e-3F}, "W", 2), tags, 1);
  ASSERT_TRUE(in_watts.has_value());
  EXPECT_NEAR(values_of(in_watts.value())[0], 2e-3, 1e-9);
  Processor volts{mode(TraceMode::average)};
  std::ignore = volts.process(frame({1.0F}, "V"), tags, 1);
  auto const in_volts = volts.process(frame({0.0F}, "V", 2), tags, 1);
  ASSERT_TRUE(in_volts.has_value());
  EXPECT_NEAR(values_of(in_volts.value())[0], std::sqrt(0.5), 1e-6);
}

TEST(Measure, AnAverageIsExponentialWithWeightOneOverNAfterNFrames) {
  Processor processor{mode(TraceMode::average, 2)};
  auto const tags = schema();
  std::ignore = processor.process(frame({1.0F}, "W", 1), tags, 1);
  std::ignore = processor.process(frame({3.0F}, "W", 2), tags, 1);       // mean 2
  auto const result = processor.process(frame({6.0F}, "W", 3), tags, 1); // 2 + (6 − 2) / 2
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(values_of(result.value())[0], 4.0, 1e-6);
  EXPECT_EQ(result->traces.front().count, 3U);
}

TEST(Measure, MaxHoldKeepsTheLargestAndMinHoldTheSmallestValue) {
  auto const tags = schema();
  Processor max{mode(TraceMode::max_hold)};
  Processor min{mode(TraceMode::min_hold)};
  for(auto const &[sequence, values] :
      std::vector<std::pair<std::uint64_t, std::vector<float>>>{{1, {-50, -10, -30}}, {2, {-20, -40, -35}}, {3, {-60, -15, -5}}}) {
    std::ignore = max.process(frame(values, "dBm", sequence), tags, 1);
    std::ignore = min.process(frame(values, "dBm", sequence), tags, 1);
  }
  auto const held_max = max.process(frame({-100, -100, -100}, "dBm", 4), tags, 1);
  auto const held_min = min.process(frame({0, 0, 0}, "dBm", 4), tags, 1);
  ASSERT_TRUE(held_max.has_value());
  ASSERT_TRUE(held_min.has_value());
  EXPECT_EQ(values_of(held_max.value()), (std::vector<float>{-20, -10, -5}));
  EXPECT_EQ(values_of(held_min.value()), (std::vector<float>{-60, -40, -35}));
}

TEST(Measure, AHoldRestartsWhenTheWindowTheUnitOrTheProvenanceChanges) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::max_hold)};
  std::ignore = processor.process(frame({-10, -10}, "dBm", 1, 0, 100), tags, 1);
  auto const window = processor.process(frame({-50, -50}, "dBm", 2, 0, 200), tags, 1);
  ASSERT_TRUE(window.has_value());
  EXPECT_EQ(values_of(window.value()), (std::vector<float>{-50, -50}));
  EXPECT_EQ(window->traces.front().count, 1U);
  auto const unit = processor.process(frame({40, 40}, "dBµV", 3, 0, 200), tags, 1);
  ASSERT_TRUE(unit.has_value());
  EXPECT_EQ(unit->traces.front().count, 1U);
  auto const same = processor.process(frame({30, 30}, "dBµV", 4, 0, 200), tags, 1);
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->traces.front().count, 2U);
  EXPECT_EQ(values_of(same.value()), (std::vector<float>{40, 40}));
  auto const rbw = processor.process(frame({30, 30}, "dBµV", 5, 0, 200, {{"rbw", 1000.0}}), tags, 1);
  ASSERT_TRUE(rbw.has_value());
  EXPECT_EQ(rbw->traces.front().count, 1U);
  EXPECT_EQ(values_of(rbw.value()), (std::vector<float>{30, 30}));
}

TEST(Measure, AHoldCountsMissedSweepsByTheDeviceCounterAndOtherwiseBySequence) {
  auto const tags = schema();
  Processor counter{mode(TraceMode::max_hold)};
  auto with_count = [](std::uint64_t sequence, std::uint64_t sweeps) {
    auto out = std::make_shared<Frame>(*frame({-10}, "dBm", sequence));
    out->device_sweep_count = sweeps;
    return std::shared_ptr<Frame const>(out);
  };
  std::ignore = counter.process(with_count(1, 100), tags, 1);
  auto const counted = counter.process(with_count(2, 104), tags, 1);
  ASSERT_TRUE(counted.has_value());
  EXPECT_EQ(counted->traces.front().count, 2U);
  EXPECT_EQ(counted->traces.front().sweeps, 5U);
  Processor sequence{mode(TraceMode::min_hold)};
  std::ignore = sequence.process(frame({-10}, "dBm", 1), tags, 1);
  auto const jumped = sequence.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(jumped.has_value());
  EXPECT_EQ(jumped->traces.front().count, 2U);
  EXPECT_EQ(jumped->traces.front().sweeps, 4U);
}

TEST(Measure, IncompleteFramesAndFramesOlderThanTheSettingsAreNotUsed) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::average)};
  auto partial = std::make_shared<Frame>(*frame({-10}));
  partial->complete = false;
  EXPECT_FALSE(processor.process(partial, tags, 1).has_value());
  EXPECT_FALSE(processor.process(frame({-10}), tags, 2).has_value()); // settings sequence 1 < 2
  auto const used = processor.process(frame({-10}), tags, 1);
  ASSERT_TRUE(used.has_value());
  EXPECT_EQ(used->traces.front().count, 1U);
}

TEST(Measure, ARunningSweepAddsItsPointsToAnAverageWithoutBeingCounted) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::average)};
  auto const running = [](std::vector<float> values, std::uint32_t swept, std::uint64_t sequence) {
    auto out = std::make_shared<Frame>(*frame(std::move(values), "W", sequence));
    out->complete = false;
    out->swept = swept;
    return std::shared_ptr<Frame const>(out);
  };
  std::ignore = processor.process(frame({1.0F, 1.0F}, "W", 1), tags, 1);
  for(int again = 0; again < 2; ++again) {
    auto const shown = processor.process(running({3.0F, 1.0F}, 1, 2), tags, 1);
    ASSERT_TRUE(shown.has_value());
    EXPECT_EQ(values_of(*shown), (std::vector<float>{2.0F, 1.0F}));
  }
  Processor decibels{mode(TraceMode::average)};
  auto partial = std::make_shared<Frame>(*frame({-20.0F, -50.0F}, "dBm", 2));
  partial->swept = 1;
  std::ignore = decibels.process(frame({-20.0F, -30.0F}, "dBm", 1), tags, 1);
  EXPECT_FLOAT_EQ(values_of(decibels.process(partial, tags, 1).value()).back(), -30.0F);
  auto const whole = processor.process(frame({3.0F, 3.0F}, "W", 2), tags, 1);
  ASSERT_TRUE(whole.has_value());
  EXPECT_EQ(values_of(*whole), (std::vector<float>{2.0F, 2.0F}));
  EXPECT_EQ(whole->traces.front().count, 2U);
}

TEST(Measure, TheSameFrameAgainIsNotCountedTwice) {
  auto const tags = schema();
  for(auto const held : {TraceMode::average, TraceMode::max_hold}) {
    Processor processor{mode(held)};
    std::ignore = processor.process(frame({1.0F}, "W", 1), tags, 1);
    auto const first = processor.process(frame({3.0F}, "W", 2), tags, 1);
    auto const again = processor.process(frame({3.0F}, "W", 2), tags, 1);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(values_of(*again), values_of(*first));
    EXPECT_EQ(again->traces.front().count, 2U);
  }
}

TEST(Measure, ConfigureRestartsOnlyWhenTheModeOrTheCountChanges) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::average)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), tags, 1);
  Settings with_marker = mode(TraceMode::average);
  with_marker.markers.push_back(marker("m1", MarkerKind::peak));
  processor.configure(with_marker);
  auto const kept = processor.process(frame({-10}, "dBm", 2), tags, 1);
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept->traces.front().count, 2U);
  processor.configure(mode(TraceMode::average, 5));
  auto const restarted = processor.process(frame({-10}, "dBm", 3), tags, 1);
  ASSERT_TRUE(restarted.has_value());
  EXPECT_EQ(restarted->traces.front().count, 1U);
  processor.reset();
  auto const reset = processor.process(frame({-10}, "dBm", 4), tags, 1);
  ASSERT_TRUE(reset.has_value());
  EXPECT_EQ(reset->traces.front().count, 1U);
}

TEST(Measure, AComplexTraceAveragesAsVectorsAndHoldsThePointWithItsPhase) {
  auto const tags = schema();
  Settings settings = mode(TraceMode::average);
  settings.traces[1].mode = TraceMode::max_hold;
  settings.traces[2].mode = TraceMode::min_hold;
  settings.traces[3].mode = TraceMode::clear_write;
  Processor processor{settings};
  auto complex_frame = [](std::uint64_t sequence, std::complex<float> value) {
    auto out = std::make_shared<Frame>(*frame({0}, "", sequence));
    out->channels.front().data = std::vector<std::complex<float>>{value};
    return std::shared_ptr<Frame const>(out);
  };
  std::ignore = processor.process(complex_frame(1, {0, 1}), tags, 1);
  auto const result = processor.process(complex_frame(2, {-0.5F, 0}), tags, 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->frame->channels.size(), 4U);
  auto const first = [&result](std::size_t trace) { return std::get<std::vector<std::complex<float>>>(result->frame->channels[trace].data).front(); };
  EXPECT_EQ(first(0), std::complex<float>(-0.25F, 0.5F));
  EXPECT_EQ(first(1), std::complex<float>(0, 1));
  EXPECT_EQ(first(2), std::complex<float>(-0.5F, 0));
  EXPECT_EQ(first(3), std::complex<float>(-0.5F, 0));
}

TEST(Measure, TwelveTracesOfOneChannelAreAllDelivered) {
  Settings settings;
  for(auto &trace : settings.traces) {
    trace.mode = TraceMode::clear_write;
  }
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces.size(), 12U);
  EXPECT_EQ(result->traces.back().id, 12U);
}

TEST(Measure, TheDeviceTraceModeIsNamedWhenBothTheDeviceAndLayer2Process) {
  auto const tags = schema();
  Processor processor{mode(TraceMode::max_hold)};
  auto const on_average = processor.process(frame({-10}, "dBm", 1, 0, 0, {{"trace[1].mode", std::string{"avg"}}}), tags, 1);
  ASSERT_TRUE(on_average.has_value());
  EXPECT_EQ(on_average->device_trace_mode, "average");
  auto const on_clear = processor.process(frame({-10}, "dBm", 2, 0, 0, {{"trace[1].mode", std::string{"clear"}}}), tags, 1);
  ASSERT_TRUE(on_clear.has_value());
  EXPECT_EQ(on_clear->device_trace_mode, "");
  Settings marker_settings = mode(TraceMode::clear_write);
  marker_settings.markers = {marker("m1", MarkerKind::peak)};
  Processor markers_only{std::move(marker_settings)};
  auto const plain = markers_only.process(frame({-10}, "dBm", 1, 0, 0, {{"trace[1].mode", std::string{"avg"}}}), tags, 1);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->device_trace_mode, "");
}

TEST(Measure, AProcessorKeepsUpWithALargeTraceAtFrameRate) {
  auto const tags = schema();
  Settings settings = mode(TraceMode::average);
  settings.markers = {marker("m1", MarkerKind::peak), marker("m2", MarkerKind::next_peak, "m1"), marker("m3", MarkerKind::ndb, "m1")};
  settings.traces[0].math = "-T1M1";
  Memory memory;
  Processor processor{settings};
  std::vector<float> values(10001);
  for(auto [index, value] : std::views::enumerate(values)) {
    value = static_cast<float>(-100.0 + (50.0 * std::exp(-std::pow((static_cast<double>(index) - 5000.0) / 50.0, 2))));
  }
  constexpr int frames = 50;
  std::clock_t const begin = std::clock(); // processor time: a busy machine does not count
  for(int sequence = 1; sequence <= frames; ++sequence) {
    ASSERT_TRUE(processor.process(frame(values, "dBm", static_cast<std::uint64_t>(sequence)), tags, 1, &memory).has_value());
    if(sequence == 1) {
      memory.slots[0][0] = Memory::Slot{.frame = processor.last_processed()};
    }
  }
  double const per_frame_ms = 1000.0 * static_cast<double>(std::clock() - begin) / CLOCKS_PER_SEC / frames;
  std::cout << "10001 points, average, 3 markers and the math: " << per_frame_ms << " ms per frame\n";
  // Unoptimized and with a neighbour on the same core it takes 5 to 17 ms; anything quadratic takes seconds.
  EXPECT_LT(per_frame_ms, static_cast<double>(rfbench::test_support::latency(std::chrono::milliseconds{50}).count()));
}

TEST(Measure, DataMinusMemoryInDbOnARealChannel) {
  // −10 dBm against −20 dBm is +10 dB; 2 W against 1 W is +3.01 dB; 2 V against 1 V is +6.02 dB; a plain unit keeps the plain
  // difference.
  Memory memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  memory.slots[0][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  auto const dbm = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(dbm.has_value());
  EXPECT_EQ(dbm->frame->channels.front().unit, "dB");
  EXPECT_EQ(dbm->traces[0].math_reason, "");
  auto const &dbm_values = std::get<std::vector<float>>(dbm->frame->channels.front().data);
  EXPECT_NEAR(dbm_values[0], 10.0, 1e-5);
  EXPECT_NEAR(dbm_values[1], -10.0, 1e-5);
  memory.slots[0][0] = Memory::Slot{.frame = frame({1.0F, 1.0F}, "W"), .mode = TraceMode::clear_write};
  auto const watt = processor.process(frame({2.0F, 0.5F}, "W"), schema(), 1, &memory);
  ASSERT_TRUE(watt.has_value());
  auto const &watt_values = std::get<std::vector<float>>(watt->frame->channels.front().data);
  EXPECT_NEAR(watt_values[0], 3.0103, 1e-3);
  EXPECT_NEAR(watt_values[1], -3.0103, 1e-3);
  memory.slots[0][0] = Memory::Slot{.frame = frame({1.0F, 1.0F}, "V"), .mode = TraceMode::clear_write};
  auto const volt = processor.process(frame({2.0F, 0.5F}, "V"), schema(), 1, &memory);
  ASSERT_TRUE(volt.has_value());
  auto const &volt_values = std::get<std::vector<float>>(volt->frame->channels.front().data);
  EXPECT_NEAR(volt_values[0], 6.0206, 1e-3);
  EXPECT_NEAR(volt_values[1], -6.0206, 1e-3);
  memory.slots[0][0] = Memory::Slot{.frame = frame({2.0F, 2.0F}, "counts"), .mode = TraceMode::clear_write};
  auto const plain = processor.process(frame({5.0F, 1.0F}, "counts"), schema(), 1, &memory);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->frame->channels.front().unit, "counts");
  auto const &plain_values = std::get<std::vector<float>>(plain->frame->channels.front().data);
  EXPECT_NEAR(plain_values[0], 3.0, 1e-5);
  EXPECT_NEAR(plain_values[1], -1.0, 1e-5);
}

TEST(Measure, EachTraceComparesWithItsOwnMemory) {
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F})};
  memory.slots[1][0] = Memory::Slot{.frame = frame({-40.0F, -40.0F})};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  settings.traces[1].mode = TraceMode::max_hold;
  settings.traces[1].math = "-T2M1";
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.memory = 1;
  on_memory.trace_no = 2;
  settings.markers = {on_memory};
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->frame->channels.size(), 2U);
  EXPECT_EQ(std::get<std::vector<float>>(result->frame->channels[0].data), (std::vector<float>{10.0F, -10.0F}));
  EXPECT_EQ(std::get<std::vector<float>>(result->frame->channels[1].data), (std::vector<float>{30.0F, 10.0F}));
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_NEAR(result->markers[0].y.value_or(0), -40.0, 1e-5);
}

TEST(Measure, DataOverMemoryOnAComplexChannel) {
  // (1 + 1j) / (1 + 0j) is 1 + 1j; (2 + 0j) / (1 + 1j) is 1 − 1j; the result has no unit.
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = complex_frame({{1, 0}, {1, 1}}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "/T1M1";
  Processor processor{settings};
  auto const result = processor.process(complex_frame({{1, 1}, {2, 0}}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->frame->channels.front().unit, "");
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0].real(), 1.0, 1e-6);
  EXPECT_NEAR(values[0].imag(), 1.0, 1e-6);
  EXPECT_NEAR(values[1].real(), 1.0, 1e-6);
  EXPECT_NEAR(values[1].imag(), -1.0, 1e-6);
}

TEST(Measure, AComplexTraceTakesTheFourOperationsAndAnOffset) {
  Memory memory;
  memory.slots[1][2] = Memory::Slot{.frame = complex_frame({{0, 2}, {0, 2}}), .mode = TraceMode::clear_write};
  for(auto const &[math, offset, expected] :
      {std::tuple{"-T2M3", 0.0, std::complex{4.0F, -2.0F}}, std::tuple{"+T2M3", 0.0, std::complex{4.0F, 2.0F}},
       std::tuple{"*T2M3", 0.0, std::complex{0.0F, 8.0F}}, std::tuple{"/T2M3", 20.0, std::complex{0.0F, -20.0F}},
       std::tuple{"", -20.0, std::complex{0.4F, 0.0F}}}) {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[0].math = math;
    settings.traces[0].offset = offset;
    Processor processor{settings};
    auto const result = processor.process(complex_frame({{4, 0}, {4, 0}}), schema(), 1, &memory);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[0].math_reason, "") << math;
    auto const value = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data)[1];
    EXPECT_NEAR(std::abs(value - expected), 0, 1e-5) << math << " " << value;
  }
}

TEST(Measure, ALevelTakesAnOffsetInDbButNoProduct) {
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the unit, then the math
  auto const run = [](std::string const &unit, std::string const &math, double offset) {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[0].math = math;
    settings.traces[0].offset = offset;
    settings.traces[1].mode = TraceMode::clear_write;
    Processor processor{settings};
    auto const result = processor.process(frame({2.0F, 2.0F}, unit), schema(), 1);
    return std::pair{std::get<std::vector<float>>(result->frame->channels.front().data)[0], result->traces[0].math_reason};
  };
  EXPECT_NEAR(run("dBm", "", 10).first, 12, 1e-5);
  EXPECT_NEAR(run("dBm", "-T2", 10).first, 10, 1e-5);
  EXPECT_NEAR(run("W", "", 10).first, 20, 1e-5);
  EXPECT_NEAR(run("V", "", 20).first, 20, 1e-5);
  EXPECT_NEAR(run("V", "-T2", 20).first, 20, 1e-5); // a difference is in dB
  EXPECT_EQ(run("counts", "", 10), (std::pair{2.0F, std::string{"an offset in dB needs a level"}}));
  EXPECT_EQ(run("dBm", "*T2", 10), (std::pair{2.0F, std::string{"× and ÷ need a complex trace"}}));
  EXPECT_EQ(run("dBm", "/T2", 0), (std::pair{2.0F, std::string{"× and ÷ need a complex trace"}}));
  Settings settings = mode(TraceMode::clear_write);
  EXPECT_FALSE(rfbench::measure::active(settings));
  settings.traces[0].offset = 1;
  EXPECT_TRUE(rfbench::measure::active(settings));
  for(double const outside : {-201.0, 201.0, static_cast<double>(NAN)}) {
    settings.traces[0].offset = outside;
    EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "trace 1: offset is not within -200-200");
  }
}

TEST(Measure, ATraceHasFourMemoriesWithMarkersOfTheirOwn) {
  Memory memory;
  Settings settings = mode(TraceMode::clear_write);
  for(std::uint8_t number = 1; number <= rfbench::measure::memory_limit; ++number) {
    memory.slots[0][number - 1U] = Memory::Slot{.frame = frame({-10.0F * static_cast<float>(number), -90.0F})};
    settings.markers.push_back(marker("m" + std::to_string(number), MarkerKind::peak));
    settings.markers.back().memory = number;
  }
  rfbench::measure::chain_markers(settings); // one marker per memory: each stays a peak
  settings.traces[0].math = "-T1M4";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(std::get<std::vector<float>>(result->frame->channels.front().data), (std::vector<float>{30.0F, 60.0F}));
  ASSERT_EQ(result->markers.size(), 4U);
  for(auto const &[index, readout] : std::views::enumerate(result->markers)) {
    EXPECT_EQ(readout.memory, index + 1);
    EXPECT_NEAR(readout.y.value_or(0), -10.0 * static_cast<double>(index + 1), 1e-5);
  }
  settings.markers[0].memory = 5;
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "marker m1: memory is not within 0-4");
}

TEST(Measure, TheMathReadsATouchstoneMemoryBetweenItsPoints) {
  auto const complex_frame = [](device::Axis axis, std::vector<std::complex<float>> values) {
    auto out = std::make_shared<Frame>(*frame({0}));
    out->x = std::move(axis);
    out->channels.front().unit = "";
    out->channels.front().data = std::move(values);
    return out;
  };
  auto const file = complex_frame({.points = std::vector<double>{1e9, 2e9}, .unit = "Hz"}, {{1, 0}, {0, 1}});
  file->provenance.emplace_back(rfbench::measure::touchstone_file, device::Value{true});
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = file};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "*T1M1";
  Processor processor{settings};
  auto const live = complex_frame({.points = device::Grid{.start = 1e9, .stop = 2.5e9, .count = 4}, .unit = "Hz"}, {1, 1, 1, 1});
  auto const result = processor.process(live, schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "");
  auto const &values = std::get<std::vector<std::complex<float>>>(result->frame->channels.front().data);
  EXPECT_NEAR(std::abs(values[0] - std::complex<float>{1, 0}), 0, 1e-6);
  EXPECT_NEAR(std::abs(values[1] - std::complex<float>{0.5F, 0.5F}), 0, 1e-6);
  EXPECT_NEAR(std::abs(values[2] - std::complex<float>{0, 1}), 0, 1e-6);
  EXPECT_TRUE(std::isnan(values[3].real()));
}

TEST(Measure, TheMemoryMathIsRefusedWhenTheXAxisDoesNotMatch) {
  // The memory holds three points, the frame two: the math is refused and the frame is delivered unchanged.
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "the memory's x axis does not match the frame's");
  auto const &values = std::get<std::vector<float>>(result->frame->channels.front().data);
  EXPECT_NEAR(values[0], -10.0F, 1e-6);
  EXPECT_NEAR(values[1], -30.0F, 1e-6);
}

TEST(Measure, TheMemoryMathIsRefusedWhenTheChannelsDoNotMatch) {
  // A unit change (dBm to dBµV) leaves the x axis alone; the channels differ and the math is refused.
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}, "dBµV"), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}, "dBm"), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "the units of the two traces differ");
}

TEST(Measure, ATrackingReferenceIsRefusedOnceASettingChanged) {
  // A reference stored with the generator's output on normalises only frames taken with the same settings.
  auto const with = [](std::shared_ptr<Frame const> const &taken, bool output, double gain) {
    Frame copy = *taken;
    copy.provenance = {{"generator.output", rfbench::device::Value{output}}, {"generator.gain.pga", rfbench::device::Value{gain}}};
    return std::make_shared<Frame const>(std::move(copy));
  };
  Memory memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  auto const reason = [&](std::shared_ptr<Frame const> const &live) {
    auto const result = processor.process(live, schema(), 1, &memory);
    EXPECT_TRUE(result.has_value());
    return result.has_value() ? result->traces[0].math_reason : std::string{"failed"};
  };
  memory.slots[0][0] = Memory::Slot{.frame = with(frame({-20.0F, -20.0F}), true, 10), .mode = TraceMode::clear_write};
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), true, 10)), "");
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), true, 20)), "the settings changed since the reference was stored with the output on");
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), false, 10)), "the settings changed since the reference was stored with the output on");
  // any other memory keeps comparing across a settings change
  memory.slots[0][0] = Memory::Slot{.frame = with(frame({-20.0F, -20.0F}), false, 10), .mode = TraceMode::clear_write};
  EXPECT_EQ(reason(with(frame({-10.0F, -30.0F}), false, 20)), "");
}

TEST(Measure, TheMemoryMathIsRefusedWithoutAMemory) {
  Memory const memory;
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "trace 1 has no memory 1");
}

TEST(Measure, AMarkerOnAMemoryReadsTheMemorysTrace) {
  // The memory peaks at its first point (−10 dBm at the edge, so no parabola moves it).
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = frame({-10.0F, -30.0F, -50.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.memory = 1;
  settings.markers = {on_memory};
  Processor processor{settings};
  auto const result = processor.process(frame({-30.0F, -50.0F, -10.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].memory, 1);
  EXPECT_NEAR(result->markers[0].x, 0.0, 1e-9);
  EXPECT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(result->markers[0].y.value(), -10.0, 1e-5);
  EXPECT_EQ(result->markers[0].unit, "dBm");
}

TEST(Measure, AMarkerOnAnEmptyMemoryIsNotFound) {
  Memory const memory;
  Settings settings = mode(TraceMode::clear_write);
  MarkerSpec on_memory = marker("m1", MarkerKind::peak);
  on_memory.memory = 1;
  settings.markers = {on_memory};
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_FALSE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].memory, 1);
  EXPECT_EQ(result->markers[0].warnings, std::vector<std::string>{"trace 1 has no memory 1"});
}

TEST(Measure, TwoTracesOnOneSourceDeliverClearWriteAndMaxHold) {
  // The device delivers trace[1] once, layer 2 computes both results.
  Settings settings;
  settings.traces[1].mode = TraceMode::max_hold;
  Processor processor{settings};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->frame->channels.size(), 2U); // one channel per trace, both of the source's id
  EXPECT_EQ(result->frame->channels[0].id, "trace[1]");
  EXPECT_EQ(result->frame->channels[1].id, "trace[1]");
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -30.0, 1e-6); // the clear write
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -10.0, 1e-6); // the hold
  ASSERT_EQ(result->traces.size(), 2U);
  EXPECT_EQ(result->traces[0].mode, TraceMode::clear_write);
  EXPECT_EQ(result->traces[0].count, 1U); // a clear_write trace counts 1
  EXPECT_EQ(result->traces[1].mode, TraceMode::max_hold);
  EXPECT_EQ(result->traces[1].count, 2U);
  EXPECT_EQ(result->traces[1].sweeps, 2U);
}

TEST(Measure, TheAverageCountIsPerTrace) {
  Settings settings;
  settings.traces[0].mode = TraceMode::average;
  settings.traces[0].count = 2;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::average;
  settings.traces[1].count = 10;
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-10.0F}, {-10.0F}, 1), schema(), 1);
  std::ignore = processor.process(two_channel_frame({-20.0F}, {-20.0F}, 2), schema(), 1);
  auto const result = processor.process(two_channel_frame({-40.0F}, {-40.0F}, 3), schema(), 1);
  // The weight is 1/min(count, k) after −10, −20 and −40 dBm: −15.60 dBm at count 2, −14.35 dBm at 10.
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -15.599, 1e-2);
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], -14.354, 1e-2);
  EXPECT_EQ(result->traces[0].average_count, 2U);
  EXPECT_EQ(result->traces[1].average_count, 10U);
}

TEST(Measure, ABlankTraceDeliversNoChannelAndNoEntry) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]"; // blank: its channel is appended raw
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-30}, {5}, 1), schema(), 1);
  auto const result = processor.process(two_channel_frame({-10}, {7}, 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->traces.size(), 1U);
  ASSERT_EQ(result->frame->channels.size(), 2U);
  EXPECT_EQ(result->frame->channels[1].id, "trace[2]");
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -10.0, 1e-6);
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], 7.0, 1e-6);
}

TEST(Measure, AViewTraceFreezesTheLastResultOfAnotherMode) {
  Processor processor{mode(TraceMode::average, 2)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  ASSERT_TRUE(processor.process(frame({-20}, "dBm", 2), schema(), 1).has_value());
  processor.configure(mode(TraceMode::view));
  auto const frozen = processor.process(frame({-30}, "dBm", 3), schema(), 1);
  ASSERT_TRUE(frozen.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(frozen->frame->channels[0].data)[0], -12.596, 1e-3); // the average froze
  EXPECT_EQ(frozen->traces.front().count, 2U);                                                  // the counts froze at the switch
  auto const later = processor.process(frame({-40}, "dBm", 4), schema(), 1);
  ASSERT_TRUE(later.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(later->frame->channels[0].data)[0], -12.596, 1e-3);
  EXPECT_EQ(later->traces.front().count, 2U); // they do not advance afterwards
  EXPECT_EQ(later->traces.front().sweeps, 2U);
}

TEST(Measure, AViewTraceFromTheStartFreezesTheFirstFrame) {
  Processor processor{mode(TraceMode::view)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-20}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[0].data)[0], -10.0, 1e-6);
  EXPECT_EQ(result->traces.front().count, 1U);
  EXPECT_EQ(result->traces.front().sweeps, 1U);
}

TEST(Measure, AMarkerOnTraceTwoReadsTraceTwo) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::clear_write;
  MarkerSpec on_two = marker("m1", MarkerKind::peak);
  on_two.trace_no = 2;
  settings.markers = {on_two};
  Processor processor{settings};
  auto const result = processor.process(two_channel_frame({-10, -50, -10}, {-50, -10, -50}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].channel, "trace[2]");
  EXPECT_NEAR(result->markers[0].x, 1.0, 1e-9);
  ASSERT_TRUE(result->markers[0].y.has_value());
  EXPECT_NEAR(result->markers[0].y.value(), -10.0, 1e-5);
}

TEST(Measure, AMarkerOnABlankTraceReadsTheFirstChannelWithItsSourceId) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]"; // blank
  MarkerSpec on_blank = marker("m1", MarkerKind::peak);
  on_blank.trace_no = 2;
  settings.markers = {on_blank};
  Processor processor{settings};
  auto const result = processor.process(two_channel_frame({-10, -50, -10}, {-50, -10, -50}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_EQ(result->markers[0].channel, "trace[2]"); // the raw channel no non-blank trace sources
  EXPECT_NEAR(result->markers[0].x, 1.0, 1e-9);
}

TEST(Measure, ANoiseMarkerJudgesTheModeOfTheTraceItSitsOn) {
  Settings settings;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::max_hold;
  MarkerSpec on_two = marker("m1", MarkerKind::noise);
  on_two.trace_no = 2;
  settings.markers = {on_two};
  Processor processor{settings};
  auto with_rbw = std::make_shared<Frame>(*two_channel_frame({-10, -50, -10}, {-50, -10, -50}));
  with_rbw->provenance.emplace_back("rbw", 1000.0);
  auto const result = processor.process(with_rbw, schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 1U);
  EXPECT_EQ(result->markers[0].warnings, std::vector<std::string>{"held trace"});
}

TEST(Measure, AReferenceOnAnotherChannelIsFoundWithoutDx) {
  // Same id, but another channel, so no dx and dy.
  Settings settings;
  settings.traces[1].mode = TraceMode::max_hold;
  MarkerSpec second = marker("m2", MarkerKind::peak, "", 3, "m1");
  second.trace_no = 2;
  settings.markers = {marker("m1", MarkerKind::peak), second};
  Processor processor{settings};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  auto const result = processor.process(frame({-30}, "dBm", 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->markers.size(), 2U);
  EXPECT_TRUE(result->markers[0].found);
  EXPECT_TRUE(result->markers[1].found);
  EXPECT_FALSE(result->markers[1].dx.has_value());
  EXPECT_FALSE(result->markers[1].dy.has_value());
}

TEST(Measure, ASourceThatLeftTheStreamDeliversNoChannelAndClearsTheState) {
  Settings settings;
  settings.traces[0].mode = TraceMode::max_hold;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].mode = TraceMode::average;
  Processor processor{settings};
  std::ignore = processor.process(two_channel_frame({-30}, {5}, 1), schema(), 1);
  auto const both = processor.process(two_channel_frame({-10}, {7}, 2), schema(), 1);
  ASSERT_TRUE(both.has_value());
  ASSERT_EQ(both->traces.size(), 2U);
  auto const gone = processor.process(frame({-20}, "dBm", 3), schema(), 1); // trace[2] written off: one channel only
  ASSERT_TRUE(gone.has_value());
  ASSERT_EQ(gone->traces.size(), 1U);
  EXPECT_EQ(gone->frame->channels.size(), 1U);
  auto const back = processor.process(two_channel_frame({-40}, {9}, 4), schema(), 1);
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->traces.size(), 2U);
  EXPECT_EQ(back->traces[1].count, 1U); // its state was cleared while its source was gone
}

TEST(Measure, ALastProcessedHoldsTheFrameBeforeTheTraceMath) {
  Memory memory;
  memory.slots[0][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::max_hold);
  settings.traces[0].math = "-T1M1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->frame->channels[0].unit, "dB"); // the math replaced the displayed channels
  ASSERT_TRUE(processor.last_processed() != nullptr);
  EXPECT_EQ(processor.last_processed()->channels[0].unit, "dBm");
  auto const &held = std::get<std::vector<float>>(processor.last_processed()->channels[0].data);
  EXPECT_NEAR(held[0], -10.0, 1e-6);
  EXPECT_NEAR(held[1], -30.0, 1e-6);
}

TEST(Measure, ATraceSettingThatBreaksARuleIsRefused) {
  std::vector<device::Id> const channels{"trace[1]"};
  Settings bad_source = mode(TraceMode::clear_write);
  bad_source.traces[1].source = "trace[9]";
  EXPECT_EQ(rfbench::measure::check(bad_source, channels).value_or(""), "trace 2: source is not a channel of the stream");
  Settings bad_count = mode(TraceMode::clear_write);
  bad_count.traces[0].count = 1;
  EXPECT_EQ(rfbench::measure::check(bad_count, channels).value_or(""), "trace 1: count is not within 2-10000");
  Settings bad_trace_no = mode(TraceMode::clear_write);
  MarkerSpec out_of_range = marker("m1", MarkerKind::peak);
  out_of_range.trace_no = 13;
  bad_trace_no.markers = {out_of_range};
  EXPECT_EQ(rfbench::measure::check(bad_trace_no, channels).value_or(""), "marker m1: trace_no is not within 1-12");
}

TEST(Measure, AViewTraceOnAnotherPointCountDeliversNothingAndKeepsTheFreeze) {
  // The frozen result cannot ride a frame of another point count: every channel holds x.count values.
  Processor processor{mode(TraceMode::average, 2)};
  std::ignore = processor.process(frame({-10}, "dBm", 1), schema(), 1);
  ASSERT_TRUE(processor.process(frame({-20}, "dBm", 2), schema(), 1).has_value());
  processor.configure(mode(TraceMode::view));
  auto const other = processor.process(frame({-30, -40}, "dBm", 3), schema(), 1);
  ASSERT_TRUE(other.has_value());
  EXPECT_TRUE(other->traces.empty()); // the device's frame goes through unchanged
  EXPECT_EQ(other->frame->channels.size(), 1U);
  auto const back = processor.process(frame({-50}, "dBm", 4), schema(), 1);
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->traces.size(), 1U);
  EXPECT_NEAR(std::get<std::vector<float>>(back->frame->channels[0].data)[0], -12.596, 1e-3); // the freeze kept
}

TEST(Measure, AViewTraceOnAnotherAxisDeliversNothingUntilTheAxisIsBack) {
  for(bool const from_the_start : {false, true}) {
    Processor processor{mode(from_the_start ? TraceMode::view : TraceMode::average)};
    std::ignore = processor.process(frame({-10, -10}, "dBm", 1, 100e6, 200e6), schema(), 1);
    processor.configure(mode(TraceMode::view));
    auto const retuned = processor.process(frame({-30, -40}, "dBm", 2, 400e6, 500e6), schema(), 1);
    ASSERT_TRUE(retuned.has_value());
    EXPECT_TRUE(retuned->traces.empty()) << from_the_start; // 150 MHz must not show at 450 MHz
    EXPECT_NEAR(values_of(*retuned)[0], -30.0, 1e-6);
    auto const back = processor.process(frame({-50, -50}, "dBm", 3, 100e6, 200e6), schema(), 1);
    ASSERT_TRUE(back.has_value());
    ASSERT_EQ(back->traces.size(), 1U);
    EXPECT_NEAR(values_of(*back)[0], -10.0, 1e-6);
  }
}

TEST(Measure, ANoiseMarkerUsesTheChannelItsOwnDetectorParameter) {
  // `trace[2]` carries its own `detector` parameter; the stream's stays trace[1]'s.
  device::Schema schema;
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id and tag name different things; a wrapper type adds noise
  auto choice = [&schema](std::string const &id, std::string const &tag, std::string const &value) {
    device::Parameter parameter;
    parameter.id = id;
    parameter.tag = tag;
    parameter.type = device::Type::choice;
    parameter.choices = {{.id = value, .label = value, .tag_value = value}};
    schema.parameters.push_back(std::move(parameter));
  };
  choice("detector", "spectrum.detector", "sample");
  choice("trace[2].detector", "spectrum.detector", "rms");
  device::Parameter rbw;
  rbw.id = "rbw";
  rbw.tag = "spectrum.rbw";
  rbw.type = device::Type::real;
  schema.parameters.push_back(rbw);
  auto input = std::make_shared<Frame>(*two_channel_frame({-100, -100, -100}, {-100, -100, -100}));
  input->provenance = {{"detector", "sample"}, {"trace[2].detector", "rms"}, {"rbw", 1000.0}};
  MarkerSpec noise = marker("m1", MarkerKind::noise);
  noise.x = 1;
  auto const readouts =
      rfbench::measure::evaluate_markers(*input, schema, {noise}, {rfbench::measure::MarkerPlace{.channel = 1, .mode = TraceMode::clear_write}}, 0);
  ASSERT_TRUE(readouts[0].found);
  ASSERT_TRUE(readouts[0].noise.has_value());
  EXPECT_NEAR(readouts[0].noise.value(), -130.0, 1e-2); // −100 − 10·log10(1000) + 0, the rms detector's correction
  EXPECT_EQ(readouts[0].warnings, std::vector<std::string>{"no ENBW ratio, using 1"});
}

TEST(Measure, ATraceMathSubtractsAnotherTracesChannel) {
  // T1 − T1 reads 0 dB whatever the levels are.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "-T1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->traces.size(), 2U);
  EXPECT_EQ(result->traces[1].math_reason, "");
  EXPECT_EQ(result->frame->channels[1].unit, "dB");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[1].data);
  EXPECT_NEAR(values[0], 0.0, 1e-5);
  EXPECT_NEAR(values[1], 0.0, 1e-5);
}

TEST(Measure, ATraceMathBetweenTwoChannelsKeepsItsOrder) {
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[2]";
  settings.traces[1].math = "-T1";
  Processor processor{settings};
  auto const result = processor.process(two_channel_frame({-10.0F, -30.0F}, {-15.0F, -20.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces.at(1).math_reason, "");
  auto const &values = std::get<std::vector<float>>(result->frame->channels.at(1).data);
  EXPECT_NEAR(values.at(0), -5.0, 1e-5); // T2 - T1
  EXPECT_NEAR(values.at(1), 10.0, 1e-5);
}

TEST(Measure, ATraceMathAddsInPower) {
  // T1 + T1 of −10 dBm is 10·log10(2·10^(−1)) = −6.99 dBm: a level, in the channel's unit.
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "+T1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -10.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[1].math_reason, "");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[1].data);
  EXPECT_NEAR(values[0], -6.9897, 1e-3);
  EXPECT_NEAR(values[1], -6.9897, 1e-3);
  EXPECT_EQ(result->frame->channels[1].unit, result->frame->channels[0].unit);
}

TEST(Measure, ATraceMathSumOfVoltsAndWattsKeepsTheUnit) {
  // 3 V and 3 V add in power to √18 V; 3 W and 3 W to 6 W.
  for(auto const &[unit, expected] : {std::pair{"V", std::sqrt(18.0)}, std::pair{"W", 6.0}}) {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[1].mode = TraceMode::clear_write;
    settings.traces[1].source = "trace[1]";
    settings.traces[1].math = "+T1";
    Processor processor{settings};
    auto input = frame({3.0F, 3.0F});
    auto linear = std::make_shared<Frame>(*input);
    linear->channels[0].unit = unit;
    auto const result = processor.process(linear, schema(), 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->frame->channels[1].unit, unit);
    EXPECT_NEAR(std::get<std::vector<float>>(result->frame->channels[1].data)[0], expected, 1e-5);
  }
}

TEST(Measure, ATraceMathSubtractsAMemory) {
  // The memory holds −20 dBm, the frame reads −10 dBm.
  Memory memory;
  memory.slots[1][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F}), .mode = TraceMode::clear_write};
  Settings settings = mode(TraceMode::clear_write);
  settings.traces[0].mode = TraceMode::blank;
  settings.traces[1].mode = TraceMode::clear_write;
  settings.traces[1].source = "trace[1]";
  settings.traces[1].math = "-T2M1";
  Processor processor{settings};
  auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->traces[0].math_reason, "");
  auto const &values = std::get<std::vector<float>>(result->frame->channels[0].data);
  EXPECT_NEAR(values[0], 10.0, 1e-5);
  EXPECT_NEAR(values[1], -10.0, 1e-5);
}

TEST(Measure, TheTraceMathReasonNamesWhyItDidNotApply) {
  // The frame is delivered as it was.
  {
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[0].math = "-T2"; // trace 2 is blank: it delivers no channel
    Processor processor{settings};
    auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[0].math_reason, "trace 2 delivers no channel");
  }
  {
    Memory memory;
    memory.slots[1][0] = Memory::Slot{.frame = frame({-20.0F, -20.0F, -20.0F}), .mode = TraceMode::clear_write};
    Settings settings = mode(TraceMode::clear_write);
    settings.traces[1].mode = TraceMode::clear_write;
    settings.traces[1].source = "trace[1]";
    settings.traces[1].math = "-T2M1";
    Processor processor{settings};
    auto const result = processor.process(frame({-10.0F, -30.0F}), schema(), 1, &memory);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->traces[1].math_reason, "the memory's x axis does not match the frame's");
  }
}

TEST(Measure, ASweepCounterThatStandsStillCountsFramesBySequence) {
  Processor processor{mode(TraceMode::max_hold)};
  for(std::uint64_t const sequence : {1U, 2U}) {
    auto input = std::make_shared<Frame>(*frame({-10}, "dBm", sequence));
    input->device_sweep_count = 100;
    auto const out = processor.process(input, schema(), 1);
    EXPECT_EQ(out.value().traces.front().sweeps, sequence);
  }
}

TEST(Measure, ALimitLineAndARippleTableReadTheirOwnTrace) {
  // Trace 1 follows the sweep, trace 2 holds the first one.
  Settings settings = with_limits({limit_line("L1", {{0, -30}, {1, -30}})});
  settings.limits[0].trace_no = 2;
  settings.traces[1].mode = TraceMode::max_hold;
  settings.ripple = {{.id = "R1", .name = "", .trace_no = 2, .bands = {{.f1 = 0, .f2 = 1, .max = 5}}}};
  Processor processor{std::move(settings)};
  std::ignore = processor.process(frame({-10, -20}, "dBm", 1), schema(), 1);
  auto const out = processor.process(frame({-50, -50}, "dBm", 2), schema(), 1).value();
  EXPECT_EQ(out.traces.at(1).id, 2U);
  EXPECT_FALSE(out.limits.value().lines.at(0).passed);
  EXPECT_DOUBLE_EQ(out.ripple.value().tables.at(0).bands.at(0).measured.value(), 10.0);
}

TEST(Measure, RenamingAFixtureKeepsAHold) {
  Settings settings = mode(TraceMode::max_hold);
  settings.fixtures = {{.name = "a", .points = {{.f = 1}, {.f = 2}}}};
  Processor processor{settings};
  (void)processor.process(frame({0}, "dBm", 1), schema(), 1);
  settings.fixtures[0].name = "b";
  processor.configure(settings);
  EXPECT_EQ(processor.process(frame({0}, "dBm", 2), schema(), 1).value().traces.front().count, 2U);
}

TEST(Measure, APointWithoutAValueStaysInNoAverageAndNoHold) {
  float const gap = std::numeric_limits<float>::quiet_NaN();
  for(auto const trace_mode : {TraceMode::average, TraceMode::max_hold, TraceMode::min_hold}) {
    Processor processor{mode(trace_mode, 10)};
    static_cast<void>(processor.process(frame({gap, -20}, "dBm", 1), schema(), 1));
    static_cast<void>(processor.process(frame({-30, gap}, "dBm", 2), schema(), 1));
    auto const values = values_of(processor.process(frame({-30, -20}, "dBm", 3), schema(), 1).value());
    EXPECT_NEAR(values[0], -30.0F, 1e-4);
    EXPECT_NEAR(values[1], -20.0F, 1e-4);
  }
  rfbench::measure::Hold held;
  held.add({std::numeric_limits<double>::quiet_NaN(), -20}, "average");
  held.add({-30, std::numeric_limits<double>::quiet_NaN()}, "average");
  EXPECT_NEAR(held.levels()[0], -30.0, 1e-9);
  EXPECT_NEAR(held.levels()[1], -20.0, 1e-9);

  // A missing value takes no share of the weight: the mean of -30 and -20 dBm in power.
  float const mean = -22.596F;
  Processor averaged{mode(TraceMode::average, 10)};
  static_cast<void>(averaged.process(frame({gap}, "dBm", 1), schema(), 1));
  static_cast<void>(averaged.process(frame({-30}, "dBm", 2), schema(), 1));
  EXPECT_NEAR(values_of(averaged.process(frame({-20}, "dBm", 3), schema(), 1).value())[0], mean, 1e-3);
  rfbench::measure::Hold sums;
  for(double const level : {std::numeric_limits<double>::quiet_NaN(), -30.0, -20.0}) {
    sums.add({level}, "average");
  }
  EXPECT_NEAR(sums.levels()[0], mean, 1e-3);
}

} // namespace
