#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <complex>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "recorder.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/sigmf.hpp"
#include "rfbench/server/device_manager.hpp"
#include "write_file.hpp"

namespace {

namespace device = rfbench::device;
using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
using rfbench::server::Recorder;
using rfbench::server::RecorderOptions;
using rfbench::server::RecordStatus;
using rfbench::server::write_file;
using Samples = std::vector<std::complex<float>>;
using namespace std::chrono_literals;

constexpr auto limit = 10s;
constexpr std::size_t block_samples = 4096;

class Directory {
public:
  Directory()
      : path(std::filesystem::temp_directory_path() /
             ("rfbench-ut-record-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    std::filesystem::create_directories(path);
  }
  ~Directory() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
  Directory(Directory const &) = delete;
  Directory &operator=(Directory const &) = delete;
  Directory(Directory &&) = delete;
  Directory &operator=(Directory &&) = delete;

  std::filesystem::path path;
};

Samples samples_of(std::filesystem::path const &file) {
  std::ifstream stream{file, std::ios::binary};
  std::string const bytes{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  Samples samples(bytes.size() / sizeof(std::complex<float>));
  std::memcpy(static_cast<void *>(samples.data()), bytes.data(), samples.size() * sizeof(std::complex<float>));
  return samples;
}

nlohmann::json json_of(std::filesystem::path const &file) {
  std::ifstream stream{file, std::ios::binary};
  return nlohmann::json::parse(stream, nullptr, false);
}

std::shared_ptr<device::Schema const> iq_schema() {
  device::Schema schema;
  device::Parameter center;
  center.id = "lo";
  center.tag = "iq.center";
  device::Parameter rate;
  rate.id = "fs";
  rate.tag = "iq.sample_rate";
  schema.parameters = {center, rate};
  return std::make_shared<device::Schema const>(std::move(schema));
}

// 1000 samples at 1 MS/s; `index` counts from 1 and every sample says the block.
std::shared_ptr<device::Frame const> block(std::uint64_t index, double center = 1e8, std::uint64_t settings = 1) {
  device::Frame frame;
  frame.stream = "rx";
  frame.sequence = index;
  frame.settings_sequence = settings;
  double const start = static_cast<double>(index - 1) * 1e-3;
  frame.x = {.points = device::Grid{.start = start, .stop = start + 1e-3, .count = 1000}, .unit = "s"};
  frame.provenance = {{"lo", device::Value{center}}, {"fs", device::Value{1e6}}};
  frame.channels = {{.id = "rx[1]", .unit = "", .data = Samples(1000, std::complex<float>{static_cast<float>(index), 0})}};
  return std::make_shared<device::Frame const>(std::move(frame));
}

struct Recording {
  std::mutex mutex;
  std::vector<RecordStatus> reports;
  std::unique_ptr<Recorder> recorder;
  Directory directory;

  device::Result<bool> start(RecorderOptions options, double seconds, std::uint64_t bytes = 0, std::vector<std::string> const &labels = {}) {
    options.period = 5ms;
    Recorder::Setup setup{.directory = directory.path,
                          .name = "r",
                          .stream = "rx",
                          .hardware = "a radio",
                          .software = "test",
                          .rate = 1e6,
                          .limit = {.seconds = seconds, .bytes = bytes},
                          .channels = labels.empty() ? 1 : labels.size(),
                          .channel_labels = labels};
    auto started = Recorder::start(std::move(setup), std::move(options), [this](RecordStatus const &status) {
      std::scoped_lock const lock{mutex};
      reports.push_back(status);
    });
    if(!started.has_value()) {
      return std::unexpected(started.error());
    }
    recorder = std::move(*started);
    return true;
  }

  std::optional<RecordStatus> wait(std::function<bool(RecordStatus const &)> const &wanted) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      {
        std::scoped_lock const lock{mutex};
        for(auto const &report : reports) {
          if(wanted(report)) {
            return report;
          }
        }
      }
      std::this_thread::sleep_for(2ms);
    }
    return std::nullopt;
  }

  std::optional<RecordStatus> ended() {
    return wait([](RecordStatus const &status) { return !status.active; });
  }

