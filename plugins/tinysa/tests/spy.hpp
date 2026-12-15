#ifndef RFBENCH_TINYSA_TESTS_SPY_HPP
#define RFBENCH_TINYSA_TESTS_SPY_HPP

// The spy of a replayed tinySA stream: every write the plugin made and every reply it read. The unit tests and the
// conformance suite share it.

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::tinysa_spy {

namespace transport = rfbench::transport;

// A stream that logs every write and every reply around a replay, so a test can check what the plugin sent (§5: "sent"
// means the spy's log, as the FSH tests do). The replay itself refuses a write the recording does not hold.
class SpyStream final : public transport::Stream {
public:
  explicit SpyStream(std::unique_ptr<transport::Stream> inner_stream,
                     std::shared_ptr<std::vector<std::string>> shared_writes = nullptr)
      : inner{std::move(inner_stream)}, shared{std::move(shared_writes)} {}

  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    if (shared != nullptr) {
      shared->emplace_back(data);
    }
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if (reply.has_value()) {
      replies.push_back(*reply);
    }
    return reply;
  }
  void discard_input() override { inner->discard_input(); }

  std::vector<std::string> writes;
  std::vector<std::string> replies;

private:
  std::unique_ptr<transport::Stream> inner;
  // the writes also kept by the caller, which outlives the device that owns this stream (the conformance suite reads them after close)
  std::shared_ptr<std::vector<std::string>> shared;
};

} // namespace rfbench::tinysa_spy

#endif
