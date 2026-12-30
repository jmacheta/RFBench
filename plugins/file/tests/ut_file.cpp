#include <fstream>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "recording_dir.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/sigmf.hpp"
#include "rfbench/plugins/file/file_device.hpp"

namespace {

using namespace rfbench::device;
using rfbench::plugins::file::FileDriver;
using Samples = std::vector<std::complex<float>>;

class SilentHost final : public Host {
public:
  void log(Level /*level*/, std::string /*message*/) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }
};

// Stops after a number of samples.
class Collector final : public Sink {
public:
  explicit Collector(std::size_t wanted) : wanted(wanted) {}
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return samples.size() >= wanted ? StopReason::pause : StopReason::none; }
  void frame(Frame frame) override {
    auto const &data = std::get<Samples>(frame.channels.at(0).data);
    samples.insert(samples.end(), data.begin(), data.end());
    frames.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    for(auto &[id, value] : values) {
      seen.emplace_back(id, std::move(value));
    }
    settings_sequence = sequence;
  }
  void schema_changed() override {}

  std::size_t wanted;
  Samples samples;
  std::vector<Frame> frames;
  Values seen;
  std::uint64_t settings_sequence = 0;
};

Samples ramp(std::size_t count) {
  Samples samples;
  for(std::size_t index = 0; index < count; ++index) {
    samples.emplace_back(static_cast<float>(index), -static_cast<float>(index));
  }
  return samples;
}

// cf32 at 1 MS/s; after 5000 of them 700 were lost and the center moved.
constexpr std::size_t two_count = 6000;
constexpr std::size_t second_start = 5000;
constexpr std::size_t lost_samples = 700;
constexpr double rate_hz = 1e6;
constexpr double first_center_hz = 1e8;
constexpr double second_center_hz = 2e8;

char const *const two_segments = R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1e6,"core:hw":"a radio"},
  "captures":[{"core:sample_start":0,"core:frequency":1e8,"core:datetime":"2026-01-02T03:04:05.000000Z"},
              {"core:sample_start":5000,"core:global_index":5700,"core:frequency":2e8}]})";

std::unique_ptr<Device> open_in(RecordingDir const &dir, std::string const &name) {
  FileDriver driver{dir.path};
  SilentHost host;
  Collector progress{0};
  auto device = driver.open("file:" + name, host, progress);
  EXPECT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  return device.has_value() ? std::move(*device) : nullptr;
}

// "" when it is not.
std::string why_refused(std::string const &global, std::string const &captures = "[]") {
  auto const parsed = parse_sigmf_meta(R"({"global":)" + global + R"(,"captures":)" + captures + "}");
  return parsed.has_value() ? std::string{} : parsed.error().message;
}

char const *const good_global = R"({"core:datatype":"cf32_le","core:sample_rate":1000})";

TEST(Sigmf, RefusesTheGlobalFieldsItCannotPlayAndSaysWhy) {
  EXPECT_EQ(why_refused(good_global), "");
  std::vector<std::pair<std::string, std::string>> const refusals{
      {R"({"core:datatype":"rf32_le","core:sample_rate":1})", "rf32_le is not supported"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":0})", "num_channels"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":33})", "num_channels"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":"2"})", "num_channels"},
      {R"({"core:datatype":"cf32_le"})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":-1})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1e-300})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:dataset":"a.bin"})", "core:dataset"}};
  for(auto const &[global, reason] : refusals) {
    EXPECT_NE(why_refused(global).find(reason), std::string::npos) << global << ": " << why_refused(global);
  }
}

