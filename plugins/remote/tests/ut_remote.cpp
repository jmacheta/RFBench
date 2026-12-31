#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "civetweb.h"

#include "remote_internal.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/plugins/remote/remote.hpp"
#include "rfbench/server/announcer.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/posix.hpp"
#include "rfbench/transport/announce.hpp"
#include "rfbench/transport/udp_socket.hpp"

namespace {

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

class Observer {
public:
  explicit Observer(Server &server) : manager(server.manager), client(manager.connect()), queue(manager.queue(client)) {
    EXPECT_TRUE(call("hello", {{"protocol", 2}}).contains("result"));
  }
  ~Observer() { manager.disconnect(client); }
  Observer(Observer const &) = delete;
  Observer &operator=(Observer const &) = delete;
  Observer(Observer &&) = delete;
  Observer &operator=(Observer &&) = delete;

  // The frames that arrive meanwhile are kept.
  json call(std::string const &method, json params = json::object()) {
    int const id = ++last;
    manager.request(client, json{{"id", id}, {"method", method}, {"params", std::move(params)}});
    auto const end = Clock::now() + 30s;
    while(Clock::now() < end) {
      if(auto message = take(); message.has_value() && message->value("id", -1) == id) {
        return *message;
      }
    }
    ADD_FAILURE() << "no answer to " << method;
    return json::object();
  }
  std::optional<json> take() {
    auto out = queue->pop(20ms);
    if(!out.has_value()) {
      return std::nullopt;
    }
    if(auto const *frame = std::get_if<rfbench::server::EncodedFrame>(&*out)) {
      frames.push_back(**frame);
      return std::nullopt;
    }
    return std::optional<json>{std::move(std::get<json>(*out))};
  }
  std::string open(std::string const &address) { return call("device.open", {{"address", address}})["result"].value("device", ""); }
  json devices() { return call("devices.list")["result"]["devices"]; }

