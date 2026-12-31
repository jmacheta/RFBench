#ifndef RFBENCH_TRANSPORT_READ_UNTIL_HPP
#define RFBENCH_TRANSPORT_READ_UNTIL_HPP

#include <chrono>
#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// Waits up to `timeout` for the first byte; 0 on a timeout.
using ReadSome = std::function<Result<std::size_t>(std::span<char> buffer, std::chrono::milliseconds timeout)>;

/** `pending` holds the bytes after the delimiter for the next call. */
[[nodiscard]] Result<std::string> read_until(ReadSome const &read_some, std::string &pending, std::string_view delimiter,
                                             std::chrono::milliseconds timeout) RFBENCH_PRE(!delimiter.empty());

} // namespace rfbench::transport

#endif
