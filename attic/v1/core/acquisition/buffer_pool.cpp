#include "rfbench/buffer_pool.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>

namespace rfbench {

namespace {

// The block alignment: a cache line, so that two consumers of one multi-channel block never share a line and the free-list link at the
// start of a free block is aligned for every format.
constexpr std::size_t block_alignment = 64;
constexpr std::size_t min_block_bytes = 16; // the least a block can hold: the free-list link and the block's own size

// What a free block starts with: the free list lives inside the free blocks themselves, so returning a block allocates nothing.
struct FreeNode {
  FreeNode *next;
  std::size_t bytes; // the block's own size, which its release hands back, not the size that was asked for
};

static_assert(sizeof(FreeNode) <= min_block_bytes);

} // namespace

// The pool's data; a block's release holds a PoolRef to it, so it outlives the pool object by as long as a block is out.
struct BufferPool::State {
  std::size_t budget; // the most bytes held at once, handed out or free
  std::size_t used = 0;
  std::mutex mutex;
  FreeNode *free_head = nullptr; // released blocks, a stack; the best fit is found by a scan, cheap while pools hold a handful of sizes

  /**
   * Makes a pool state of a budget.
   *
   * @param budget_bytes the budget
   */
  explicit State(std::size_t budget_bytes) : budget{budget_bytes} {}

  ~State() {
    while(free_head != nullptr) {
      FreeNode *const gone = free_head;
      free_head = gone->next;
      ::operator delete(static_cast<void *>(gone), std::align_val_t{block_alignment});
    }
  }
};

// What a block's release gets: the pool's state, kept alive until the last block is back.
struct BufferPool::PoolRef {
  std::shared_ptr<State> keeper;
  std::size_t held_bytes; // the block's own size
};

BufferPool::BufferPool(std::size_t budget_bytes) : state{std::make_shared<State>(budget_bytes)} {}

void BufferPool::release_block(void *context, std::byte *memory) noexcept {
  std::unique_ptr<PoolRef> const owner{static_cast<PoolRef *>(context)}; // its death lets go of the pool's state
  State &pool = *owner->keeper;
  std::scoped_lock const lock{pool.mutex};
  auto *const node = reinterpret_cast<FreeNode *>(memory);
  node->bytes = owner->held_bytes;
  node->next = pool.free_head;
  pool.free_head = node;
}

ResultBlock BufferPool::try_acquire(std::size_t const wanted_bytes) {
  if(wanted_bytes == 0) {
    return {};
  }
  std::scoped_lock const lock{state->mutex};
  std::size_t const bytes = std::max(wanted_bytes, min_block_bytes); // 64-byte-aligned storage of at least min_block_bytes always holds a link
  // the best fit among the free blocks: the smallest that still holds the wanted size, so a freed big block serves a later small request
  FreeNode *best = nullptr;
  FreeNode **best_link = nullptr;
  for(FreeNode **link = &state->free_head; *link != nullptr; link = &(*link)->next) {
    if((*link)->bytes >= bytes && (best == nullptr || (*link)->bytes < best->bytes)) {
      best = *link;
      best_link = link;
    }
  }
  std::byte *memory;
  std::size_t held_bytes;
  if(best != nullptr) {
    *best_link = best->next;
    held_bytes = best->bytes;
    memory = reinterpret_cast<std::byte *>(best);
  } else {
    // no free block fits this request: give the free ones back to the system, largest first, until the wanted size fits, so that a
    // changed block size never exhausts the pool for good
    while(state->free_head != nullptr && state->budget - state->used < bytes) {
      FreeNode **biggest = &state->free_head;
      for(FreeNode **link = &state->free_head; *link != nullptr; link = &(*link)->next) {
        if((*link)->bytes > (*biggest)->bytes) {
          biggest = link;
        }
      }
      FreeNode *const gone = *biggest;
      *biggest = gone->next;
      state->used -= gone->bytes;
      ::operator delete(static_cast<void *>(gone), std::align_val_t{block_alignment});
    }
    if(bytes > state->budget - state->used) { // written as a difference so that a huge bytes cannot wrap the sum past the budget
      return {};
    }
    state->used += bytes;
    held_bytes = bytes;
    memory = static_cast<std::byte *>(::operator new(bytes, std::align_val_t{block_alignment}));
  }
  auto *const keeper = new(std::nothrow) PoolRef{.keeper = state, .held_bytes = held_bytes};
  if(keeper == nullptr) { // no room for the bookkeeping: the block goes back and the caller gets nothing
    auto *const node = reinterpret_cast<FreeNode *>(memory);
    node->bytes = held_bytes;
    node->next = state->free_head;
    state->free_head = node;
    return {};
  }
  return ResultBlock{memory, held_bytes, &release_block, keeper};
}

std::size_t BufferPool::budget_bytes() const noexcept {
  std::scoped_lock const lock{state->mutex};
  return state->budget;
}

std::size_t BufferPool::used_bytes() const noexcept {
  std::scoped_lock const lock{state->mutex};
  return state->used;
}

std::size_t BufferPool::leased_bytes() const noexcept {
  std::scoped_lock const lock{state->mutex};
  std::size_t free_bytes = 0;
  for(FreeNode const *node = state->free_head; node != nullptr; node = node->next) {
    free_bytes += node->bytes; // the free list holds a handful of blocks; a scan is cheaper than a counter to keep in step
  }
  return state->used - free_bytes;
}

} // namespace rfbench
