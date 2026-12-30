// The runner thread pushes, the computation's thread pops.
#pragma once

#include <complex>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <stop_token>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/measure/iq_view.hpp"
#include "rfbench/measure/spectrum.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

struct IqBlock {
  std::shared_ptr<device::Frame const> frame;
  std::shared_ptr<device::Schema const> schema;
  measure::IqView::Wanted views; // what somebody takes of the job's settings
};

// A push never waits: past the bound the waiting blocks are dropped and the next pop says so.
class BlockQueue {
public:
  struct Popped {
    IqBlock block;
    bool lost = false; // blocks before this one were dropped
  };

  explicit BlockQueue(std::size_t max_samples) : max_samples(max_samples) { RFBENCH_ASSERT(max_samples > 0); }

  void push(IqBlock block) RFBENCH_PRE(block.frame != nullptr && block.schema != nullptr) {
    {
      device::Lock const lock{mutex};
      std::size_t const count = samples_of(*block.frame);
      if(!waiting.empty() && samples + count > max_samples) {
        waiting.clear();
        samples = 0;
        lost = true;
      }
      samples += count;
      waiting.push_back(std::move(block));
    }
    ready.notify_one();
  }

  // nullopt once a stop is requested.
  std::optional<Popped> pop(std::stop_token const &stop) {
    device::Lock lock{mutex};
    if(!ready.wait(lock, stop, [this]() RFBENCH_REQUIRES(mutex) { return !waiting.empty(); }) || stop.stop_requested()) {
      return std::nullopt;
    }
    Popped popped{.block = std::move(waiting.front()), .lost = std::exchange(lost, false)};
    waiting.pop_front();
    RFBENCH_ASSERT(samples >= samples_of(*popped.block.frame));
    samples -= samples_of(*popped.block.frame);
    return popped;
  }

private:
  static std::size_t samples_of(device::Frame const &frame) {
    std::size_t count = 0;
    for(auto const &channel : frame.channels) {
      count += std::visit([](auto const &data) { return data.size(); }, channel.data);
    }
    return count;
  }

  std::size_t max_samples;
  device::Mutex mutex;
  std::condition_variable_any ready;
  std::deque<IqBlock> waiting RFBENCH_GUARDED_BY(mutex);
  std::size_t samples RFBENCH_GUARDED_BY(mutex) = 0;
  bool lost RFBENCH_GUARDED_BY(mutex) = false;
};

using IqSpec = std::variant<measure::SpectrumSpec, measure::IqViewSpec>;

// The clients with these settings share it.
struct IqJob {
  static constexpr std::size_t max_queued_samples = 1U << 22U; // 32 MiB of samples

  device::Id source; // the iq stream
  IqSpec spec;
  BlockQueue queue{max_queued_samples};
  std::jthread thread; // last: joined before the rest goes
};

} // namespace rfbench::server
