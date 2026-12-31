#pragma once

// What the relay tests share: a server to relay, and one that follows a script.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "civetweb.h"
#include "remote_internal.hpp"

#include "rfbench/plugins/remote/remote.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace remote_test {

using namespace std::chrono_literals;
using nlohmann::json;
using rfbench::device::Code;
using rfbench::device::Device;
using rfbench::device::Frame;
using rfbench::device::StopReason;
using rfbench::device::Value;
using rfbench::device::Values;
using rfbench::plugins::remote::neighbours;
using rfbench::plugins::remote::RemoteDriver;
using Clock = std::chrono::steady_clock;

class Recorder final : public rfbench::device::Sink {
public:
  void report(double fraction, std::string_view /*note*/) override { fractions.push_back(fraction); }
  void busy_until(Clock::time_point expected_end, std::string_view note) override {
    busy_end = expected_end;
    busy_notes.emplace_back(note);
  }
  void not_busy() override { ++not_busy_calls; }
  [[nodiscard]] StopReason stop_requested() const override {
    if(Clock::now() > limit) {
      return StopReason::close;
    }
    return stop ? stop() : StopReason::none;
  }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values values, std::uint64_t settings_sequence) override {
    changes.insert(changes.end(), values.begin(), values.end());
    sequence = settings_sequence;
  }
  void schema_changed() override { schema_changes += 1; }

  // Until `done` holds, the call fails, or 10 s have passed (then cancelled).
  rfbench::device::Result<void> acquire(Device &device, std::function<bool()> done) {
    limit = Clock::now() + 30s;
    stop = [done = std::move(done)] { return done() ? StopReason::pause : StopReason::none; };
    return device.acquire(*this);
  }

  std::function<StopReason()> stop;
  Clock::time_point limit = Clock::time_point::max();
  std::vector<Frame> frames;
  Values changes;
  std::uint64_t sequence = 0;
  int schema_changes = 0;
  std::vector<double> fractions;
  std::vector<std::string> busy_notes;
  Clock::time_point busy_end;
  int not_busy_calls = 0;
};

class Host final : public rfbench::device::Host {
public:
  void log(rfbench::device::Level /*level*/, std::string message) override { lines.push_back(std::move(message)); }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
  std::vector<std::string> lines;
};

struct Server {
  Server() : manager({RFBENCH_UT_REMOTE_SERVER_PLUGINS}, {}) {
    auto started = rfbench::server::HttpServer::start(manager, "127.0.0.1", 0, ".");
    http.emplace(std::move(started.value()));
    name = "127.0.0.1:" + std::to_string(http->port());
  }
  [[nodiscard]] std::string address(std::string const &inner) const { return "remote:" + name + "?inner=" + inner; }

  rfbench::server::DeviceManager manager;
  std::optional<rfbench::server::HttpServer> http;
  std::string name;
};

// Enough of the protocol to open one device, and then whatever a test sets.
class Script {
public:
  Script() {
    std::array<char const *, 7> options{"listening_ports", "127.0.0.1:0", "num_threads", "4", "tcp_nodelay", "1", nullptr};
    context = mg_start(nullptr, nullptr, options.data());
    mg_set_websocket_handler(context, "/ws", nullptr, nullptr, &Script::on_data, nullptr, this);
    mg_server_port port{};
    mg_get_server_ports(context, 1, &port);
    name = "127.0.0.1:" + std::to_string(port.port);
  }
  ~Script() { mg_stop(context); }
  Script(Script const &) = delete;
  Script &operator=(Script const &) = delete;
  Script(Script &&) = delete;
  Script &operator=(Script &&) = delete;

  [[nodiscard]] std::string address() const { return "remote:" + name + "?inner=sim:x"; }

  // What a request of `method` gets instead of the script's answer; false goes on with the script.
  std::function<bool(mg_connection *, std::string const &method, json const &id)> instead;
  std::atomic_bool silent{false};
  std::atomic_int pongs{0};
  int protocol = 2;
  char const *kind = "trace";
  std::string name;
  std::vector<std::string> methods; // guarded by mutex
  std::mutex mutex;

  static void text(mg_connection *conn, std::string const &message) {
    mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_TEXT, message.data(), message.size());
  }
  static void event(mg_connection *conn, std::string const &name, json params) {
    params["device"] = "d";
    text(conn, json{{"event", name}, {"params", std::move(params)}}.dump());
  }
  static json schema(char const *kind) {
    return {{"device_label", "scripted"},
            {"parameters", {{{"id", "level"}, {"type", "real"}}}},
            {"streams", {{{"id", "s"}, {"kind", kind}, {"channels", {"c"}}}}}};
  }

private:
  static int on_data(mg_connection *conn, int bits, char *data, size_t length, void *user) {
    auto *self = static_cast<Script *>(user);
    self->pongs += (static_cast<unsigned>(bits) & 0xFU) == MG_WEBSOCKET_OPCODE_PONG ? 1 : 0;
    if((static_cast<unsigned>(bits) & 0xFU) != MG_WEBSOCKET_OPCODE_TEXT || self->silent) {
      return 1;
    }
    auto const request = json::parse(std::string_view{data, length}, nullptr, false);
    std::string const method = request.value("method", "");
    json const id = request.value("id", json{});
    {
      std::scoped_lock const lock{self->mutex};
      self->methods.push_back(method);
    }
    if(self->instead && self->instead(conn, method, id)) {
      return 1;
    }
    json result = json::object();
    if(method == "hello") {
      result = {{"protocol", self->protocol}};
    } else if(method == "devices.list") {
      result = {{"devices", json::array()}};
    } else if(method == "device.open") {
      result = {{"device", "d"}};
    } else if(method == "device.read") {
      result = {{"values", {{"level", 1.0}}}};
    }
    text(conn, json{{"id", id}, {"result", result}}.dump());
    if(method == "device.watch") {
      event(conn, "device.schema", {{"schema", schema(self->kind)}});
      event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    }
    return 1;
  }

  mg_context *context = nullptr;
};

class Remote : public ::testing::Test {
protected:
  rfbench::device::Result<std::unique_ptr<Device>> open(std::string const &address) {
    progress.limit = Clock::now() + 30s;
    return driver.open(address, host, progress);
  }
  std::unique_ptr<Device> opened(std::string const &address) {
    auto device = open(address);
    EXPECT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
    return device.has_value() ? std::move(*device) : nullptr;
  }

  RemoteDriver driver;
  Host host;
  Recorder progress;
};

inline Value value_of(Values const &values, std::string const &id) {
  auto const found = std::ranges::find(values, id, &std::pair<std::string, Value>::first);
  return found == values.end() ? Value{} : found->second;
}

} // namespace remote_test
