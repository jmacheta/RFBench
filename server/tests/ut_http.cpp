// The protocol over WebSocket: the server in-process on port 0, clients with civetweb's WebSocket client API, the sim
// plugin on real time.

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
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"
#include "rfbench/test_support/posix.hpp"
#include "ws_client.hpp"

namespace {

using rfbench::server::DeviceManager;
using rfbench::server::HttpServer;

// Every wait of a test ends here; the server answers far inside it.
constexpr auto limit = std::chrono::seconds(5);

// A server over the plugin directory the build puts the modules in, on a free port, with an empty webui directory.
class Http : public ::testing::Test {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_HTTP_PLUGINS}, std::vector<std::string>{});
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

  std::unique_ptr<DeviceManager> manager;
  std::unique_ptr<HttpServer> server;
  std::filesystem::path webui;
};

TEST_F(Http, AWebSocketClientCompletesHello) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_FALSE((*answer)["result"]["client"].get<std::string>().empty());
  EXPECT_EQ((*answer)["result"]["protocol"], 1);
  EXPECT_EQ((*answer)["result"]["server"].get<std::string>().rfind("rfbench ", 0), 0U);
  // The server answers with the plugins it loaded; the sim one is among them.
  bool has_sim = false;
  for(auto const &plugin : (*answer)["result"]["plugins"]) {
    has_sim = has_sim || plugin == "sim";
  }
  EXPECT_TRUE(has_sim);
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

// A browser sends a large message, a calibration file, as several frames.
TEST_F(Http, AMessageInTwoFramesIsOneRequest) {
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
  client.send_in_two(R"({"id":1,"method":"hello","params":{"client":"spec","protocol":1}})");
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
  client.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  ASSERT_TRUE(client.wait_answer(1).has_value());
  auto const begin = std::chrono::steady_clock::now();
  server.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - begin, limit);
}

// A pulled cable closes nothing: the server's pings find it out, and what the client held is free again.
TEST_F(Http, AClientThatAnswersNoPingLosesItsControl) {
  server.reset();
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::milliseconds(50));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient silent;
  WsClient alive;
  silent.answers_pings = false;
  for(WsClient *const client : {&silent, &alive}) {
    ASSERT_TRUE(client->connect(server->port(), std::chrono::steady_clock::now() + limit));
    client->send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
    ASSERT_TRUE(client->wait_answer(1).has_value());
  }
  silent.send(request(2, "device.open", {{"address", "sim:analyzer"}}));
  auto const opened = silent.wait_answer(2);
  ASSERT_TRUE(opened.has_value() && opened->contains("result"));
  auto const device = (*opened)["result"]["device"];
  silent.send(request(3, "device.take_control", {{"device", device}}));
  auto const taken = silent.wait_answer(3);
  ASSERT_TRUE(taken.has_value() && taken->contains("result"));

  EXPECT_TRUE(silent.wait_closed(limit));
  EXPECT_FALSE(alive.wait_closed(std::chrono::milliseconds(700))); // twice what the silent one was given
  // The server releases the control as it drops the client, a moment after the client sees the end.
  auto const end = std::chrono::steady_clock::now() + limit;
  bool free = false;
  for(int id = 2; !free && std::chrono::steady_clock::now() < end; ++id) {
    alive.send(request(id, "device.take_control", {{"device", device}}));
    auto const answer = alive.wait_answer(id);
    ASSERT_TRUE(answer.has_value());
    free = answer->contains("result");
  }
  EXPECT_TRUE(free);
}

// The same during a stream: the sender blocks on the full socket, and the pings wait behind it. The control is free
// after the send limit and six pings.
TEST_F(Http, AClientThatStopsReadingAStreamLosesItsControl) {
  server.reset();
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::milliseconds(500), std::chrono::seconds(1));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient silent;
  WsClient alive;
  for(WsClient *const client : {&silent, &alive}) {
    ASSERT_TRUE(client->connect(server->port(), std::chrono::steady_clock::now() + limit));
    client->send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
    ASSERT_TRUE(client->wait_answer(1).has_value());
  }
  silent.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = silent.wait_answer(2);
  ASSERT_TRUE(opened.has_value() && opened->contains("result"));
  auto const device = (*opened)["result"]["device"];
  silent.send(request(3, "device.take_control", {{"device", device}}));
  ASSERT_TRUE(silent.wait_answer(3).has_value());
  // Long sweeps: their frames fill the socket within seconds, so the sender blocks.
  silent.send(request(9, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep.points", 10001})})}}));
  ASSERT_TRUE(silent.wait_answer(9).has_value());
  silent.send(request(4, "device.watch", {{"device", device}}));
  ASSERT_TRUE(silent.wait_answer(4).has_value());
  ASSERT_TRUE(silent.wait_binary().has_value()); // the stream runs

  silent.reads = false;
  silent.answers_pings = false;
  auto const stopped = std::chrono::steady_clock::now();
  auto const end = stopped + std::chrono::seconds(8); // about 3 s; a send without its limit waits 30 s
  bool free = false;
  for(int id = 2; !free && std::chrono::steady_clock::now() < end; ++id) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    alive.send(request(id, "device.take_control", {{"device", device}}));
    auto const answer = alive.wait_answer(id);
    ASSERT_TRUE(answer.has_value());
    free = answer->contains("result");
  }
  auto const taken = std::chrono::duration<double>(std::chrono::steady_clock::now() - stopped).count();
  RecordProperty("released_after_s", std::to_string(taken));
  std::cout << "control free after " << taken << " s\n";
  silent.reads = true;
  EXPECT_TRUE(free);
}

