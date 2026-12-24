// The IQ blocks waiting for one computation on them: the runner thread pushes, the computation's thread pops.
#pragma once

#include <complex>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/iq_view.hpp"
#include "rfbench/measure/spectrum.hpp"

namespace rfbench::server {

// One IQ frame with the schema it came under.
struct IqBlock {
  std::shared_ptr<device::Frame const> frame;
  std::shared_ptr<device::Schema const> schema;
  bool demodulate = false; // somebody takes the demodulated streams of the job's settings
};

// A bounded queue of IQ blocks. A push never waits: past the bound, the waiting blocks are dropped and the next pop says so.
class BlockQueue {
public:
  struct Popped {
    IqBlock block;
    bool lost = false; // blocks before this one were dropped
  };

  explicit BlockQueue(std::size_t max_samples) : max_samples(max_samples) {}

  void push(IqBlock block) {
    {
      std::scoped_lock const lock{mutex};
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

  // Waits for a block; nullopt once a stop is requested.
  std::optional<Popped> pop(std::stop_token const &stop) {
    std::unique_lock lock{mutex};
    if(!ready.wait(lock, stop, [this] { return !waiting.empty(); }) || stop.stop_requested()) {
      return std::nullopt;
    }
    Popped popped{.block = std::move(waiting.front()), .lost = std::exchange(lost, false)};
    waiting.pop_front();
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
  std::mutex mutex;
  std::condition_variable_any ready;
  std::deque<IqBlock> waiting;
  std::size_t samples = 0;
  bool lost = false;
};

// The settings of one computation: a spectrum, or the views over time.
using IqSpec = std::variant<measure::SpectrumSpec, measure::IqViewSpec>;

// One computation on an IQ stream of a device: the clients with these settings share it.
struct IqJob {
  static constexpr std::size_t max_queued_samples = 1U << 22U; // 32 MiB of samples

  device::Id source; // the iq stream
  IqSpec spec;
  BlockQueue queue{max_queued_samples};
  std::jthread thread; // last: joined before the rest goes
};

} // namespace rfbench::server
