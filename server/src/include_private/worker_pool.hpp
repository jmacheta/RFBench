#ifndef RFBENCH_SERVER_WORKER_POOL_HPP
#define RFBENCH_SERVER_WORKER_POOL_HPP

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <thread>
#include <vector>

#include "rfbench/device/mutex.hpp"

namespace rfbench::server {

// Threads that run what is posted, in its order.
class WorkerPool {
public:
  explicit WorkerPool(std::size_t threads);
  WorkerPool(WorkerPool const &) = delete;
  WorkerPool &operator=(WorkerPool const &) = delete;
  ~WorkerPool() { stop(); }

  // Dropped once stop() has begun.
  void post(std::function<void()> task);
  // Returns once the queue is empty and the threads have ended.
  void stop();

private:
  void work();

  device::Mutex mutex;
  std::condition_variable wake;
  std::deque<std::function<void()>> tasks RFBENCH_GUARDED_BY(mutex);
  bool stopping RFBENCH_GUARDED_BY(mutex) = false;
  std::vector<std::jthread> workers; // last, so that they end before the rest goes
};

} // namespace rfbench::server

#endif