  rfbench::server::DeviceManager &manager;
  std::string client;
  std::shared_ptr<rfbench::server::SendQueue> queue;
  std::vector<std::string> frames;
  int last = 0;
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

Value value_of(Values const &values, std::string const &id) {
  auto const found = std::ranges::find(values, id, &std::pair<std::string, Value>::first);
  return found == values.end() ? Value{} : found->second;
}

std::vector<rfbench::device::Found> discovered(RemoteDriver &driver, std::vector<std::string> configured = {}) {
  rfbench::device::DiscoveryContext context;
  context.configured = std::move(configured);
  context.deadline = Clock::now() + 2s;
  return driver.discover(context);
}

TEST_F(Remote, DiscoveryListsTheDevicesOfTheServersNamedAndNoRelayedOnes) {
  Server const server;
  EXPECT_TRUE(discovered(driver).empty()) << "nothing is asked without a named server";
  // the server asks itself through its own remote plugin, which must end and must not be listed
  ::setenv("RFBENCH_REMOTES", server.name.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no thread reads it now
  auto const found = discovered(driver);
  ::unsetenv("RFBENCH_REMOTES"); // NOLINT(concurrency-mt-unsafe): the discovery has ended
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "remote:" + server.name + "?inner=sim:analyzer");
  EXPECT_EQ(found[0].serial, server.name + "-sim-1");
  EXPECT_EQ(found[1].address, "remote:" + server.name + "?inner=sim:vna");
  EXPECT_EQ(found[2].address, "remote:" + server.name + "?inner=sim:receiver");
}

TEST_F(Remote, ALocalDiscoveryLeavesTheDevicesOfOtherServersOut) {
  Server const server;
  Server relay;
  Observer other{relay};
  ::setenv("RFBENCH_REMOTES", server.name.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no thread reads it now
  auto const all = other.call("devices.discover");
  auto const local = other.call("devices.discover", {{"local", true}});
  ::unsetenv("RFBENCH_REMOTES"); // NOLINT(concurrency-mt-unsafe): the discoveries have ended
  auto const relayed = [](json const &answer) {
    return std::ranges::count_if(answer["result"]["devices"],
                                 [](json const &entry) { return entry["address"].get<std::string>().starts_with("remote:"); });
  };
  EXPECT_EQ(relayed(all), 3);
  EXPECT_EQ(relayed(local), 0);
}

rfbench::transport::Datagram answer_of(std::uint64_t instance, std::uint32_t address = 0x7F000001, std::uint16_t port = 8080) {
  return {.data = rfbench::transport::encode_announcement({.instance = instance, .port = port, .name = "lab"}), .address = address, .port = 1};
}

TEST(RemoteNeighbours, LeaveOutSelfDuplicatesAndGarbageAndAreCapped) {
  std::vector<rfbench::transport::Datagram> received{
      answer_of(1), answer_of(2, 0x0A000002, 9000), answer_of(2, 0x0A000003), {.data = "RFBA", .address = 1, .port = 1}};
  auto const found = neighbours(received, 1);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "10.0.0.2") << "the sender's address, and the first answer of an instance";
  EXPECT_EQ(found[0].port, 9000);
  EXPECT_EQ(found[0].name, "lab");
  for(std::uint64_t instance = 10; instance < 40; ++instance) {
    received.push_back(answer_of(instance));
  }
  EXPECT_EQ(neighbours(received, 1).size(), rfbench::plugins::remote::max_neighbours);
}

TEST_F(Remote, DiscoveryFindsAnAnnouncedServerAndNotItself) {
  Server const server;
  auto const port = rfbench::transport::UdpSocket::open(0x7F000001, 0).value().port();
  std::string const target = "127.0.0.1:" + std::to_string(port);
  auto const announcer = rfbench::server::Announcer::start(*rfbench::transport::discovery_target(target.c_str()), "127.0.0.1",
                                                           {.instance = 7, .port = server.http->port(), .name = "lab-pc"});
  ASSERT_NE(announcer, nullptr);
  ::setenv("RFBENCH_DISCOVERY", target.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no thread reads it now
  ::setenv("RFBENCH_INSTANCE", "8", 1);             // NOLINT(concurrency-mt-unsafe): as above
  auto const found = discovered(driver);
  ::setenv("RFBENCH_INSTANCE", "7", 1); // NOLINT(concurrency-mt-unsafe): the discovery has ended
  auto const own = discovered(driver);
  auto const configured = [&] {
    ::setenv("RFBENCH_INSTANCE", "8", 1); // NOLINT(concurrency-mt-unsafe): as above
    return discovered(driver, {server.address("sim:vna")});
  }();
  ::unsetenv("RFBENCH_DISCOVERY"); // NOLINT(concurrency-mt-unsafe): as above
  ::unsetenv("RFBENCH_INSTANCE");  // NOLINT(concurrency-mt-unsafe): as above
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, server.address("sim:analyzer"));
  EXPECT_TRUE(found[0].label.ends_with(" on lab-pc")) << found[0].label;
  EXPECT_TRUE(own.empty());
  ASSERT_EQ(configured.size(), 3U) << "a server both configured and found is listed once";
  EXPECT_EQ(configured[1].address, server.address("sim:vna"));
}

TEST_F(Remote, AConfiguredAddressIsListedAsWrittenAndAloneOfItsServer) {
  Server const server;
  auto const found = discovered(driver, {server.address("sim:vna")});
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, server.address("sim:vna"));
}

TEST_F(Remote, AServerNamedTwiceIsListedOnceAndAWrongNameIsPassedOver) {
  Server const server;
  std::string const list = " , no server, " + server.name + " , 127.0.0.1:0" + server.name.substr(server.name.find(':') + 1) + "," + server.name;
  ::setenv("RFBENCH_REMOTES", list.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no thread reads it now
  auto const found = discovered(driver, {server.address("sim:vna")});
  ::unsetenv("RFBENCH_REMOTES"); // NOLINT(concurrency-mt-unsafe): the discovery has ended
  EXPECT_EQ(found.size(), 3U);
}

TEST_F(Remote, AServerThatAcceptsAndNeverAnswersCostsNoMoreThanTheDeadline) {
  auto const listener = ::socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_GE(listener, 0);
  sockaddr_in bound{};
  bound.sin_family = AF_INET;
  bound.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes a sockaddr
  ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr *>(&bound), sizeof(bound)), 0);
  ASSERT_EQ(::listen(listener, 4), 0);
  socklen_t length = sizeof(bound);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes a sockaddr
  ::getsockname(listener, reinterpret_cast<sockaddr *>(&bound), &length);
  std::string const name = "127.0.0.1:" + std::to_string(ntohs(bound.sin_port));
  auto const begin = Clock::now();
  EXPECT_TRUE(discovered(driver, {"remote:" + name + "?inner=sim:vna"}).empty());
  EXPECT_LT(Clock::now() - begin, rfbench::test_support::latency(3s));
  rfbench::test_support::close_socket(listener); // the abandoned connect ends with it
}