  [[nodiscard]] std::filesystem::path meta() const { return directory.path / "r.sigmf-meta"; }
  [[nodiscard]] std::filesystem::path data() const { return directory.path / "r.sigmf-data"; }
};

TEST(Recorder, WritesTheSamplesUpToTheByteLimitWithASegmentPerChange) {
  Recording run;
  ASSERT_TRUE(run.start({}, 0, std::uint64_t{3500} * 8).has_value());
  run.recorder->push(block(1), iq_schema());
  run.recorder->push(block(2, 2e8, 2), iq_schema());
  run.recorder->push(block(4, 2e8, 2), iq_schema()); // block 3 never came: 1000 samples lost
  auto flagged = *block(5, 2e8, 2);
  flagged.gap = true; // the device's own flag: a loss of unknown length
  run.recorder->push(std::make_shared<device::Frame const>(std::move(flagged)), iq_schema());
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "the limit was reached");
  EXPECT_EQ(last->bytes, 3500U * 8);
  EXPECT_EQ(last->gaps, 2U);
  EXPECT_NEAR(last->seconds, 3.5e-3, 1e-12);

  auto const written = samples_of(run.data());
  ASSERT_EQ(written.size(), 3500U);
  EXPECT_EQ(written[999].real(), 1);
  EXPECT_EQ(written[1000].real(), 2);
  EXPECT_EQ(written[2000].real(), 4);
  EXPECT_EQ(written[3499].real(), 5);
  auto const meta = json_of(run.meta());
  EXPECT_EQ(meta["global"]["core:datatype"], "cf32_le");
  EXPECT_EQ(meta["global"]["core:sample_rate"], 1e6);
  EXPECT_EQ(meta["global"]["core:hw"], "a radio");
  EXPECT_EQ(meta["global"]["rfbench:complete"], true);
  ASSERT_EQ(meta["captures"].size(), 4U);
  EXPECT_EQ(meta["captures"][1]["core:sample_start"], 1000);
  EXPECT_EQ(meta["captures"][1]["core:frequency"], 2e8);
  EXPECT_EQ(meta["captures"][1]["rfbench:settings"]["lo"], 2e8);
  EXPECT_FALSE(meta["captures"][1].contains("rfbench:gap"));
  EXPECT_EQ(meta["captures"][2]["core:sample_start"], 2000);
  EXPECT_EQ(meta["captures"][2]["core:global_index"], 3000);
  EXPECT_EQ(meta["captures"][2]["rfbench:gap"], true);
  EXPECT_EQ(meta["captures"][3]["core:sample_start"], 3000);
  EXPECT_EQ(meta["captures"][3]["rfbench:gap"], true);
}

TEST(Recorder, WritesTheSamplesUpToTheTimeLimit) {
  Recording run;
  ASSERT_TRUE(run.start({}, 2.5e-3).has_value());
  for(std::uint64_t index = 1; index <= 4; ++index) {
    run.recorder->push(block(index), iq_schema());
  }
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "the limit was reached");
  EXPECT_EQ(samples_of(run.data()).size(), 2500U);
  EXPECT_FALSE(json_of(run.meta())["captures"][0].contains("rfbench:sample_rate"));
}

TEST(Recorder, TheMetadataReadsWholeWhileItIsReplaced) {
  Recording run;
  ASSERT_TRUE(run.start({}, 10).has_value());
  auto const meta = run.meta();
  run.recorder.reset();
  std::ifstream file{meta, std::ios::binary};
  std::string const small{std::istreambuf_iterator<char>{file}, {}};
  file.close();
  std::jthread const writer{[&](std::stop_token const &stop) {
    for(int turn = 0; !stop.stop_requested(); ++turn) {
      auto const next = std::filesystem::path{meta} += ".next";
      std::ofstream{next, std::ios::binary} << std::string(turn % 2 == 0 ? 0 : 100000, ' ') << small;
      std::error_code busy; // Windows refuses the rename while the reader holds the file
      std::filesystem::rename(next, meta, busy);
    }
  }};
  for(int turn = 0; turn < 500; ++turn) {
    auto const found = device::read_recording(run.directory.path, "r");
    ASSERT_TRUE(found.has_value() || !found.error().message.contains("SigMF JSON")) << found.error().message;
    if(found.has_value()) {
      ASSERT_TRUE(found->bytes == small.size() || found->bytes == small.size() + 100000) << found->bytes;
    }
  }
}

