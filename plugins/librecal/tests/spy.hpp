#ifndef RFBENCH_LIBRECAL_TESTS_SPY_HPP
#define RFBENCH_LIBRECAL_TESTS_SPY_HPP

// The spy of a replayed LibreCAL stream: every command the plugin wrote, without its line end.

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::librecal_spy {

class SpyStream final : public transport::Stream {
public:
  SpyStream(std::unique_ptr<transport::Stream> inner_stream, std::shared_ptr<std::vector<std::string>> log)
      : inner{std::move(inner_stream)}, sent{std::move(log)} {}

  transport::Result<void> write(std::string_view data) override {
    std::string_view command = data;
    while (command.ends_with('\n') || command.ends_with('\r')) {
      command.remove_suffix(1);
    }
    sent->emplace_back(command);
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    return inner->read_until(delimiter, timeout);
  }
  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<transport::Stream> inner;
  std::shared_ptr<std::vector<std::string>> sent;
};

} // namespace rfbench::librecal_spy

#endif
