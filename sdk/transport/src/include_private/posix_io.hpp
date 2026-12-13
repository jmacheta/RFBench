#ifndef RFBENCH_TRANSPORT_POSIX_IO_HPP
#define RFBENCH_TRANSPORT_POSIX_IO_HPP

#include <chrono>
#include <expected>
#include <string>
#include <string_view>

#include "rfbench/transport/stream.hpp"

// What the POSIX streams share: errors of system calls, waiting with poll, and reading up to a delimiter.

namespace rfbench::transport::posix {

/**
 * Makes an error of the last failed system call.
 *
 * @param what what was being done
 *
 * @return the error: in_use for a device another program has, disconnected for one that is gone, else failed
 */
[[nodiscard]] std::unexpected<Error> system_error(std::string const &what);

/**
 * Waits until a file descriptor is ready; a signal does not shorten the wait.
 *
 * @param descriptor the file descriptor
 * @param events POLLIN or POLLOUT
 * @param timeout how long to wait
 *
 * @return true when it is ready, false on a timeout
 */
[[nodiscard]] Result<bool> wait_for(int descriptor, short events, std::chrono::milliseconds timeout);

/**
 * Reads up to and including a delimiter, keeping the bytes after it for the next call.
 *
 * @param descriptor the file descriptor, non-blocking
 * @param pending the bytes read and not returned yet
 * @param delimiter the bytes that end the reply
 * @param timeout how long to wait for the delimiter
 *
 * @return the bytes with the delimiter at their end, or why there are none
 */
[[nodiscard]] Result<std::string> read_until(int descriptor, std::string &pending, std::string_view delimiter,
                                             std::chrono::milliseconds timeout);

} // namespace rfbench::transport::posix

#endif
