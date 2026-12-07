// The BufferPool, the Result views and the Subscriber queues, on synthetic results that own their memory.
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/result.hpp"
#include "rfbench/subscriber.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::BufferPool;
using rfbench::Result;
using rfbench::Subscriber;

/**
 * Makes a result over freshly allocated floats, as a test that owns no BufferPool.
 *
 * @param values the levels
 *
 * @return the result
 */
[[nodiscard]] std::shared_ptr<Result const> make_result(std::vector<float> values) {
  auto *const memory = static_cast<float *>(::operator new(values.size() * sizeof(float)));
  std::shared_ptr<void> block(memory, [](void *pointer) noexcept { ::operator delete(pointer); });
  auto result = std::make_shared<Result>();
  result->header.capability_id = RFBENCH_SPECTRUM_V1;
  result->data = {.block = std::move(block),
                  .count = static_cast<std::uint32_t>(values.size()),
                  .channels = 1,
                  .format = RFBENCH_SAMPLES_F32,
                  .scale = 1.0,
                  .offset = 0.0};
  for(std::size_t index = 0; index < values.size(); ++index) {
    memory[index] = values[index];
  }
  return result;
}

TEST(BufferPool, HandsOutUpToTheBudgetAndNothingMore) {
  BufferPool pool{100};
  auto const first = pool.try_acquire(60);
  ASSERT_TRUE(first != nullptr);
  EXPECT_EQ(pool.used_bytes(), 60U);
  EXPECT_TRUE(pool.try_acquire(50) == nullptr) << "the budget is used up";
  EXPECT_TRUE(pool.try_acquire(40) != nullptr);
  EXPECT_EQ(pool.used_bytes(), 100U);
  EXPECT_TRUE(pool.budget_bytes() == 100U);
}

TEST(BufferPool, AReleasedBlockOfTheSameSizeComesBack) {
  BufferPool pool{64};
  auto first = pool.try_acquire(64);
  ASSERT_TRUE(first != nullptr);
  void *const address = first.get();
  EXPECT_TRUE(pool.try_acquire(64) == nullptr) << "the pool does not hand the same block out twice";
  first.reset();
  EXPECT_EQ(pool.used_bytes(), 64U) << "a released block stays accounted until the pool itself dies";
  auto const reuse = pool.try_acquire(64);
  ASSERT_TRUE(reuse != nullptr);
  EXPECT_EQ(reuse.get(), address) << "the free block comes back instead of new memory";
}

TEST(BufferPool, AReleasedBiggerBlockServesASmallerRequest) {
  BufferPool pool{64};
  auto big = pool.try_acquire(64);
  ASSERT_TRUE(big != nullptr);
  big.reset();
  auto const small = pool.try_acquire(32);
  ASSERT_TRUE(small != nullptr) << "the freed 64-byte block serves the 32-byte request";
  EXPECT_EQ(pool.used_bytes(), 64U);
  EXPECT_TRUE(pool.try_acquire(32) == nullptr) << "the rest of a lent block stays accounted and unused";
  EXPECT_TRUE(pool.try_acquire(64) == nullptr) << "while the small block is out, the budget has nothing left";
}

TEST(BufferPool, TheBlocksOutliveThePool) {
  auto block = [&] {
    BufferPool pool{1024};
    return pool.try_acquire(256);
  }();
  ASSERT_TRUE(block != nullptr);
  auto *const values = static_cast<float *>(block.get());
  values[0] = 1.5F; // writing through a block of a pool that is gone
  block.reset();    // the last block frees its memory with the pool state
}

TEST(BufferPool, TheMemoryIsAlignedForEverySampleFormat) {
  BufferPool pool{4096};
  auto const block = pool.try_acquire(100); // an odd size on purpose
  ASSERT_TRUE(block != nullptr);
  auto const address = reinterpret_cast<std::uintptr_t>(block.get());
  EXPECT_EQ(address % alignof(std::max_align_t), 0U);
}

TEST(Result, ChannelsAreStridedViewsOfTheSameBlock) {
  constexpr std::size_t points = 8;
  auto *const memory = static_cast<float *>(::operator new(2 * points * sizeof(float)));
  auto block = std::shared_ptr<void>(memory, [](void *pointer) noexcept { ::operator delete(pointer); });
  for(std::size_t index = 0; index < points; ++index) {
    memory[index] = static_cast<float>(index);
    memory[points + index] = -static_cast<float>(index);
  }
  Result trace;
  trace.data = {.block = std::move(block),
                .count = static_cast<std::uint32_t>(points),
                .channels = 2,
                .format = RFBENCH_SAMPLES_F32,
                .channel_stride_bytes = points * sizeof(float),
                .scale = 1.0,
                .offset = 0.0};
  ASSERT_EQ(trace.levels().size(), points);
  EXPECT_EQ(trace.levels().data(), memory);
  ASSERT_EQ(trace.negative_levels().size(), points);
  EXPECT_EQ(trace.negative_levels().data(), memory + points);
  EXPECT_EQ(trace.negative_levels()[3], -3.0F);
  EXPECT_TRUE(trace.channel<std::int16_t>(0).empty()) << "a type that is not the format views nothing";
}

