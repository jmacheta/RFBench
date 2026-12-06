// The API server over a real WebSocket, against the built-in sim plugin.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <unistd.h>

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rfbench/security.hpp"
#include "rfbench/server.hpp"
#ifdef RFBENCH_TLS
#include <boost/asio/ssl.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace http = beast::http;
using nlohmann::json;
using namespace std::chrono_literals;

constexpr std::string_view token = "secret";

// A binary trace frame taken apart; the layout is checked while parsing.
struct TraceFrame {
  json header;
  std::vector<float> levels;
};

// A client of the API that reads synchronously and keeps the notifications and binary frames it reads on the way to an answer.
class Client {
public:
  // Connects from the source address, the loopback address when it is empty, with the Host header and the Origin header when not empty.
  explicit Client(std::uint16_t port, std::string_view origin = {}, std::string const &host = "127.0.0.1", std::string_view source = {}) {
    if(!source.empty()) {
      stream.next_layer().open(asio::ip::tcp::v4());
      stream.next_layer().bind({asio::ip::make_address(source), 0});
    }
    stream.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
    if(!origin.empty()) {
      stream.set_option(websocket::stream_base::decorator(
          [origin = std::string{origin}](websocket::request_type &request) { request.set(beast::http::field::origin, origin); }));
    }
    stream.handshake(host, "/api");
  }

  // Sends a frame and returns the next answer.
  json send_text(std::string const &text) {
    stream.text(true);
    stream.write(asio::buffer(text));
    for(;;) {
      json message = next();
      if(!message.contains("id")) {
        notifications.push_back(std::move(message));
      } else {
        return message;
      }
    }
  }

  json call(std::string const &method, json params = json::object()) {
    return send_text(json{{"jsonrpc", "2.0"}, {"id", ++last_id}, {"method", method}, {"params", std::move(params)}}.dump());
  }

  json hello(std::string_view with = token) { return call("session.hello", {{"api", 1}, {"token", with}, {"client", "test"}}); }

  // Returns the next notification of a method, dropping the others before it.
  json notification(std::string_view method) {
    for(;;) {
      json message;
      if(notifications.empty()) {
        message = next();
      } else {
        message = std::move(notifications.front());
        notifications.pop_front();
      }
      if(message.value("method", "") == method) {
        return message["params"];
      }
    }
  }

  // Returns the next trace frame, reading on until one arrives.
  TraceFrame trace_frame() {
    while(frames.empty()) {
      if(std::optional<json> message = read(); message.has_value()) {
        notifications.push_back(*std::move(message));
      }
    }
    std::string const frame = std::move(frames.front());
    frames.pop_front();
    std::uint32_t length = 0;
    EXPECT_GE(frame.size(), sizeof(length));
    std::memcpy(&length, frame.data(), sizeof(length));
    std::size_t const data = (sizeof(length) + length + 3) / 4 * 4;
    EXPECT_LE(data, frame.size());
    EXPECT_EQ(frame.substr(sizeof(length) + length, data - sizeof(length) - length).find_first_not_of(' '), std::string::npos);
    TraceFrame parsed{.header = json::parse(frame.substr(sizeof(length), length)), .levels = {}};
    parsed.levels.resize(parsed.header["points"].get<std::size_t>());
    EXPECT_EQ(frame.size() - data, parsed.levels.size() * sizeof(float));
    std::memcpy(parsed.levels.data(), frame.data() + data, parsed.levels.size() * sizeof(float));
    return parsed;
  }

  // The binary frames that arrived and nobody asked for yet.
  [[nodiscard]] std::size_t pending_frames() const { return frames.size(); }

private:
  // Reads one message: a text frame is returned, a binary frame waits in frames.
  std::optional<json> read() {
    beast::flat_buffer buffer;
    stream.read(buffer);
    if(stream.got_binary()) {
      frames.push_back(beast::buffers_to_string(buffer.data()));
      return std::nullopt;
    }
    return std::optional<json>{std::in_place, json::parse(beast::buffers_to_string(buffer.data()))};
  }

  // Reads until a text frame arrives.
  json next() {
    for(;;) {
      if(std::optional<json> message = read(); message.has_value()) {
        return *std::move(message);
      }
    }
  }

  asio::io_context io;
  websocket::stream<asio::ip::tcp::socket> stream{io};
  std::deque<json> notifications;
  std::deque<std::string> frames;
  int last_id = 0;
};

class ServerTest : public testing::Test {
protected:
  rfbench::Server server{
      {.address = "127.0.0.1", .port = 0, .token = std::string{token}, .gui_directory = {}, .token_file = {}, .certificate = {}, .private_key = {}}};
};

// Opens the sim, takes control and returns the instrument's ID.
std::string open_controlled(Client &client) {
  json const opened = client.call("instrument.open", {{"address", "sim:spectrum"}});
  std::string id = opened["result"]["id"];
  EXPECT_TRUE(client.call("control.take", {{"id", id}}).contains("result"));
  return id;
}

TEST_F(ServerTest, AnswersAMessageThatIsNoJsonWithAParseError) {
  Client client{server.port()};
  json const answer = client.send_text("{");
  EXPECT_EQ(answer["error"]["code"], -32700);
  EXPECT_TRUE(answer["id"].is_null());
}

TEST_F(ServerTest, RefusesAnInvalidRequest) {
  Client client{server.port()};
  EXPECT_EQ(client.send_text(R"({"id":1,"method":"plugins.list"})")["error"]["code"], -32600);
  EXPECT_EQ(client.send_text("[]")["error"]["code"], -32600);
}

TEST_F(ServerTest, RefusesEverythingBeforeHello) {
  Client client{server.port()};
  EXPECT_EQ(client.call("plugins.list")["error"]["code"], 2001);
  EXPECT_EQ(client.call("session.hello", {{"api", 1}, {"token", "wrong"}})["error"]["code"], 2001);
  EXPECT_EQ(client.call("session.hello", {{"api", 2}, {"token", token}})["error"]["code"], 2006);
  EXPECT_EQ(client.call("plugins.list")["error"]["code"], 2001);
}

TEST_F(ServerTest, HelloReturnsTheSession) {
  Client client{server.port()};
  json const result = client.hello()["result"];
  EXPECT_EQ(result["api"], json({{"major", 1}, {"minor", 0}}));
  EXPECT_EQ(result["role"], "operator");
  EXPECT_EQ(result["session"], "s-1");
  EXPECT_TRUE(result["engine"]["version"].is_string());
}

TEST_F(ServerTest, RefusesAnUnknownMethodAndInvalidParams) {
  Client client{server.port()};
  client.hello();
  EXPECT_EQ(client.call("spectrum.nothing")["error"]["code"], -32601);
  EXPECT_EQ(client.call("instrument.open")["error"]["code"], 1001);
  EXPECT_EQ(client.call("instrument.open", {{"address", 5}})["error"]["code"], 1001);
  EXPECT_EQ(client.send_text(R"({"jsonrpc":"2.0","id":9,"method":"plugins.list","params":[1]})")["error"]["code"], 1001);
  EXPECT_EQ(client.call("spectrum.settings", {{"id", "none-1"}})["error"]["code"], 2004);
}

TEST_F(ServerTest, OpeningAnAddressTwiceReturnsTheSameId) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  json const a = first.call("instrument.open", {{"address", "sim:spectrum"}});
  json const b = second.call("instrument.open", {{"address", "sim:spectrum"}});
  EXPECT_EQ(a["result"]["id"], "sim-1");
  EXPECT_EQ(b["result"]["id"], "sim-1");
  EXPECT_EQ(a["result"]["capabilities"], json::array({"spectrum.v1", "device_settings.v1", "signal_source.v1"}));
  EXPECT_EQ(second.notification("instruments.changed"), json({{"id", "sim-1"}, {"address", "sim:spectrum"}, {"opened", true}}));
  EXPECT_EQ(first.call("instrument.open", {{"address", "sim:nothing"}})["error"]["code"], 1001);
}

