#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "sim_test.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/device/segments.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace {

using namespace sim_test;

class SimVna : public Sim {
protected:
  explicit SimVna(SimOptions const &options = {}) : Sim(options, &make_sim_vna) {}

  // The first frame whose settings sequence reached `sequence`.
  std::optional<Frame> frame_of(std::uint64_t sequence) {
    for(std::size_t want = 1; want < 20; ++want) {
      if(!collect_frames(want)) {
        return std::nullopt;
      }
      auto const frame = frames().back().frame;
      if(frame->settings_sequence >= sequence) {
        return *frame;
      }
    }
    return std::nullopt;
  }
};

class SimVnaCalibrated : public SimVna {
protected:
  SimVnaCalibrated() : SimVna(SimOptions{.calibrated = true}) {}
};

std::vector<std::complex<float>> const &complex_channel(Frame const &frame, std::size_t index) {
  auto const *values = std::get_if<std::vector<std::complex<float>>>(&frame.channels.at(index).data);
  if(values == nullptr) {
    ADD_FAILURE() << "channel is not complex data";
    static std::vector<std::complex<float>> const empty;
    return empty;
  }
  return *values;
}

double db_of(std::complex<float> value) { return 20.0 * std::log10(std::abs(value)); }

TEST_F(SimVna, ASimVnaHasTheLibreVnaSchemaAndTags) {
  auto const schema = recorder.last("schema");
  ASSERT_TRUE(schema.has_value());
  ASSERT_TRUE(schema->schema.has_value());
  auto tag_of = [&](std::string_view id) -> std::string {
    for(auto const &parameter : schema->schema->parameters) {
      if(parameter.id == id) {
        return parameter.tag;
      }
    }
    return "absent";
  };
  EXPECT_EQ(tag_of("sweep.start"), "spectrum.start");
  EXPECT_EQ(tag_of("sweep.points"), "spectrum.points");
  EXPECT_EQ(tag_of("if_bandwidth"), "vna.if_bandwidth");
  EXPECT_EQ(tag_of("generator.level"), "generator.level");
  EXPECT_EQ(tag_of("s_parameters.select"), "vna.parameters");
  EXPECT_EQ(tag_of("calibration.active"), "vna.calibration");
  EXPECT_EQ(tag_of("continuous"), "spectrum.continuous");
  ASSERT_EQ(schema->schema->streams.size(), 1U);
  EXPECT_EQ(schema->schema->streams[0].id, "s_parameters");
  EXPECT_EQ(schema->schema->streams[0].channels, (std::vector<Id>{"s11", "s21"}));
  EXPECT_EQ(string_value(value_of(schema->values, "calibration.active").value()), "None");
}

TEST_F(SimVna, ASimVnaFrameIsComplexLinearVsHzAndUncalibrated) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const frame = *frames()[0].frame;
  EXPECT_EQ(frame.stream, "s_parameters");
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid_of(frame).count, 501U);
  EXPECT_DOUBLE_EQ(grid_of(frame).start, 1.5e9);
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[0].id, "s11");
  EXPECT_EQ(frame.channels[1].id, "s21");
  EXPECT_EQ(frame.channels[0].unit, "");
  EXPECT_EQ(complex_channel(frame, 0).size(), 501U);
  EXPECT_TRUE(frame.uncalibrated);
  EXPECT_EQ(string_value(value_of(frame.provenance, "calibration.active").value()), "None");
  EXPECT_DOUBLE_EQ(real_value(value_of(frame.provenance, "if_bandwidth").value()), 1e3);
}

TEST_F(SimVnaCalibrated, ASimVnaWithCalibrationDeliversCalibratedFrames) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  EXPECT_FALSE(frames()[0].frame->uncalibrated);
  auto const schema = recorder.last("schema");
  ASSERT_TRUE(schema.has_value());
  EXPECT_EQ(string_value(value_of(schema->values, "calibration.active").value()), "SOLT");
}

