#include "iq_job.hpp"
#include "manager_test.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"
#include "ut_server.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace {

using namespace server_test;

TEST(SendQueue, QueuedValuesAreMergedPerId) {
  SendQueue queue;
  auto const values = [](std::string const &device, nlohmann::json params) {
    return nlohmann::json{{"event", "device.values"}, {"params", {{"device", device}, {"values", std::move(params)}, {"settings_sequence", 1}}}};
  };
  queue.push_text(values("d1", {{"rbw", 1.0}}));
  queue.push_text(values("d1", {{"rbw", 2.0}, {"detector", "peak"}}));
  auto const merged = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(merged.has_value());
  auto const &text = std::get<nlohmann::json>(*merged);
  EXPECT_EQ(text["params"]["values"].size(), 2U);
  EXPECT_EQ(text["params"]["values"]["rbw"], 2.0);

  queue.push_text(values("d2", {{"rbw", 3.0}}));
  auto const second = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(std::get<nlohmann::json>(*second)["params"]["device"], "d2");

  queue.set_streams("d1", {{"spectrum", Delivery::latest}, {"rx", Delivery::none}});
  auto const bytes = [](std::string const &what) { return std::make_shared<std::string const>(what); };
  queue.push_frame("d1", "rx", bytes("dropped"), false);
  queue.push_frame("d1", "spectrum", bytes("older"), false);
  queue.push_frame("d1", "spectrum", bytes("newer"), false);
  auto const frame = queue.pop(std::chrono::milliseconds(100));
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(*std::get<rfbench::server::EncodedFrame>(*frame), "newer");
  EXPECT_FALSE(queue.pop(std::chrono::milliseconds(10)).has_value());
}

TEST(SendQueue, ANoneStreamDropsTheFrameItAlreadyHolds) {
  SendQueue queue;
  queue.set_streams("d1", {{"spectrum", Delivery::latest}});
  queue.push_frame("d1", "spectrum", std::make_shared<std::string const>("held"), false);
  queue.set_streams("d1", {{"spectrum", Delivery::none}});
  EXPECT_FALSE(queue.pop(std::chrono::milliseconds(10)).has_value());
}

// "" when no frame waits.
std::string pop_frame(SendQueue &queue) {
  auto const out = queue.pop(std::chrono::milliseconds(0));
  return out.has_value() ? *std::get<rfbench::server::EncodedFrame>(*out) : std::string{};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper
void push_numbered(SendQueue &queue, std::string const &stream, std::size_t count, std::size_t size = 0) {
  for(std::size_t i = 0; i < count; ++i) {
    std::string bytes = std::to_string(i);
    bytes.resize(std::max(size, bytes.size()), ' ');
    queue.push_frame("d1", stream, std::make_shared<std::string const>(std::move(bytes)), false);
  }
}

TEST(SendQueue, AnAllStreamKeepsItsFramesInOrderAndDropsTheOldestPast1024) {
  // The client never pops while the frames come in.
  SendQueue queue;
  queue.set_streams("d1", {{"rx", Delivery::all}});
  push_numbered(queue, "rx", SendQueue::all_max_frames + 3);
  for(std::size_t i = 3; i < SendQueue::all_max_frames + 3; ++i) {
    ASSERT_EQ(pop_frame(queue), std::to_string(i));
  }
  EXPECT_EQ(pop_frame(queue), "");
}

TEST(SendQueue, AnAllStreamHoldsNoMoreThanItsByteBound) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", Delivery::all}});
  constexpr std::size_t size = std::size_t{1} << 20U;
  constexpr std::size_t kept = SendQueue::all_max_bytes / size;
  push_numbered(queue, "rx", kept + 5, size);
  std::size_t count = 0;
  std::size_t first = 0;
  for(std::string frame = pop_frame(queue); !frame.empty(); frame = pop_frame(queue)) {
    first = count == 0 ? std::stoul(frame) : first;
    ++count;
  }
  EXPECT_EQ(count, kept);
  EXPECT_EQ(first, 5U);

  // A single frame over the bound is still delivered.
  queue.push_frame("d1", "rx", std::make_shared<std::string const>(SendQueue::all_max_bytes + 1, 'x'), false);
  EXPECT_EQ(pop_frame(queue).size(), SendQueue::all_max_bytes + 1);
}

TEST(SendQueue, TheStreamsTakeTurns) {
  SendQueue queue;
  queue.set_streams("d1", {{"1", Delivery::all}, {"2", Delivery::all}, {"3", Delivery::all}});
  for(std::string const stream : {"1", "1", "2", "2", "3", "3"}) {
    queue.push_frame("d1", stream, std::make_shared<std::string const>(stream), false);
  }
  std::string order;
  for(std::string frame = pop_frame(queue); !frame.empty(); frame = pop_frame(queue)) {
    order += frame;
  }
  EXPECT_EQ(order, "123123");
}

