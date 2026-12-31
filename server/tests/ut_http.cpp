#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"
#include "rfbench/server/logging.hpp"
#include "rfbench/test_support/data_directory.hpp"
#include "rfbench/test_support/posix.hpp"
#include "ws_client.hpp"

namespace {

using rfbench::server::DeviceManager;
using rfbench::server::HttpServer;

constexpr auto limit = std::chrono::seconds(30);

class Http : public ::testing::Test {
protected:
  void SetUp() override {
    manager =
        std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_HTTP_PLUGINS, RFBENCH_UT_EVTEST}, std::vector<std::string>{});
    webui = std::filesystem::temp_directory_path() / ("rfbench_ut_http_" + std::to_string(static_cast<long>(getpid())));
    std::filesystem::create_directories(webui);
    auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui);
    ASSERT_TRUE(started.has_value()) << started.error().message;
    server = std::make_unique<HttpServer>(std::move(*started));
  }

  void TearDown() override {
    server.reset(); // stops civetweb and joins the sender threads before the manager goes away
    manager.reset();
    std::error_code ignored;
    std::filesystem::remove_all(webui, ignored);
  }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  rfbench::test_support::DataDirectory data; // before the manager, which reads it
  std::unique_ptr<DeviceManager> manager;
  std::unique_ptr<HttpServer> server;
  std::filesystem::path webui;
};

TEST_F(Http, AWebSocketClientCompletesHello) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send(request(1, "hello", {{"protocol", 2}}));
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_EQ((*answer)["result"]["protocol"], 2);
  EXPECT_EQ((*answer)["result"]["server"].get<std::string>().rfind("rfbench ", 0), 0U);
}

TEST_F(Http, ANinthClientIsServed) {
  std::ofstream{webui / "index.html"} << "page";
  std::array<WsClient, 9> clients;
  for(std::size_t index = 0; index + 1 < clients.size(); ++index) {
    ASSERT_TRUE(clients.at(index).connect(server->port(), std::chrono::steady_clock::now() + limit));
  }
  std::string body;
  ASSERT_EQ(http_get(server->port(), "/", body), 200);
  ASSERT_TRUE(clients.back().connect(server->port(), std::chrono::steady_clock::now() + limit));
  clients.back().send(request(1, "hello", {{"protocol", 2}}));
  EXPECT_TRUE(clients.back().wait_answer(1).has_value());
}

TEST_F(Http, OnlyThisServersPagesConnect) {
  auto const status = [&](std::string const &host, std::string const &origin) {
    std::array<char, 256> error{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): civetweb's API
    auto *const conn = mg_download("127.0.0.1", server->port(), 0, error.data(), error.size(),
                                   "GET /ws HTTP/1.1\r\nHost: %s\r\n%sUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                                   host.c_str(), origin.empty() ? "" : ("Origin: " + origin + "\r\n").c_str());
    if(conn == nullptr) {
      return 0;
    }
    int const code = mg_get_response_info(conn)->status_code;
    mg_close_connection(conn);
    return code;
  };
  EXPECT_EQ(status("127.0.0.1:8080", ""), 101);
  EXPECT_EQ(status("127.0.0.1:8080", "http://127.0.0.1:8080"), 101);
  EXPECT_EQ(status("localhost:8080", "http://LocalHost:8080"), 101);
  EXPECT_EQ(status("[::1]:8080", "http://[::1]:8080"), 101);
  EXPECT_EQ(status("bench.local", "https://bench.local"), 101);
  EXPECT_NE(status("127.0.0.1:8080", "http://example.com"), 101);
  EXPECT_NE(status("127.0.0.1:8080", "http://127.0.0.1:3000"), 101);
  EXPECT_NE(status("127.0.0.1:8080", "null"), 101);
  EXPECT_NE(status("example.com:8080", "http://example.com:8080"), 101); // its name points at 127.0.0.1
}

TEST_F(Http, ANonJsonMessageIsAnsweredWithBadRequest) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send_raw("{");
  auto const answer = client.wait_answer(nullptr);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ((*answer)["error"]["code"], "bad_request") << answer->dump();
  EXPECT_EQ((*answer)["error"]["message"], "the message is not valid JSON") << answer->dump();
}

