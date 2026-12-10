// The rfb command line's tests (doc/plan.md P4c): the built rfb binary as a child process — `devices` through popen,
// `serve` through posix_spawn, a WebSocket client and plain HTTP against it, on port 18081.

#include <gtest/gtest.h>

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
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
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include <nlohmann/json.hpp>

#include "civetweb.h"

extern char **environ;

namespace {

// The port the serve tests run rfb on; the tests run one after another and the teardown reaps the child.
constexpr std::uint16_t port = 18081;

// Every wait of a test ends here; rfb answers far inside it.
constexpr auto connect_limit = std::chrono::seconds(5);
constexpr auto answer_limit = std::chrono::seconds(5);
constexpr auto exit_limit = std::chrono::seconds(2);

// One WebSocket client of a test: it connects to the rfb process, retrying while that one starts, and the test waits
// for the messages here.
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
   * Connects to the /ws endpoint, retrying every 100 ms until the deadline, because rfb may still be starting.
   *
   * @param port the port rfb listens on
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

  /**
   * Sends one text message to the server.
   *
   * @param message the message, as JSON
   */
  void send(nlohmann::json const &message) {
    std::string const text = message.dump();
    mg_websocket_client_write(conn_, MG_WEBSOCKET_OPCODE_TEXT, text.data(), text.size());
  }

  /**
   * Waits for the answer of one request, skipping the events that come with it.
   *
   * @param id the id of the request
   *
   * @return the message with that id, or nullopt when it did not come
   */
  std::optional<nlohmann::json> wait_answer(nlohmann::json const &id) {
    auto const end = std::chrono::steady_clock::now() + answer_limit;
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

private:
  static int on_data(struct mg_connection *, int bits, char *data, size_t data_len, void *user) {
    auto *self = static_cast<WsClient *>(user);
    std::string const payload(data, data_len);
    {
      std::lock_guard lock{self->mutex_};
      if ((bits & 0xF) == MG_WEBSOCKET_OPCODE_TEXT) {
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

// A fixture over the rfb binary: a temporary web UI directory with an index.html, and the serve child process.
class Rfb : public ::testing::Test {
protected:
  void SetUp() override {
    webui_ = std::filesystem::temp_directory_path() / ("rfbench_ut_rfb_" + std::to_string(static_cast<long>(getpid())));
    std::filesystem::create_directories(webui_);
    std::ofstream index{webui_ / "index.html"};
    index << "<html><body>rfbench ut rfb</body></html>\n";
  }

  void TearDown() override {
    if (pid_ > 0) {
      int status = 0;
      if (waitpid(pid_, &status, WNOHANG) == 0) {
        kill(pid_, SIGKILL);
        waitpid(pid_, &status, 0);
      }
      pid_ = -1;
    }
    std::error_code ignored;
    std::filesystem::remove_all(webui_, ignored);
  }

  /**
   * Starts rfb serve on the test port with the fixture's web UI directory and keeps the child's pid.
   */
  void spawn_serve() {
    std::string rfb = RFBENCH_RFB;
    std::string port_text = std::to_string(port);
    std::string webui = webui_.string();
    char *argv[] = {rfb.data(), const_cast<char *>("serve"), const_cast<char *>("--port"), port_text.data(),
                    const_cast<char *>("--webui"), webui.data(), nullptr};
    EXPECT_EQ(posix_spawn(&pid_, argv[0], nullptr, nullptr, argv, environ), 0);
  }

  pid_t pid_ = -1;
  std::filesystem::path webui_;
};

TEST_F(Rfb, RfbDevicesListsTheSimDevice) {
  // Both paths are quoted so that a build tree with a space in it still runs.
  std::string const command =
      "\"" + std::string{RFBENCH_RFB} + "\" devices --plugins \"" + RFBENCH_UT_SERVER_PLUGINS + "\"";
  FILE *const pipe = popen(command.c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  std::string output;
  char line[1024];
  while (fgets(line, sizeof(line), pipe) != nullptr) {
    output += line;
  }
  int const status = pclose(pipe);
  ASSERT_TRUE(WIFEXITED(status)) << output;
  EXPECT_EQ(WEXITSTATUS(status), 0) << output;

  // Other modules in the directory may find real devices on the bench; only the sim entry is checked.
  bool found = false;
  std::istringstream stream{output};
  std::string row;
  while (std::getline(stream, row)) {
    found = found || row.starts_with("sim:analyzer");
  }
  EXPECT_TRUE(found) << output;
}

TEST_F(Rfb, RfbServeAnswersHelloAndServesTheWebUi) {
  spawn_serve();
  ASSERT_GT(pid_, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  client.send({{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 1}}}});
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_FALSE((*answer)["result"].value("client", std::string{}).empty());
  EXPECT_EQ((*answer)["result"].value("protocol", 0), 1);

  std::string body;
  EXPECT_EQ(http_get(port, "/", body), 200);
  EXPECT_NE(body.find("rfbench ut rfb"), std::string::npos) << body;
}

TEST_F(Rfb, RfbServeEndsWithin2SecondsOnSigint) {
  spawn_serve();
  ASSERT_GT(pid_, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  ASSERT_EQ(kill(pid_, SIGINT), 0);
  auto const begin = std::chrono::steady_clock::now();
  int status = 0;
  bool exited = false;
  while (std::chrono::steady_clock::now() - begin < exit_limit) {
    pid_t const done = waitpid(pid_, &status, WNOHANG);
    if (done == pid_) {
      exited = true;
      break;
    }
    if (done < 0) {
      break; // waitpid failed; the expectations below report it
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_TRUE(exited);
  if (exited) {
    pid_ = -1; // reaped here; the teardown must not signal a reused pid
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
  }
}

} // namespace