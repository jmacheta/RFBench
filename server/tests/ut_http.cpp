// The protocol over WebSocket (doc/server.md#tests P4b): the server in-process on port 0, clients with civetweb's
// WebSocket client API, the sim plugin on real time.

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "civetweb.h"

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace {

using rfbench::server::DeviceManager;
using rfbench::server::HttpServer;

// Every wait of a test ends here; the server answers far inside it.
constexpr auto limit = std::chrono::seconds(5);

// One WebSocket client of a test: civetweb's client thread hands it the messages, the test waits for them here.
class WsClient {
public:
  explicit WsClient(std::uint16_t port) {
    char error[256] = {0};
    conn_ = mg_connect_websocket_client("127.0.0.1", static_cast<int>(port), 0, error, sizeof(error), "/ws", nullptr,
                                        &WsClient::on_data, &WsClient::on_close, this);
  }

  WsClient(WsClient const &) = delete;
  WsClient &operator=(WsClient const &) = delete;

  ~WsClient() {
    if (conn_ != nullptr) {
      mg_close_connection(conn_); // joins civetweb's client thread
      conn_ = nullptr;
    }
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
int http_get(std::uint16_t port, std::string const &path, std::string &body) {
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

// A server over the plugin directory the build puts the modules in, on a free port, with an empty webui directory.
class Http : public ::testing::Test {
protected:
  void SetUp() override {
    manager_ = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_HTTP_PLUGINS},
                                               std::vector<std::string>{});
    webui_ = std::filesystem::temp_directory_path() / ("rfbench_ut_http_" + std::to_string(static_cast<long>(getpid())));
    std::filesystem::create_directories(webui_);
    auto started = HttpServer::start(*manager_, "127.0.0.1", 0, webui_);
    ASSERT_TRUE(started.has_value()) << started.error().message;
    server_ = std::make_unique<HttpServer>(std::move(*started));
  }

  void TearDown() override {
    server_.reset(); // stops civetweb and joins the sender threads before the manager goes away
    manager_.reset();
    std::error_code ignored;
    std::filesystem::remove_all(webui_, ignored);
  }

  [[nodiscard]] nlohmann::json request(int id, std::string const &method,
                                       nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", std::move(method)}, {"params", std::move(params)}};
  }

  std::unique_ptr<DeviceManager> manager_;
  std::unique_ptr<HttpServer> server_;
  std::filesystem::path webui_;
};

TEST_F(Http, AWebSocketClientCompletesHello) {
  WsClient client(server_->port());
  ASSERT_TRUE(client.connected());
  client.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_FALSE((*answer)["result"]["client"].get<std::string>().empty());
  EXPECT_EQ((*answer)["result"]["protocol"], 1);
  EXPECT_EQ((*answer)["result"]["server"].get<std::string>().rfind("rfbench ", 0), 0u);
  // The server answers with the plugins it loaded; the sim one is among them.
  bool has_sim = false;
  for (auto const &plugin : (*answer)["result"]["plugins"]) {
    has_sim = has_sim || plugin == "sim";
  }
  EXPECT_TRUE(has_sim);
}

TEST_F(Http, ANonJsonMessageIsAnsweredWithBadRequest) {
  WsClient client(server_->port());
  ASSERT_TRUE(client.connected());
  client.send_raw("{");
  auto const answer = client.wait_answer(nullptr);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["error"]["code"], "bad_request") << answer->dump();
}

TEST_F(Http, AServerOnAPortInUseFailsToStart) {
  auto const second = HttpServer::start(*manager_, "127.0.0.1", server_->port(), webui_);
  ASSERT_FALSE(second.has_value());
  EXPECT_NE(second.error().message.find(std::to_string(server_->port())), std::string::npos) << second.error().message;
}

TEST_F(Http, StoppingTheServerWithAClientConnectedReturns) {
  WsClient client(server_->port());
  ASSERT_TRUE(client.connected());
  client.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  ASSERT_TRUE(client.wait_answer(1).has_value());
  auto const begin = std::chrono::steady_clock::now();
  server_.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - begin, limit);
}