TEST_F(Remote, OpenReportsWhatIsWrong) {
  Server const server;
  auto const code = [this](std::string const &address) {
    auto const result = open(address);
    return result.has_value() ? std::optional<Code>{} : std::optional<Code>{result.error().code};
  };
  EXPECT_EQ(code("remote:" + server.name), Code::invalid_argument);
  EXPECT_EQ(code("remote:::1?inner=sim:vna"), Code::invalid_argument) << "an IPv6 address needs brackets";
  EXPECT_EQ(code("remote:127.0.0.1:99999?inner=sim:vna"), Code::invalid_argument);
  EXPECT_EQ(code(server.address("nothing:here")), Code::invalid_argument) << "the server's own error";
  EXPECT_EQ(code("remote:127.0.0.1:1?inner=sim:vna"), Code::disconnected);
  Script script;
  script.protocol = 3;
  EXPECT_EQ(code(script.address()), Code::unsupported);
}

TEST_F(Remote, WritesAreReadBackCoercedAndRefused) {
  Server const server;
  auto device = opened(server.address("sim:analyzer%3Fspeed%3D1000"));
  ASSERT_NE(device, nullptr);
  auto const report = device->write({{"sweep.points", Value{std::int64_t{201}}}, {"rbw", Value{1.0e12}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 2U);
  EXPECT_EQ(report->results[0].outcome, rfbench::device::Outcome::applied);
  EXPECT_EQ(report->results[1].outcome, rfbench::device::Outcome::coerced);
  EXPECT_GT(report->settings_sequence, 1U);
  std::vector<std::string> const ids{"sweep.points"};
  auto const read = device->read(ids, progress);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(std::get<std::int64_t>(value_of(*read, "sweep.points")), 201);
}

TEST_F(Remote, AnotherClientWritesBesideTheRelayAndADeviceOpenBeforeItStaysOpen) {
  Server server;
  Observer other{server};
  std::string const id = other.open("sim:analyzer");
  auto device = opened(server.address("sim:analyzer"));
  ASSERT_NE(device, nullptr);
  ASSERT_TRUE(other.call("device.write", {{"device", id}, {"changes", json::array({json::array({"sweep.points", 101})})}}).contains("result"));
  EXPECT_TRUE(device->write({{"sweep.points", Value{std::int64_t{201}}}}, progress).has_value());
  device.reset();
  EXPECT_EQ(other.devices().size(), 1U) << "a device open before the relay stays open";
}

TEST_F(Remote, AWriteReachesADeviceClosedAndOpenedAgainWhileTheRelayDidNotWatch) {
  Server server;
  Observer other{server};
  std::string const id = other.open("sim:analyzer");
  auto device = opened(server.address("sim:analyzer"));
  ASSERT_NE(device, nullptr);
  ASSERT_TRUE(other.call("device.close", {{"device", id}, {"force", true}}).contains("result"));
  ASSERT_EQ(other.open("sim:analyzer"), id);
  auto const report = device->write({{"sweep.points", Value{std::int64_t{201}}}}, progress);
  EXPECT_TRUE(report.has_value()) << report.error().message;
}

TEST_F(Remote, ADeviceTheRelayOpenedIsClosedWithIt) {
  Server server;
  Observer other{server};
  auto device = opened(server.address("sim:vna"));
  ASSERT_NE(device, nullptr);
  EXPECT_EQ(other.devices().size(), 1U);
  device.reset();
  EXPECT_EQ(other.devices().size(), 0U);
}

TEST_F(Remote, ADeviceAnotherClientWatchesStaysOpenAtTheRemoteWhenTheRelayCloses) {
  Server server;
  Observer other{server};
  auto device = opened(server.address("sim:vna"));
  ASSERT_NE(device, nullptr);
  std::string const id = other.devices().at(0).at("device");
  ASSERT_TRUE(other.call("device.watch", {{"device", id}}).contains("result"));
  device.reset();
  EXPECT_EQ(other.devices().size(), 1U);
  EXPECT_EQ(other.call("device.close", {{"device", id}})["result"], (json{{"closed", true}}));
}

TEST_F(Remote, AFrameIsBitIdenticalToTheRemotes) {
  Server server;
  Observer other{server};
  for(std::string const name : {"analyzer", "vna"}) {
    std::string const stream = name == "vna" ? "s_parameters" : "spectrum";
    std::string const id = other.open("sim:" + name);
    other.frames.clear();
    ASSERT_TRUE(other.call("device.watch", {{"device", id}, {"streams", {{stream, "all"}}}}).contains("result"));
    auto device = opened(server.address("sim:" + name));
    ASSERT_NE(device, nullptr);
    progress.frames.clear();
    ASSERT_TRUE(progress.acquire(*device, [this] { return progress.frames.size() >= 3; }).has_value());
    ASSERT_GE(progress.frames.size(), 3U) << name;
    Frame const &mine = progress.frames.back();
    std::optional<Frame> theirs;
    auto const end = Clock::now() + 30s;
    for(std::size_t next = 0; !theirs.has_value() && Clock::now() < end;) {
      (void)other.take();
      for(; next < other.frames.size(); ++next) {
        auto decoded = rfbench::device::decode_frame(other.frames[next]);
        ASSERT_TRUE(decoded.has_value());
        if(decoded->second.time == mine.time) {
          theirs = std::move(decoded->second);
        }
      }
    }
    ASSERT_TRUE(theirs.has_value()) << name;
    // the sequence is the local runner's; every other field is the remote's
    theirs->sequence = mine.sequence;
    EXPECT_EQ(rfbench::device::encode_frame(mine, "x"), rfbench::device::encode_frame(*theirs, "x")) << name;
    device.reset();
    ASSERT_TRUE(other.call("device.close", {{"device", id}}).contains("result"));
  }
}

TEST_F(Remote, TwoDevicesOfOneServerBothDeliverFrames) {
  Server const server;
  auto analyzer = opened(server.address("sim:analyzer%3Fspeed%3D1000"));
  auto vna = opened(server.address("sim:vna%3Fspeed%3D1000"));
  ASSERT_NE(analyzer, nullptr);
  ASSERT_NE(vna, nullptr);
  for(auto *device : {analyzer.get(), vna.get(), analyzer.get()}) {
    progress.frames.clear();
    ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.frames.empty(); }).has_value());
    ASSERT_FALSE(progress.frames.empty());
    EXPECT_EQ(progress.frames.front().stream, device == vna.get() ? "s_parameters" : "spectrum");
  }
}

