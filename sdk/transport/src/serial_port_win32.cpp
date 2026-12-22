// SerialPort on Windows: a COM port opened without sharing, overlapped transfers for the timeouts.
#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <string>
#include <tuple>
#include <utility>

#include <windows.h>

#include "rfbench/transport/serial_port.hpp"
#include "win32_io.hpp"

namespace rfbench::transport {

namespace {

constexpr std::array<unsigned, 8> speeds{9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};
constexpr std::chrono::milliseconds write_timeout{1000};

using win32::system_error;

} // namespace

struct SerialPort::Impl {
  HANDLE port;
  HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr); // one transfer at a time: a stream has one thread
  std::string pending;                                       // bytes read and not returned yet
  DCB original{};                                            // the port's settings before open, restored on close
  bool has_original = false;

  explicit Impl(HANDLE port) : port{port} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() {
    if (has_original) {
      std::ignore = SetCommState(port, &original); // a port that is gone cannot be restored
    }
    CloseHandle(port);
    CloseHandle(done);
  }

  /**
   * Waits for the transfer that a ReadFile or WriteFile started, and cancels it when the time is up.
   *
   * @param started what ReadFile or WriteFile returned
   * @param transfer its OVERLAPPED
   * @param timeout how long to wait
   * @param what the call, for the error
   *
   * @return the bytes transferred, which on a timeout is what arrived before the cancel
   */
  [[nodiscard]] Result<std::size_t> finish(BOOL started, OVERLAPPED &transfer, std::chrono::milliseconds timeout, char const *what) const {
    if (started == FALSE) {
      if (DWORD const code = GetLastError(); code != ERROR_IO_PENDING) {
        return system_error(what, code);
      }
      constexpr std::chrono::milliseconds longest{INFINITE - 1};
      if (WaitForSingleObject(done, static_cast<DWORD>(std::min(timeout, longest).count())) == WAIT_TIMEOUT) {
        CancelIoEx(port, &transfer);
      }
    }
    DWORD count = 0;
    if (GetOverlappedResult(port, &transfer, &count, TRUE) == FALSE) {
      if (DWORD const code = GetLastError(); code != ERROR_OPERATION_ABORTED) {
        return system_error(what, code);
      }
    }
    return count;
  }
};

SerialPort::SerialPort(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
SerialPort::SerialPort(SerialPort &&other) noexcept = default;
SerialPort &SerialPort::operator=(SerialPort &&other) noexcept = default;
SerialPort::~SerialPort() = default;

Result<SerialPort> SerialPort::open(std::string const &path, unsigned baud) {
  if (std::ranges::find(speeds, baud) == speeds.end()) {
    return std::unexpected{Error{.status = Status::failed, .message = "unsupported baud rate " + std::to_string(baud)}};
  }
  // COM10 and above open only with the device namespace
  std::string const device = path.starts_with("\\\\") ? path : "\\\\.\\" + path;
  HANDLE const port = CreateFileW(win32::widen(device).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED, nullptr);
  if (port == INVALID_HANDLE_VALUE) {
    return system_error("open " + path, GetLastError());
  }
  auto impl = std::make_unique<Impl>(port); // closes the port on every return below
  DCB settings{};
  settings.DCBlength = sizeof(settings);
  if (GetCommState(port, &settings) == FALSE) {
    return system_error("configure " + path, GetLastError());
  }
  impl->original = settings;
  impl->has_original = true;
  settings.BaudRate = baud;
  settings.ByteSize = 8;
  settings.Parity = NOPARITY;
  settings.StopBits = ONESTOPBIT;
  settings.fBinary = TRUE;
  settings.fParity = FALSE;
  settings.fOutxCtsFlow = FALSE;
  settings.fOutxDsrFlow = FALSE;
  settings.fDsrSensitivity = FALSE;
  settings.fDtrControl = DTR_CONTROL_ENABLE; // USB CDC devices send only while the host asserts it
  settings.fRtsControl = RTS_CONTROL_ENABLE;
  settings.fOutX = FALSE;
  settings.fInX = FALSE;
  settings.fNull = FALSE;
  settings.fErrorChar = FALSE;
  settings.fAbortOnError = FALSE;
  // a read returns with what is there, and waits for the first byte until it is cancelled
  COMMTIMEOUTS timeouts{.ReadIntervalTimeout = MAXDWORD,
                        .ReadTotalTimeoutMultiplier = MAXDWORD,
                        .ReadTotalTimeoutConstant = MAXDWORD - 1,
                        .WriteTotalTimeoutMultiplier = 0,
                        .WriteTotalTimeoutConstant = 0};
  if (SetCommState(port, &settings) == FALSE || SetCommTimeouts(port, &timeouts) == FALSE ||
      PurgeComm(port, PURGE_RXCLEAR | PURGE_TXCLEAR) == FALSE) {
    return system_error("configure " + path, GetLastError());
  }
  return SerialPort{std::move(impl)};
}

Result<void> SerialPort::write(std::string_view data) {
  while (!data.empty()) {
    OVERLAPPED transfer{};
    transfer.hEvent = impl->done;
    BOOL const started = WriteFile(impl->port, data.data(), static_cast<DWORD>(data.size()), nullptr, &transfer);
    auto const written = impl->finish(started, transfer, write_timeout, "write");
    if (!written.has_value()) {
      return std::unexpected{written.error()};
    }
    if (*written == 0) {
      return std::unexpected{Error{.status = Status::timeout, .message = "the port does not accept data"}};
    }
    data.remove_prefix(*written);
  }
  return {};
}

Result<std::string> SerialPort::read_until(std::string_view delimiter, std::chrono::milliseconds timeout) {
  return win32::read_until(
      [this](std::span<char> buffer, std::chrono::milliseconds left) -> Result<std::size_t> {
        OVERLAPPED transfer{};
        transfer.hEvent = impl->done;
        BOOL const started = ReadFile(impl->port, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &transfer);
        return impl->finish(started, transfer, left, "read");
      },
      impl->pending, delimiter, timeout);
}

void SerialPort::discard_input() {
  impl->pending.clear();
  std::ignore = PurgeComm(impl->port, PURGE_RXCLEAR); // a port that is gone fails the next read anyway
}

} // namespace rfbench::transport