TEST_F(ServerTest, ChangingNeedsControlAndTakingItFromAnotherClientNeedsForce) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  json const settings{{"id", id}, {"settings", {{"points", 101}}}};
  EXPECT_EQ(second.call("spectrum.configure", settings)["error"]["code"], 2003);
  EXPECT_EQ(second.call("instrument.close", {{"id", id}})["error"]["code"], 2003);
  EXPECT_EQ(second.call("control.release", {{"id", id}})["error"]["code"], 2003);
  json const refused = second.call("control.take", {{"id", id}});
  EXPECT_EQ(refused["error"]["code"], 1006);
  json const first_controller{{"session", "s-1"}, {"client", "test"}, {"role", "operator"}, {"remote", false}};
  json const second_controller{{"session", "s-2"}, {"client", "test"}, {"role", "operator"}, {"remote", false}};
  EXPECT_EQ(refused["error"]["data"], first_controller);
  EXPECT_TRUE(second.call("control.take", {{"id", id}, {"force", true}}).contains("result"));
  EXPECT_EQ(first.notification("control.changed"), json({{"id", id}, {"controller", first_controller}}));
  EXPECT_EQ(first.notification("control.changed"), json({{"id", id}, {"controller", second_controller}}));
  EXPECT_EQ(first.call("spectrum.configure", settings)["error"]["code"], 2003);
  EXPECT_EQ(second.call("spectrum.configure", settings)["result"]["applied"]["points"], 101);
  EXPECT_TRUE(first.call("instrument.abort", {{"id", id}}).contains("result"));
}

TEST_F(ServerTest, ASessionThatEndsReleasesControl) {
  Client second{server.port()};
  second.hello();
  std::string id;
  {
    Client first{server.port()};
    first.hello();
    id = open_controlled(first);
  }
  for(;;) {
    if(json const changed = second.notification("control.changed"); changed["controller"].is_null()) {
      break;
    }
  }
  EXPECT_TRUE(second.call("control.take", {{"id", id}}).contains("result"));
}

