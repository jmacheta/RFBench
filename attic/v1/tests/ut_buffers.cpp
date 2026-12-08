// The BufferPool, the Result views and the Subscriber queues, on synthetic results that own their memory.
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/result.hpp"
#include "rfbench/subscriber.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::BufferPool;
using rfbench::Result;
using rfbench::ResultBlock;
using rfbench::Subscriber;

/**
 * Frees a plain block made by block_of, with the alignment it was made with.
 *
 * @param context unused
 * @param memory the block
 */
void free_block(void *context, std::byte *memory) noexcept {
  std::ignore = context;
  ::operator delete(memory, std::align_val_t{64});
}

/**
 * Makes an owned block of plain storage, as a test that owns no BufferPool.
 *
 * @param bytes the size of the block
 *
 * @return the block
 */
[[nodiscard]] ResultBlock block_of(std::size_t bytes) {
  return {static_cast<std::byte *>(::operator new(bytes, std::align_val_t{64})), bytes, &free_block};
}

/**
 * Makes a result over freshly allocated floats, as a test that owns no BufferPool.
 *
 * @param values the levels
 *
 * @return the result
 */
[[nodiscard]] std::shared_ptr<Result const> make_result(std::vector<float> values, RfbenchSampleFormat format = RFBENCH_SAMPLES_F32) {
  Result result;
  result.header.capability_id = RFBENCH_SPECTRUM_V1;
  result.data = {.block = block_of(values.size() * rfbench::sample_bytes(format)),
                 .count = static_cast<std::uint32_t>(values.size()),
                 .channels = 1,
                 .format = format,
                 .scale = 1.0,
                 .offset = 0.0};
  auto *const bytes = result.data.block.data();
  for(std::size_t index = 0; index < values.size(); ++index) {
    if(format == RFBENCH_SAMPLES_CI16) {
      reinterpret_cast<std::int16_t *>(bytes)[2 * index] = static_cast<std::int16_t>(values[index]); // the I of a complex sample
    } else {
      reinterpret_cast<float *>(bytes)[index] = values[index];
    }
  }
  return std::make_shared<Result const>(std::move(result));
}

TEST(BufferPool, HandsOutUpToTheBudgetAndNothingMore) {
  BufferPool pool{100};
  auto const first = pool.try_acquire(60);
  ASSERT_TRUE(static_cast<bool>(first));
  EXPECT_EQ(pool.used_bytes(), 60U);
  EXPECT_FALSE(static_cast<bool>(pool.try_acquire(50))) << "the budget is used up";
  EXPECT_TRUE(static_cast<bool>(pool.try_acquire(40)));
  EXPECT_EQ(pool.used_bytes(), 100U);
  EXPECT_TRUE(pool.budget_bytes() == 100U);
}

TEST(BufferPool, AReleasedBlockOfTheSameSizeComesBack) {
  BufferPool pool{64};
  auto first = pool.try_acquire(64);
  ASSERT_TRUE(static_cast<bool>(first));
  std::byte *const address = first.data();
  EXPECT_FALSE(static_cast<bool>(pool.try_acquire(64))) << "the pool does not hand the same block out twice";
  first = {};
  EXPECT_EQ(pool.used_bytes(), 64U) << "a released block stays accounted until the pool itself dies";
  auto const reuse = pool.try_acquire(64);
  ASSERT_TRUE(static_cast<bool>(reuse));
  EXPECT_EQ(reuse.data(), address) << "the free block comes back instead of new memory";
}

TEST(BufferPool, AReleasedBiggerBlockServesASmallerRequest) {
  BufferPool pool{64};
  auto big = pool.try_acquire(64);
  ASSERT_TRUE(static_cast<bool>(big));
  big = {};
  auto const small = pool.try_acquire(32);
  ASSERT_TRUE(static_cast<bool>(small)) << "the freed 64-byte block serves the 32-byte request";
  EXPECT_EQ(pool.used_bytes(), 64U);
  EXPECT_FALSE(static_cast<bool>(pool.try_acquire(32))) << "the rest of a lent block stays accounted and unused";
  EXPECT_FALSE(static_cast<bool>(pool.try_acquire(64))) << "while the small block is out, the budget has nothing left";
}

TEST(BufferPool, AChangedBlockSizeReleasesTheFreeOnesItCannotReuse) {
  BufferPool pool{256};
  std::vector<ResultBlock> blocks;
  for(int round = 0; round < 4; ++round) {
    auto block = pool.try_acquire(64);
    ASSERT_TRUE(static_cast<bool>(block));
    blocks.push_back(std::move(block));
  }
  EXPECT_FALSE(static_cast<bool>(pool.try_acquire(128))) << "every byte is handed out";
  blocks.clear(); // everything is free again, in blocks of 64
  auto const bigger = pool.try_acquire(128);
  ASSERT_TRUE(static_cast<bool>(bigger)) << "free blocks that fit no request go back to the system, so a new size never exhausts the pool";
  EXPECT_EQ(pool.used_bytes(), 256U);
  EXPECT_TRUE(static_cast<bool>(pool.try_acquire(64)));
}

