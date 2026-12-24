// SerialPort on POSIX: termios in raw mode, poll for the timeouts, an exclusive lock against other programs.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <string>
#include <tuple>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "posix_io.hpp"
#include "rfbench/transport/serial_port.hpp"

namespace rfbench::transport {

namespace {

constexpr std::array<std::pair<unsigned, speed_t>, 8> speeds{
    {{9600, B9600}, {19200, B19200}, {38400, B38400}, {57600, B57600}, {115200, B115200}, {230400, B230400}, {460800, B460800}, {921600, B921600}}};
constexpr std::chrono::milliseconds write_timeout{1000};

using posix::system_error;
using posix::wait_for;

} // namespace

struct SerialPort::Impl {
  int descriptor;
  std::string pending; // bytes read and not returned yet
  termios original{};  // the port's settings before open, restored on close
  bool has_original = false;

  explicit Impl(int descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() {
    if(has_original) {
      // The exclusive flag outlives this descriptor while anything else keeps the terminal open.
      std::ignore = ::ioctl(descriptor, TIOCNXCL); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): ioctl's interface is variadic
      std::ignore = ::tcsetattr(descriptor, TCSANOW, &original); // a port that is gone cannot be restored
    }
    ::close(descriptor);
  }
};

SerialPort::SerialPort(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
SerialPort::SerialPort(SerialPort &&other) noexcept = default;
SerialPort &SerialPort::operator=(SerialPort &&other) noexcept = default;
SerialPort::~SerialPort() = default;

Result<SerialPort> SerialPort::open(std::string const &path, unsigned baud) {
  auto const *const speed = std::ranges::find(speeds, baud, &std::pair<unsigned, speed_t>::first);
  if(speed == speeds.end()) {
    return std::unexpected{Error{.status = Status::failed, .message = "unsupported baud rate " + std::to_string(baud)}};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): open's signature is variadic; without O_CREAT no mode follows the flags
  int const descriptor = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if(descriptor < 0) {
    return system_error("open " + path);
  }
  auto impl = std::make_unique<Impl>(descriptor); // closes the port on every return below
  termios settings{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): ioctl's interface is variadic
  if(::flock(descriptor, LOCK_EX | LOCK_NB) != 0 || ::ioctl(descriptor, TIOCEXCL) != 0 ||
     ::tcgetattr(descriptor, &settings) != 0) { // flock: programs that ignore TIOCEXCL
    return system_error("configure " + path);
  }
  impl->original = settings;
  impl->has_original = true;
  ::cfmakeraw(&settings);
  settings.c_cflag |= CLOCAL | CREAD;
  settings.c_cflag &= ~static_cast<tcflag_t>(CSTOPB | CRTSCTS);
  settings.c_cc[VMIN] = 0;
  settings.c_cc[VTIME] = 0;
  if(::cfsetspeed(&settings, speed->second) != 0 || ::tcsetattr(descriptor, TCSANOW, &settings) != 0 || ::tcflush(descriptor, TCIOFLUSH) != 0) {
    return system_error("configure " + path);
  }
  return SerialPort{std::move(impl)};
}

Result<void> SerialPort::write(std::string_view data) {
  while(!data.empty()) {
    ssize_t const written = ::write(impl->descriptor, data.data(), data.size());
    if(written >= 0) {
      data.remove_prefix(static_cast<std::size_t>(written));
    } else if(errno == EAGAIN || errno == EINTR) {
      auto const ready = wait_for(impl->descriptor, POLLOUT, write_timeout);
      if(!ready.has_value()) {
        return std::unexpected{ready.error()};
      }
      if(!ready.value()) {
        return std::unexpected{Error{.status = Status::timeout, .message = "the port does not accept data"}};
      }
    } else {
      return system_error("write");
    }
  }
  return {};
}

Result<std::string> SerialPort::read_until(std::string_view delimiter, std::chrono::milliseconds timeout) {
  return posix::read_until(impl->descriptor, impl->pending, delimiter, timeout);
}

void SerialPort::discard_input() {
  impl->pending.clear();
  std::ignore = ::tcflush(impl->descriptor, TCIFLUSH); // a port that is gone fails the next read anyway
}

} // namespace rfbench::transport