TEST_F(ServerTest, AcquiresATraceOfTheConfiguredSettings) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  json const applied = client.call("spectrum.configure", {{"id", id}, {"settings", {{"center_hz", 1e9}, {"span_hz", 10e6}, {"points", 101}}}});
  EXPECT_EQ(applied["result"]["applied"]["center_hz"], 1e9);
  json const trace = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  EXPECT_EQ(trace["start_hz"], 995e6);
  EXPECT_EQ(trace["stop_hz"], 1005e6);
  EXPECT_EQ(trace["levels"].size(), 101U);
  EXPECT_EQ(trace["unit"], "dbm");
  EXPECT_TRUE(trace["end_ns"].is_string());
  EXPECT_NEAR(trace["sweep_time_s"].get<double>(),
              static_cast<double>(std::stoll(trace["end_ns"].get<std::string>()) - std::stoll(trace["start_ns"].get<std::string>())) / 1e9, 1e-9);
  EXPECT_EQ(client.call("spectrum.limits", {{"id", id}})["result"]["unit"], "dbm");
  EXPECT_EQ(trace["applied"]["points"], 101);
  EXPECT_EQ(client.call("spectrum.settings", {{"id", id}})["result"]["applied"]["span_hz"], 10e6);
  EXPECT_EQ(client.call("spectrum.limits", {{"id", id}})["result"]["points"], json({{"min", 11.0}, {"max", 10001.0}}));
  EXPECT_EQ(client.call("spectrum.configure", {{"id", id}, {"settings", {{"points", 5}}}})["error"]["data"], json({{"setting", "points"}}));
  EXPECT_EQ(client.call("spectrum.configure", {{"id", id}, {"settings", {{"colour", 5}}}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("spectrum.configure", {{"id", id}, {"settings", json::object()}, {"dry_run", true}})["error"]["code"], 1002);
}

TEST_F(ServerTest, AnIqSourceIsASpectrumInstrumentInDbfs) {
  Client client{server.port()};
  client.hello();
  json const opened = client.call("instrument.open", {{"address", "sim:iq"}})["result"];
  EXPECT_EQ(opened["capabilities"], json({"iq.v1", "device_settings.v1", "spectrum.v1"}));
  std::string const id = opened["id"];
  ASSERT_TRUE(client.call("control.take", {{"id", id}}).contains("result"));
  json const limits = client.call("spectrum.limits", {{"id", id}})["result"];
  EXPECT_EQ(limits["unit"], "dbfs");
  EXPECT_EQ(limits["settable"], json({"center_hz", "span_hz", "points", "rbw_hz", "rbw_auto", "detector", "trace_mode", "average_count"}));
  EXPECT_EQ(limits["trace_modes"], json({"clear_write", "max_hold", "min_hold", "average"}));
  EXPECT_FALSE(limits.contains("points_values"));
  EXPECT_EQ(limits["span_hz"], json({{"min", 1.0}, {"max", 6e9}}));
  json const applied =
      client.call("spectrum.configure",
                  {{"id", id}, {"settings", {{"center_hz", 999.9e6}, {"span_hz", 500e3}, {"points", 1001}, {"rbw_hz", 1e3}}}})["result"]["applied"];
  EXPECT_EQ(applied["points"], 1001);
  EXPECT_EQ(applied["span_hz"], 500e3);
  EXPECT_NEAR(applied["rbw_hz"], 1e3, 0.1) << "the whole-number window at the rate the engine raised for this span";
  EXPECT_EQ(applied["rbw_auto"], false);
  EXPECT_FALSE(applied.contains("attenuation_db"));
  EXPECT_EQ(client.call("spectrum.configure", {{"id", id}, {"settings", {{"vbw_hz", 1e3}}}})["error"]["code"], 1002);
  json const held =
      client.call("spectrum.configure", {{"id", id}, {"settings", {{"trace_mode", "max_hold"}, {"average_count", 5}}}})["result"]["applied"];
  EXPECT_EQ(held["trace_mode"], "max_hold");
  EXPECT_EQ(held["average_count"], 5);
  EXPECT_EQ(held["points"], 1001);
  EXPECT_EQ(client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"]["applied"]["trace_mode"], "max_hold");
  EXPECT_EQ(client.call("spectrum.configure", {{"id", id}, {"settings", {{"trace_mode", "average"}, {"average_count", 0}}}})["error"]["code"], 1001);
  ASSERT_TRUE(client.call("spectrum.configure", {{"id", id}, {"settings", {{"trace_mode", "clear_write"}}}}).contains("result"));
  ASSERT_TRUE(client.call("markers.set", {{"id", id}, {"markers", json::array({{{"name", "M1"}, {"type", "peak"}}})}}).contains("result"));
  json const trace = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  EXPECT_EQ(trace["unit"], "dbfs");
  EXPECT_EQ(trace["calibration"], "relative");
  EXPECT_GT(trace["sweep_time_s"].get<double>(), 0.0);
  EXPECT_NEAR(trace["enbw_hz"].get<double>(), applied["rbw_hz"].get<double>() * 1.5 / 1.44, 1e-6);
  EXPECT_EQ(trace["levels"].size(), 1001U);
  EXPECT_FALSE(trace.contains("negative_levels"));
  EXPECT_EQ(trace["markers"][0]["frequency_hz"], 1e9);
  EXPECT_NEAR(trace["markers"][0]["level"].get<double>(), -30.0, 1.6); // up to the scalloping loss of a tone between bins
  EXPECT_EQ(client.call("markers.peaks", {{"id", id}, {"count", 1}})["result"]["peaks"][0]["frequency_hz"], 1e9);
  ASSERT_TRUE(client.call("spectrum.configure", {{"id", id}, {"settings", {{"detector", "auto_peak"}, {"rbw_hz", 100}}}}).contains("result"));
  json const both = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  ASSERT_EQ(both["negative_levels"].size(), 1001U);
  EXPECT_LT(both["negative_levels"][0].get<double>(), both["levels"][0].get<double>());
}

TEST_F(ServerTest, DeviceSettingsAreDescribedReadSetAndAnnounced) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  json const described = second.call("settings.describe", {{"id", id}})["result"]["settings"];
  ASSERT_EQ(described.size(), 8U);
  EXPECT_EQ(described[0], json({{"name", "sim.noise_figure_db"},
                                {"label", "Noise figure"},
                                {"help", "Raises the noise floor by this many decibels."},
                                {"unit", "dB"},
                                {"type", "number"},
                                {"read_only", false},
                                {"output", false},
                                {"range", {{"min", 0.0}, {"max", 40.0}}}}));
  EXPECT_EQ(described[3]["type"], "choice");
  EXPECT_EQ(described[3]["choices"], json({"hann", "flat_top", "rectangular"}));
  EXPECT_FALSE(described[3].contains("range"));
  EXPECT_TRUE(described[5]["read_only"].get<bool>());
  EXPECT_TRUE(described[6]["output"].get<bool>());
  EXPECT_EQ(second.call("settings.get", {{"id", id}, {"name", "sim.tone_on"}})["result"]["value"], true);
  EXPECT_EQ(second.call("settings.get", {{"id", id}, {"name", "sim.window"}})["result"]["value"], "hann");
  EXPECT_EQ(second.call("settings.get", {{"id", id}, {"name", "sim.averages"}})["result"]["value"], 1);
  EXPECT_EQ(second.call("settings.get", {{"id", id}, {"name", "sim.nothing"}})["error"]["code"], 1002);
  json const set = {{"id", id}, {"name", "sim.noise_figure_db"}, {"value", 20}};
  EXPECT_EQ(second.call("settings.set", set)["error"]["code"], 2003);
  EXPECT_EQ(first.call("settings.set", set)["result"]["applied"], 20.0);
  json const announced = second.notification("settings.changed");
  EXPECT_EQ(announced, json({{"id", id}, {"name", "sim.noise_figure_db"}, {"value", 20.0}}));
  EXPECT_EQ(second.call("settings.get", {{"id", id}, {"name", "sim.noise_figure_db"}})["result"]["value"], 20.0);
  EXPECT_EQ(first.call("settings.set", {{"id", id}, {"name", "sim.window"}, {"value", "flat_top"}})["result"]["applied"], "flat_top");
  EXPECT_EQ(first.call("settings.set", {{"id", id}, {"name", "sim.averages"}, {"value", 5}})["result"]["applied"], 5);
  EXPECT_EQ(first.call("settings.set", {{"id", id}, {"name", "sim.note"}, {"value", "bench 3"}})["result"]["applied"], "bench 3");
  EXPECT_EQ(first.call("settings.set", {{"id", id}, {"name", "sim.output_on"}, {"value", true}})["result"]["applied"], true);
}

TEST_F(ServerTest, DeviceSettingsRefuseWhatTheDescriptorForbids) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  auto const set = [&](std::string const &name, json value) {
    return client.call("settings.set", {{"id", id}, {"name", name}, {"value", std::move(value)}});
  };
  EXPECT_EQ(set("sim.nothing", 1)["error"]["code"], 1002);
  EXPECT_EQ(set("sim.noise_figure_db", "loud")["error"]["code"], 1001);
  EXPECT_EQ(set("sim.noise_figure_db", 41)["error"]["code"], 1001) << "the driver checks the range";
  EXPECT_EQ(set("sim.averages", 2.5)["error"]["code"], 1001);
  EXPECT_EQ(set("sim.tone_on", 1)["error"]["code"], 1001);
  EXPECT_EQ(set("sim.window", "gauss")["error"]["code"], 1001);
  EXPECT_EQ(set("sim.note", 5)["error"]["code"], 1001);
  EXPECT_EQ(set("sim.note", std::string(200, 'x'))["error"]["code"], 1001);
  EXPECT_EQ(set("sim.temperature_c", 30.0)["error"]["code"], 1001) << "read-only";
  EXPECT_EQ(client.call("settings.set", {{"id", id}, {"name", "sim.tone_on"}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("settings.get", {{"id", id}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("settings.describe", {{"id", "none-1"}})["error"]["code"], 2004);
}

TEST_F(ServerTest, ADeviceSettingChangesTheTracesOfASpectrumAndOfAnIqInstrument) {
  Client client{server.port()};
  client.hello();
  for(std::string const address : {"sim:spectrum", "sim:iq"}) {
    json const opened = client.call("instrument.open", {{"address", address}})["result"];
    std::string const id = opened["id"];
    ASSERT_TRUE(client.call("control.take", {{"id", id}}).contains("result"));
    ASSERT_TRUE(client.call("spectrum.configure", {{"id", id}, {"settings", {{"center_hz", 999.9e6}, {"span_hz", 1.024e6}, {"points", 1024}}}})
                    .contains("result"));
    auto const floor = [&] {
      json const levels = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"]["levels"];
      std::vector<double> sorted = levels.get<std::vector<double>>();
      std::ranges::nth_element(sorted, sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2));
      return sorted[sorted.size() / 2];
    };
    double const before = floor();
    ASSERT_TRUE(client.call("settings.set", {{"id", id}, {"name", "sim.noise_figure_db"}, {"value", 20}}).contains("result")) << address;
    EXPECT_NEAR(floor() - before, 20.0, 3.0) << address;
  }
}

TEST_F(ServerTest, ClosingTellsEveryClient) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  EXPECT_TRUE(first.call("instrument.close", {{"id", id}}).contains("result"));
  for(;;) {
    if(second.notification("instrument.state")["state"] == "closed") {
      break;
    }
  }
  EXPECT_EQ(second.notification("instruments.changed")["opened"], false);
  EXPECT_EQ(second.call("instruments.list")["result"]["instruments"], json::array());
  EXPECT_EQ(second.call("spectrum.acquire", {{"id", id}})["error"]["code"], 2004);
}

// Configures the sim for small traces and subscribes; returns the subscription's ID.
std::string subscribe(Client &client, std::string const &id, double max_rate_hz) {
  EXPECT_TRUE(
      client.call("spectrum.configure", {{"id", id}, {"settings", {{"center_hz", 1e9}, {"span_hz", 10e6}, {"points", 101}}}}).contains("result"));
  json const subscribed = client.call("spectrum.subscribe", {{"id", id}, {"max_rate_hz", max_rate_hz}});
  EXPECT_TRUE(subscribed.contains("result"));
  return subscribed["result"]["subscription"];
}

TEST_F(ServerTest, SubscribingStreamsBinaryTraceFrames) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  std::string const subscription = subscribe(client, id, 100);
  for(std::uint64_t sequence = 0; sequence < 3; ++sequence) {
    TraceFrame const frame = client.trace_frame();
    EXPECT_EQ(frame.header["type"], "trace");
    EXPECT_EQ(frame.header["subscription"], subscription);
    EXPECT_EQ(frame.header["sequence"], sequence);
    EXPECT_EQ(frame.header["points"], 101);
    EXPECT_EQ(frame.header["start_hz"], 995e6);
    EXPECT_EQ(frame.header["unit"], "dbm");
    EXPECT_FALSE(frame.header.contains("levels"));
    EXPECT_EQ(frame.header["applied"]["points"], 101);
    EXPECT_NEAR(frame.header["enbw_hz"].get<double>(), frame.header["applied"]["rbw_hz"].get<double>() * 1.065, 1e-6);
    ASSERT_EQ(frame.levels.size(), 101U);
    EXPECT_TRUE(std::isfinite(frame.levels[50]));
  }
  EXPECT_EQ(client.call("spectrum.subscribe", {{"id", id}, {"max_rate_hz", 0}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("spectrum.subscribe", {{"id", "none-1"}})["error"]["code"], 2004);
}

TEST_F(ServerTest, ASubscriptionDeliversNoMoreThanItsMaxRate) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  std::ignore = subscribe(client, id, 5);
  auto const start = std::chrono::steady_clock::now();
  std::ignore = client.trace_frame();
  int frames = 1;
  while(std::chrono::steady_clock::now() - start < 1s) {
    std::ignore = client.trace_frame();
    ++frames;
  }
  EXPECT_GE(frames, 3);
  EXPECT_LE(frames, 7);
}

TEST_F(ServerTest, TwoSessionsSubscribeToOneInstrument) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  std::string const one = subscribe(first, id, 100);
  json const other = second.call("spectrum.subscribe", {{"id", id}, {"max_rate_hz", 100}}); // watching needs no control
  ASSERT_TRUE(other.contains("result"));
  std::string const two = other["result"]["subscription"];
  EXPECT_NE(one, two);
  for(int frame = 0; frame < 3; ++frame) {
    EXPECT_EQ(first.trace_frame().header["subscription"], one);
    EXPECT_EQ(second.trace_frame().header["subscription"], two);
  }
  EXPECT_EQ(second.call("spectrum.unsubscribe", {{"subscription", one}})["error"]["code"], 1001); // not the session's own
}

TEST_F(ServerTest, UnsubscribingStopsTheFrames) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  std::string const subscription = subscribe(client, id, 100);
  std::ignore = client.trace_frame();
  EXPECT_TRUE(client.call("spectrum.unsubscribe", {{"subscription", subscription}}).contains("result"));
  EXPECT_EQ(client.call("spectrum.unsubscribe", {{"subscription", subscription}})["error"]["code"], 1001);
  std::this_thread::sleep_for(300ms);
  EXPECT_TRUE(client.call("spectrum.settings", {{"id", id}}).contains("result")); // reads what the engine sent meanwhile
  while(client.pending_frames() > 0) {
    std::ignore = client.trace_frame(); // those sent before the answer
  }
  std::this_thread::sleep_for(300ms);
  EXPECT_TRUE(client.call("spectrum.settings", {{"id", id}}).contains("result"));
  EXPECT_EQ(client.pending_frames(), 0U);
}