TEST_F(Remote, TheRemoteDeviceIsWatchedOnlyWhileTheRelayIs) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  auto const count = [&script](std::string const &method) {
    std::scoped_lock const lock{script.mutex};
    return std::ranges::count(script.methods, method);
  };
  EXPECT_EQ(count("device.watch"), 1);
  EXPECT_EQ(count("device.unwatch"), 1) << "the open's watch ends with the open";
  auto const end = Clock::now() + 300ms;
  ASSERT_TRUE(progress.acquire(*device, [end] { return Clock::now() > end; }).has_value());
  EXPECT_EQ(count("device.watch"), 2);
  EXPECT_EQ(count("device.unwatch"), 1) << "a pause keeps watching";
  progress.stop = [] { return StopReason::idle; };
  ASSERT_TRUE(device->acquire(progress).has_value());
  EXPECT_EQ(count("device.unwatch"), 2);
}

TEST_F(Remote, AnActionReturnsItsResultsAndReportsProgress) {
  Server const server;
  auto device = opened(server.address("sim:analyzer%3Fspeed%3D20"));
  ASSERT_NE(device, nullptr);
  auto const result = device->run("self_test", {}, progress);
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_FALSE(progress.fractions.empty());
  auto const unknown = device->run("no.such.action", {}, progress);
  EXPECT_FALSE(unknown.has_value());
}