TEST(Recorder, TheMetadataIsAlreadyValidWhileItRuns) {
  Recording run;
  ASSERT_TRUE(run.start({}, 10).has_value());
  // at once, before any sample
  EXPECT_TRUE(device::read_recording(run.directory.path, "r").has_value());
  run.recorder->push(block(1), iq_schema());
  auto const end = std::chrono::steady_clock::now() + limit;
  std::uint64_t samples = 0;
  double center = 0;
  while((samples < 1000 || center == 0) && std::chrono::steady_clock::now() < end) {
    auto const found = device::read_recording(run.directory.path, "r");
    ASSERT_TRUE(found.has_value()) << found.error().message;
    samples = found->samples;
    center = found->info.captures.front().center;
    std::this_thread::sleep_for(2ms);
  }
  EXPECT_EQ(samples, 1000U);
  EXPECT_EQ(center, 1e8);
  EXPECT_EQ(json_of(run.meta())["global"]["rfbench:complete"], false);
}

TEST(Recorder, AFullQueueLosesFramesAsAGapWithoutWaiting) {
  Recording run;
  std::atomic<bool> stalled{false};
  std::atomic<bool> disk_free{true};
  std::atomic<int> calls{0};
  RecorderOptions options;
  options.queue_bytes = std::size_t{3} * 8000; // three blocks
  options.disk_reserve = 1;
  options.free_space = [&](std::filesystem::path const &) -> std::uint64_t {
    if(++calls == 2) { // the first is the start's: the writer's first check hangs, a disk that does not keep up
      stalled = true;
      while(!disk_free) {
        std::this_thread::sleep_for(1ms);
      }
    }
    return std::uint64_t{1} << 40U;
  };
  disk_free = false;
  ASSERT_TRUE(run.start(options, 10).has_value());
  while(!stalled) {
    std::this_thread::sleep_for(1ms);
  }
  for(std::uint64_t index = 1; index <= 10; ++index) {
    run.recorder->push(block(index), iq_schema());
  }
  disk_free = true;
  ASSERT_TRUE(run.wait([](RecordStatus const &status) { return status.bytes == std::uint64_t{3} * 8000; }).has_value());
  run.recorder->push(block(11), iq_schema());
  run.recorder->stop("stopped");
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "stopped");
  EXPECT_EQ(last->bytes, 4U * 8000);
  EXPECT_EQ(last->gaps, 1U);
  auto const meta = json_of(run.meta());
  ASSERT_EQ(meta["captures"].size(), 2U);
  EXPECT_EQ(meta["captures"][1]["core:sample_start"], 3000);
  EXPECT_EQ(meta["captures"][1]["core:global_index"], 10000);
}

TEST(Recorder, RefusesALimitTheDiskCannotHoldAndStopsAtTheReserve) {
  std::atomic<std::uint64_t> free_bytes{2'000'000};
  RecorderOptions options;
  options.disk_reserve = 1'000'000;
  options.free_space = [&](std::filesystem::path const &) { return free_bytes.load(); };
  Recording refused;
  auto const too_long = refused.start(options, 1); // 8 MB at 1 MS/s
  ASSERT_FALSE(too_long.has_value());
  EXPECT_NE(too_long.error().message.find("not enough free disk space"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(refused.data()));

  Recording run;
  ASSERT_TRUE(run.start(options, 0.1).has_value());
  free_bytes = 999'999; // someone else filled the disk
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "the free disk space reached the reserve");
}

#ifdef __linux__ // /dev/full stands for the full disk
TEST(Recorder, ADiskThatFillsUpEndsIt) {
  Recording run;
  std::filesystem::create_symlink("/dev/full", run.data());
  ASSERT_TRUE(run.start({}, 10).has_value());
  for(std::uint64_t index = 1; index <= 3; ++index) {
    run.recorder->push(block(index), iq_schema());
  }
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "writing the data failed");
}

TEST(WriteFile, AFullDiskLeavesTheOldFile) {
  Recording const run; // for its directory
  auto const path = run.data();
  ASSERT_TRUE(write_file(path, "old"));
  std::filesystem::create_symlink("/dev/full", path.string() + ".tmp");
  EXPECT_FALSE(write_file(path, "new"));
  std::ifstream file{path};
  EXPECT_EQ((std::string{std::istreambuf_iterator<char>{file}, {}}), "old");
  EXPECT_FALSE(std::filesystem::exists(std::filesystem::symlink_status(path.string() + ".tmp")));
}
#endif

