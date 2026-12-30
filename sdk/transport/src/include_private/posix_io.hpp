#ifndef RFBENCH_TRANSPORT_POSIX_IO_HPP
#define RFBENCH_TRANSPORT_POSIX_IO_HPP

#include <chrono>
#include <expected>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::transport::posix {

/** in_use for a device another program has, disconnected for one that is gone, else failed. */
[[nodiscard]] std::unexpected<Error> system_error(std::string const &what);

/** For a read or write on an open connection: a network that lost the other end is disconnected too. */
[[nodiscard]] std::unexpected<Error> connection_error(std::string const &what);

/** `events`: POLLIN or POLLOUT; false on a timeout. A signal does not shorten the wait. */
[[nodiscard]] Result<bool> wait_for(int descriptor, short events, std::chrono::milliseconds timeout) RFBENCH_PRE(descriptor >= 0);

/** `pending` holds the bytes after the delimiter for the next call. The descriptor is non-blocking. */
[[nodiscard]] Result<std::string> read_until(int descriptor, std::string &pending, std::string_view delimiter, std::chrono::milliseconds timeout)
    RFBENCH_PRE(!delimiter.empty());

} // namespace rfbench::transport::posix

#endif