// Configures the sim for traces of 101 points around its 1 GHz tone.
void configure_around_tone(Client &client, std::string const &id) {
  EXPECT_TRUE(
      client.call("spectrum.configure", {{"id", id}, {"settings", {{"center_hz", 1e9}, {"span_hz", 10e6}, {"points", 101}}}}).contains("result"));
}

TEST_F(ServerTest, MarkersComeWithEveryTraceOfTheirClientOnly) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  configure_around_tone(first, id);
  json const markers = json::array({{{"name", "M1"}, {"type", "peak"}},
                                    {{"name", "M2"}, {"type", "normal"}, {"frequency_hz", 1.0003e9}},
                                    {{"name", "M3"}, {"type", "delta"}, {"reference", "M1"}, {"frequency_hz", 1.0003e9}},
                                    {{"name", "M4"}, {"type", "noise"}, {"frequency_hz", 1.003e9}},
                                    {{"name", "M5"}, {"type", "next_peak"}, {"after", "M1"}}});
  // no trace yet: the markers have names only
  EXPECT_EQ(second.call("markers.set", {{"id", id}, {"markers", markers}})["result"]["markers"][0], json({{"name", "M1"}})); // needs no control
  json const trace = second.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  json const &values = trace["markers"];
  ASSERT_EQ(values.size(), 5U);
  EXPECT_EQ(values[0]["frequency_hz"], 1e9);
  EXPECT_GT(values[0]["level"], -40);
  EXPECT_EQ(values[1]["frequency_hz"], 1.0003e9);
  EXPECT_EQ(values[2]["delta_hz"], 1.0003e9 - 1e9);
  EXPECT_LT(values[2]["delta_db"], -30);
  EXPECT_TRUE(values[3].contains("level")); // the sim has an ENBW ratio
  EXPECT_LT(values[3]["level"], -100);
  EXPECT_EQ(second.call("markers.set", {{"id", id}, {"markers", markers}})["result"]["markers"], values); // on the latest trace
  EXPECT_EQ(first.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"]["markers"], json::array());
}

TEST_F(ServerTest, MarkersAreInTheHeaderOfEveryFrame) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  EXPECT_TRUE(client.call("markers.set", {{"id", id}, {"markers", json::array({{{"name", "M1"}, {"type", "peak"}}})}}).contains("result"));
  std::ignore = subscribe(client, id, 100);
  for(int frame = 0; frame < 3; ++frame) {
    json const markers = client.trace_frame().header["markers"];
    ASSERT_EQ(markers.size(), 1U);
    EXPECT_EQ(markers[0]["name"], "M1");
    EXPECT_EQ(markers[0]["frequency_hz"], 1e9);
  }
  EXPECT_TRUE(client.call("markers.set", {{"id", id}, {"markers", json::array()}}).contains("result"));
  while(client.trace_frame().header["markers"].size() != 0) {
  }
}

TEST_F(ServerTest, MarkersGetAnswersTheListAndItsValues) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  EXPECT_EQ(client.call("markers.get", {{"id", id}})["result"], json({{"markers", json::array()}, {"values", json::array()}}));
  json const markers = json::array({{{"name", "M1"}, {"type", "peak"}}, {{"name", "M2"}, {"type", "normal"}, {"frequency_hz", 1.0003e9}}});
  ASSERT_TRUE(client.call("markers.set", {{"id", id}, {"markers", markers}}).contains("result"));
  json const before = client.call("markers.get", {{"id", id}})["result"]; // no trace yet
  EXPECT_EQ(before["markers"], markers);
  EXPECT_EQ(before["values"], json::array({{{"name", "M1"}}, {{"name", "M2"}}}));
  json const trace = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  EXPECT_EQ(client.call("markers.get", {{"id", id}})["result"]["values"], trace["markers"]);
  ASSERT_TRUE(client.call("markers.set", {{"id", id}, {"markers", json::array()}}).contains("result"));
  EXPECT_EQ(client.call("markers.get", {{"id", id}})["result"]["markers"], json::array());
  EXPECT_EQ(client.call("markers.get", {{"id", "none-1"}})["error"]["code"], 2004);
}