TEST_F(Remote, ASchemaChangeAtTheRemoteIsReported) {
  Server server;
  Observer other{server};
  std::string const id = other.open("sim:analyzer?speed=1000");
  auto device = opened(server.address("sim:analyzer%3Fspeed%3D1000"));
  ASSERT_NE(device, nullptr);
  std::ignore = device->schema();
  ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.frames.empty(); }).has_value());
  ASSERT_TRUE(other.call("device.write", {{"device", id}, {"changes", json::array({json::array({"unit.power", "dBmV"})})}}).contains("result"));
  ASSERT_TRUE(progress.acquire(*device, [this] { return progress.schema_changes > 0; }).has_value());
  EXPECT_EQ(progress.schema_changes, 1);
  auto const schema = device->schema();
  auto const level = std::ranges::find(schema.parameters, std::string{"ref_level"}, &rfbench::device::Parameter::id);
  ASSERT_NE(level, schema.parameters.end());
  EXPECT_EQ(level->unit, "dBmV");
}

TEST_F(Remote, ADeviceClosedAtTheRemoteIsDisconnected) {
  Server server;
  Observer other{server};
  std::string const id = other.open("sim:analyzer?speed=1000");
  auto device = opened(server.address("sim:analyzer%3Fspeed%3D1000"));
  ASSERT_NE(device, nullptr);
  ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.frames.empty(); }).has_value());
  ASSERT_TRUE(other.call("device.close", {{"device", id}, {"force", true}}).contains("result"));
  auto const lost = progress.acquire(*device, [] { return false; });
  ASSERT_FALSE(lost.has_value());
  EXPECT_EQ(lost.error().code, Code::disconnected) << lost.error().message;
  EXPECT_EQ(lost.error().message, "the device was closed at the server");
  EXPECT_FALSE(device->read({}, progress).has_value());
}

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

TEST_F(Remote, ASingleSweepArmedBeforeAnyoneWatchesIsDelivered) {
  Server const origin;
  Server local;
  Observer client{local};
  std::string const vna = client.open(origin.address("sim:vna%3Fspeed%3D100"));
  json const stopped = json::array({json::array({"continuous", false})});
  ASSERT_TRUE(client.call("device.write", {{"device", vna}, {"changes", stopped}}).contains("result"));
  ASSERT_TRUE(client.call("device.run", {{"device", vna}, {"action", "single_sweep"}}).contains("result"));
  bool armed = false;
  for(auto const end = Clock::now() + 10s; !armed && Clock::now() < end;) {
    auto const message = client.take();
    armed = message.has_value() && message->value("event", "") == "operation.done";
  }
  ASSERT_TRUE(armed);
  std::this_thread::sleep_for(100ms); // a sweep lasts 10 ms: one that did not wait has gone by
  ASSERT_TRUE(client.call("device.watch", {{"device", vna}}).contains("result"));
  for(auto const end = Clock::now() + 5s; client.frames.empty() && Clock::now() < end;) {
    std::ignore = client.take();
  }
  EXPECT_FALSE(client.frames.empty());
}

TEST_F(Remote, ARelayedVnaIsCalibratedWithALocalModule) {
  Server const origin;
  Server local;
  Observer client{local};
  std::string const vna = client.open(origin.address("sim:vna%3Fspeed%3D100%26ecal%3D12"));
  std::string const ecal = client.open("sim:ecal");
  json const started = client.call("calibration.run", {{"device", vna}, {"ecal", ecal}, {"stimulus_dbm", -20}});
  ASSERT_TRUE(started.contains("result")) << started.dump();
  json done;
  for(auto const end = Clock::now() + 30s; done.is_null() && Clock::now() < end;) {
    if(auto message = client.take(); message.has_value() && message->value("event", "") == "operation.done") {
      done = (*message)["params"];
    }
  }
  ASSERT_TRUE(done.contains("result")) << done.dump();
  EXPECT_EQ(done["result"]["calibration"], "SOLT 1,2 · 1.5 GHz–3.5 GHz");
}

