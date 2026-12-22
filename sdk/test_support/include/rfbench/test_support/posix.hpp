#ifndef RFBENCH_TEST_SUPPORT_POSIX_HPP
#define RFBENCH_TEST_SUPPORT_POSIX_HPP

// The POSIX names the tests use, on Windows too: the environment, the process id, and loopback sockets.

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>

#  include <process.h>
#  pragma comment(lib, "ws2_32.lib")

#  include <cstdlib>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <unistd.h>

#  include <cstdlib>
#endif

#ifdef _WIN32
using ssize_t = int;
using socklen_t = int;

inline int poll(pollfd *descriptors, unsigned long count, int timeout_ms) { return WSAPoll(descriptors, count, timeout_ms); }

inline int setenv(char const *name, char const *value, int overwrite) {
  return overwrite == 0 && std::getenv(name) != nullptr ? 0 : _putenv_s(name, value);
}
inline int unsetenv(char const *name) { return _putenv_s(name, ""); }
inline int getpid() { return _getpid(); }

namespace rfbench::test_support {

// Winsock is started before the first test of a program that includes this.
inline int const winsock_started = [] {
  WSADATA data{};
  return WSAStartup(MAKEWORD(2, 2), &data);
}();

using socket_t = SOCKET;
inline int close_socket(socket_t descriptor) { return closesocket(descriptor); }

} // namespace rfbench::test_support
#else
namespace rfbench::test_support {

using socket_t = int;
inline int close_socket(socket_t descriptor) { return ::close(descriptor); }

} // namespace rfbench::test_support
#endif

#endif
