#include "rfbench/subscriber.hpp"

#include <chrono>
#include <utility>

namespace rfbench {

Subscriber::Subscriber(Policy const policy, std::size_t const capacity)
    : policy{policy}, capacity{policy == Policy::latest ? 1 : (capacity != 0 ? capacity : 1)} {}

void Subscriber::publish(std::shared_ptr<Result const> result) {
  {
    std::scoped_lock const lock{mutex};
    if(policy == Policy::latest && !queue.empty()) {
      ++dropped; // the new result replaces the old one
      queue.pop_front();
    } else if(policy == Policy::lossless && queue.size() >= capacity) {
      queue.pop_front(); // the oldest drops out and the next delivered result carries the gap
      ++dropped;
      gap_pending = true;
    }
    queue.push_back(std::move(result));
  }
  changed.notify_all();
}

Delivery Subscriber::next(std::chrono::nanoseconds const timeout) {
  std::unique_lock lock{mutex};
  if(timeout <= std::chrono::nanoseconds::zero()) {
    if(queue.empty()) {
      return {};
    }
  } else if(!changed.wait_for(lock, timeout, [this] { return !queue.empty(); })) {
    return {};
  }
  auto result = std::move(queue.front());
  queue.pop_front();
  std::uint32_t const flags = gap_pending ? RFBENCH_RESULT_GAP : 0U; // the lost results of this queue, told to this reader only
  gap_pending = false;
  return Delivery{.result = std::move(result), .flags = flags};
}

std::uint64_t Subscriber::skipped() const noexcept {
  std::scoped_lock const lock{mutex};
  return dropped;
}

} // namespace rfbench
