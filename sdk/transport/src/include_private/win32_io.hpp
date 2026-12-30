#ifndef RFBENCH_TRANSPORT_WIN32_IO_HPP
#define RFBENCH_TRANSPORT_WIN32_IO_HPP

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::transport::win32 {

/**
 * `code`: from GetLastError or WSAGetLastError. in_use for a device another program has, disconnected for one that is gone,
 * else failed.
 */
[[nodiscard]] std::unexpected<Error> system_error(std::string const &what, unsigned long code);

/** For a read or write on an open socket: a network that lost the other end is disconnected too. */
[[nodiscard]] std::unexpected<Error> connection_error(std::string const &what, unsigned long code);

[[nodiscard]] std::wstring widen(std::string_view text);

[[nodiscard]] std::string narrow(std::wstring_view text);

// Waits up to `timeout` for the first byte; 0 on a timeout.
using ReadSome = std::function<Result<std::size_t>(std::span<char> buffer, std::chrono::milliseconds timeout)>;

/** `pending` holds the bytes after the delimiter for the next call. */
[[nodiscard]] Result<std::string> read_until(ReadSome const &read_some, std::string &pending, std::string_view delimiter,
                                             std::chrono::milliseconds timeout) RFBENCH_PRE(!delimiter.empty());

} // namespace rfbench::transport::win32

#endif