TEST(Recorder, AStreamOfTwoChannelsEndsIt) {
  Recording run;
  ASSERT_TRUE(run.start({}, 10).has_value());
  auto two = *block(1);
  two.channels.push_back(two.channels.front());
  run.recorder->push(std::make_shared<device::Frame const>(std::move(two)), iq_schema());
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "the stream's channels changed");
  EXPECT_EQ(last->bytes, 0U);
}

// The second channel says the negated block in the imaginary part.
std::shared_ptr<device::Frame const> two_block(std::uint64_t index) {
  auto two = *block(index);
  two.channels.push_back({.id = "rx[2]", .unit = "", .data = Samples(1000, std::complex<float>{0, -static_cast<float>(index)})});
  return std::make_shared<device::Frame const>(std::move(two));
}

TEST(Recorder, TwoChannelsAreInterleavedAndCountedPerInstant) {
  Recording run;
  std::vector<std::string> const labels{"RX1 antenna", "RX2 antenna"};
  ASSERT_TRUE(run.start({}, 0, std::uint64_t{1500} * 16, labels).has_value());
  run.recorder->push(two_block(1), iq_schema());
  run.recorder->push(two_block(3), iq_schema()); // block 2 never came: 1000 instants lost in both channels
  auto const last = run.ended();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->reason, "the limit was reached");
  EXPECT_EQ(last->bytes, 1500U * 16);
  EXPECT_EQ(last->gaps, 1U);
  EXPECT_NEAR(last->seconds, 1.5e-3, 1e-12);
  auto const written = samples_of(run.data());
  ASSERT_EQ(written.size(), 3000U);
  EXPECT_EQ(written[0], (std::complex<float>{1, 0}));
  EXPECT_EQ(written[1], (std::complex<float>{0, -1}));
  EXPECT_EQ(written[2998], (std::complex<float>{3, 0}));
  EXPECT_EQ(written[2999], (std::complex<float>{0, -3}));
  auto const meta = json_of(run.meta());
  EXPECT_EQ(meta["global"]["core:num_channels"], 2);
  EXPECT_EQ(meta["global"]["rfbench:channels"][1]["label"], "RX2 antenna");
  EXPECT_EQ(meta["captures"][1]["core:sample_start"], 1000);
  EXPECT_EQ(meta["captures"][1]["core:global_index"], 2000);
}

TEST(Recorder, TheDiskNeededCountsEveryChannel) {
  Recording run;
  RecorderOptions options;
  options.disk_reserve = 0;
  options.free_space = [](std::filesystem::path const & /*directory*/) { return std::uint64_t{12000000}; };
  // 1 s at 1 MS/s: 8 MB of one channel, 16 MB of two
  auto const refused = run.start(options, 1, 0, {"a", "b"});
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, device::Code::io_error);
  EXPECT_TRUE(run.start(options, 1).has_value());
}

class RecordServer : public testing::Test {
protected:
  void SetUp() override {
    std::string const data = directory.path.string();
#ifdef _WIN32
    _putenv_s("XDG_DATA_HOME", data.c_str());
#else
    setenv("XDG_DATA_HOME", data.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no other thread runs yet
#endif
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{});
    client = connect();
  }

  ClientId connect() {
    ClientId const id = manager->connect();
    static_cast<void>(ask(id, "hello", {{"protocol", 2}}));
    return id;
  }

  // Frames are kept, events are handed to `seen`.
  nlohmann::json next(ClientId const &who) {
    auto const message = manager->queue(who)->pop(100ms);
    if(!message.has_value()) {
      return {};
    }
    if(auto const *const bytes = std::get_if<rfbench::server::EncodedFrame>(&*message); bytes != nullptr) {
      auto decoded = device::decode_frame(**bytes);
      EXPECT_TRUE(decoded.has_value());
      if(only.empty() || decoded->first == only) {
        frames.push_back(std::move(decoded->second));
      }
      return {};
    }
    auto text = std::get<nlohmann::json>(*message);
    if(text.value("event", "") == "device.recording") {
      recordings.push_back(text["params"]);
    }
    return text;
  }