TEST(Sigmf, RefusesTheCapturesItCannotPlayAndWhatIsNoMetadata) {
  std::vector<std::pair<std::string, std::string>> const refusals{{R"([{"core:sample_start":0,"core:header_bytes":4}])", "header_bytes"},
                                                                  {R"([{"core:sample_start":9},{"core:sample_start":3}])", "order"},
                                                                  {R"([{"core:sample_start":-1}])", "sample index"},
                                                                  {R"([7])", "not an object"},
                                                                  {R"([{"core:sample_start":0,"rfbench:sample_rate":-1}])", "sample rate"}};
  for(auto const &[captures, reason] : refusals) {
    EXPECT_NE(why_refused(good_global, captures).find(reason), std::string::npos) << captures;
  }
  constexpr std::size_t far_too_deep = 100000;
  for(auto const &text : {std::string{"{"}, std::string{"[1]"}, std::string(far_too_deep, '[')}) {
    EXPECT_FALSE(parse_sigmf_meta(text).has_value()) << text.substr(0, 8);
  }
}

TEST(Sigmf, SamplesBeforeTheFirstCaptureKeepTheTimeOfTheRest) {
  auto const meta =
      parse_sigmf_meta(R"({"global":)" + std::string{good_global} + R"(,"captures":[{"core:sample_start":100},{"core:sample_start":200}]})");
  ASSERT_TRUE(meta.has_value());
  EXPECT_EQ(meta->captures.at(0).sample_start, 0U);
  EXPECT_EQ(meta->captures.at(0).global_index, 0U);
  EXPECT_EQ(meta->captures.at(1).global_index, 200U);
}

TEST(Sigmf, ANameStaysInItsDirectory) {
  EXPECT_TRUE(is_safe_file_name("sim-1_20260101-120000"));
  EXPECT_TRUE(is_safe_file_name("my capture (2)"));
  for(char const *name : {"", ".", "..", "../x", "a/b", "a\\b", "C:x", "a\nb", ".hidden", "\xff", "a\"b"}) {
    EXPECT_FALSE(is_safe_file_name(name)) << name;
  }
  EXPECT_EQ(recording_address("a?b=1&c%"), "file:a%3Fb%3D1%26c%25");
  EXPECT_EQ(parse_address(recording_address("a?b=1&c%"))->locator, "a?b=1&c%");
}

TEST(Sigmf, TheListTakesUtf8NamesAndPassesOverOthers) {
  RecordingDir const dir;
  std::string const name = "\xC5\xBC\xC3\xB3\xC5\x82_1";
  for(auto const extension : {sigmf_meta_extension, sigmf_data_extension}) {
    std::ofstream{recording_path(dir.path, name, extension), std::ios::binary} << R"({"global":{"core:datatype":"cu8","core:sample_rate":1000}})";
  }
#ifndef _WIN32 // a name there is UTF-16 and always converts
  std::ofstream{dir.path / "\xff.sigmf-meta"} << "{}";
#endif
  EXPECT_EQ(list_recordings(dir.path), std::vector{name});
  EXPECT_TRUE(read_recording(dir.path, name).has_value());
}

// 0 or 1.
void expect_settings_of(Frame const &frame, std::uint32_t segment) {
  EXPECT_EQ(as_number(*find_value(frame.provenance, "iq.center")), first_center_hz + (segment * (second_center_hz - first_center_hz)));
  EXPECT_EQ(frame.settings_sequence, segment + 1);
}

// The gap, the stream time over the loss, and each segment's settings.
void expect_two_segments(std::vector<Frame> const &frames) {
  double const loss_s = static_cast<double>(lost_samples) / rate_hz;
  std::size_t index = 0;
  double next_x = 0;
  for(Frame const &frame : frames) {
    auto const &grid = std::get<Grid>(frame.x.points);
    auto const segment = static_cast<std::uint32_t>(index >= second_start);
    EXPECT_EQ(frame.gap, index == second_start) << index;
    EXPECT_NEAR(grid.start, (static_cast<double>(index) / rate_hz) + (segment * loss_s), 1e-9);
    EXPECT_NEAR(next_x + (static_cast<double>(index == second_start) * loss_s), grid.start, 1e-9);
    expect_settings_of(frame, segment);
    next_x = grid.stop;
    index += grid.count;
  }
}