TEST_F(Http, AMessageNestedTooDeepIsRefusedAndTheConnectionStays) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  constexpr std::size_t levels = 100'000; // a recursive walk of this overflows the stack
  client.send_raw(R"({"id":)" + std::string(levels, '[') + std::string(levels, ']') + R"(,"method":"hello"})");
  auto const deep = client.wait_answer(nullptr);
  ASSERT_TRUE(deep.has_value());
  EXPECT_EQ((*deep)["error"]["code"], "bad_request") << deep->dump();
  client.send(nlohmann::json{{"id", 1.5}, {"method", "hello"}, {"params", {{"protocol", 2}}}});
  auto const fraction = client.wait_answer(nullptr);
  ASSERT_TRUE(fraction.has_value());
  EXPECT_EQ((*fraction)["error"]["message"], "the id is not an integer or a string") << fraction->dump();
  client.send(request(1, "hello", {{"protocol", 2}}));
  EXPECT_TRUE(client.wait_answer(1).has_value());
}

TEST_F(Http, AnErrorWithBytesThatAreNoTextIsSent) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send(request(1, "hello", {{"protocol", 2}}));
  client.send(request(2, "device.open", {{"address", "evtest:plain?throw=3"}}));
  auto const answer = client.wait_answer(2);
  ASSERT_TRUE(answer.has_value());
  EXPECT_NE((*answer)["error"].value("message", "").find("x\uFFFD"), std::string::npos) << answer->dump();
}

// A browser sends a large message, a calibration file, as several frames.
TEST_F(Http, AMessageInTwoFramesIsOneRequest) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send_in_two(R"({"id":1,"method":"hello","params":{"protocol":2}})");
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  EXPECT_TRUE((*answer)["result"].contains("server")) << answer->dump();
}

TEST_F(Http, AServerOnAPortInUseFailsToStart) {
  auto const second = HttpServer::start(*manager, "127.0.0.1", server->port(), webui);
  ASSERT_FALSE(second.has_value());
  EXPECT_NE(second.error().message.find(std::to_string(server->port())), std::string::npos) << second.error().message;
}

TEST_F(Http, StoppingTheServerWithAClientConnectedReturns) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send(request(1, "hello", {{"protocol", 2}}));
  ASSERT_TRUE(client.wait_answer(1).has_value());
  auto const begin = std::chrono::steady_clock::now();
  server.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - begin, limit);
}

// A pulled cable closes nothing: the server's pings find it out.
TEST_F(Http, AClientThatAnswersNoPingIsDisconnected) {
  server.reset();
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::milliseconds(50));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient silent;
  WsClient alive;
  silent.answers_pings = false;
  for(WsClient *const client : {&silent, &alive}) {
    ASSERT_TRUE(client->connect(server->port(), std::chrono::steady_clock::now() + limit));
    client->send(request(1, "hello", {{"protocol", 2}}));
    ASSERT_TRUE(client->wait_answer(1).has_value());
  }
  EXPECT_TRUE(silent.wait_closed(limit));
  EXPECT_FALSE(alive.wait_closed(std::chrono::milliseconds(700))); // twice what the silent one was given
}