  nlohmann::json ask(ClientId const &who, std::string const &method, nlohmann::json const &params) {
    int const id = ++requests;
    manager->request(who, {{"id", id}, {"method", method}, {"params", params}});
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto message = next(who);
      if(message.is_object() && message.value("id", 0) == id) {
        return message.contains("result") ? message["result"] : message["error"];
      }
    }
    ADD_FAILURE() << "no answer to " << method;
    return {};
  }

  bool until(std::function<bool()> const &wanted) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(!wanted() && std::chrono::steady_clock::now() < end) {
      static_cast<void>(next(client));
    }
    return wanted();
  }

  [[nodiscard]] bool recording_ended() const { return !recordings.empty() && !recordings.back().at("active").get<bool>(); }

  // One change of one parameter; returns its result.
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the protocol's order, device then parameter
  nlohmann::json write(std::string const &device, std::string const &id, nlohmann::json const &value) {
    nlohmann::json const changes = nlohmann::json::array({nlohmann::json::array({id, value})});
    return ask(client, "device.write", {{"device", device}, {"changes", changes}}).value("results", nlohmann::json::array({nullptr}))[0];
  }

  std::string open_sim_iq() {
    auto const sim = ask(client, "device.open", {{"address", "sim:analyzer"}}).value("device", "");
    EXPECT_EQ(write(sim, "mode", "iq").value("outcome", ""), "applied");
    EXPECT_EQ(write(sim, "tone.frequency", 100.1e6).value("outcome", ""), "applied");
    return sim;
  }

  Directory directory;
  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::vector<device::Frame> frames;
  std::string only;                       // when set, the frames of this device alone are kept
  std::vector<nlohmann::json> recordings; // the params of every device.recording
  int requests = 0;
};

Samples const &samples_in(device::Frame const &frame) { return std::get<Samples>(frame.channels.at(0).data); }

TEST_F(RecordServer, WhatTheSimSendsIsRecordedAndPlayedBackSampleForSampleWithItsGaps) {
  auto const sim = open_sim_iq();
  ASSERT_EQ(write(sim, "iq.overflow_every", 40).value("outcome", ""), "applied");
  static_cast<void>(ask(client, "device.watch", {{"device", sim}, {"streams", {{"rx", "all"}}}}));
  // long enough for a spectrum update between two gaps
  std::size_t const blocks = 64;
  std::size_t const wanted = blocks * block_samples;
  auto const started = ask(client, "record.start", {{"device", sim}, {"bytes", wanted * 8}});
  ASSERT_TRUE(started.contains("name")) << started;
  std::string const name = started["name"];
  EXPECT_TRUE(std::regex_match(name, std::regex{"[A-Za-z0-9_-]+_20[0-9]{6}-[0-9]{6}"})) << name;
  ASSERT_TRUE(until([&] { return recording_ended(); }));
  EXPECT_EQ(recordings.back().at("reason"), "the limit was reached");
  EXPECT_EQ(recordings.back().at("bytes"), wanted * 8);
  auto const files = directory.path / "rfbench" / "recordings";
  Samples const written = samples_of(files / (name + ".sigmf-data"));
  ASSERT_EQ(written.size(), wanted);

  // a run of the frames the client got, gaps and all
  auto const recorded_from = [&] {
    return std::ranges::find_if(
        frames, [&](device::Frame const &frame) { return std::equal(samples_in(frame).begin(), samples_in(frame).end(), written.begin()); });
  };
  // The recording may be over before the client got the last of its frames.
  ASSERT_TRUE(until([&] { return frames.end() - recorded_from() >= static_cast<std::ptrdiff_t>(blocks); }));
  auto const first = recorded_from();
  std::size_t const first_gap = first->gap ? 1 : 0; // the next request may bring frames, and `first` ends with that
  std::vector<std::size_t> gaps;
  for(std::size_t index = 0; index < blocks; ++index) {
    auto const &frame = *(first + static_cast<std::ptrdiff_t>(index));
    ASSERT_TRUE(std::equal(samples_in(frame).begin(), samples_in(frame).end(), written.begin() + static_cast<std::ptrdiff_t>(index * block_samples)))
        << index;
    if(frame.gap && index > 0) {
      gaps.push_back(index * block_samples);
    }
  }
  ASSERT_FALSE(gaps.empty());

  auto const listed = ask(client, "recordings.list", nlohmann::json::object()).at("recordings");
  ASSERT_EQ(listed.size(), 1U);
  EXPECT_EQ(listed[0]["name"], name);
  EXPECT_EQ(listed[0]["center"], 1e8);
  EXPECT_EQ(listed[0]["sample_rate"], 1e6);
  EXPECT_EQ(listed[0]["samples"], wanted);
  EXPECT_NEAR(listed[0]["seconds"].get<double>(), wanted / 1e6, 1e-9);
  EXPECT_EQ(listed[0]["recording"], false);
  EXPECT_EQ(listed[0]["gaps"].get<std::size_t>(), gaps.size() + first_gap);

  static_cast<void>(ask(client, "device.close", {{"device", sim}}));
  auto const opened = ask(client, "device.open", {{"address", listed[0]["address"]}});
  ASSERT_TRUE(opened.contains("device")) << opened;
  std::string const player = opened["device"];
  frames.clear();
  only = player; // the last frames of the sim may still be queued
  static_cast<void>(ask(client, "device.watch", {{"device", player}, {"streams", {{"rx", "all"}, {"rx.spectrum", "latest"}}}}));
  Samples played;
  std::vector<std::size_t> played_gaps;
  bool spectrum = false;
  std::size_t read = 0;
  ASSERT_TRUE(until([&] {
    for(; read < frames.size(); ++read) {
      if(frames[read].stream == "rx.spectrum") {
        spectrum = true;
      } else if(played.size() < wanted) {
        if(frames[read].gap) {
          played_gaps.push_back(played.size());
        }
        played.insert(played.end(), samples_in(frames[read]).begin(), samples_in(frames[read]).end());
      }
    }
    return played.size() >= wanted && spectrum;
  }));
  played.resize(wanted);
  EXPECT_EQ(played, written);
  if(!played_gaps.empty() && played_gaps.front() == 0) {
    played_gaps.erase(played_gaps.begin());
  }
  EXPECT_EQ(played_gaps, gaps);

  // open as a device, it stays
  EXPECT_EQ(ask(client, "recordings.delete", {{"name", name}}).at("code"), "busy");
  static_cast<void>(ask(client, "device.close", {{"device", player}}));
  auto deleted = ask(client, "recordings.delete", {{"name", name}});
  for(int attempt = 0; attempt < 100 && deleted.value("code", "") == "busy"; ++attempt) { // the close is still running
    std::this_thread::sleep_for(10ms);
    deleted = ask(client, "recordings.delete", {{"name", name}});
  }
  EXPECT_EQ(deleted, nlohmann::json::object());
  EXPECT_FALSE(std::filesystem::exists(files / (name + ".sigmf-data")));
  EXPECT_FALSE(std::filesystem::exists(files / (name + ".sigmf-meta")));
}