TEST_F(ServerTest, RefusesBadMarkers) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  for(json const &markers :
      {json::array({{{"name", "M1"}, {"type", "delta"}, {"frequency_hz", 1e9}}}),
       json::array({{{"name", "M1"}, {"type", "delta"}, {"reference", "M2"}, {"frequency_hz", 1e9}}}),
       json::array({{{"name", "M1"}, {"type", "next_peak"}, {"after", "M1"}}}), json::array({{{"name", "M1"}, {"type", "normal"}}}),
       json::array({{{"name", "M1"}, {"type", "normal"}, {"frequency_hz", "1e9"}}}), json::array({{{"name", "M1"}, {"type", "waveform"}}}),
       json::array({{{"type", "peak"}}}), json::array({{{"name", "M1"}, {"type", "peak"}}, {{"name", "M1"}, {"type", "peak"}}}),
       json{{"name", "M1"}}}) {
    EXPECT_EQ(client.call("markers.set", {{"id", id}, {"markers", markers}})["error"]["code"], 1001) << markers;
  }
  EXPECT_EQ(client.call("markers.set",
                        {{"id", id}, {"markers", json::array({{{"name", "M1"}, {"type", "band_power"}, {"frequency_hz", 1e9}}})}})["error"]["code"],
            1001); // no span_hz
  EXPECT_EQ(client.call("markers.set", {{"id", id}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("markers.set", {{"id", "none-1"}, {"markers", json::array()}})["error"]["code"], 2004);
}

TEST_F(ServerTest, MeasurementsAndLimitLinesComeWithEveryTraceOfTheirClientOnly) {
  Client first{server.port()};
  Client second{server.port()};
  first.hello();
  second.hello();
  std::string const id = open_controlled(first);
  configure_around_tone(first, id);
  json const measurements = json::array({{{"name", "C1"}, {"type", "channel_power"}, {"center_hz", 1e9}, {"bandwidth_hz", 1e6}},
                                         {{"name", "O1"}, {"type", "obw"}, {"center_hz", 1e9}, {"bandwidth_hz", 2e6}, {"x_db", 20}},
                                         {{"name", "S1"}, {"type", "snr"}, {"noise_hz", 1.003e9}},
                                         {{"name", "C2"}, {"type", "channel_power"}, {"center_hz", 1.006e9}, {"bandwidth_hz", 1e6}}});
  json const limits =
      json::array({{{"name", "L1"},
                    {"type", "upper"},
                    {"points", json::array({{{"frequency_hz", 0.99e9}, {"level", -50}}, {{"frequency_hz", 1.01e9}, {"level", -50}}})}}});
  EXPECT_EQ(second.call("measurements.set", {{"id", id}, {"measurements", measurements}})["result"]["measurements"][0], json({{"name", "C1"}}));
  EXPECT_EQ(second.call("limits.set", {{"id", id}, {"limits", limits}})["result"]["limits"], json::array({{{"name", "L1"}}}));
  json const trace = second.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  json const &values = trace["measurements"];
  ASSERT_EQ(values.size(), 4U);
  EXPECT_NEAR(values[0]["power"].get<double>(), -30, 3); // the sim's tone
  EXPECT_EQ(values[0]["near_noise_floor"], false);
  EXPECT_LT(values[1]["bandwidth_hz"].get<double>(), 0.5e6);
  EXPECT_TRUE(values[1].contains("x_db_bandwidth_hz"));
  EXPECT_GT(values[2]["snr_db"].get<double>(), 40);
  EXPECT_EQ(values[2]["signal_hz"], 1e9);
  EXPECT_EQ(values[3]["error"], "the band leaves the trace's span");
  json const &tested = trace["limits"][0];
  EXPECT_EQ(tested["pass"], false);
  EXPECT_EQ(tested["margin_hz"], 1e9);
  EXPECT_LE(tested["failures"][0]["start_hz"].get<double>(), 1e9);
  EXPECT_GE(tested["failures"][0]["stop_hz"].get<double>(), 1e9);
  EXPECT_EQ(first.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"]["measurements"], json::array());
  json const got = second.call("measurements.get", {{"id", id}})["result"];
  EXPECT_EQ(got["measurements"], measurements);
  EXPECT_EQ(got["values"].size(), 4U);
  EXPECT_EQ(second.call("limits.get", {{"id", id}})["result"]["limits"], limits);
  EXPECT_TRUE(second.call("spectrum.subscribe", {{"id", id}, {"max_rate_hz", 100}}).contains("result"));
  json const header = second.trace_frame().header;
  EXPECT_EQ(header["measurements"].size(), 4U);
  EXPECT_EQ(header["limits"][0]["name"], "L1");
}

TEST_F(ServerTest, RefusesBadMeasurementsAndLimitLines) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  for(json const &measurements :
      {json::array({{{"name", "C1"}, {"type", "channel_power"}, {"center_hz", 1e9}}}), json::array({{{"name", "C1"}, {"type", "waveform"}}}),
       json::array({{{"name", "S1"}, {"type", "snr"}}}), json::array({{{"name", "O1"}, {"type", "obw"}, {"percent", "99"}}}), json{{"name", "O1"}}}) {
    EXPECT_EQ(client.call("measurements.set", {{"id", id}, {"measurements", measurements}})["error"]["code"], 1001) << measurements;
  }
  for(json const &limits :
      {json::array({{{"name", "L1"}, {"type", "upper"}, {"points", json::array({{{"frequency_hz", 1e9}, {"level", 0}}})}}}),
       json::array({{{"name", "L1"}, {"type", "side"}, {"points", json::array()}}}),
       json::array({{{"name", "L1"}, {"type", "lower"}, {"points", json::array({json::array({1e9, 0}), json::array({2e9, 0})})}}})}) {
    EXPECT_EQ(client.call("limits.set", {{"id", id}, {"limits", limits}})["error"]["code"], 1001) << limits;
  }
  EXPECT_EQ(client.call("measurements.get", {{"id", "none-1"}})["error"]["code"], 2004);
}

TEST_F(ServerTest, AStoredReferenceIsSubtractedFromTheTracesOfItsSession) {
  Client client{server.port()};
  Client other{server.port()};
  client.hello();
  other.hello();
  std::string const id = open_controlled(client);
  configure_around_tone(client, id);
  EXPECT_EQ(client.call("references.store", {{"id", id}, {"name", "R1"}})["error"]["code"], 1001); // no trace yet
  json const acquired = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  json const stored = client.call("references.store", {{"id", id}, {"name", "R1"}})["result"]["trace"];
  EXPECT_EQ(stored["levels"], acquired["levels"]);
  EXPECT_EQ(client.call("references.list", {{"id", id}})["result"]["references"], json::array({"R1"}));
  EXPECT_EQ(client.call("references.get", {{"id", id}, {"name", "R1"}})["result"]["trace"]["levels"], acquired["levels"]);
  EXPECT_EQ(other.call("references.list", {{"id", id}})["result"]["references"], json::array());
  EXPECT_EQ(client.call("trace_math.set", {{"id", id}, {"reference", "R2"}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("trace_math.set", {{"id", id}, {"reference", "R1"}, {"offset_db", 3}})["result"],
            json({{"offset_db", 3}, {"reference", "R1"}}));
  json const difference = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"];
  EXPECT_EQ(difference["unit"], "db");
  EXPECT_EQ(difference["math"], json({{"offset_db", 3}, {"reference", "R1"}}));
  EXPECT_NEAR(difference["levels"][50].get<double>(), 3, 1); // the tone minus itself
  EXPECT_EQ(other.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}})["result"]["trace"]["unit"], "dbm");
  std::ignore = subscribe(client, id, 100);
  TraceFrame const frame = client.trace_frame();
  EXPECT_EQ(frame.header["unit"], "db");
  EXPECT_NEAR(frame.levels[50], 3, 1);
  EXPECT_EQ(client.call("references.delete", {{"id", id}, {"name", "R1"}})["result"], nullptr);
  EXPECT_EQ(client.call("trace_math.get", {{"id", id}})["result"], json({{"offset_db", 3}}));
  EXPECT_EQ(client.call("references.get", {{"id", id}, {"name", "R1"}})["error"]["code"], 1001);
}

TEST_F(ServerTest, ListsThePeaksOfTheLatestTrace) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  configure_around_tone(client, id);
  EXPECT_EQ(client.call("markers.peaks", {{"id", id}})["result"]["peaks"], json::array()); // no trace yet
  std::ignore = client.call("spectrum.acquire", {{"id", id}, {"timeout_s", 10}});
  json const peaks = client.call("markers.peaks", {{"id", id}, {"count", 3}, {"threshold", -60}, {"excursion_db", 10}})["result"]["peaks"];
  ASSERT_EQ(peaks.size(), 1U);
  EXPECT_EQ(peaks[0]["frequency_hz"], 1e9);
  EXPECT_GT(peaks[0]["level"], -40);
  EXPECT_EQ(client.call("markers.peaks", {{"id", id}, {"threshold", 0}})["result"]["peaks"], json::array());
  for(json const &params : {json{{"id", id}, {"count", 0}}, json{{"id", id}, {"count", "3"}}, json{{"id", id}, {"threshold", "x"}},
                            json{{"id", id}, {"excursion_db", -1}}}) {
    EXPECT_EQ(client.call("markers.peaks", params)["error"]["code"], 1001) << params;
  }
}