TEST(BufferPool, TheBlocksOutliveThePool) {
  auto block = [&] {
    BufferPool pool{1024};
    return pool.try_acquire(256);
  }();
  ASSERT_TRUE(static_cast<bool>(block));
  auto *const values = reinterpret_cast<float *>(block.data());
  values[0] = 1.5F; // writing through a block of a pool that is gone
  block = {};       // the last block frees its memory with the pool state
}

TEST(BufferPool, TheMemoryIsAlignedToACacheLine) {
  BufferPool pool{4096};
  for(std::size_t const bytes : {100U, 64U, 4096U - 16U}) { // odd sizes on purpose
    auto const block = pool.try_acquire(bytes);
    ASSERT_TRUE(static_cast<bool>(block));
    auto const address = reinterpret_cast<std::uintptr_t>(block.data());
    EXPECT_EQ(address % 64U, 0U) << "a block of " << bytes << " bytes starts on a 64-byte boundary";
  }
}

TEST(Result, ChannelsAreStridedViewsOfTheSameBlock) {
  constexpr std::size_t points = 8;
  auto block = block_of(2 * points * sizeof(float));
  auto *const memory = reinterpret_cast<float *>(block.data());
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

TEST(Result, TheChannelTypeMustMatchTheSampleFormatNotJustItsSize) {
  auto const ci16 = make_result({1.0F, 2.0F, 3.0F}, RFBENCH_SAMPLES_CI16); // four bytes a sample, like a float
  EXPECT_EQ(ci16->channel<std::complex<std::int16_t>>(0).size(), 3U);
  EXPECT_TRUE(ci16->channel<float>(0).empty()) << "floats view nothing in a complex integer block";
  auto const f32 = make_result({1.0F, 2.0F});
  EXPECT_TRUE(f32->channel<std::int32_t>(0).empty()) << "an integer type views nothing in a float block";
  EXPECT_EQ(f32->channel<float>(0).size(), 2U);
}

TEST(Subscriber, AGapFlagMarksTheDeliveryNotTheResult) {
  auto const result = make_result({1.0F});
  Subscriber overflowing{Subscriber::Policy::lossless, 1};
  Subscriber calm{Subscriber::Policy::lossless, 4};
  overflowing.publish(make_result({2.0F}));
  overflowing.publish(result); // the first drops out: the next delivery to this reader only carries the gap
  calm.publish(result);
  auto const got = overflowing.next(0ns);
  ASSERT_TRUE(got.result != nullptr);
  EXPECT_EQ(got.result, result) << "the very result object is delivered, not a copy";
  EXPECT_TRUE((got.flags & RFBENCH_RESULT_GAP) != 0U);
  EXPECT_EQ(result->header.flags & RFBENCH_RESULT_GAP, 0U) << "the shared result keeps its own flags";
  auto const quiet = calm.next(0ns);
  EXPECT_EQ(quiet.result, result);
  EXPECT_EQ(quiet.flags & RFBENCH_RESULT_GAP, 0U) << "another queue's overflow is not this one's gap";
}

// One behavior of both queue policies: what an empty or full queue does with the next arrival.
class SubscriberPolicy : public ::testing::TestWithParam<Subscriber::Policy> {
protected:
  [[nodiscard]] Subscriber subscriber(std::size_t capacity) const { return Subscriber{GetParam(), capacity}; }
};

TEST_P(SubscriberPolicy, AnEmptyQueueTimesOut) {
  Subscriber queue = subscriber(4);
  EXPECT_TRUE(queue.next(10ms).result == nullptr);
  EXPECT_TRUE(queue.next(0ns).result == nullptr);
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
  ASSERT_TRUE(got.result != nullptr);
  EXPECT_EQ(got.result->levels().data(), address) << "the consumer sees the very memory the producer published";
  EXPECT_EQ(queue.skipped(), 0U);
}

TEST_P(SubscriberPolicy, AFullQueueNeverStopsTheProducer) {
  Subscriber queue = subscriber(2);
  auto const result = make_result({1.0F});
  for(int round = 0; round < 1000; ++round) {
    queue.publish(result); // no reader at all: this must not wait
  }
  EXPECT_TRUE(queue.next(0ns).result != nullptr);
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
  ASSERT_TRUE(got.result != nullptr);
  EXPECT_EQ(got.result->levels()[0], 2.0F);
  EXPECT_EQ(queue.skipped(), 1U);
  EXPECT_TRUE(queue.next(0ns).result == nullptr) << "the replaced result is gone, not queued";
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
  ASSERT_TRUE(got.result != nullptr);
  EXPECT_EQ(got.result->levels()[0], 2.0F);
  EXPECT_TRUE((got.flags & RFBENCH_RESULT_GAP) != 0U);
  EXPECT_EQ(got.result, second) << "the gap is told with the very result the producer published";
  EXPECT_EQ(queue.skipped(), 1U);
  auto const next = queue.next(0ns);
  ASSERT_TRUE(next.result != nullptr);
  EXPECT_EQ(next.flags & RFBENCH_RESULT_GAP, 0U) << "only the first delivery after a drop carries the gap";
  EXPECT_EQ(next.result->levels()[0], 3.0F);
}

} // namespace