TEST(FileDevice, PlaysTheSamplesWithTheGapAndTheSettingsOfEachSegment) {
  RecordingDir const dir;
  Samples const written = ramp(two_count);
  dir.write("two", two_segments, bytes_of(written));
  auto const device = open_in(dir, "two");
  ASSERT_NE(device, nullptr);
  Collector sink{written.size()};
  ASSERT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(sink.samples, written);
  expect_two_segments(sink.frames);
  EXPECT_EQ(as_number(*find_value(sink.seen, "iq.center")), second_center_hz);
}

TEST(FileDevice, ScalesTheIntegerFormatsToFullScale) {
  constexpr std::uint8_t half_of_full = 128 + 64; // cu8 is unsigned around 128
  RecordingDir const dir;
  auto const meta = [](std::string const &type) { return R"({"global":{"core:datatype":")" + type + R"(","core:sample_rate":1000}})"; };
  dir.write("i16", meta("ci16_le"), bytes_of(std::vector<std::int16_t>{16384, -32768}));
  dir.write("i8", meta("ci8"), bytes_of(std::vector<std::int8_t>{64, -128}));
  dir.write("u8", meta("cu8"), bytes_of(std::vector<std::uint8_t>{half_of_full, 0}));
  for(char const *name : {"i16", "i8", "u8"}) {
    auto const device = open_in(dir, name);
    ASSERT_NE(device, nullptr);
    Collector sink{1};
    ASSERT_TRUE(device->acquire(sink).has_value());
    ASSERT_EQ(sink.samples.size(), 1U) << name;
    EXPECT_EQ(sink.samples[0], (std::complex<float>{0.5F, -1.0F})) << name;
  }
}

TEST(FileDevice, SeeksStopsAtTheEndWithoutLoopAndPlaysAgainOnRun) {
  RecordingDir const dir;
  Samples const written = ramp(two_count);
  dir.write("two", two_segments, bytes_of(written));
  auto const device = open_in(dir, "two");
  ASSERT_NE(device, nullptr);
  Collector progress{0};
  constexpr std::size_t seek_to = 5500;
  constexpr std::size_t more_than_the_file = 100000;
  constexpr double past_the_end_s = 99.0;
  auto report = device->write({{"loop", Value{false}}, {"position", Value{static_cast<double>(seek_to) / rate_hz}}}, progress);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_EQ(report->settings_sequence, 2U); // the second segment's center
  Collector sink{more_than_the_file};
  ASSERT_TRUE(device->acquire(sink).has_value()); // returns at the end
  ASSERT_EQ(sink.samples.size(), two_count - seek_to);
  EXPECT_EQ(sink.samples.front(), written[seek_to]);
  EXPECT_TRUE(sink.frames.front().gap) << "after a seek";
  EXPECT_TRUE(same_value(*find_value(sink.seen, "continuous"), Value{false}));

  report = device->write({{"continuous", Value{true}}, {"position", Value{past_the_end_s}}}, progress);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.at(1).outcome, Outcome::coerced);
  EXPECT_NEAR(as_number(report->results.at(1).value).value_or(0), static_cast<double>(two_count) / rate_hz, 1e-9);
  report = device->write({{"continuous", Value{true}}}, progress);
  Collector again{10};
  ASSERT_TRUE(device->acquire(again).has_value());
  EXPECT_EQ(again.samples.front(), written[0]);

  report = device->write({{"position", Value{past_the_end_s}}, {"continuous", Value{true}}}, progress);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.at(0).outcome, Outcome::coerced) << "Run at the end moved it to the start";
  EXPECT_EQ(as_number(report->results.at(0).value), 0.0);
}

