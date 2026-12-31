#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "civetweb.h"
#include "remote_fixture.hpp"
#include "remote_internal.hpp"

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace remote_test;

TEST_F(Remote, ALostConnectionIsDisconnectedAndCloseReturnsPromptly) {
  auto server = std::make_unique<Server>();
  auto device = opened(server->address("sim:analyzer%3Fspeed%3D1000"));
  ASSERT_NE(device, nullptr);
  ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.frames.empty(); }).has_value());
  server->http.reset();
  auto const lost = progress.acquire(*device, [] { return false; });
  ASSERT_FALSE(lost.has_value());
  EXPECT_EQ(lost.error().code, Code::disconnected) << lost.error().message;
  auto const begin = Clock::now();
  device.reset();
  EXPECT_LT(Clock::now() - begin, rfbench::test_support::latency(2s));
}

TEST_F(Remote, ASilentServerIsDisconnectedAndCloseReturnsPromptly) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.silent = true;
  auto const begin = Clock::now();
  auto const read = device->read({}, progress);
  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code, Code::disconnected) << read.error().message;
  EXPECT_LT(Clock::now() - begin, 8s);
  auto const closing = Clock::now();
  device.reset();
  EXPECT_LT(Clock::now() - closing, rfbench::test_support::latency(2s));
}

TEST_F(Remote, CloseReturnsPromptlyWhenThePeerDiedUnnoticed) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.silent = true;
  auto const begin = Clock::now();
  device.reset(); // the close of the remote device is never answered
  EXPECT_LT(Clock::now() - begin, rfbench::test_support::latency(2s));
}

TEST_F(Remote, ACloseEndsAWaitingAcquireAtOnce) {
  Script const script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  auto const begin = Clock::now();
  progress.stop = [begin] { return Clock::now() - begin > 200ms ? StopReason::close : StopReason::none; };
  auto const result = device->acquire(progress);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::cancelled);
  EXPECT_LT(Clock::now() - begin, rfbench::test_support::latency(700ms));
}

TEST_F(Remote, AMalformedMessageOrFrameEndsTheConnection) {
  auto const oversized_grid = [] {
    std::string const header = R"({"device":"d","stream":"s","sequence":1,"settings_sequence":1,"time_start":"2026-12-22T00:00:00Z",)"
                               R"("time":"2026-12-22T00:00:00Z","device_sweep_count":null,"x":{"start":0,"stop":1,"count":4000000000,"unit":"Hz"},)"
                               R"("y":null,"channels":[{"id":"c","unit":"dBm","complex":false}],"provenance":{},"info":{}})";
    std::string message(4, '\0');
    message[0] = static_cast<char>(header.size() & 0xFFU);
    message[1] = static_cast<char>(header.size() >> 8U);
    return message + header;
  }();
  struct Bad {
    char const *what;
    int opcode;
    std::string message;
  };
  std::vector<Bad> const all{
      {"no JSON", MG_WEBSOCKET_OPCODE_TEXT, "{"},
      {"deeply nested", MG_WEBSOCKET_OPCODE_TEXT, std::string(100000, '[') + std::string(100000, ']')},
      {"no event and no answer", MG_WEBSOCKET_OPCODE_TEXT, R"({"params":{}})"},
      {"a schema of the wrong type", MG_WEBSOCKET_OPCODE_TEXT, R"({"event":"device.schema","params":{"device":"d","schema":7}})"},
      {"a value that does not decode", MG_WEBSOCKET_OPCODE_TEXT, R"({"event":"device.values","params":{"device":"d","values":{"level":"high"}}})"},
      {"an answer without a result", MG_WEBSOCKET_OPCODE_TEXT, ""},
      {"a short frame", MG_WEBSOCKET_OPCODE_BINARY, "ab"},
      {"a frame that claims more than it carries", MG_WEBSOCKET_OPCODE_BINARY, oversized_grid},
  };
  for(Bad const &bad : all) {
    Script script;
    auto device = opened(script.address());
    ASSERT_NE(device, nullptr);
    script.instead = [&bad](mg_connection *conn, std::string const &method, json const &id) {
      if(method != "device.read") {
        return false;
      }
      if(bad.message.empty()) {
        Script::text(conn, json{{"id", id}}.dump());
      } else {
        mg_websocket_write(conn, bad.opcode, bad.message.data(), bad.message.size());
      }
      return true;
    };
    auto const read = device->read({}, progress);
    ASSERT_FALSE(read.has_value()) << bad.what;
    EXPECT_EQ(read.error().code, Code::disconnected) << bad.what << ": " << read.error().message;
    auto const again = device->read({}, progress);
    EXPECT_FALSE(again.has_value()) << bad.what;
  }
}

