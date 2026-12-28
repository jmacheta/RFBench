// The fake stream of the fuzz targets: its replies are the fuzzer's bytes.
#ifndef RFBENCH_TEST_SUPPORT_FUZZ_STREAM_HPP
#define RFBENCH_TEST_SUPPORT_FUZZ_STREAM_HPP

#include "rfbench/transport/stream.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace rfbench::test_support {

/**
 * A stream whose input is fixed: read_until gives the bytes up to the delimiter, a timeout for the first `timeouts`
 * delimiters that are missing (the bytes stay), and a disconnect after that, so that no call waits for its own timeout.
 * Each discard_input drops the next line when the low bit of `drops` is set, and shifts `drops` right by one.
 * Gated: every write releases one reply (a device answers a command), and a read without a released reply times out,
 * so that the plugin's reads of stale input see nothing.
 */
class FuzzStream final : public transport::Stream {
public:
  /**
   * @param input the bytes the device answers with
   * @param timeouts how many missing delimiters report a timeout before the stream reports a disconnect
   * @param drops one bit per discard_input: set, the call drops the next line
   * @param gated whether every write releases one reply
   */
  FuzzStream(std::string input, int timeouts, std::uint8_t drops, bool gated = false)
      : input{std::move(input)}, timeouts{timeouts}, drops{drops}, gated{gated} {}

  /**
   * Accepts the bytes and drops them; the input does not depend on what was sent.
   *
   * @return nothing
   */
  [[nodiscard]] transport::Result<void> write(std::string_view) override {
    if(gated) {
      ++released;
    }
    return {};
  }

  /**
   * Gives the next reply up to the delimiter; the timeout argument is not waited for.
   *
   * @return the bytes with the delimiter, or a timeout or disconnect when there is no delimiter
   */
  [[nodiscard]] transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds) override {
    if(gated && released == 0) {
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "no reply released"});
    }
    if(position < input.size() && input[position] == silence) {
      ++position;
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "no answer"});
    }
    auto const end = input.find(delimiter, position);
    if(end != std::string::npos) {
      std::string reply = input.substr(position, end + delimiter.size() - position);
      position = end + delimiter.size();
      if(gated) {
        --released;
      }
      return reply;
    }
    if(timeouts > 0) {
      --timeouts;
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "no delimiter yet"});
    }
    position = input.size();
    return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "the fuzz input ended"});
  }

  /**
   * Drops the next line when the drop bit says so; a real device sends nothing unasked, so there is otherwise no stale
   * input to drop and the remaining input stays for the next reply.
   */
  void discard_input() override {
    if((drops & 1U) != 0) {
      auto const end = input.find('\n', position);
      position = end == std::string::npos ? input.size() : end + 1;
    }
    drops = static_cast<std::uint8_t>(drops >> 1U);
  }

  /** In the place of a reply: the device does not answer this once. */
  static constexpr char silence = '\x15';

private:
  std::string input;
  std::size_t position = 0;
  int timeouts;
  std::uint8_t drops;
  bool gated;
  int released = 0;
};

} // namespace rfbench::test_support

#endif