// A send waits its limit for a client to take something: a shorter stall costs it nothing.
TEST_F(Http, AClientThatReadsAgainAfterAShortStallKeepsItsConnectionAndControl) {
  server.reset();
  auto started = HttpServer::start(*manager, "127.0.0.1", 0, webui, std::chrono::seconds(5), std::chrono::seconds(4));
  ASSERT_TRUE(started.has_value()) << started.error().message;
  server = std::make_unique<HttpServer>(std::move(*started));
  WsClient slow;
  ASSERT_TRUE(slow.connect(server->port(), std::chrono::steady_clock::now() + limit));
  slow.send(request(1, "hello", {{"client", "test"}, {"protocol", 1}}));
  ASSERT_TRUE(slow.wait_answer(1).has_value());
  slow.send(request(2, "device.open", {{"address", "sim:analyzer?speed=1000"}}));
  auto const opened = slow.wait_answer(2);
  ASSERT_TRUE(opened.has_value() && opened->contains("result"));
  auto const device = (*opened)["result"]["device"];
  slow.send(request(3, "device.take_control", {{"device", device}}));
  ASSERT_TRUE(slow.wait_answer(3).has_value());
  // Long sweeps: their frames fill the socket within seconds, so the sender blocks.
  slow.send(request(9, "device.write", {{"device", device}, {"changes", nlohmann::json::array({nlohmann::json::array({"sweep.points", 10001})})}}));
  ASSERT_TRUE(slow.wait_answer(9).has_value());
  slow.send(request(4, "device.watch", {{"device", device}}));
  ASSERT_TRUE(slow.wait_answer(4).has_value());
  ASSERT_TRUE(slow.wait_binary().has_value());

  slow.reads = false;
  std::this_thread::sleep_for(std::chrono::seconds(4)); // the socket fills first, then the send waits
  slow.reads = true;
  EXPECT_FALSE(slow.wait_closed(std::chrono::seconds(2)));
  slow.send(request(5, "device.release_control", {{"device", device}}));
  auto const released = slow.wait_answer(5);
  ASSERT_TRUE(released.has_value());
  EXPECT_TRUE(released->contains("result")) << released->dump();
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

  auto const hello = has_result(ask("hello", {{"client", "test"}, {"protocol", 1}}), "hello");
  ASSERT_FALSE(hello.is_null());

  // Other modules in the directory may find real devices; only the sim entry is checked.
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

  auto const taken = has_result(ask("device.take_control", {{"device", device}}), "device.take_control");
  ASSERT_FALSE(taken.is_null());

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
  WsClient client;
  ASSERT_TRUE(client.connect(server->port(), std::chrono::steady_clock::now() + limit));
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

  // A directory is not listed.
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
  std::string const data = webui.string();
#ifdef _WIN32
  _putenv_s("XDG_DATA_HOME", data.c_str());
#else
  setenv("XDG_DATA_HOME", data.c_str(), 1); // NOLINT(concurrency-mt-unsafe): the server has no request yet
#endif
  std::filesystem::create_directories(webui / "rfbench" / "recordings");
  std::ofstream{webui / "rfbench" / "recordings" / "a b.sigmf-data"} << "samples";
  std::ofstream{webui / "rfbench" / "recordings" / "other.txt"} << "secret";
  std::ofstream{webui / "rfbench" / "secret.sigmf-data"} << "secret";

  std::string body;
  EXPECT_EQ(http_get(server->port(), "/recordings/a%20b.sigmf-data", body), 200);
  EXPECT_EQ(body, "samples");
  for(char const *path : {"/recordings/other.txt", "/recordings/absent.sigmf-data", "/recordings/..%2Fsecret.sigmf-data", "/recordings/"}) {
    body.clear();
    EXPECT_EQ(http_get(server->port(), path, body), 404) << path;
    EXPECT_EQ(body.find("secret"), std::string::npos) << path;
  }
}

} // namespace