TEST_F(RecordServer, BothReceiversAreRecordedAlignedAndPlayedBackWithTheReceiverChoice) {
  auto const sim = ask(client, "device.open", {{"address", "sim:analyzer?rx_channels=2"}}).value("device", "");
  ASSERT_EQ(write(sim, "mode", "iq").value("outcome", ""), "applied");
  ASSERT_EQ(write(sim, "tone.frequency", 100.1e6).value("outcome", ""), "applied");
  static_cast<void>(ask(client, "device.watch", {{"device", sim}, {"streams", nlohmann::json::object()}}));
  std::size_t const wanted = 64 * block_samples; // long enough for a spectrum update
  auto const started = ask(client, "record.start", {{"device", sim}, {"bytes", wanted * 16}});
  ASSERT_TRUE(started.contains("name")) << started;
  std::string const name = started["name"];
  ASSERT_TRUE(until([&] { return recording_ended(); }));
  auto const files = directory.path / "rfbench" / "recordings";
  Samples const written = samples_of(files / (name + ".sigmf-data"));
  ASSERT_EQ(written.size(), 2 * wanted);
  Samples first;
  Samples second;
  for(std::size_t index = 0; index < wanted; ++index) {
    first.push_back(written[2 * index]);
    second.push_back(written[(2 * index) + 1]);
    ASSERT_EQ(second.back(), first.back() * 0.5F) << index; // the sim's second channel, aligned
  }
  auto const listed = ask(client, "recordings.list", nlohmann::json::object()).at("recordings").at(0);
  EXPECT_EQ(listed["channels"], 2);
  EXPECT_EQ(listed["samples"], wanted);
  EXPECT_NEAR(listed["seconds"].get<double>(), wanted / 1e6, 1e-9);

  static_cast<void>(ask(client, "device.close", {{"device", sim}}));
  auto const player = ask(client, "device.open", {{"address", listed["address"]}}).value("device", "");
  only = player;
  frames.clear();
  static_cast<void>(ask(client, "device.watch", {{"device", player}, {"streams", {{"rx", "all"}, {"rx.spectrum", "latest"}}}}));
  auto const spectrum_of = [&](std::size_t channels) {
    return std::ranges::any_of(frames, [&](auto const &frame) { return frame.stream == "rx.spectrum" && frame.channels.size() == channels; });
  };
  auto const iq_of = [&](std::size_t channels) {
    return std::ranges::find_if(frames, [&](auto const &frame) { return frame.stream == "rx" && frame.channels.size() == channels; });
  };
  ASSERT_TRUE(until([&] { return iq_of(2) != frames.end() && spectrum_of(2); }));
  auto const &both = *iq_of(2);
  EXPECT_EQ(std::get<Samples>(both.channels[1].data).front(), samples_in(both).front() * 0.5F);

  ASSERT_EQ(write(player, "receiver", "rx2").value("outcome", ""), "applied");
  frames.clear();
  ASSERT_TRUE(until([&] { return iq_of(1) != frames.end() && spectrum_of(1); }));
  Samples const &one = samples_in(*iq_of(1));
  EXPECT_FALSE(std::ranges::search(second, one).empty()); // a run of the second channel's samples
}

