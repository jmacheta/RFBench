#ifndef RFBENCH_BUFFER_POOL_HPP
#define RFBENCH_BUFFER_POOL_HPP

#include <cstddef>
#include <memory>

// A pool of memory blocks with a fixed byte budget, one per instrument. try_acquire never waits: when the budget is used up it returns
// nothing. The pool's state lives as long as the last block handed out, so a block may outlive the pool object and is freed by the
// last owner.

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
   * Takes a block of the wanted size from the pool, reusing the smallest released block that still fits when one waits in the pool.
   * The block's memory is aligned for samples of every format.
   *
   * @param bytes the size of the block
   *
   * @return the block, whose owner returns it to the pool when the last reference goes, or nullptr when the budget is used up
   */
  [[nodiscard]] std::shared_ptr<void> try_acquire(std::size_t bytes);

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

private:
  struct State; // the pool's data, shared with every block's deleter
  std::shared_ptr<State> state;
};

} // namespace rfbench

#endif