TEST_F(SimVna, ASimVnaMeasuresABandPassFilterThatIsPassive) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const frame = *frames()[0].frame;
  auto const &s11 = complex_channel(frame, 0);
  auto const &s21 = complex_channel(frame, 1);
  std::size_t const center = 237; // 1.5 GHz + 237 * 4 MHz = 2.448 GHz, inside the pass band
  EXPECT_GT(db_of(s21[center]), -1.5);
  EXPECT_LT(db_of(s11[center]), -12.0);
  EXPECT_LT(db_of(s21[0]), -60.0); // 1.5 GHz: far below the band
  EXPECT_LT(db_of(s21[500]), -60.0);
  EXPECT_GT(db_of(s11[0]), -0.5); // out of band the filter reflects
  for(auto point : std::views::iota(std::size_t{0}, s11.size())) {
    double const power = std::norm(s11[point]) + std::norm(s21[point]);
    EXPECT_LT(power, 1.0 + 1e-3) << "point " << point; // a passive network: |S11|² + |S21|² ≤ 1 within the noise
  }
}

TEST_F(SimVna, ASimVnaWindowWriteChangesTheNextFrame) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto write =
      post_write(*runner, {{Id{"sweep.center"}, Value{2.45e9}}, {Id{"sweep.span"}, Value{400e6}}, {Id{"sweep.points"}, Value{std::int64_t{201}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "write the window"));
  EXPECT_EQ((*result)->settings_sequence, 2U);
  EXPECT_DOUBLE_EQ(real_value(value_of((*result)->changed, "sweep.start").value()), 2.25e9);
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).start, 2.25e9);
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).stop, 2.65e9);
  EXPECT_EQ(grid_of(frame.value()).count, 201U);
}

TEST_F(SimVna, ASimVnaSweepsItsSegmentsEachWithItsOwnNoise) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  Table const segments = to_table(std::vector<SweepSegment>{
      {.start_hz = 1e6, .stop_hz = 2e6, .points = 201, .if_bandwidth_hz = 50e3, .level_dbm = -40},
      {.start_hz = 2e6, .stop_hz = 3e6, .points = 101, .if_bandwidth_hz = 1e3, .level_dbm = 0},
  });
  auto write = post_write(*runner, {{Id{"sweep.type"}, Value{std::string{"segments"}}}, {Id{"sweep.segments"}, Value{segments}}});
  ASSERT_TRUE(post_ok(write.finish(), "write the segments"));
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  auto const &points = std::get<std::vector<double>>(frame->x.points);
  ASSERT_EQ(points.size(), 302U);
  EXPECT_EQ(points[201], 2e6 + 1);
  EXPECT_EQ(points.back(), 3e6);
  // the filter blocks here: S21 is noise
  auto const &through = complex_channel(*frame, 1);
  auto const largest = [&](std::size_t first, std::size_t count) {
    return db_of(std::ranges::max(std::span{through}.subspan(first, count), {}, [](auto value) { return std::abs(value); }));
  };
  EXPECT_NEAR(largest(0, 201), -85, 6);
  EXPECT_NEAR(largest(201, 101), -142, 6);
}

TEST_F(SimVna, ASimVnaPowerSweepCompressesTheGain) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto write = post_write(*runner, {{Id{"sweep.type"}, Value{std::string{"power"}}}, {Id{"sweep.points"}, Value{std::int64_t{201}}}});
  ASSERT_TRUE(post_ok(write.finish(), "write the power sweep"));
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->x.unit, "dBm");
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).start, -30);
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).stop, -10);
  auto const &through = complex_channel(*frame, 1);
  ASSERT_EQ(through.size(), 201U);
  EXPECT_NEAR(db_of(through[0]) - db_of(through[100]), 0, 0.05);   // flat up to -20 dBm
  EXPECT_NEAR(db_of(through[100]) - db_of(through[150]), 1, 0.05); // 1 dB down at -15 dBm
  EXPECT_NEAR(db_of(through[100]) - db_of(through[200]), 2, 0.05);
  auto window = post_write(*runner, {{Id{"sweep.power_start"}, Value{-5.0}}});
  auto const moved = window.finish();
  ASSERT_TRUE(post_ok(moved, "write during a power sweep"));
  EXPECT_DOUBLE_EQ(real_value(value_of((*moved)->changed, "sweep.power_stop").value()), -5); // dragged along
}