TEST_F(ServerTest, ClosingTheInstrumentEndsItsSubscriptions) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  std::string const subscription = subscribe(client, id, 100);
  std::ignore = client.trace_frame();
  EXPECT_TRUE(client.call("instrument.close", {{"id", id}}).contains("result"));
  EXPECT_EQ(client.notification("subscription.ended"), json({{"subscription", subscription}, {"reason", "closed"}}));
}

TEST_F(ServerTest, RefusesABrowserPageOfAnotherOrigin) {
  EXPECT_THROW(Client(server.port(), "http://example.com"), beast::system_error);
  for(std::string const host : {"127.0.0.1", "localhost"}) {
    Client own{server.port(), "http://" + host + ":" + std::to_string(server.port())};
    EXPECT_TRUE(own.hello().contains("result"));
  }
}

// Sends one HTTP GET with the target as given, unnormalized, and returns the answer.
http::response<http::string_body> get(std::uint16_t port, std::string const &target, std::string const &host = "127.0.0.1") {
  asio::io_context io;
  beast::tcp_stream stream{io};
  stream.connect({asio::ip::make_address("127.0.0.1"), port});
  http::request<http::empty_body> request{http::verb::get, target, 11};
  request.set(http::field::host, host);
  http::write(stream, request);
  beast::flat_buffer buffer;
  http::response<http::string_body> response;
  http::read(stream, buffer, response);
  return response;
}

// Writes a file with its name as its content.
void write_named(std::filesystem::path const &file) {
  std::filesystem::create_directories(file.parent_path());
  std::ofstream{file} << file.filename().string();
}

// A server with a GUI directory, next to a file that must stay unreachable.
class GuiTest : public testing::Test {
protected:
  GuiTest() {
    std::filesystem::remove_all(root);
    for(char const *name : {"gui/index.html", "gui/app.js", "gui/style.css", "gui/icon.svg", "gui/data.bin", "gui/sub/page.html", "secret.txt"}) {
      write_named(root / name);
    }
    std::filesystem::create_symlink(root / "secret.txt", root / "gui" / "link.txt");
  }

  ~GuiTest() override {
    std::error_code ignored;
    std::ignore = std::filesystem::remove_all(root, ignored); // a directory left behind is harmless
  }

  GuiTest(GuiTest const &) = delete;
  GuiTest &operator=(GuiTest const &) = delete;
  GuiTest(GuiTest &&) = delete;
  GuiTest &operator=(GuiTest &&) = delete;

  std::filesystem::path root = std::filesystem::path{testing::TempDir()} / ("rfbench_gui_" + std::to_string(getpid()));
  rfbench::Server server{{.address = "127.0.0.1",
                          .port = 0,
                          .token = std::string{token},
                          .gui_directory = root / "gui",
                          .token_file = {},
                          .certificate = {},
                          .private_key = {}}};
};

TEST_F(GuiTest, ServesTheIndexAtTheRoot) {
  auto const response = get(server.port(), "/");
  EXPECT_EQ(response.result(), http::status::ok);
  EXPECT_EQ(response[http::field::content_type], "text/html; charset=utf-8");
  EXPECT_EQ(response.body(), "index.html");
  EXPECT_EQ(get(server.port(), "/?x=1").body(), "index.html");
}

TEST_F(GuiTest, ServesFilesWithTheirContentType) {
  for(auto const &[target, type] : {std::pair{"/app.js", "text/javascript; charset=utf-8"}, std::pair{"/style.css", "text/css; charset=utf-8"},
                                    std::pair{"/icon.svg", "image/svg+xml"}, std::pair{"/data.bin", "application/octet-stream"},
                                    std::pair{"/sub/page.html", "text/html; charset=utf-8"}}) {
    auto const response = get(server.port(), target);
    EXPECT_EQ(response.result(), http::status::ok) << target;
    EXPECT_EQ(response[http::field::content_type], type) << target;
    EXPECT_EQ(response.body(), std::filesystem::path{target}.filename().string());
    EXPECT_EQ(response[http::field::x_content_type_options], "nosniff");
  }
}

TEST_F(GuiTest, AnswersAnythingElseWithNotFound) {
  for(char const *target : {"/nothing.js", "/sub", "/sub/", "app.js", "/api"}) {
    EXPECT_EQ(get(server.port(), target).result(), http::status::not_found) << target;
  }
}

TEST_F(GuiTest, ServesNothingOutsideItsDirectory) {
  std::string const secret = (root / "secret.txt").string();
  for(std::string const &target : std::vector<std::string>{"/../secret.txt", "/%2e%2e/secret.txt", "/sub/../../secret.txt", "/..%2fsecret.txt",
                                                           "/" + secret, "/./../secret.txt", "/link.txt"}) {
    EXPECT_EQ(get(server.port(), target).result(), http::status::not_found) << target;
  }
}

TEST_F(ServerTest, ServesNoFilesWithoutAGuiDirectory) { EXPECT_EQ(get(server.port(), "/").result(), http::status::not_found); }

TEST(Server, ListensOnTheLoopbackInterfaceOnlyWithoutTls) {
  for(char const *address : {"0.0.0.0", "::", "192.168.1.20", "localhost", ""}) {
    EXPECT_THROW(
        rfbench::Server({.address = address, .port = 0, .token = "x", .gui_directory = {}, .token_file = {}, .certificate = {}, .private_key = {}}),
        std::invalid_argument)
        << address;
  }
}

TEST_F(ServerTest, RefusesAHostThatIsNotTheEngine) {
  std::string const port = std::to_string(server.port());
  for(std::string const &host :
      std::vector<std::string>{"evil.example", "evil.example:" + port, "127.0.0.1:1", "127.0.0.1.evil.example", "::1", "[::1]:1"}) {
    EXPECT_THROW(Client(server.port(), {}, host), beast::system_error) << host;
    EXPECT_EQ(get(server.port(), "/", host).result(), http::status::forbidden) << host;
  }
  for(std::string const &host : std::vector<std::string>{"localhost:" + port, "LOCALHOST:" + port, "127.0.0.1:" + port, "[::1]:" + port, "127.0.0.1",
                                                         asio::ip::host_name() + ":" + port, asio::ip::host_name() + ".local:" + port}) {
    EXPECT_TRUE(Client(server.port(), {}, host).hello().contains("result")) << host;
    EXPECT_EQ(get(server.port(), "/", host).result(), http::status::not_found) << host;
  }
}

TEST_F(ServerTest, RefusesAnOriginOfAnotherSchemeOrPort) {
  std::string const port = std::to_string(server.port());
  for(std::string const &origin :
      std::vector<std::string>{"https://127.0.0.1:" + port, "http://127.0.0.1:1", "http://evil.example:" + port, "null"}) {
    EXPECT_THROW(Client(server.port(), origin), beast::system_error) << origin;
  }
}

TEST_F(ServerTest, RefusesHellosFromAnAddressAfterTooManyInvalidTokens) {
  Client client{server.port()};
  for(int attempt = 0; attempt < 5; ++attempt) {
    EXPECT_EQ(client.hello("wrong")["error"]["message"], "the token is not valid");
  }
  json const refused = client.hello();
  EXPECT_EQ(refused["error"]["code"], 2001);
  EXPECT_NE(refused["error"]["message"], "the token is not valid");
  EXPECT_EQ(Client(server.port()).hello()["error"]["code"], 2001) << "a new connection from the same address";
  EXPECT_EQ(Client(server.port(), {}, "127.0.0.1", "127.0.0.2").hello("wrong")["error"]["message"], "the token is not valid") << "another address";
}

#ifdef RFBENCH_TLS

// Makes an empty directory for a test.
std::filesystem::path fresh_directory(std::string const &name) {
  std::filesystem::path directory = std::filesystem::path{testing::TempDir()} / ("rfbench_" + name + "_" + std::to_string(getpid()));
  std::filesystem::remove_all(directory);
  return directory;
}

