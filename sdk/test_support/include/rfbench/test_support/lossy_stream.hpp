#ifndef RFBENCH_TEST_SUPPORT_LOSSY_STREAM_HPP
#define RFBENCH_TEST_SUPPORT_LOSSY_STREAM_HPP

#include "rfbench/device/device.hpp"
#include "rfbench/test_support/fuzz_device.hpp"
#include "rfbench/transport/stream.hpp"

#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace rfbench::test_support {

/** Loses the connection at one of its calls and stays lost. */
class LossyStream final : public transport::Stream {
public:
  /**
   * @param inner the stream until then
   * @param calls how many writes and reads work
   * @param lost set once the connection is lost
   */
  LossyStream(std::unique_ptr<transport::Stream> inner, std::size_t calls, std::shared_ptr<bool> lost)
      : inner{std::move(inner)}, left{calls}, lost{std::move(lost)} {}

  [[nodiscard]] transport::Result<void> write(std::string_view data) override {
    if(gone()) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "unplugged"});
    }
    return inner->write(data);
  }

  [[nodiscard]] transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(gone()) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "unplugged"});
    }
    return inner->read_until(delimiter, timeout);
  }

  void discard_input() override {
    if(!*lost) {
      inner->discard_input();
    }
  }

private:
  bool gone() {
    if(left == 0) {
      *lost = true;
      return true;
    }
    --left;
    return false;
  }

  std::unique_ptr<transport::Stream> inner;
  std::size_t left;
  std::shared_ptr<bool> lost;
};

using OpenOverStream =
    std::function<device::Result<std::unique_ptr<device::Device>>(std::unique_ptr<transport::Stream>, device::Host &, device::Progress &)>;

/**
 * Replays a recording once per call it holds, the connection lost at that call: the call that meets the loss must say
 * `disconnected`.
 *
 * @param recording the recorded session
 * @param open opens the plugin's device over a stream
 * @param use what the recording does after the open; the first error ends it
 */
inline void lose_the_connection_everywhere(std::filesystem::path const &recording, OpenOverStream const &open,
                                           std::function<device::Result<void>(device::Device &, device::Sink &)> const &use) {
  constexpr std::chrono::seconds budget{60}; // ends a hang only: a loaded machine replays slowly
  auto const lose_after = [&](std::size_t calls, std::atomic<bool> &over) {
    SCOPED_TRACE("lost after " + std::to_string(calls) + " calls");
    auto replayed = transport::replay(recording);
    ASSERT_TRUE(replayed.has_value()) << replayed.error().message;
    auto const lost = std::make_shared<bool>(false);
    QuietHost host;
    FuzzSink sink{budget};
    auto device = open(std::make_unique<LossyStream>(std::move(*replayed), calls, lost), host, sink);
    ASSERT_TRUE(device.has_value() || *lost) << device.error().message;
    auto const result = device.has_value() && !*lost ? use(**device, sink) : device.transform([](auto &) {});
    if(!*lost) {
      over = true;
      EXPECT_TRUE(result.has_value()) << result.error().message;
      EXPECT_GT(calls, 0U);
      return;
    }
    ASSERT_FALSE(result.has_value()) << "the loss is hidden";
    EXPECT_EQ(result.error().code, device::Code::disconnected) << result.error().message;
  };
  // More threads are slower on Windows, whose debug heap has one lock.
  constexpr std::size_t threads = 4;
  std::atomic<std::size_t> next{0};
  std::atomic<bool> over{false};
  std::vector<std::jthread> workers;
  for(std::size_t count = 0; count < threads; ++count) {
    workers.emplace_back([&] {
      while(!over && !::testing::Test::HasFailure()) {
        lose_after(next++, over);
      }
    });
  }
}

} // namespace rfbench::test_support

#endif