TEST_F(Remote, TheSpectrumOfARelayedIqStreamIsComputedHere) {
  Server const origin;
  Server local;
  Observer client{local};
  std::string const device = client.open(origin.address("sim:analyzer%3Fspeed%3D100"));
  json const changes = json::array({json::array({"mode", "iq"}), json::array({"tone.frequency", 100.1e6})});
  ASSERT_TRUE(client.call("device.write", {{"device", device}, {"changes", changes}}).contains("result"));
  ASSERT_TRUE(client.call("device.watch", {{"device", device}, {"streams", {{"rx.spectrum", "latest"}}}}).contains("result"));
  json header;
  std::size_t offered = 0; // computed streams of the schema the watch brought
  for(auto const end = Clock::now() + 20s; header.is_null() && Clock::now() < end;) {
    if(auto const message = client.take(); message.has_value() && message->value("event", "") == "device.schema") {
      offered = 0;
      for(auto const &stream : (*message)["params"]["schema"]["streams"]) {
        offered += stream["id"] == "rx.spectrum" ? 1U : 0U;
      }
    }
    for(auto const &frame : client.frames) {
      std::uint32_t length = 0;
      std::memcpy(&length, frame.data(), sizeof(length));
      json decoded = json::parse(std::string_view{frame.data() + sizeof(length), length});
      EXPECT_EQ(decoded["stream"], "rx.spectrum");
      if(decoded["channels"][0]["unit"] == "dBFS") {
        header = std::move(decoded);
      }
    }
    client.frames.clear();
  }
  ASSERT_FALSE(header.is_null());
  EXPECT_EQ(header["x"]["count"], 4096);
  EXPECT_EQ(offered, 1U);
}

TEST_F(Remote, AnIqFrameAfterOneTheServerDroppedCarriesAGap) {
  Script script;
  script.kind = "iq";
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  int watches = 0;
  script.instead = [&watches](mg_connection *conn, std::string const &method, json const &id) {
    // the watch that asks for frames, after the schema has named the stream
    if(method != "device.watch" || ++watches > 1) {
      return false;
    }
    Script::text(conn, json{{"id", id}, {"result", json::object()}}.dump());
    Script::event(conn, "device.schema", {{"schema", Script::schema("iq")}});
    Script::event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    for(std::uint64_t const sequence : {1U, 2U, 5U}) {
      Frame frame;
      frame.stream = "s";
      frame.sequence = sequence;
      frame.x = {.points = rfbench::device::Grid{.start = 0, .stop = 1, .count = 1}, .unit = "s"};
      frame.channels = {{.id = "c", .unit = "", .data = std::vector<float>{0.0F}}};
      std::string const message = rfbench::device::encode_frame(frame, "d");
      mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_BINARY, message.data(), message.size());
    }
    return true;
  };
  ASSERT_TRUE(progress.acquire(*device, [this] { return progress.frames.size() >= 3; }).has_value());
  ASSERT_EQ(progress.frames.size(), 3U);
  EXPECT_FALSE(progress.frames[0].gap);
  EXPECT_FALSE(progress.frames[1].gap);
  EXPECT_TRUE(progress.frames[2].gap);
}

TEST_F(Remote, AFrameWithTheChannelsOfAnEarlierSchemaIsDropped) {
  Script script;
  script.kind = "iq";
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  int watches = 0;
  script.instead = [&watches](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.watch" || ++watches > 1) {
      return false;
    }
    Script::text(conn, json{{"id", id}, {"result", json::object()}}.dump());
    Script::event(conn, "device.schema", {{"schema", Script::schema("iq")}});
    Script::event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    for(char const *channel : {"of_the_old_schema", "c"}) {
      Frame frame;
      frame.stream = "s";
      frame.x = {.points = rfbench::device::Grid{.start = 0, .stop = 1, .count = 1}, .unit = "s"};
      frame.channels = {{.id = channel, .unit = "", .data = std::vector<float>{0.0F}}};
      std::string const message = rfbench::device::encode_frame(frame, "d");
      mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_BINARY, message.data(), message.size());
    }
    return true;
  };
  ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.frames.empty(); }).has_value());
  ASSERT_EQ(progress.frames.size(), 1U);
  EXPECT_EQ(progress.frames[0].channels[0].id, "c");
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