// A server with a token store that has a script and an agent token.
class TokenTest : public testing::Test {
protected:
  TokenTest() = default;

  ~TokenTest() override {
    std::error_code ignored;
    std::ignore = std::filesystem::remove_all(directory, ignored); // a directory left behind is harmless
  }

  TokenTest(TokenTest const &) = delete;
  TokenTest &operator=(TokenTest const &) = delete;
  TokenTest(TokenTest &&) = delete;
  TokenTest &operator=(TokenTest &&) = delete;

  std::filesystem::path directory = fresh_directory("tokens");
  std::filesystem::path store = directory / "tokens.json";
  std::string script = rfbench::add_token(store, "script", "laptop");
  std::string agent = rfbench::add_token(store, "agent", "");
  rfbench::Server server{{.address = "127.0.0.1",
                          .port = 0,
                          .token = std::string{token},
                          .gui_directory = {},
                          .token_file = store,
                          .certificate = {},
                          .private_key = {}}};
};

TEST_F(TokenTest, HelloGivesTheRoleOfAStoredTokenUntilItIsRevoked) {
  EXPECT_EQ(Client(server.port()).hello(script)["result"]["role"], "script");
  EXPECT_EQ(Client(server.port()).hello(agent)["result"]["role"], "agent");
  EXPECT_EQ(Client(server.port()).hello(rfbench::sha256_hex(script))["error"]["code"], 2001) << "the hash is no token";
  ASSERT_TRUE(rfbench::revoke_token(store, "laptop"));
  EXPECT_EQ(Client(server.port()).hello(script)["error"]["code"], 2001);
  EXPECT_EQ(Client(server.port()).hello(agent)["result"]["role"], "agent");
}

TEST_F(TokenTest, AnAgentTakesNoControlFromAnotherClientAndChangesNoDeviceSettings) {
  Client person{server.port()};
  Client model{server.port()};
  person.hello();
  model.hello(agent);
  std::string const id = open_controlled(person);
  json const refused = model.call("control.take", {{"id", id}, {"force", true}});
  EXPECT_EQ(refused["error"]["code"], 2002);
  EXPECT_EQ(refused["error"]["data"]["session"], "s-1");
  EXPECT_TRUE(person.call("control.release", {{"id", id}}).contains("result"));
  EXPECT_TRUE(model.call("control.take", {{"id", id}}).contains("result"));
  EXPECT_EQ(model.call("spectrum.configure", {{"id", id}, {"settings", {{"points", 101}}}})["result"]["applied"]["points"], 101);
  json const setting = model.call("settings.set", {{"id", id}, {"name", "sim.noise_figure_db"}, {"value", 20}});
  EXPECT_EQ(setting["error"]["code"], 2002);
  EXPECT_EQ(setting["error"]["data"], json({{"setting", "sim.noise_figure_db"}}));
  EXPECT_EQ(person.notification("control.changed")["controller"]["role"], "operator");
  EXPECT_EQ(person.notification("control.changed")["controller"], nullptr);
  EXPECT_EQ(person.notification("control.changed")["controller"]["role"], "agent");
}

TEST_F(TokenTest, AClientOnAnotherMachineNeedsAStoredTokenAndChangesNoOutputs) {
  Client observer{server.port()};
  observer.hello();
  Client remote{server.port(), {}, "127.0.0.1", "127.0.0.2"}; // its address is not the one it reached
  EXPECT_EQ(remote.hello()["error"]["code"], 2001) << "the operator token of the engine file is for this machine";
  EXPECT_EQ(remote.hello(script)["result"]["role"], "script");
  std::string const id = open_controlled(remote);
  EXPECT_EQ(observer.notification("control.changed")["controller"],
            json({{"session", "s-2"}, {"client", "test"}, {"role", "script"}, {"remote", true}}));
  json const output = remote.call("settings.set", {{"id", id}, {"name", "sim.output_on"}, {"value", false}});
  EXPECT_EQ(output["error"]["code"], 2002);
  EXPECT_EQ(output["error"]["data"], json({{"setting", "sim.output_on"}}));
  EXPECT_EQ(remote.call("settings.set", {{"id", id}, {"name", "sim.noise_figure_db"}, {"value", 20}})["result"]["applied"], 20.0);
}