TEST(FileDevice, ASingleSweepAtTheEndRunsAtTheRateOfTheFirstSegment) {
  RecordingDir const dir;
  constexpr std::size_t count = 3000;
  dir.write("rates", R"({"global":{"core:datatype":"cf32_le","core:sample_rate":10000},"captures":[
      {"core:sample_start":0,"core:frequency":1e6},{"core:sample_start":2000,"core:frequency":1e6,"rfbench:sample_rate":1000000}]})",
            bytes_of(ramp(count)));
  auto const device = open_in(dir, "rates");
  ASSERT_NE(device, nullptr);
  Collector progress{0};
  ASSERT_TRUE(device->write({{"continuous", Value{false}}, {"position", Value{99.0}}}, progress).has_value());
  ASSERT_TRUE(device->run("single_sweep", {}, progress).has_value());
  constexpr std::size_t expected = 1000; // a tenth of a second at 10 kS/s
  Collector sink{10 * expected};
  ASSERT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(sink.samples.size(), expected);
}

void expect_a_gap_at_every(std::size_t length, std::vector<Frame> const &frames) {
  std::size_t index = 0;
  for(Frame const &frame : frames) {
    EXPECT_EQ(frame.gap, index != 0 && index % length == 0) << index;
    index += std::get<Grid>(frame.x.points).count;
  }
}

TEST(FileDevice, ASingleSweepPlaysATenthOfASecondAndLoopStartsOver) {
  constexpr std::size_t short_count = 3000;
  constexpr std::size_t tenth_of_a_second = 10000; // at the recording's 100 kS/s
  constexpr std::size_t far_more = 1000000;
  RecordingDir const dir;
  dir.write("short", R"({"global":{"core:datatype":"cf32_le","core:sample_rate":100000}})", bytes_of(ramp(short_count)));
  auto const device = open_in(dir, "short");
  ASSERT_NE(device, nullptr);
  Collector progress{0};
  ASSERT_TRUE(device->write({{"continuous", Value{false}}}, progress).has_value());
  Collector idle{1};
  ASSERT_TRUE(device->acquire(idle).has_value());
  EXPECT_TRUE(idle.samples.empty());
  ASSERT_TRUE(device->run("single_sweep", {}, progress).has_value());
  Collector sink{far_more};
  auto const began = std::chrono::steady_clock::now();
  ASSERT_TRUE(device->acquire(sink).has_value());
  // Real time: the last block is delivered once the earlier ones have played.
  EXPECT_GE(std::chrono::steady_clock::now() - began, std::chrono::milliseconds{80});
  EXPECT_EQ(sink.samples.size(), tenth_of_a_second); // the samples looped
  EXPECT_EQ(sink.samples[short_count], sink.samples[0]);
  expect_a_gap_at_every(short_count, sink.frames);
}

TEST(FileDevice, ACutOffOrDamagedRecordingOpensWithWhatIsThereOrSaysWhy) {
  RecordingDir const dir;
  dir.write("cut", two_segments, bytes_of(ramp(100)) + "xyz"); // the second capture starts past the end, and a half sample
  auto const device = open_in(dir, "cut");
  ASSERT_NE(device, nullptr);
  Collector progress{0};
  auto const length = device->read({"recording.length"}, progress);
  ASSERT_TRUE(length.has_value());
  EXPECT_NEAR(as_number(length->front().second).value_or(0), 100e-6, 1e-12);
  dir.write("empty", two_segments, "");
  dir.write("junk", "not json", "12345678");
  FileDriver driver{dir.path};
  SilentHost host;
  EXPECT_NE(driver.open("file:empty", host, progress).error().message.find("no samples"), std::string::npos);
  EXPECT_NE(driver.open("file:junk", host, progress).error().message.find("junk"), std::string::npos);
  EXPECT_FALSE(driver.open("file:absent", host, progress).has_value());
  EXPECT_FALSE(driver.open("file:../cut", host, progress).has_value());
}

char const *const two_channels = R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1e6,"core:num_channels":2,
  "rfbench:channels":[{"label":"RX1 LNAW"},{"label":"RX2 LNAL"}]},"captures":[{"core:sample_start":0}]})";

// `count` instants; the second channel is the first negated.
Samples two_ramps(std::size_t count) {
  Samples samples;
  for(Samples const one = ramp(count); auto const sample : one) {
    samples.push_back(sample);
    samples.push_back(-sample);
  }
  return samples;
}

