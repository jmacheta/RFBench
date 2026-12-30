#include <exception>
#include <string>
#include <utility>

#include "rfbench/server/logging.hpp"
#include "worker_pool.hpp"

namespace rfbench::server {

WorkerPool::WorkerPool(std::size_t threads) {
  for(std::size_t number = 0; number < threads; ++number) {
    workers.emplace_back([this] { work(); });
  }
}

void WorkerPool::post(std::function<void()> task) {
  {
    device::Lock const lock{mutex};
    if(stopping) {
      return;
    }
    tasks.push_back(std::move(task));
  }
  wake.notify_one();
}

void WorkerPool::work() {
  for(;;) {
    std::function<void()> task;
    {
      device::Lock lock{mutex};
      wake.wait(lock, [this]() RFBENCH_REQUIRES(mutex) { return stopping || !tasks.empty(); });
      if(tasks.empty()) {
        return;
      }
      task = std::move(tasks.front());
      tasks.pop_front();
    }
    try {
      task();
    } catch(std::exception const &error) { // out of the thread it would end the server
      logging::server_log(device::Level::error, std::string{"a task failed: "} + error.what());
    }
  }
}

void WorkerPool::stop() {
  {
    device::Lock const lock{mutex};
    stopping = true;
  }
  wake.notify_all();
  workers.clear();
}

} // namespace rfbench::server
