#ifndef RFBENCH_BUFFER_POOL_HPP
#define RFBENCH_BUFFER_POOL_HPP

#include <cstddef>
#include <memory>

#include "rfbench/result.hpp"

// A pool of memory blocks with a fixed byte budget, one per instrument. try_acquire never waits: when the budget cannot hold the wanted
// block, even after the pool has released its free blocks of other sizes, it hands out nothing. Blocks are 64-byte aligned. The pool's
// state lives as long as the last block handed out, so a block may outlive the pool object and is freed by the last owner; returning a
// block allocates nothing and cannot throw.

namespace rfbench {

class BufferPool {
public:
  /**
   * Makes a pool with a budget of bytes.
   *
   * @param budget_bytes the most bytes the pool may hold at once
   */
  explicit BufferPool(std::size_t budget_bytes);

  BufferPool(BufferPool const &) = delete;
  BufferPool &operator=(BufferPool const &) = delete;
  BufferPool(BufferPool &&) = delete;
  BufferPool &operator=(BufferPool &&) = delete;

  /**
   * Takes a block of the wanted size from the pool, reusing the smallest released block that still fits when one waits in the pool,
   * and releasing free blocks to the system until the wanted size fits when none does.
   *
   * @param bytes the size of the block; blocks below 16 bytes take 16 and are still 64-byte aligned
   *
   * @return the block, whose owner returns it to the pool when it goes, and nothing when the budget cannot hold it
   */
  [[nodiscard]] ResultBlock try_acquire(std::size_t bytes);

  /**
   * Tells the budget.
   *
   * @return the bytes the pool may hold at once
   */
  [[nodiscard]] std::size_t budget_bytes() const noexcept;

  /**
   * Tells the bytes the pool holds, handed out or waiting to be reused.
   *
   * @return the bytes in use
   */
  [[nodiscard]] std::size_t used_bytes() const noexcept;

  /**
   * Tells the bytes in blocks that are out and not yet returned: what the pool holds minus its free list, so zero once every
   * block is back.
   *
   * @return the leased bytes
   */
  [[nodiscard]] std::size_t leased_bytes() const noexcept;

private:
  struct State; // the pool's data, shared with every block's release
  struct PoolRef;
  std::shared_ptr<State> state;

  /**
   * Returns a block to its pool; the ResultBlock release of every block this pool hands out.
   *
   * @param context a PoolRef, deleted here, holding the pool's state
   * @param memory the block
   */
  static void release_block(void *context, std::byte *memory) noexcept;
};

} // namespace rfbench

#endif