TEST(RemoteMirror, AValueTheSchemaDoesNotHoldIsDropped) {
  rfbench::plugins::remote::Mirror mirror;
  mirror.device = "d";
  auto const apply = [&mirror](std::string const &event, json params) {
    params["device"] = "d";
    EXPECT_TRUE(mirror.apply({{"event", event}, {"params", std::move(params)}}).has_value()) << event;
  };
  apply("device.schema", {{"schema", Script::schema("trace")}});
  apply("device.values", {{"values", {{"level", 2.0}, {"made.up", 3.0}}}, {"settings_sequence", 1}});
  EXPECT_EQ(mirror.values.size(), 1U);
  EXPECT_TRUE(mirror.values.contains("level"));
}

TEST(RemoteMirror, AWriteResultThatDoesNotAnswerTheChangesIsRefused) {
  rfbench::device::Values const changes{{"level", Value{1.0}}};
  auto const decoded = [&changes](json results) {
    return rfbench::plugins::remote::decode_report({{"results", std::move(results)}, {"changed", json::object()}, {"settings_sequence", 2U}}, changes,
                                                   {});
  };
  auto const result = [](char const *id) { return json{{"id", id}, {"outcome", "applied"}, {"value", nullptr}}; };
  EXPECT_TRUE(decoded(json::array({result("level")})).has_value());
  EXPECT_FALSE(decoded(json::array()).has_value());
  EXPECT_FALSE(decoded(json::array({result("other")})).has_value());
  EXPECT_FALSE(decoded(json::array({result("level"), result("level")})).has_value());
}

// the bytes of fuzz/regressions/remote_message/busy-centuries-away
TEST_F(Remote, ABusyEndCenturiesAgoStaysInThePast) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [](mg_connection *conn, std::string const &method, json const & /*id*/) {
    if(method == "device.read") {
      Script::text(
          conn,
          R"({"event":"device.busy","params":{"device":"d","busy":true,"until":"1713-12-10T10:42:55.123456Z","seconds":-1e18,"note":"sweep"}})");
    }
    return false;
  };
  ASSERT_TRUE(device->read({}, progress).has_value());
  EXPECT_EQ(progress.busy_notes, std::vector<std::string>{"sweep"});
  EXPECT_LE(progress.busy_end, Clock::now());
}

TEST_F(Remote, LogsBusyStatesAndErrorsPassThrough) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [](mg_connection *conn, std::string const &method, json const &id) {
    if(method == "device.read") {
      Script::event(conn, "device.log", {{"level", "warning"}, {"message", "the fan is loud"}});
      Script::event(conn, "device.busy", {{"busy", true}, {"until", nullptr}, {"note", "waiting for trigger"}});
      Script::text(conn, json{{"id", id}, {"error", {{"code", "timeout"}, {"message", "no reply"}, {"target", "level"}}}}.dump());
      return true;
    }
    return false;
  };
  auto const read = device->read({}, progress);
  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code, Code::timeout);
  EXPECT_EQ(read.error().message, "no reply");
  EXPECT_EQ(read.error().id, "level");
  EXPECT_EQ(host.lines, std::vector<std::string>{"the fan is loud"});
  EXPECT_EQ(progress.busy_notes, std::vector<std::string>{"waiting for trigger"});
}

TEST_F(Remote, IdsTheSchemaDoesNotHaveAreNotKept) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.read") {
      return false;
    }
    Script::text(conn, json{{"id", id}, {"result", {{"values", {{"level", 2.0}, {"other", 3.0}}}}}}.dump());
    return true;
  };
  auto const read = device->read({}, progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  ASSERT_EQ(read->size(), 1U);
  EXPECT_EQ(read->front().first, "level");
}

TEST_F(Remote, ABusyDeviceEndsByTheSecondsLeftNotByTheOtherClock) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  script.instead = [](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.watch") {
      return false;
    }
    Script::text(conn, json{{"id", id}, {"result", json::object()}}.dump());
    Script::event(conn, "device.schema", {{"schema", Script::schema("trace")}});
    Script::event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    Script::event(conn, "device.busy", {{"busy", true}, {"until", "2000-01-01T00:00:00Z"}, {"seconds", 120}, {"note", "sweep"}});
    return true;
  };
  std::ignore = device->schema();
  ASSERT_TRUE(progress.acquire(*device, [this] { return !progress.busy_notes.empty(); }).has_value());
  EXPECT_GT(progress.busy_end - Clock::now(), 60s);
}