// FIN and opcode in `first`: what mg_websocket_write cannot send.
void raw_frame(mg_connection *conn, unsigned first, std::string const &payload) {
  std::string message{static_cast<char>(first), static_cast<char>(payload.size())};
  ASSERT_LT(payload.size(), 126U);
  message += payload;
  mg_write(conn, message.data(), message.size());
}

TEST_F(Remote, AFragmentedMessageIsJoinedAndFragmentsOutOfOrderEndTheConnection) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  bool broken = false;
  script.instead = [&broken](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.read") {
      return false;
    }
    std::string const answer = json{{"id", id}, {"result", {{"values", {{"level", 2.0}}}}}}.dump();
    if(broken) {
      raw_frame(conn, 0x80U, answer); // a continuation of nothing
      return true;
    }
    raw_frame(conn, 0x01U, answer.substr(0, 5));
    raw_frame(conn, 0x89U, ""); // a ping between the fragments
    raw_frame(conn, 0x00U, answer.substr(5, 5));
    raw_frame(conn, 0x80U, answer.substr(10));
    return true;
  };
  auto const read = device->read({}, progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_EQ(std::get<double>(value_of(*read, "level")), 2.0);
  for(auto const end = Clock::now() + 30s; script.pongs == 0 && Clock::now() < end;) {
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_EQ(script.pongs, 1); // a server drops a client that does not answer its pings
  broken = true;
  auto const lost = device->read({}, progress);
  ASSERT_FALSE(lost.has_value());
  EXPECT_EQ(lost.error().code, Code::disconnected) << lost.error().message;
}

TEST_F(Remote, FragmentsBeyondTheLimitEndTheConnection) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [](mg_connection *conn, std::string const &method, json const & /*id*/) {
    if(method != "device.read") {
      return false;
    }
    std::string const part(1U << 20U, ' ');
    for(unsigned index = 0; index < 20; ++index) { // never finished: 20 MiB of a 16 MiB text message
      std::string header{static_cast<char>(index == 0 ? 0x01 : 0x00), 127, 0, 0, 0, 0, 0, 0x10, 0, 0};
      if(mg_write(conn, header.data(), header.size()) <= 0 || mg_write(conn, part.data(), part.size()) <= 0) {
        break;
      }
    }
    return true;
  };
  auto const read = device->read({}, progress);
  ASSERT_FALSE(read.has_value());
  EXPECT_NE(read.error().message.find("beyond the limits"), std::string::npos) << read.error().message;
}

TEST_F(Remote, CloseReturnsPromptlyWhenThePeerDiedInTheMiddleOfAFrame) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [&script](mg_connection *conn, std::string const &method, json const & /*id*/) {
    if(method != "device.read") {
      return false;
    }
    // a sweep that lasts, then a frame that claims a mebibyte and never carries it
    Script::event(conn, "device.busy", {{"busy", true}, {"until", nullptr}, {"note", "waiting for trigger"}});
    std::string const header{static_cast<char>(0x82), 127, 0, 0, 0, 0, 0, 0x10, 0, 0};
    mg_write(conn, header.data(), header.size());
    script.silent = true;
    return true;
  };
  EXPECT_FALSE(device->read({}, progress).has_value());
  auto const closing = Clock::now();
  device.reset();
  EXPECT_LT(Clock::now() - closing, rfbench::test_support::latency(2s));
}