TEST_F(RecordServer, AnyClientStopsARecordingAndItOutlivesItsStarter) {
  auto const sim = open_sim_iq();
  ClientId const other = connect();
  EXPECT_EQ(ask(client, "record.start", {{"device", sim}, {"seconds", 1}, {"bytes", 800}}).at("code"), "bad_request");
  EXPECT_EQ(ask(client, "record.start", {{"device", sim}, {"seconds", -1}}).at("code"), "bad_request");
  EXPECT_EQ(ask(client, "record.start", {{"device", sim}, {"bytes", 1e15}}).at("code"), "io_error");
  // no stream of the sim asked for: the recording still takes the samples
  static_cast<void>(ask(client, "device.watch", {{"device", sim}}));
  auto const started = ask(client, "record.start", {{"device", sim}});
  ASSERT_TRUE(started.contains("name")) << started;
  EXPECT_EQ(ask(client, "record.start", {{"device", sim}}).at("code"), "busy");
  ASSERT_TRUE(until([&] { return !recordings.empty() && recordings.back().at("bytes") > 0; }));
  EXPECT_EQ(recordings.back().at("limit_seconds"), 10);
  EXPECT_EQ(ask(client, "recordings.list", nlohmann::json::object()).at("recordings")[0]["recording"], true);
  EXPECT_EQ(ask(client, "recordings.delete", {{"name", started["name"]}}).at("code"), "busy");
  EXPECT_EQ(ask(other, "record.stop", {{"device", sim}}), nlohmann::json::object());
  ASSERT_TRUE(until([&] { return recording_ended(); }));
  EXPECT_EQ(recordings.back().at("reason"), "stopped");
  EXPECT_EQ(ask(client, "recordings.delete", {{"name", "../x"}}).at("code"), "bad_request");
}

TEST_F(RecordServer, LeavingTheIqModeOrClosingTheDeviceEndsTheRecording) {
  auto const sim = open_sim_iq();
  static_cast<void>(ask(client, "device.watch", {{"device", sim}}));
  ASSERT_TRUE(ask(client, "record.start", {{"device", sim}}).contains("name"));
  static_cast<void>(write(sim, "mode", "analyzer"));
  ASSERT_TRUE(until([&] { return recording_ended(); }));
  EXPECT_EQ(recordings.back().at("reason"), "the device left the IQ mode");
  EXPECT_EQ(ask(client, "record.start", {{"device", sim}}).at("code"), "unsupported");

  static_cast<void>(write(sim, "mode", "iq"));
  recordings.clear();
  auto const started = ask(client, "record.start", {{"device", sim}});
  ASSERT_TRUE(started.contains("name"));
  static_cast<void>(ask(client, "device.close", {{"device", sim}}));
  ASSERT_TRUE(until([&] { return recording_ended(); }));
  EXPECT_EQ(recordings.back().at("reason"), "the device was closed");
}

TEST_F(RecordServer, AManagerThatShutsDownFinishesItsRecording) {
  auto const sim = open_sim_iq();
  auto const started = ask(client, "record.start", {{"device", sim}});
  ASSERT_TRUE(started.contains("name")) << started;
  manager.reset();
  auto const meta = json_of(directory.path / "rfbench" / "recordings" / (started["name"].get<std::string>() + ".sigmf-meta"));
  EXPECT_EQ(meta["global"]["rfbench:complete"], true);
}

} // namespace