// One vector per channel.
std::vector<Samples> played_channels(Device &device, std::size_t instants) {
  Collector sink{instants};
  EXPECT_TRUE(device.acquire(sink).has_value());
  std::vector<Samples> channels(sink.frames.empty() ? 0 : sink.frames.front().channels.size());
  for(Frame const &frame : sink.frames) {
    for(std::size_t index = 0; index < channels.size(); ++index) {
      auto const &data = std::get<Samples>(frame.channels.at(index).data);
      channels[index].insert(channels[index].end(), data.begin(), data.end());
    }
  }
  return channels;
}

TEST(FileDevice, PlaysTheChannelsOfARecordingAsTheReceiverChoiceSays) {
  RecordingDir const dir;
  dir.write("two", two_channels, bytes_of(two_ramps(second_start)));
  auto const device = open_in(dir, "two");
  ASSERT_NE(device, nullptr);
  auto schema = device->schema();
  EXPECT_EQ(schema.streams.at(0).channels, (std::vector<Id>{"rx[1]", "rx[2]"}));
  EXPECT_EQ(schema.streams.at(0).channel_labels, (std::vector<std::string>{"RX1 LNAW", "RX2 LNAL"}));
  auto const *const receiver = find_parameter(schema.parameters, "receiver");
  ASSERT_NE(receiver, nullptr);
  EXPECT_EQ(receiver->choices.size(), 3U);
  EXPECT_EQ(receiver->choices.back().label, "RX1 + RX2");

  Collector progress{0};
  auto channels = played_channels(*device, 4096);
  ASSERT_EQ(channels.size(), 2U);
  EXPECT_EQ(channels[0].at(100), (std::complex<float>{100, -100}));
  EXPECT_EQ(channels[1].at(100), (std::complex<float>{-100, 100}));

  auto const report = device->write({{"receiver", Value{std::string{"rx2"}}}, {"position", Value{0.0}}}, progress);
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  schema = device->schema();
  EXPECT_EQ(schema.streams.at(0).channels, std::vector<Id>{"rx[1]"});
  EXPECT_EQ(schema.streams.at(0).channel_labels, std::vector<std::string>{"RX2 LNAL"});
  channels = played_channels(*device, 4096);
  ASSERT_EQ(channels.size(), 1U);
  EXPECT_EQ(channels[0].at(100), (std::complex<float>{-100, 100}));
}

TEST(Sigmf, ADataFileOfTheWrongLengthForItsChannelsIsRefusedUnlessTheRecordingWasCutOff) {
  RecordingDir const dir;
  std::string const data = bytes_of(two_ramps(10)) + std::string(8, '\0'); // half an instant too much
  dir.write("two", two_channels, data);
  auto const refused = read_recording(dir.path, "two");
  ASSERT_FALSE(refused.has_value());
  EXPECT_NE(refused.error().message.find("whole samples of 2 channels"), std::string::npos);
  dir.write("cut", R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":2,"rfbench:complete":false}})", data);
  auto const cut = read_recording(dir.path, "cut");
  ASSERT_TRUE(cut.has_value());
  EXPECT_EQ(cut->samples, 10U);
}

TEST(FileDriver, ListsTheRecordingsAsDevices) {
  RecordingDir const dir;
  dir.write("b one", two_segments, "");
  dir.write("a", two_segments, "");
  FileDriver driver{dir.path};
  DiscoveryContext context;
  context.open = {"file:a"};
  context.deadline = std::chrono::steady_clock::now() + std::chrono::minutes(1);
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].address, "file:a");
  EXPECT_EQ(found[0].label, "Recording a");
  EXPECT_TRUE(found[0].in_use);
  EXPECT_EQ(found[1].address, "file:b one");
  EXPECT_FALSE(found[1].in_use);
}

TEST(FileDriver, TheModuleLoads) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_FILE);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ(library.value()->driver().name(), "file");
}

} // namespace
