#ifndef RFBENCH_TINYSA_TESTS_SPY_HPP
#define RFBENCH_TINYSA_TESTS_SPY_HPP

// Every write the plugin made and every reply it read.

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::tinysa_spy {

namespace transport = rfbench::transport;

class SpyStream final : public transport::Stream {
public:
  explicit SpyStream(std::unique_ptr<transport::Stream> inner_stream, std::shared_ptr<std::vector<std::string>> shared_writes = nullptr)
      : inner{std::move(inner_stream)}, shared{std::move(shared_writes)} {}

  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    if(shared != nullptr) {
      shared->emplace_back(data);
    }
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if(reply.has_value()) {
      replies.push_back(*reply);
    }
    return reply;
  }
  [[nodiscard]] std::string_view waiting() const override { return inner->waiting(); }
  void discard_input() override { inner->discard_input(); }

  std::vector<std::string> writes;
  std::vector<std::string> replies;

private:
  std::unique_ptr<transport::Stream> inner;
  // also kept by the caller: the conformance suite reads them after close
  std::shared_ptr<std::vector<std::string>> shared;
};

} // namespace rfbench::tinysa_spy

#endif