TEST_F(Http, EveryMethodAnswersOverWebSocket) {
  WsClient client(server_->port());
  ASSERT_TRUE(client.connected());
  int next_id = 0;
  auto const ask = [&](std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    int const id = ++next_id;
    client.send(request(id, method, std::move(params)));
    return client.wait_answer(id);
  };
  auto const has_result = [](std::optional<nlohmann::json> const &answer, std::string const &method) {
    EXPECT_TRUE(answer.has_value()) << method;
    if (!answer.has_value()) {
      return nlohmann::json{};
    }
    EXPECT_TRUE(answer->contains("result")) << method << answer->dump();
    return (*answer)["result"];
  };

  auto const hello = has_result(ask("hello", {{"client", "test"}, {"protocol", 1}}), "hello");
  ASSERT_FALSE(hello.is_null());

  // Other modules in the directory may find real devices; only the sim entry is checked.
  auto const discovered = has_result(ask("devices.discover"), "devices.discover");
  ASSERT_FALSE(discovered.is_null());
  bool found_sim = false;
  for (auto const &device : discovered["devices"]) {
    found_sim = found_sim || device["address"] == "sim:analyzer";
  }
  EXPECT_TRUE(found_sim);

  auto const listed = has_result(ask("devices.list"), "devices.list");
  ASSERT_FALSE(listed.is_null());

  auto const opened = has_result(ask("device.open", {{"address", "sim:analyzer?speed=1000"}}), "device.open");
  ASSERT_FALSE(opened.is_null());
  std::string const device = opened.value("device", std::string{});
  ASSERT_FALSE(device.empty());

  auto const taken = has_result(ask("device.take_control", {{"device", device}}), "device.take_control");
  ASSERT_FALSE(taken.is_null());

  auto const watched = has_result(ask("device.watch", {{"device", device}}), "device.watch");
  ASSERT_FALSE(watched.is_null());

  auto const read = has_result(ask("device.read", {{"device", device}, {"ids", nlohmann::json::array()}}), "device.read");
  ASSERT_FALSE(read.is_null());

  auto const written =
      has_result(ask("device.write", {{"device", device},
                                      {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", 1000.0})})}}),
                 "device.write");
  ASSERT_FALSE(written.is_null());

  auto const run = has_result(ask("device.run", {{"device", device}, {"action", "self_test"}}), "device.run");
  ASSERT_FALSE(run.is_null());
  std::string const operation = run.value("operation", std::string{});
  ASSERT_FALSE(operation.empty());

  // The operation may be over by now; its cancel answers with a result or with an error, either way it answers.
  auto const cancelled = ask("operation.cancel", {{"operation", operation}});
  EXPECT_TRUE(cancelled.has_value());

  auto const unwatched = has_result(ask("device.unwatch", {{"device", device}}), "device.unwatch");
  ASSERT_FALSE(unwatched.is_null());

  auto const released = has_result(ask("device.release_control", {{"device", device}}), "device.release_control");
  ASSERT_FALSE(released.is_null());

  auto const closed = has_result(ask("device.close", {{"device", device}}), "device.close");
  ASSERT_FALSE(closed.is_null());
}

TEST_F(Http, AFrameArrivesAsOneBinaryMessage) {
  WsClient client(server_->port());
  ASSERT_TRUE(client.connected());
  client.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  ASSERT_TRUE(client.wait_answer(1).has_value());
  client.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = client.wait_answer(2);
  ASSERT_TRUE(opened.has_value());
  ASSERT_TRUE(opened->contains("result")) << opened->dump();
  std::string const device = (*opened)["result"].value("device", std::string{});
  ASSERT_FALSE(device.empty());
  client.send(request(3, "device.watch", {{"device", device}}));
  ASSERT_TRUE(client.wait_answer(3).has_value());

  // The sender writes one frame per binary message, so the whole message decodes as one frame.
  auto const frame = client.wait_binary();
  ASSERT_TRUE(frame.has_value());
  auto const decoded = rfbench::device::decode_frame(*frame);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
  EXPECT_EQ(decoded->first, device);
  EXPECT_EQ(decoded->second.stream, "spectrum");
  EXPECT_GT(decoded->second.sequence, 0u);
}

TEST_F(Http, StaticFilesAreServed) {
  {
    std::ofstream index{webui_ / "index.html"};
    index << "<html><body>rfbench webui</body></html>\n";
  }

  std::string body;
  EXPECT_EQ(http_get(server_->port(), "/", body), 200);
  EXPECT_NE(body.find("rfbench webui"), std::string::npos) << body;

  body.clear();
  EXPECT_EQ(http_get(server_->port(), "/no-such-file.html", body), 404);

  // A file next to the webui directory is out of the document root.
  std::filesystem::path const outside = webui_.parent_path() / (webui_.filename().string() + "_secret.txt");
  { std::ofstream{outside} << "secret\n"; }
  body.clear();
  EXPECT_EQ(http_get(server_->port(), "/../" + outside.filename().string(), body), 404);
  std::filesystem::remove(outside);

  // A directory is not listed.
  std::filesystem::create_directories(webui_ / "assets");
  { std::ofstream{webui_ / "assets" / "a.js"} << "x\n"; }
  body.clear();
  int const status = http_get(server_->port(), "/assets/", body);
  EXPECT_TRUE(status == 403 || status == 404) << status;
  EXPECT_EQ(body.find("a.js"), std::string::npos) << body;
}

} // namespace