#ifndef RFBENCH_TRANSPORT_WIN32_IO_HPP
#define RFBENCH_TRANSPORT_WIN32_IO_HPP

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "rfbench/transport/stream.hpp"

// What the Windows sources share: errors of system calls, UTF-8 and UTF-16, and reading up to a delimiter.

namespace rfbench::transport::win32 {

/**
 * Makes an error of a failed system or Winsock call.
 *
 * @param what what was being done
 * @param code what GetLastError or WSAGetLastError said
 *
 * @return the error: in_use for a device another program has, disconnected for one that is gone, else failed
 */
[[nodiscard]] std::unexpected<Error> system_error(std::string const &what, unsigned long code);

[[nodiscard]] std::wstring widen(std::string_view text);

[[nodiscard]] std::string narrow(std::wstring_view text);

// One read of at most `buffer.size()` bytes that waits up to `timeout` for the first one: the count, 0 on a timeout.
using ReadSome = std::function<Result<std::size_t>(std::span<char> buffer, std::chrono::milliseconds timeout)>;

/**
 * Reads up to and including a delimiter, keeping the bytes after it for the next call.
 *
 * @param read_some the stream's read
 * @param pending the bytes read and not returned yet
 * @param delimiter the bytes that end the reply
 * @param timeout how long to wait for the delimiter
 *
 * @return the bytes with the delimiter at their end, or why there are none
 */
[[nodiscard]] Result<std::string> read_until(ReadSome const &read_some, std::string &pending, std::string_view delimiter,
                                             std::chrono::milliseconds timeout);

} // namespace rfbench::transport::win32

#endif
