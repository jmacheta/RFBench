#ifndef RFBENCH_SERVER_TESTS_WS_CLIENT_HPP
#define RFBENCH_SERVER_TESTS_WS_CLIENT_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <nlohmann/json.hpp>

#include "civetweb.h"

class WsClient {
public:
  WsClient() = default;
  WsClient(WsClient const &) = delete;
  WsClient &operator=(WsClient const &) = delete;

  ~WsClient() {
    if(conn != nullptr) {
      mg_close_connection(conn); // joins civetweb's client thread
      conn = nullptr;
    }
  }

  /** Retries every 100 ms: the server may still be starting. */
  bool connect(std::uint16_t port, std::chrono::steady_clock::time_point end) {
    while(std::chrono::steady_clock::now() < end) {
      char error[256] = {0};
      conn = mg_connect_websocket_client("127.0.0.1", static_cast<int>(port), 0, error, sizeof(error), "/ws", nullptr, &WsClient::on_data,
                                         &WsClient::on_close, this);
      if(conn != nullptr) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
  }

  [[nodiscard]] bool connected() const { return conn != nullptr; }

  // Without it the client looks like one whose network went silent.
  std::atomic_bool answers_pings{true};

  // false: nothing more is read from the socket. Set it back to true before the client is destroyed.
  std::atomic_bool reads{true};

  // Makes the socket to `port` take little, so that a stall soon reaches the sender. False where it cannot be found.
  static bool take_little(std::uint16_t port) {
    bool found = false;
#ifndef _WIN32
    constexpr int most_fds = 1024;
    constexpr int little = 64 * 1024;
    for(int fd = 3; fd < most_fds; ++fd) { // civetweb does not tell its socket
      sockaddr_in peer{};
      socklen_t length = sizeof(peer);
      if(getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &length) == 0 && peer.sin_family == AF_INET && ntohs(peer.sin_port) == port) {
        found = setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &little, sizeof(little)) == 0;
      }
    }
#endif
    return found;
  }

  bool wait_closed(std::chrono::milliseconds patience) {
    std::unique_lock lock{mutex};
    return cv.wait_for(lock, patience, [this] { return closed; });
  }

  void send(nlohmann::json const &message) { send_raw(message.dump()); }

  void send_raw(std::string const &text) { mg_websocket_client_write(conn, MG_WEBSOCKET_OPCODE_TEXT, text.data(), text.size()); }

  /** As a browser sends a large message; up to 125 bytes a frame. civetweb's own write always sends one frame. */
  void send_in_two(std::string const &text) {
    auto const frame = [this](unsigned char first, std::string const &payload) {
      // A client's frames are masked; a key of zeros leaves the payload as it is.
      std::string out{static_cast<char>(first), static_cast<char>(0x80U | payload.size()), 0, 0, 0, 0};
      out += payload;
      mg_write(conn, out.data(), out.size());
    };
    std::size_t const half = text.size() / 2;
    frame(0x01, text.substr(0, half)); // text, more to come
    frame(0x80, text.substr(half));    // continuation, the last one
  }

  /** A null id takes the answer to a message that is not JSON. */
  std::optional<nlohmann::json> wait_answer(nlohmann::json const &id) {
    auto const end = std::chrono::steady_clock::now() + limit;
    std::unique_lock lock{mutex};
    for(;;) {
      auto const found =
          std::find_if(texts.begin(), texts.end(), [id](nlohmann::json const &message) { return message.contains("id") && message["id"] == id; });
      if(found != texts.end()) {
        nlohmann::json answer = *found;
        texts.erase(found);
        return std::optional<nlohmann::json>{std::move(answer)};
      }
      auto const left = end - std::chrono::steady_clock::now();
      if(left <= std::chrono::milliseconds::zero() || closed) {
        return std::nullopt;
      }
      cv.wait_for(lock, left);
    }
  }

  std::optional<std::string> wait_binary() {
    auto const end = std::chrono::steady_clock::now() + limit;
    std::unique_lock lock{mutex};
    for(;;) {
      if(!binary.empty()) {
        std::string frame = std::move(binary.front());
        binary.pop_front();
        return std::optional<std::string>{std::move(frame)};
      }
      auto const left = end - std::chrono::steady_clock::now();
      if(left <= std::chrono::milliseconds::zero() || closed) {
        return std::nullopt;
      }
      cv.wait_for(lock, left);
    }
  }

private:
  static int on_data(struct mg_connection *from, int bits, char *data, size_t data_len, void *user) {
    auto *self = static_cast<WsClient *>(user);
    while(!self->reads) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::string const payload(data, data_len);
    if((bits & 0xF) == MG_WEBSOCKET_OPCODE_PING && self->answers_pings) {
      mg_websocket_client_write(from, MG_WEBSOCKET_OPCODE_PONG, data, data_len);
    }
    {
      std::lock_guard lock{self->mutex};
      if((bits & 0xF) == MG_WEBSOCKET_OPCODE_BINARY) {
        self->binary.push_back(payload);
      } else if((bits & 0xF) == MG_WEBSOCKET_OPCODE_TEXT) {
        auto const message = nlohmann::json::parse(payload, nullptr, false);
        if(!message.is_discarded()) {
          self->texts.push_back(message);
        }
      }
    }
    self->cv.notify_all();
    return 1;
  }

  static void on_close(const struct mg_connection *, void *user) {
    auto *self = static_cast<WsClient *>(user);
    {
      std::lock_guard lock{self->mutex};
      self->closed = true;
    }
    self->cv.notify_all();
  }

  static constexpr auto limit = std::chrono::seconds(30);

  struct mg_connection *conn = nullptr;
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<nlohmann::json> texts;
  std::deque<std::string> binary;
  bool closed = false;
};

/** The status code, or -1 when the connection or the response failed. */
inline int http_get(std::uint16_t port, std::string const &path, std::string &body) {
  char error[256] = {0};
  struct mg_connection *conn = mg_connect_client("127.0.0.1", static_cast<int>(port), 0, error, sizeof(error));
  if(conn == nullptr) {
    return -1;
  }
  mg_printf(conn, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", path.c_str());
  if(mg_get_response(conn, error, sizeof(error), 5000) < 0) {
    mg_close_connection(conn);
    return -1;
  }
  auto const *info = mg_get_response_info(conn);
  int const status = (info != nullptr) ? info->status_code : -1;
  char buf[4096];
  for(;;) {
    int const n = mg_read(conn, buf, sizeof(buf));
    if(n <= 0) {
      break;
    }
    body.append(buf, static_cast<std::size_t>(n));
  }
  mg_close_connection(conn);
  return status;
}

#endif // RFBENCH_SERVER_TESTS_WS_CLIENT_HPP