TEST_F(SimVna, ASimVnaTellsAWindowThatCollapsedAndRefusesANegativeSpanWhole) {
  auto inverted = post_write(*runner, {{Id{"sweep.start"}, Value{3e9}}, {Id{"sweep.stop"}, Value{2e9}}});
  auto const collapsed = inverted.finish();
  ASSERT_TRUE(post_ok(collapsed, "the inverted window"));
  for(auto const &result : collapsed.value().value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
    EXPECT_DOUBLE_EQ(real_value(result.value), 2e9) << result.id;
  }
  auto negative = post_write(*runner, {{Id{"sweep.start"}, Value{1e9}}, {Id{"sweep.span"}, Value{-1e6}}});
  auto const refused = negative.finish();
  ASSERT_TRUE(post_ok(refused, "the negative span"));
  for(auto const &result : refused.value().value().results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
  }
  EXPECT_DOUBLE_EQ(real_value(refused.value().value().results.front().value), 2e9);
}

TEST_F(SimVna, ASimVnaCoercesNumbersOutsideTheirRanges) {
  auto write =
      post_write(*runner, {{Id{"if_bandwidth"}, Value{1e6}}, {Id{"generator.level"}, Value{10.0}}, {Id{"sweep.points"}, Value{std::int64_t{1}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "write out of range"));
  ASSERT_EQ((*result)->results.size(), 3U);
  for(auto const &entry : (*result)->results) {
    EXPECT_EQ(entry.outcome, Outcome::coerced) << entry.id;
  }
  EXPECT_DOUBLE_EQ(real_value((*result)->results[0].value), 50e3);
  EXPECT_DOUBLE_EQ(real_value((*result)->results[1].value), 0.0);
  EXPECT_EQ(std::get<std::int64_t>((*result)->results[2].value), 2);
  auto read_only = post_write(*runner, {{Id{"calibration.active"}, Value{std::string{"SOLT"}}}});
  auto const refused = read_only.finish();
  ASSERT_TRUE(post_ok(refused, "write the calibration"));
  EXPECT_EQ((*refused)->results[0].outcome, Outcome::rejected);
}

TEST_F(SimVna, ASimVnaFullSelectionAddsS12AndS22AndChangesTheSchema) {
  runner->watch();
  auto write = post_write(*runner, {{Id{"s_parameters.select"}, Value{std::string{"full"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "select full"));
  EXPECT_TRUE((*result)->schema_changed);
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->channels.size(), 4U);
  EXPECT_EQ(frame->channels[2].id, "s12");
  EXPECT_EQ(frame->channels[3].id, "s22");
  auto const &s21 = complex_channel(*frame, 1);
  auto const &s12 = complex_channel(*frame, 2);
  EXPECT_NEAR(db_of(s21[250]), db_of(s12[250]), 0.1); // a reciprocal network
}

TEST_F(SimVna, ASimVnaStoppedSweepsOnlyWhenArmed) {
  auto write = post_write(*runner, {{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(post_ok(write.finish(), "stop"));
  runner->watch();
  clock.advance(5s);
  EXPECT_FALSE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }, 300ms));
  auto single = post_run(*runner, Id{"single_sweep"}, {});
  ASSERT_TRUE(post_ok(single.finish(), "single sweep"));
  EXPECT_TRUE(advance_until([&] { return recorder.count("frame") >= 1; }, 5000ms));
}

} // namespace