TEST_F(Remote, CloseDoesNotWaitOutABusyPeer) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [&script](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.read") {
      return false;
    }
    Script::event(conn, "device.busy", {{"busy", true}, {"until", nullptr}, {"note", "waiting for trigger"}});
    Script::text(conn, json{{"id", id}, {"result", {{"values", json::object()}}}}.dump());
    script.silent = true;
    return true;
  };
  ASSERT_TRUE(device->read({}, progress).has_value());
  auto const closing = Clock::now();
  device.reset();
  EXPECT_LT(Clock::now() - closing, rfbench::test_support::latency(2s));
}

TEST_F(Remote, AnIpv6ServerIsReachedByItsAddressInBrackets) {
  rfbench::server::DeviceManager manager({RFBENCH_UT_REMOTE_SERVER_PLUGINS}, {});
  auto http = rfbench::server::HttpServer::start(manager, "[::1]", 0, ".");
  if(!http.has_value()) {
    GTEST_SKIP() << "no IPv6 loopback";
  }
  EXPECT_NE(opened("remote:[::1]:" + std::to_string(http->port()) + "?inner=sim:vna"), nullptr);
}

std::unique_ptr<rfbench::plugins::remote::Link> linked(Script &script, rfbench::device::Progress const &progress,
                                                       std::function<void(mg_connection *)> flood) {
  script.instead = [flood = std::move(flood)](mg_connection *conn, std::string const &method, json const & /*id*/) {
    if(method != "flood") {
      return false;
    }
    flood(conn);
    return true;
  };
  auto const server = rfbench::plugins::remote::parse_server(script.name);
  auto link = rfbench::plugins::remote::Link::connect(server.value(), Clock::now() + 30s, progress);
  EXPECT_TRUE(link.has_value());
  return link.has_value() ? std::move(*link) : nullptr;
}

TEST_F(Remote, TextsNobodyTakesEndTheConnectionAtTheByteBound) {
  Script script;
  auto link = linked(script, progress, [](mg_connection *conn) {
    // nine of 8 MiB: each within the message limit, together past what may wait
    std::string const message = json{{"event", "device.log"}, {"note", std::string(8U << 20U, 'x')}}.dump();
    for(int count = 0; count < 9; ++count) {
      Script::text(conn, message);
    }
  });
  ASSERT_NE(link, nullptr);
  ASSERT_TRUE(link->send({{"method", "flood"}}));
  auto const end = Clock::now() + 60s; // 72 MiB of JSON take long in an instrumented build
  while(!link->failure().has_value() && Clock::now() < end) {
    link->wait(20ms);
  }
  EXPECT_EQ(link->failure().value_or(""), "the server sent more messages than the limit");
}

TEST_F(Remote, TheStreamsTakeTurnsSoThatAFastOneStarvesNoOther) {
  Script script;
  auto link = linked(script, progress, [](mg_connection *conn) {
    for(char const *stream : {"a", "a", "a", "b"}) {
      Frame frame;
      frame.stream = stream;
      frame.x = {.points = rfbench::device::Grid{.start = 0, .stop = 1, .count = 1}, .unit = "s"};
      std::string const message = rfbench::device::encode_frame(frame, "d");
      mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_BINARY, message.data(), message.size());
    }
    Script::text(conn, json{{"event", "device.log"}}.dump());
  });
  ASSERT_NE(link, nullptr);
  link->set_queued_streams({"a", "b"});
  ASSERT_TRUE(link->send({{"method", "flood"}}));
  auto const end = Clock::now() + 30s;
  while(!link->pop_text().has_value() && Clock::now() < end) {
    link->wait(20ms);
  }
  std::string taken;
  while(auto const frame = link->pop_frame()) {
    taken += frame->frame.stream;
  }
  EXPECT_EQ(taken, "abaa");
}

} // namespace
