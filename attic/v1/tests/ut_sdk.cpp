// driver.hpp alone: the error filling, the UTF-8 rule and the AbortGate, with no instrument and no plugin.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include "rfbench/driver.hpp"

namespace {

TEST(Driver, FillErrorKeepsMessagesWhole) {
  RfbenchError error{};
  rfbench::driver::fill_error(error, "abc", 2);
  EXPECT_STREQ(error.message, "abc");
  EXPECT_EQ(error.field, 2U);
  rfbench::driver::fill_error(error, std::string(600, 'a'));
  EXPECT_EQ(std::string{error.message}.size(), 600U); // the message is the driver's string: it is not cut to an array
}

TEST(Driver, MessagesWithRawDeviceBytesAreMadeValidUtf8) {
  RfbenchError error{};
  using namespace std::string_view_literals;
  rfbench::driver::fill_error(error, "a\xFF"
                                     "b\xC3"
                                     "c\xC0\x80"
                                     "d\xED\xA0\x80"
                                     "e\xF4\x90\x80\x80"
                                     "f\xE2\x82"sv); // stray, truncated, overlong, surrogate, too large
  EXPECT_STREQ(error.message, "a?b?c??d???e????f??");
  rfbench::driver::fill_error(error, "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80"); // é € and an emoji stay
  EXPECT_STREQ(error.message, "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80");
  rfbench::driver::fill_error(error, "x\0y"sv);
  EXPECT_STREQ(error.message, "x?y");
  rfbench::driver::fill_error(error, std::string(600, '\xFF'));
  EXPECT_EQ(std::string{error.message}, std::string(600, '?'));
}

TEST(Driver, ValueEqualsComparesContentNotPointers) {
  using rfbench::driver::bool_value;
  using rfbench::driver::number_value;
  using rfbench::driver::text_value;
  using rfbench::driver::value_equals;
  double const nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_TRUE(value_equals(number_value(nan), number_value(nan))) << "two unknowns are the same value";
  EXPECT_FALSE(value_equals(number_value(1.0), number_value(nan)));
  EXPECT_FALSE(value_equals(number_value(1.0), bool_value(false))) << "another type is never equal";
  char const held[] = "hann";
  auto const first = text_value(RFBENCH_VALUE_CHOICE, held);
  auto const copy = text_value(RFBENCH_VALUE_CHOICE, "hann"); // equal text, different pointer
  EXPECT_TRUE(value_equals(first, copy));
  auto const empty = text_value(RFBENCH_VALUE_TEXT, "");
  auto const none = text_value(RFBENCH_VALUE_TEXT, nullptr);
  EXPECT_TRUE(value_equals(empty, none)) << "an empty text and no text are the same value";
}

TEST(AbortGate, AnAbortDuringACallIsNeverLostAndOnlyHitsThatCall) {
  rfbench::driver::AbortGate gate;
  std::atomic<std::uint64_t> aborts_started = 0;
  std::atomic<std::uint64_t> aborts_returned = 0;
  std::atomic<bool> stop = false;
  std::thread aborter{[&] {
    while(!stop) {
      ++aborts_started;
      gate.abort();
      ++aborts_returned;
    }
  }};
  std::uint64_t spurious = 0;
  for(int round = 0; round < 20000; ++round) {
    std::uint64_t const returned_before = aborts_returned;
    {
      rfbench::driver::AbortGate::Call const call{gate};
      bool const aborted = gate.aborted();
      std::uint64_t const started_after = aborts_started;
      // an abort that returned before the call began cannot have marked it
      if(aborted && started_after <= returned_before) {
        ++spurious;
      }
    }
  }
  stop = true;
  aborter.join();
  EXPECT_EQ(spurious, 0U);
  EXPECT_FALSE(gate.aborted()) << "no call runs";
}

TEST(AbortGate, AnAbortThatArrivesWhileACallRunsEndsIt) {
  constexpr std::uint64_t rounds = 5000;
  rfbench::driver::AbortGate gate;
  std::atomic<std::uint64_t> calls_begun = 0;
  std::atomic<std::uint64_t> aborts_done = 0;
  auto wait_for_count = [](std::atomic<std::uint64_t> &counter, std::uint64_t count) {
    for(std::uint64_t seen = counter; seen < count; seen = counter) {
      counter.wait(seen);
    }
  };
  std::thread aborter{[&] {
    for(std::uint64_t round = 1; round <= rounds; ++round) {
      wait_for_count(calls_begun, round);
      gate.abort(); // the call runs: this abort must not be lost
      ++aborts_done;
      aborts_done.notify_one();
    }
  }};
  std::uint64_t missed = 0;
  for(std::uint64_t round = 1; round <= rounds; ++round) {
    rfbench::driver::AbortGate::Call const call{gate};
    ++calls_begun;
    calls_begun.notify_one();
    wait_for_count(aborts_done, round);
    missed += gate.aborted() ? 0U : 1U;
  }
  aborter.join();
  EXPECT_EQ(missed, 0U);
}

} // namespace