TEST(Result, WithGapSharesTheDataAndMarksOnlyTheCopy) {
  auto const plain = make_result({1.0F, 2.0F});
  auto const flagged = plain->with_gap();
  EXPECT_TRUE((flagged->header.flags & RFBENCH_RESULT_GAP) != 0U);
  EXPECT_EQ(plain->header.flags & RFBENCH_RESULT_GAP, 0U);
  EXPECT_EQ(flagged->levels().data(), plain->levels().data()) << "the gap marker shares the memory";
}

// One behavior of both queue policies: what an empty or full queue does with the next arrival.
class SubscriberPolicy : public ::testing::TestWithParam<Subscriber::Policy> {
protected:
  [[nodiscard]] Subscriber subscriber(std::size_t capacity) const { return Subscriber{GetParam(), capacity}; }
};

TEST_P(SubscriberPolicy, AnEmptyQueueTimesOut) {
  Subscriber queue = subscriber(4);
  EXPECT_TRUE(queue.next(10ms) == nullptr);
  EXPECT_TRUE(queue.next(0ns) == nullptr);
}

TEST_P(SubscriberPolicy, NextWaitsForAPublishAndKeepsTheDataAddress) {
  Subscriber queue = subscriber(4);
  auto const result = make_result({7.0F, 8.0F});
  float const *const address = result->levels().data();
  std::jthread const producer([&] {
    std::this_thread::sleep_for(10ms);
    queue.publish(result);
  });
  auto const got = queue.next(5s);
  ASSERT_TRUE(got != nullptr);
  EXPECT_EQ(got->levels().data(), address) << "the consumer sees the very memory the producer published";
  EXPECT_EQ(queue.skipped(), 0U);
}

TEST_P(SubscriberPolicy, AFullQueueNeverStopsTheProducer) {
  Subscriber queue = subscriber(2);
  auto const result = make_result({1.0F});
  for(int round = 0; round < 1000; ++round) {
    queue.publish(result); // no reader at all: this must not wait
  }
  EXPECT_TRUE(queue.next(0ns) != nullptr);
}

INSTANTIATE_TEST_SUITE_P(Policies, SubscriberPolicy, ::testing::Values(Subscriber::Policy::latest, Subscriber::Policy::lossless),
                         [](auto const &info) { return info.param == Subscriber::Policy::latest ? "latest" : "lossless"; });

TEST(Subscriber, LatestReplacesTheOldResultAndCountsIt) {
  Subscriber queue{Subscriber::Policy::latest};
  auto const first = make_result({1.0F});
  auto const second = make_result({2.0F});
  queue.publish(first);
  queue.publish(second);
  auto const got = queue.next(0ns);
  ASSERT_TRUE(got != nullptr);
  EXPECT_EQ(got->levels()[0], 2.0F);
  EXPECT_EQ(queue.skipped(), 1U);
  EXPECT_TRUE(queue.next(0ns) == nullptr) << "the replaced result is gone, not queued";
}

TEST(Subscriber, LosslessDropsTheOldestAndMarksTheNextWithGap) {
  Subscriber queue{Subscriber::Policy::lossless, 2};
  auto const first = make_result({1.0F});
  auto const second = make_result({2.0F});
  auto const third = make_result({3.0F});
  queue.publish(first);
  queue.publish(second);
  queue.publish(third); // the oldest drops out
  auto const got = queue.next(0ns);
  ASSERT_TRUE(got != nullptr);
  EXPECT_EQ(got->levels()[0], 2.0F);
  EXPECT_TRUE((got->header.flags & RFBENCH_RESULT_GAP) != 0U);
  EXPECT_EQ(got->levels().data(), second->levels().data()) << "the gap marker shares the memory of the dropped-through result";
  EXPECT_EQ(queue.skipped(), 1U);
  auto const next = queue.next(0ns);
  ASSERT_TRUE(next != nullptr);
  EXPECT_EQ(next->header.flags & RFBENCH_RESULT_GAP, 0U) << "only the first delivery after a drop carries the gap";
  EXPECT_EQ(next->levels()[0], 3.0F);
}

} // namespace
