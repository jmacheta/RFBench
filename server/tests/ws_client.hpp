#ifndef RFBENCH_SERVER_TESTS_WS_CLIENT_HPP
#define RFBENCH_SERVER_TESTS_WS_CLIENT_HPP

// The WebSocket and plain-HTTP test clients of the server tests (doc/server.md#tests), shared by ut_http.cpp and
// ut_rfb.cpp; every wait ends at the class's limit, the server answers far inside it.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "civetweb.h"

// A client of the /ws endpoint: it collects the text and binary messages that arrive and answers waits from them.
class WsClient {
public:
  WsClient() = default;
  WsClient(WsClient const &) = delete;
  WsClient &operator=(WsClient const &) = delete;

  ~WsClient() {
    if (conn_ != nullptr) {
      mg_close_connection(conn_); // joins civetweb's client thread
      conn_ = nullptr;
    }
  }

  /**
   * Connects to the /ws endpoint, retrying every 100 ms until the deadline, because the server may still be starting.
   *
   * @param port the port the server listens on
   * @param end when to give up
   *
   * @return true when the connection is up
   */
  bool connect(std::uint16_t port, std::chrono::steady_clock::time_point end) {
    while (std::chrono::steady_clock::now() < end) {
      char error[256] = {0};
      conn_ = mg_connect_websocket_client("127.0.0.1", static_cast<int>(port), 0, error, sizeof(error), "/ws", nullptr,
                                          &WsClient::on_data, &WsClient::on_close, this);
      if (conn_ != nullptr) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
  }

  [[nodiscard]] bool connected() const { return conn_ != nullptr; }

  /**
   * Sends one text message to the server.
   *
   * @param message the message, as JSON
   */
  void send(nlohmann::json const &message) { send_raw(message.dump()); }

  /**
   * Sends one text message to the server as it is.
   *
   * @param text the message bytes
   */
  void send_raw(std::string const &text) {
    mg_websocket_client_write(conn_, MG_WEBSOCKET_OPCODE_TEXT, text.data(), text.size());
  }

  /**
   * Waits for the answer of one request, skipping the events that come with it.
   *
   * @param id the id of the request; null for the answer to a message that is not JSON
   *
   * @return the message with that id, or nullopt when it did not come
   */
  std::optional<nlohmann::json> wait_answer(nlohmann::json const &id) {
    auto const end = std::chrono::steady_clock::now() + limit;
    std::unique_lock lock{mutex_};
    for (;;) {
      auto const found = std::find_if(texts_.begin(), texts_.end(),
                                      [id](nlohmann::json const &message) {
                                        return message.contains("id") && message["id"] == id;
                                      });
      if (found != texts_.end()) {
        nlohmann::json answer = *found;
        texts_.erase(found);
        return std::optional<nlohmann::json>{std::move(answer)};
      }
      auto const left = end - std::chrono::steady_clock::now();
      if (left <= std::chrono::milliseconds::zero() || closed_) {
        return std::nullopt;
      }
      cv_.wait_for(lock, left);
    }
  }

  /**
   * Waits for the next binary message.
   *
   * @return the message bytes, or nullopt when none came
   */
  std::optional<std::string> wait_binary() {
    auto const end = std::chrono::steady_clock::now() + limit;
    std::unique_lock lock{mutex_};
    for (;;) {
      if (!binary_.empty()) {
        std::string frame = std::move(binary_.front());
        binary_.pop_front();
        return std::optional<std::string>{std::move(frame)};
      }
      auto const left = end - std::chrono::steady_clock::now();
      if (left <= std::chrono::milliseconds::zero() || closed_) {
        return std::nullopt;
      }
      cv_.wait_for(lock, left);
    }
  }

private:
  static int on_data(struct mg_connection *, int bits, char *data, size_t data_len, void *user) {
    auto *self = static_cast<WsClient *>(user);
    std::string const payload(data, data_len);
    {
      std::lock_guard lock{self->mutex_};
      if ((bits & 0xF) == MG_WEBSOCKET_OPCODE_BINARY) {
        self->binary_.push_back(payload);
      } else if ((bits & 0xF) == MG_WEBSOCKET_OPCODE_TEXT) {
        auto const message = nlohmann::json::parse(payload, nullptr, false);
        if (!message.is_discarded()) {
          self->texts_.push_back(message);
        }
      }
    }
    self->cv_.notify_all();
    return 1;
  }

  static void on_close(const struct mg_connection *, void *user) {
    auto *self = static_cast<WsClient *>(user);
    {
      std::lock_guard lock{self->mutex_};
      self->closed_ = true;
    }
    self->cv_.notify_all();
  }

  static constexpr auto limit = std::chrono::seconds(5);

  struct mg_connection *conn_ = nullptr;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<nlohmann::json> texts_;
  std::deque<std::string> binary_;
  bool closed_ = false;
};

/**
 * GETs one path over plain HTTP.
 *
 * @param port the server's port
 * @param path the URI to request
 * @param body the response body, filled in
 *
 * @return the response's status code, or -1 when the connection or the response failed
 */
inline int http_get(std::uint16_t port, std::string const &path, std::string &body) {
  char error[256] = {0};
  struct mg_connection *conn = mg_connect_client("127.0.0.1", static_cast<int>(port), 0, error, sizeof(error));
  if (conn == nullptr) {
    return -1;
  }
  mg_printf(conn, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", path.c_str());
  if (mg_get_response(conn, error, sizeof(error), 5000) < 0) {
    mg_close_connection(conn);
    return -1;
  }
  auto const *info = mg_get_response_info(conn);
  int const status = (info != nullptr) ? info->status_code : -1;
  char buf[4096];
  for (;;) {
    int const n = mg_read(conn, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    body.append(buf, static_cast<std::size_t>(n));
  }
  mg_close_connection(conn);
  return status;
}

#endif // RFBENCH_SERVER_TESTS_WS_CLIENT_HPP