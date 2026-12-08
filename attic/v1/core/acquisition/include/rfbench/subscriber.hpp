#ifndef RFBENCH_SUBSCRIBER_HPP
#define RFBENCH_SUBSCRIBER_HPP

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>

#include "rfbench/result.hpp"

// One consumer's queue of results. The producer publishes under the queue's mutex and never waits for the consumer; loss is never
// silent: a replaced or dropped result grows the skipped counter, and after a lossless queue drops its oldest the next Delivery to
// that reader carries the GAP delivery flag. The flag belongs to this delivery, not to the shared Result: a loss in one queue says
// nothing about another's.

namespace rfbench {

// What next hands the reader: the result the producer published, shared with every other consumer, and the flags of this delivery to
// OR into the header flags — RFBENCH_RESULT_GAP when a result dropped out of the queue before it.
struct Delivery {
  std::shared_ptr<Result const> result; // nullptr when nothing arrived within the timeout
  std::uint32_t flags = 0;              // RfbenchResultFlags of this delivery only
};

class Subscriber {
public:
  enum class Policy : std::uint8_t {
    latest,   // a queue of one: a new result replaces the old one and the skipped counter grows
    lossless, // a queue of capacity: on overflow the oldest result drops out, and the next delivered one carries the GAP flag
  };

  /**
   * Makes a queue.
   *
   * @param policy how the queue treats a full queue
   * @param capacity the results the lossless queue holds; ignored for latest
   */
  explicit Subscriber(Policy policy, std::size_t capacity = 1);

  Subscriber(Subscriber const &) = delete;
  Subscriber &operator=(Subscriber const &) = delete;
  Subscriber(Subscriber &&) = delete;
  Subscriber &operator=(Subscriber &&) = delete;

  /**
   * Puts a result into the queue and wakes next. It never waits.
   *
   * @param result the result; every subscriber holds the same object and sees the same data
   */
  void publish(std::shared_ptr<Result const> result);

  /**
   * Takes the next result.
   *
   * @param timeout how long to wait; 0 polls
   *
   * @return the result and the flags of this delivery; result is nullptr when none arrived within the timeout
   */
  [[nodiscard]] Delivery next(std::chrono::nanoseconds timeout);

  /**
   * Tells how many results the queue lost.
   *
   * @return the results replaced (latest) or dropped (lossless) since the queue began
   */
  [[nodiscard]] std::uint64_t skipped() const noexcept;

private:
  Policy policy;
  std::size_t capacity; // the results the lossless queue holds, 1 for latest
  mutable std::mutex mutex;
  std::condition_variable changed;
  std::deque<std::shared_ptr<Result const>> queue;
  bool gap_pending = false; // a dropped result the next delivered one reports with the GAP flag
  std::uint64_t dropped = 0;
};

} // namespace rfbench

#endif