// The sender blocks on the full socket, and the pings wait behind it: the end comes after the send limit and six pings.
TEST_F(Http, AClientThatStopsReadingAStreamIsDisconnected) {
  server.reset();
  auto const log_file = webui / "server.log";
  rfbench::server::logging::start(rfbench::device::Level::info, log_file);
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::milliseconds(500), std::chrono::seconds(1));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient silent;
  WsClient alive;
  for(WsClient *const client : {&silent, &alive}) {
    ASSERT_TRUE(client->connect(server->port(), std::chrono::steady_clock::now() + limit));
    client->send(request(1, "hello", {{"protocol", 2}}));
    ASSERT_TRUE(client->wait_answer(1).has_value());
  }
  silent.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = silent.wait_answer(2);
  ASSERT_TRUE(opened.has_value() && opened->contains("result"));
  auto const device = (*opened)["result"]["device"];
  // Long sweeps: their frames fill the socket within seconds, so the sender blocks.
  silent.send(request(9, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep.points", 10001})})}}));
  ASSERT_TRUE(silent.wait_answer(9).has_value());
  silent.send(request(4, "device.watch", {{"device", device}}));
  ASSERT_TRUE(silent.wait_answer(4).has_value());
  ASSERT_TRUE(silent.wait_binary().has_value()); // the stream runs

  silent.reads = false;
  silent.answers_pings = false;
  // About 3 s once the socket is full, how soon that is depends on the system; a send without its limit waits 30 s.
  auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(25);
  auto const left = [&log_file] {
    std::ifstream const input{log_file};
    std::ostringstream held;
    held << input.rdbuf();
    return held.str().contains(" left ");
  };
  while(!left() && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_TRUE(left()) << "the server still waits for the client";
  silent.reads = true;
  silent.answers_pings = true; // only an end the server already made closes it now
  EXPECT_TRUE(silent.wait_closed(limit));
}

// A send waits its limit for a client to take something.
TEST_F(Http, AClientThatReadsAgainAfterAShortStallKeepsItsConnection) {
  server.reset();
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::seconds(5), std::chrono::seconds(4));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient slow;
  ASSERT_TRUE(slow.connect(server->port(), std::chrono::steady_clock::now() + limit));
  slow.send(request(1, "hello", {{"protocol", 2}}));
  ASSERT_TRUE(slow.wait_answer(1).has_value());
  slow.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = slow.wait_answer(2);
  ASSERT_TRUE(opened.has_value() && opened->contains("result"));
  auto const device = (*opened)["result"]["device"];
  // Long sweeps: their frames fill the socket within seconds, so the sender blocks.
  slow.send(request(9, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep.points", 10001})})}}));
  ASSERT_TRUE(slow.wait_answer(9).has_value());
  slow.send(request(4, "device.watch", {{"device", device}}));
  ASSERT_TRUE(slow.wait_answer(4).has_value());
  auto const sequence = [&slow] {
    auto const frame = slow.wait_binary();
    if(!frame.has_value()) {
      return std::uint64_t{0};
    }
    auto const decoded = rfbench::device::decode_frame(*frame);
    return decoded.has_value() ? decoded->second.sequence : std::uint64_t{0};
  };
  ASSERT_GT(sequence(), 0U);
  bool const little = WsClient::set_receive_buffer(server->port(), 64 * 1024);

  slow.reads = false;
  std::this_thread::sleep_for(std::chrono::seconds(2));          // the socket fills first, then the send waits
  WsClient::set_receive_buffer(server->port(), 4 * 1024 * 1024); // a small one is drained slowly, above all on a busy machine
  slow.reads = true;
  if(little) {
    // What waited behind the blocked send was replaced by newer frames.
    std::uint64_t last = sequence();
    std::uint64_t jump = 0;
    for(int count = 0; count < 2000 && jump < 20 && last != 0; ++count) {
      std::uint64_t const next = sequence();
      jump = next > last ? next - last : 0;
      last = next;
    }
    EXPECT_GE(jump, 20U) << "the sender was never blocked";
  }
  EXPECT_FALSE(slow.wait_closed(std::chrono::seconds(2)));
  slow.send(request(5, "device.unwatch", {{"device", device}}));
  auto const answered = slow.wait_answer(5);
  ASSERT_TRUE(answered.has_value());
  EXPECT_TRUE(answered->contains("result")) << answered->dump();
}

TEST_F(Http, EveryMethodAnswersOverWebSocket) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  int next_id = 0;
  auto const ask = [&](std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    int const id = ++next_id;
    client.send(request(id, method, std::move(params)));
    return client.wait_answer(id);
  };
  auto const has_result = [](std::optional<nlohmann::json> const &answer, std::string const &method) {
    EXPECT_TRUE(answer.has_value()) << method;
    if(!answer.has_value()) {
      return nlohmann::json{};
    }
    EXPECT_TRUE(answer->contains("result")) << method << answer->dump();
    return (*answer)["result"];
  };

  auto const hello = has_result(ask("hello", {{"protocol", 2}}), "hello");
  ASSERT_FALSE(hello.is_null());

  // Other modules in the directory may find real devices.
  auto const discovered = has_result(ask("devices.discover"), "devices.discover");
  ASSERT_FALSE(discovered.is_null());
  bool found_sim = false;
  for(auto const &device : discovered["devices"]) {
    found_sim = found_sim || device["address"] == "sim:analyzer";
  }
  EXPECT_TRUE(found_sim);

  auto const listed = has_result(ask("devices.list"), "devices.list");
  ASSERT_FALSE(listed.is_null());

  auto const opened = has_result(ask("device.open", {{"address", "sim:analyzer?speed=1000"}}), "device.open");
  ASSERT_FALSE(opened.is_null());
  std::string const device = opened.value("device", std::string{});
  ASSERT_FALSE(device.empty());

  auto const watched = has_result(ask("device.watch", {{"device", device}}), "device.watch");
  ASSERT_FALSE(watched.is_null());

  auto const read = has_result(ask("device.read", {{"device", device}, {"ids", nlohmann::json::array()}}), "device.read");
  ASSERT_FALSE(read.is_null());

  auto const written = has_result(
      ask("device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"rbw", 1000.0})})}}), "device.write");
  ASSERT_FALSE(written.is_null());

  auto const run = has_result(ask("device.run", {{"device", device}, {"action", "self_test"}}), "device.run");
  ASSERT_FALSE(run.is_null());
  std::string const operation = run.value("operation", std::string{});
  ASSERT_FALSE(operation.empty());

  // The operation may be over by now: a result or an error, either way it answers.
  auto const cancelled = ask("operation.cancel", {{"operation", operation}});
  EXPECT_TRUE(cancelled.has_value());

  auto const unwatched = has_result(ask("device.unwatch", {{"device", device}}), "device.unwatch");
  ASSERT_FALSE(unwatched.is_null());

  auto const closed = has_result(ask("device.close", {{"device", device}}), "device.close");
  ASSERT_FALSE(closed.is_null());
}

TEST_F(Http, AFrameArrivesAsOneBinaryMessage) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send(request(1, "hello", {{"protocol", 2}}));
  ASSERT_TRUE(client.wait_answer(1).has_value());
  client.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = client.wait_answer(2);
  ASSERT_TRUE(opened.has_value());
  ASSERT_TRUE(opened->contains("result")) << opened->dump();
  std::string const device = (*opened)["result"].value("device", std::string{});
  ASSERT_FALSE(device.empty());
  client.send(request(3, "device.watch", {{"device", device}}));
  ASSERT_TRUE(client.wait_answer(3).has_value());

  // The sender writes one frame per binary message.
  auto const frame = client.wait_binary();
  ASSERT_TRUE(frame.has_value());
  auto const decoded = rfbench::device::decode_frame(*frame);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
  EXPECT_EQ(decoded->first, device);
  EXPECT_EQ(decoded->second.stream, "spectrum");
  EXPECT_GT(decoded->second.sequence, 0U);
}

TEST_F(Http, StaticFilesAreServed) {
  {
    std::ofstream index{webui / "index.html"};
    index << "<html><body>rfbench webui</body></html>\n";
  }

  std::string body;
  EXPECT_EQ(http_get(server->port(), "/", body), 200);
  EXPECT_NE(body.find("rfbench webui"), std::string::npos) << body;

  body.clear();
  EXPECT_EQ(http_get(server->port(), "/no-such-file.html", body), 404);

  // A file next to the webui directory is out of the document root.
  std::filesystem::path const outside = webui.parent_path() / (webui.filename().string() + "_secret.txt");
  {
    std::ofstream{outside} << "secret\n";
  }
  body.clear();
  EXPECT_EQ(http_get(server->port(), "/../" + outside.filename().string(), body), 404);
  std::filesystem::remove(outside);

  std::filesystem::create_directories(webui / "assets");
  {
    std::ofstream{webui / "assets" / "a.js"} << "x\n";
  }
  body.clear();
  int const status = http_get(server->port(), "/assets/", body);
  EXPECT_TRUE(status == 403 || status == 404) << status;
  EXPECT_EQ(body.find("a.js"), std::string::npos) << body;
}

TEST_F(Http, TheFilesOfARecordingAreDownloadedAndNothingElse) {
  std::filesystem::create_directories(data.path / "rfbench" / "recordings");
  std::ofstream{data.path / "rfbench" / "recordings" / "a b.sigmf-data"} << "samples";
  std::ofstream{data.path / "rfbench" / "recordings" / "other.txt"} << "secret";
  std::ofstream{data.path / "rfbench" / "secret.sigmf-data"} << "secret";

  std::string body;
  EXPECT_EQ(http_get(server->port(), "/recordings/a%20b.sigmf-data", body), 200);
  EXPECT_EQ(body, "samples");
  for(char const *path : {"/recordings/other.txt", "/recordings/absent.sigmf-data", "/recordings/..%2Fsecret.sigmf-data", "/recordings/"}) {
    body.clear();
    EXPECT_EQ(http_get(server->port(), path, body), 404) << path;
    EXPECT_EQ(body.find("secret"), std::string::npos) << path;
  }
  std::filesystem::create_directories(data.path / "rfbench" / "monitors");
  std::ofstream{data.path / "rfbench" / "monitors" / "one.jsonl"} << "{}";
  body.clear();
  EXPECT_EQ(http_get(server->port(), "/monitors/one.jsonl", body), 200);
  EXPECT_EQ(body, "{}");
  EXPECT_EQ(http_get(server->port(), "/monitors/absent.jsonl", body), 404);
  EXPECT_EQ(http_get(server->port(), "/monitors/..%2Fsecret.sigmf-data", body), 404);
}

} // namespace