TEST(SendQueue, ARunningSweepReplacesAnUnsentRunningOneButNoWholeOne) {
  SendQueue queue;
  queue.set_streams("d1", {{"spectrum", Delivery::latest}});
  auto const push = [&](char const *what, bool running) { queue.push_frame("d1", "spectrum", std::make_shared<std::string const>(what), running); };
  push("10 %", true);
  push("90 %", true);
  EXPECT_EQ(pop_frame(queue), "90 %");
  push("whole", false);
  push("next 10 %", true);
  EXPECT_EQ(pop_frame(queue), "whole");
  push("10 %", true);
  push("whole", false);
  EXPECT_EQ(pop_frame(queue), "whole");
  EXPECT_EQ(pop_frame(queue), "");
}

TEST(SendQueue, AForgottenDeviceHasNoFrameLeftAndGetsNoMore) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", Delivery::all}});
  queue.set_streams("d2", {{"rx", Delivery::all}});
  push_numbered(queue, "rx", 3);
  queue.push_frame("d2", "rx", std::make_shared<std::string const>("other"), false);
  queue.forget("d1");
  push_numbered(queue, "rx", 1);
  EXPECT_EQ(pop_frame(queue), "other");
  EXPECT_EQ(pop_frame(queue), "");
}

TEST(SendQueue, TextGoesBeforeQueuedFramesAndAFullStreamStarvesNoOther) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", Delivery::all}, {"spectrum", Delivery::latest}});
  push_numbered(queue, "rx", 3);
  queue.push_frame("d1", "spectrum", std::make_shared<std::string const>("trace"), false);
  queue.push_text({{"id", 1}, {"result", nlohmann::json::object()}});
  auto const first = queue.pop(std::chrono::milliseconds(0));
  ASSERT_TRUE(first.has_value());
  EXPECT_TRUE(std::holds_alternative<nlohmann::json>(*first));
  EXPECT_EQ(pop_frame(queue), "0");
  EXPECT_EQ(pop_frame(queue), "trace");
  EXPECT_EQ(pop_frame(queue), "1");
  EXPECT_EQ(pop_frame(queue), "2");
}

TEST(SendQueue, AddedStreamsKeepTheModeTheClientChose) {
  SendQueue queue;
  queue.set_streams("d1", {{"rx", Delivery::none}});
  queue.add_streams("d1", {{"rx", Delivery::all}, {"spectrum", Delivery::latest}});
  queue.push_frame("d1", "rx", std::make_shared<std::string const>("samples"), false);
  queue.push_frame("d1", "spectrum", std::make_shared<std::string const>("trace"), false);
  EXPECT_EQ(pop_frame(queue), "trace");
  EXPECT_EQ(pop_frame(queue), "");
}

TEST(SendQueue, ValuesAreMergedOnlyWithTheLastMessageAndTakeItsSettingsSequence) {
  SendQueue queue;
  auto const push = [&queue](char const *device, int sequence) {
    queue.push_text({{"event", "device.values"}, {"params", {{"device", device}, {"values", {{"rbw", sequence}}}, {"settings_sequence", sequence}}}});
  };
  std::vector<std::pair<std::string, int>> popped;
  auto const pop_all = [&queue, &popped] {
    popped.clear();
    while(auto const out = queue.pop(std::chrono::milliseconds(0))) {
      auto const &params = std::get<nlohmann::json>(*out).at("params");
      popped.emplace_back(params.at("device"), params.at("settings_sequence"));
    }
  };
  push("d1", 1);
  push("d1", 2);
  pop_all();
  EXPECT_EQ(popped, (std::vector<std::pair<std::string, int>>{{"d1", 2}}));
  push("d1", 3);
  push("d2", 4);
  push("d1", 5);
  pop_all();
  EXPECT_EQ(popped, (std::vector<std::pair<std::string, int>>{{"d1", 3}, {"d2", 4}, {"d1", 5}}));
}

TEST(SendQueue, CloseEndsAWaitingPop) {
  SendQueue queue;
  auto waiting = std::async(std::launch::async, [&queue] { return queue.pop(std::chrono::minutes(1)); });
  EXPECT_EQ(waiting.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  queue.close();
  ASSERT_EQ(waiting.wait_for(std::chrono::seconds(30)), std::future_status::ready);
  EXPECT_FALSE(waiting.get().has_value());
}

TEST(BlockQueue, PastItsBoundTheWaitingBlocksAreDroppedAndTheNextPopSaysSo) {
  auto const block = [](std::uint64_t sequence) {
    auto frame = std::make_shared<device::Frame>();
    frame->sequence = sequence;
    frame->channels.push_back(device::Channel{.id = "rx[1]", .unit = "", .data = std::vector<std::complex<float>>(100)});
    return rfbench::server::IqBlock{.frame = std::move(frame), .schema = std::make_shared<device::Schema>(), .views = {}};
  };
  rfbench::server::BlockQueue queue{250};
  std::stop_token const never;
  queue.push(block(1));
  queue.push(block(2));
  auto first = queue.pop(never);
  EXPECT_EQ(first->block.frame->sequence, 1U);
  EXPECT_FALSE(first->lost);
  queue.push(block(3));
  queue.push(block(4)); // 2, 3 and 4 would be 300 samples
  auto const next = queue.pop(never);
  EXPECT_EQ(next->block.frame->sequence, 4U);
  EXPECT_TRUE(next->lost);
  queue.push(block(5));
  EXPECT_FALSE(queue.pop(never)->lost);
}

} // namespace
