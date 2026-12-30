#include "win32_io.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <system_error>

#include <windows.h>

namespace rfbench::transport::win32 {

std::unexpected<Error> system_error(std::string const &what, unsigned long code) {
  Status status = Status::failed;
  switch(code) {
  case ERROR_ACCESS_DENIED: // a COM port that another program has open
  case ERROR_SHARING_VIOLATION:
  case ERROR_BUSY:
    status = Status::in_use;
    break;
  case ERROR_DEVICE_NOT_CONNECTED:
  case ERROR_BAD_COMMAND: // what the USB serial driver answers once its device is unplugged
  case ERROR_GEN_FAILURE:
  case ERROR_NO_SUCH_DEVICE:
  case ERROR_BROKEN_PIPE:
  case ERROR_NETNAME_DELETED:
  case 10053: // WSAECONNABORTED
  case 10054: // WSAECONNRESET
  case 10058: // WSAESHUTDOWN
    status = Status::disconnected;
    break;
  default:
    break;
  }
  return std::unexpected{Error{.status = status, .message = what + ": " + std::system_category().message(static_cast<int>(code))}};
}

std::unexpected<Error> connection_error(std::string const &what, unsigned long code) {
  auto error = system_error(what, code);
  switch(code) {
  case 10050: // WSAENETDOWN
  case 10051: // WSAENETUNREACH
  case 10052: // WSAENETRESET
  case 10057: // WSAENOTCONN
  case 10060: // WSAETIMEDOUT
  case 10065: // WSAEHOSTUNREACH
    error.error().status = Status::disconnected;
    break;
  default:
    break;
  }
  return error;
}

std::wstring widen(std::string_view text) {
  int const length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
  return wide;
}

std::string narrow(std::wstring_view text) {
  int const length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string bytes(static_cast<std::size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), length, nullptr, nullptr);
  return bytes;
}

Result<std::string> read_until(ReadSome const &read_some, std::string &pending, std::string_view delimiter, std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()}; // a longer one would overflow the clock
  auto const deadline = std::chrono::steady_clock::now() + std::min(timeout, longest);
  std::size_t searched = 0; // the bytes of pending that cannot start the delimiter
  while(true) {
    if(auto const found = pending.find(delimiter, searched); found != std::string::npos) {
      std::string reply = pending.substr(0, found + delimiter.size());
      pending.erase(0, reply.size());
      return reply;
    }
    searched = pending.size() >= delimiter.size() ? pending.size() - delimiter.size() + 1 : 0;
    auto const left =
        std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
    std::array<char, 4096> chunk{};
    auto const count = read_some(chunk, left);
    if(!count.has_value()) {
      return std::unexpected{count.error()};
    }
    if(*count == 0) {
      return std::unexpected{Error{.status = Status::timeout, .message = "no " + std::to_string(delimiter.size()) + "-byte delimiter in time"}};
    }
    pending.append(chunk.data(), *count);
  }
}

} // namespace rfbench::transport::win32
