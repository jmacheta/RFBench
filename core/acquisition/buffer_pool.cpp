#include "rfbench/buffer_pool.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace rfbench {

// The pool's data; a block's deleter holds a shared_ptr to it, so it outlives the pool object by as long as a block is out.
struct BufferPool::State {
  std::size_t budget; // the most bytes held at once, handed out or free
  std::size_t used = 0;
  std::mutex mutex;
  std::vector<std::pair<std::size_t, void *>> free; // released blocks, reused by the next try_acquire of their size

  /**
   * Makes a pool state of a budget.
   *
   * @param budget_bytes the budget
   */
  explicit State(std::size_t budget_bytes) : budget{budget_bytes} {}

  ~State() {
    for(auto const &slot : free) {
      ::operator delete(slot.second);
    }
  }
};

BufferPool::BufferPool(std::size_t budget_bytes) : state{std::make_shared<State>(budget_bytes)} {}

std::shared_ptr<void> BufferPool::try_acquire(std::size_t const bytes) {
  if(bytes == 0) {
    return nullptr;
  }
  // ponytail: whole blocks reused by best fit, no splitting; fine while pools hold a handful of block sizes
  std::scoped_lock const lock{state->mutex};
  auto best = state->free.end();
  for(auto slot = state->free.begin(); slot != state->free.end(); ++slot) {
    if(slot->first >= bytes && (best == state->free.end() || slot->first < best->first)) {
      best = slot; // the smallest block that still fits: a freed big block serves a later smaller request
    }
  }
  void *block;
  std::size_t held_bytes; // the block's own size, which its deleter hands back, not the size that was asked for
  if(best != state->free.end()) {
    held_bytes = best->first;
    block = best->second;
    state->free.erase(best);
  } else {
    if(bytes > state->budget - state->used) { // written as a difference so that a huge bytes cannot wrap the sum past the budget
      return nullptr;
    }
    state->used += bytes;
    held_bytes = bytes;
    block = ::operator new(bytes); // operator new aligns for samples of every format
  }
  return {block, [keeper = state, held_bytes](void *returned) {
            std::scoped_lock const pool_lock{keeper->mutex};
            keeper->free.emplace_back(held_bytes, returned);
          }};
}

std::size_t BufferPool::budget_bytes() const noexcept {
  std::scoped_lock const lock{state->mutex};
  return state->budget;
}

std::size_t BufferPool::used_bytes() const noexcept {
  std::scoped_lock const lock{state->mutex};
  return state->used;
}

} // namespace rfbench