// A watch that follows a new schema fails: the next acquire asks again.
TEST_F(Remote, AWatchThatFailsAfterASchemaChangeIsSentAgain) {
  Script script;
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  std::atomic_int watches{0};
  script.instead = [&watches](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.watch") {
      return false;
    }
    int const count = ++watches;
    if(count == 2) {
      Script::text(conn, json{{"id", id}, {"error", {{"code", "device_error"}, {"message", "not now"}}}}.dump());
      return true;
    }
    Script::text(conn, json{{"id", id}, {"result", json::object()}}.dump());
    Script::event(conn, "device.schema", {{"schema", Script::schema("trace")}});
    Script::event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    if(count == 1) {
      auto changed = Script::schema("trace");
      changed["device_label"] = "changed";
      std::this_thread::sleep_for(50ms); // the watch is over by then
      Script::event(conn, "device.schema", {{"schema", changed}});
    }
    return true;
  };
  std::ignore = device->schema();
  ASSERT_TRUE(progress.acquire(*device, [this] { return progress.schema_changes > 0; }).has_value());
  std::ignore = device->schema();
  EXPECT_FALSE(progress.acquire(*device, [] { return false; }).has_value());
  ASSERT_TRUE(progress.acquire(*device, [&watches] { return watches >= 3; }).has_value());
  EXPECT_EQ(watches, 3);
}

// A command that arrives here pauses the armed sweep: it is cancelled at the other server and started again.
TEST_F(Remote, ASingleSweepArmedBeforeTheWatchOutlivesACommandThatPausesIt) {
  Script script;
  std::atomic_int runs{0};
  script.instead = [&runs](mg_connection *conn, std::string const &method, json const &id) {
    auto const answer = [&](json result) { Script::text(conn, json{{"id", id}, {"result", std::move(result)}}.dump()); };
    auto const done = [&](int operation, json end) {
      end["operation"] = std::to_string(operation);
      Script::text(conn, json{{"event", "operation.done"}, {"params", std::move(end)}}.dump());
    };
    if(method == "device.watch") {
      answer(json::object());
      auto schema = Script::schema("trace");
      schema["actions"] = {{{"id", "single_sweep"}, {"tag", "spectrum.single_sweep"}}};
      Script::event(conn, "device.schema", {{"schema", schema}});
      Script::event(conn, "device.values", {{"values", {{"level", 1.0}}}, {"settings_sequence", 1}});
    } else if(method == "device.run") {
      int const run = ++runs;
      answer({{"operation", std::to_string(run)}});
      if(run > 1) {
        done(run, {{"result", json::object()}});
      }
    } else if(method == "operation.cancel") {
      answer(json::object());
      done(1, {{"error", {{"code", "cancelled"}, {"message", "cancelled"}}}});
    } else {
      return false;
    }
    return true;
  };
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  std::ignore = device->schema();
  ASSERT_TRUE(device->run("single_sweep", {}, progress).has_value());
  auto const first = progress.acquire(*device, [&runs] { return runs == 1; }); // paused while the first sweep runs
  ASSERT_TRUE(first.has_value()) << first.error().message;
  auto const next = progress.acquire(*device, [&runs] { return runs >= 2; });
  ASSERT_TRUE(next.has_value()) << next.error().message;
  EXPECT_EQ(runs, 2);
}

// The end of an operation that was given up can come behind the one waited for.
TEST_F(Remote, TheEndOfAnotherOperationHidesNoResult) {
  Script script;
  script.instead = [](mg_connection *conn, std::string const &method, json const &id) {
    if(method != "device.run") {
      return false;
    }
    for(auto const *operation : {"2", "1"}) {
      Script::text(conn, json{{"event", "operation.done"}, {"params", {{"operation", operation}, {"result", json::object()}}}}.dump());
    }
    Script::text(conn, json{{"id", id}, {"result", {{"operation", "2"}}}}.dump());
    return true;
  };
  auto device = opened(script.address());
  ASSERT_NE(device, nullptr);
  progress.limit = Clock::now() + 5s;
  auto const result = device->run("align", {}, progress);
  EXPECT_TRUE(result.has_value()) << result.error().message;
}

} // namespace