TEST_F(TokenTest, AgentsAndRemoteClientsSwitchOutputsOnOnlyWhenAnOperatorAllowsIt) {
  Client operator_client{server.port()};
  operator_client.hello();
  Client model{server.port()};
  model.hello(agent);
  Client remote{server.port(), {}, "127.0.0.1", "127.0.0.2"};
  remote.hello(script);
  json const opened = operator_client.call("instrument.open", {{"address", "sim:spectrum"}});
  std::string const id = opened["result"]["id"];
  json const on{{"id", id}, {"settings", {{"level_dbm", -40.0}, {"output_on", true}}}};
  for(Client *client : {&model, &remote}) {
    EXPECT_TRUE(client->call("control.take", {{"id", id}}).contains("result"));
    json const refused = client->call("source.configure", on);
    EXPECT_EQ(refused["error"]["code"], 2002);
    EXPECT_EQ(refused["error"]["data"], json({{"setting", "output_on"}}));
    EXPECT_TRUE(client->call("source.configure", {{"id", id}, {"settings", {{"output_on", false}}}}).contains("result")) << "off is always allowed";
    EXPECT_EQ(client->call("safety.set", {{"id", id}, {"remote_outputs", true}})["error"]["code"], 2002);
    EXPECT_TRUE(client->call("control.release", {{"id", id}}).contains("result"));
  }
  EXPECT_EQ(operator_client.call("safety.set", {{"id", id}, {"remote_outputs", "yes"}})["error"]["code"], 1001);
  EXPECT_EQ(operator_client.call("safety.set", {{"id", id}, {"remote_outputs", true}, {"max_output_level_dbm", -30.0}})["result"],
            json({{"max_output_level_dbm", -30.0}, {"remote_outputs", true}}));
  EXPECT_TRUE(remote.call("control.take", {{"id", id}}).contains("result"));
  EXPECT_EQ(remote.call("source.configure", on)["result"]["applied"]["output_on"], true);
  EXPECT_EQ(remote.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", -20.0}}}})["error"]["code"], 2005) << "still under the limit";
}

// Reads the simulated output and how often it was switched off.
std::pair<bool, std::int64_t> sim_output(Client &client, std::string const &id) {
  return {client.call("settings.get", {{"id", id}, {"name", "sim.output_on"}})["result"]["value"].get<bool>(),
          client.call("settings.get", {{"id", id}, {"name", "sim.outputs_off_count"}})["result"]["value"].get<std::int64_t>()};
}

TEST_F(ServerTest, TheSourceRefusesLevelsAboveTheSafetyLimit) {
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  json const limits = client.call("source.limits", {{"id", id}})["result"];
  EXPECT_EQ(limits["level_dbm"], json({{"min", -100.0}, {"max", 20.0}}));
  EXPECT_EQ(limits["max_level_dbm"], -10.0);
  EXPECT_EQ(client.call("safety.get", {{"id", id}})["result"], json({{"max_output_level_dbm", -10.0}, {"remote_outputs", false}}));
  json const above = client.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", -5.0}, {"output_on", true}}}});
  EXPECT_EQ(above["error"]["code"], 2005);
  EXPECT_EQ(above["error"]["data"], json({{"setting", "level_dbm"}}));
  EXPECT_FALSE(sim_output(client, id).first);
  json const on =
      client.call("source.configure", {{"id", id}, {"settings", {{"frequency_hz", 433.92e6}, {"level_dbm", -20.0}, {"output_on", true}}}});
  EXPECT_EQ(on["result"]["applied"], json({{"frequency_hz", 433.92e6}, {"level_dbm", -20.0}, {"output_on", true}}));
  EXPECT_EQ(client.notification("source.changed")["applied"]["output_on"], true);
  EXPECT_EQ(client.call("source.configure", {{"id", id}, {"settings", {{"output_on", false}}}})["result"]["applied"]["output_on"], false);
  EXPECT_EQ(client.call("safety.set", {{"id", id}, {"max_output_level_dbm", -30.0}})["result"]["max_output_level_dbm"], -30.0);
  EXPECT_EQ(client.call("source.configure", {{"id", id}, {"settings", {{"output_on", true}}}})["error"]["code"], 2005)
      << "the level the source keeps is above the new limit";
  EXPECT_EQ(client.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", "low"}}}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("source.configure", {{"id", id}, {"settings", {{"power", 1}}}})["error"]["code"], 1001);
  EXPECT_EQ(client.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", -110.0}}}})["error"]["data"], json({{"setting", "level_dbm"}}))
      << "below the device's range";
  EXPECT_EQ(client.call("source.settings", {{"id", id}})["result"]["applied"]["output_on"], false);
}

TEST_F(ServerTest, OutputsGoOffWhenControlIsReleasedTakenOverOrItsSessionEnds) {
  Client observer{server.port()};
  observer.hello();
  std::string id;
  auto const switch_on = [&](Client &client) {
    EXPECT_TRUE(client.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", -40.0}, {"output_on", true}}}}).contains("result"));
    EXPECT_TRUE(sim_output(client, id).first);
  };
  auto const expect_off = [&](std::int64_t count) {
    json applied = observer.notification("source.changed")["applied"];
    while(applied["output_on"] == true) { // the switch on before it
      applied = observer.notification("source.changed")["applied"];
    }
    EXPECT_EQ(applied, json({{"output_on", false}}));
    EXPECT_EQ(sim_output(observer, id), std::pair(false, count));
  };
  std::int64_t count = 0;
  {
    Client first{server.port()};
    first.hello();
    id = open_controlled(first);
    count = sim_output(first, id).second;
    switch_on(first);
    EXPECT_TRUE(first.call("control.release", {{"id", id}}).contains("result"));
    expect_off(++count);
    EXPECT_TRUE(first.call("control.take", {{"id", id}}).contains("result"));
    switch_on(first);
    Client second{server.port()};
    second.hello();
    EXPECT_TRUE(second.call("control.take", {{"id", id}, {"force", true}}).contains("result"));
    expect_off(++count);
    EXPECT_TRUE(second.call("control.release", {{"id", id}}).contains("result"));
    expect_off(++count);
    EXPECT_TRUE(first.call("control.take", {{"id", id}}).contains("result"));
    switch_on(first);
  }
  expect_off(++count);
}

TEST_F(ServerTest, ClosingAndStoppingTheEngineSwitchOutputsOff) {
  std::int64_t before = 0;
  {
    rfbench::Server engine{{.address = "127.0.0.1",
                            .port = 0,
                            .token = std::string{token},
                            .gui_directory = {},
                            .token_file = {},
                            .certificate = {},
                            .private_key = {}}};
    Client client{engine.port()};
    client.hello();
    std::string const id = open_controlled(client);
    before = sim_output(client, id).second;
    EXPECT_TRUE(client.call("source.configure", {{"id", id}, {"settings", {{"level_dbm", -40.0}, {"output_on", true}}}}).contains("result"));
    EXPECT_TRUE(client.call("instrument.close", {{"id", id}}).contains("result"));
    std::string const again = open_controlled(client);
    EXPECT_EQ(sim_output(client, again), std::pair(false, before + 1)) << "the close switched it off";
    EXPECT_TRUE(client.call("source.configure", {{"id", again}, {"settings", {{"level_dbm", -40.0}, {"output_on", true}}}}).contains("result"));
  } // the engine stops with the client still connected
  Client client{server.port()};
  client.hello();
  std::string const id = open_controlled(client);
  EXPECT_GE(sim_output(client, id).second, before + 2) << "the engine's stop switched it off";
}

// A server with TLS and a certificate made for the test.
class TlsTest : public testing::Test {
protected:
  TlsTest() = default;

  ~TlsTest() override {
    std::error_code ignored;
    std::ignore = std::filesystem::remove_all(directory, ignored); // a directory left behind is harmless
  }

  TlsTest(TlsTest const &) = delete;
  TlsTest &operator=(TlsTest const &) = delete;
  TlsTest(TlsTest &&) = delete;
  TlsTest &operator=(TlsTest &&) = delete;

  std::filesystem::path directory = fresh_directory("tls");
  std::string fingerprint = rfbench::ensure_certificate(directory / "certificate.pem", directory / "key.pem", {});
  rfbench::Server server{{.address = "127.0.0.1",
                          .port = 0,
                          .token = std::string{token},
                          .gui_directory = {},
                          .token_file = {},
                          .certificate = directory / "certificate.pem",
                          .private_key = directory / "key.pem"}};
};

// A WebSocket client over TLS that trusts the certificate with the pinned fingerprint and no other.
class TlsClient {
public:
  TlsClient(std::uint16_t port, std::string_view fingerprint, std::string_view origin = {}) {
    beast::get_lowest_layer(stream).connect({asio::ip::make_address("127.0.0.1"), port});
    stream.next_layer().handshake(asio::ssl::stream_base::client);
    std::unique_ptr<X509, decltype(&X509_free)> const peer{SSL_get1_peer_certificate(stream.next_layer().native_handle()), &X509_free};
    std::array<unsigned char, EVP_MAX_MD_SIZE> hash{};
    unsigned size = 0;
    if(peer == nullptr || X509_digest(peer.get(), EVP_sha256(), hash.data(), &size) != 1) {
      throw std::runtime_error{"no certificate"};
    }
    std::string hex;
    for(unsigned char const byte : std::span{hash}.first(size)) {
      hex += std::format("{:02x}", byte);
    }
    if(hex != fingerprint) {
      throw std::runtime_error{"the certificate is not the pinned one"};
    }
    if(!origin.empty()) {
      stream.set_option(websocket::stream_base::decorator(
          [origin = std::string{origin}](websocket::request_type &request) { request.set(beast::http::field::origin, origin); }));
    }
    stream.handshake("127.0.0.1", "/api");
  }

  json call(std::string const &method, json params = json::object()) {
    stream.write(asio::buffer(json{{"jsonrpc", "2.0"}, {"id", ++last_id}, {"method", method}, {"params", std::move(params)}}.dump()));
    for(;;) {
      beast::flat_buffer buffer;
      stream.read(buffer);
      if(json message = json::parse(beast::buffers_to_string(buffer.data())); message.contains("id")) {
        return message;
      }
    }
  }

private:
  asio::io_context io;
  asio::ssl::context context{asio::ssl::context::tls_client}; // verifies nothing: the fingerprint decides
  websocket::stream<beast::ssl_stream<asio::ip::tcp::socket>> stream{io, context};
  int last_id = 0;
};

TEST_F(TlsTest, ServesTheApiOverTls) {
  TlsClient client{server.port(), fingerprint};
  EXPECT_EQ(client.call("session.hello", {{"api", 1}, {"token", token}, {"client", "test"}})["result"]["role"], "operator");
  std::string const id = client.call("instrument.open", {{"address", "sim:spectrum"}})["result"]["id"];
  EXPECT_TRUE(client.call("control.take", {{"id", id}}).contains("result"));
  EXPECT_EQ(client.call("spectrum.acquire", {{"id", id}})["result"]["trace"]["unit"], "dbm");
}

TEST_F(TlsTest, RefusesAClientWithoutTls) { EXPECT_ANY_THROW(Client{server.port()}); }

TEST_F(TlsTest, AcceptsItsHttpsOriginOnly) {
  std::string const port = std::to_string(server.port());
  EXPECT_NO_THROW(TlsClient(server.port(), fingerprint, "https://localhost:" + port));
  EXPECT_THROW(TlsClient(server.port(), fingerprint, "http://localhost:" + port), beast::system_error);
}

#endif

} // namespace
