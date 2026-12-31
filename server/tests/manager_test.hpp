// What the server tests share: a manager with the sim plugin and clients that read its messages.
#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/test_support/data_directory.hpp"

namespace server_test {

namespace device = rfbench::device;
using rfbench::server::ClientId;
using rfbench::server::Delivery;
using rfbench::server::DeviceManager;
using rfbench::server::SendQueue;

inline constexpr auto limit = std::chrono::seconds(30);

struct Message {
  nlohmann::json text;
  std::shared_ptr<std::string const> frame;
};

inline std::optional<Message> next_message(DeviceManager &manager, ClientId const &client, std::chrono::milliseconds timeout = limit) {
  auto const queue = manager.queue(client);
  if(queue == nullptr) {
    return std::nullopt;
  }
  auto const outgoing = queue->pop(timeout);
  if(!outgoing) {
    return std::nullopt;
  }
  Message message;
  if(std::holds_alternative<nlohmann::json>(*outgoing)) {
    message.text = std::get<nlohmann::json>(*outgoing);
  } else {
    message.frame = std::get<rfbench::server::EncodedFrame>(*outgoing);
  }
  return message;
}

inline std::vector<nlohmann::json> texts_until(DeviceManager &manager, ClientId const &client, int id) {
  std::vector<nlohmann::json> seen;
  auto const end = std::chrono::steady_clock::now() + limit; // frames that keep coming do not extend it
  while(std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client);
    if(!message) {
      break; // the queue went quiet
    }
    if(message->frame != nullptr) {
      continue; // a frame is not a text message
    }
    seen.push_back(message->text);
    if(message->text.contains("id") && message->text["id"] == id) {
      break;
    }
  }
  return seen;
}

inline std::optional<nlohmann::json> wait_answer(DeviceManager &manager, ClientId const &client, int id, std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!message || message->frame != nullptr) {
      continue;
    }
    if(message->text.contains("id") && message->text["id"] == id) {
      nlohmann::json answer = message->text;
      return std::optional<nlohmann::json>{std::move(answer)};
    }
  }
}

/** Skips everything else; nullopt when the event did not come. */
inline std::optional<nlohmann::json> wait_event(DeviceManager &manager, ClientId const &client, std::string_view name,
                                                std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  for(;;) {
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::milliseconds::zero()) {
      return std::nullopt;
    }
    auto message = next_message(manager, client, std::chrono::duration_cast<std::chrono::milliseconds>(left));
    if(!message || message->frame != nullptr) {
      continue;
    }
    if(message->text.value("event", std::string{}) != name) {
      continue;
    }
    nlohmann::json params = message->text.at("params");
    return std::optional<nlohmann::json>{std::move(params)};
  }
}

// The bytes parameter of an uploaded or downloaded file.
inline nlohmann::json file_json(std::string_view text) {
  device::Bytes raw;
  raw.reserve(text.size());
  for(char const letter : text) {
    raw.push_back(static_cast<std::byte>(letter));
  }
  return device::to_json(device::Value{std::move(raw)});
}

inline std::string file_text(nlohmann::json const &file) {
  auto const decoded = device::value_from_json(file, device::Type::bytes);
  EXPECT_TRUE(decoded.has_value()) << file.dump();
  std::string out;
  if(decoded.has_value()) {
    for(std::byte const byte : std::get<device::Bytes>(decoded.value())) {
      out += static_cast<char>(byte);
    }
  }
  return out;
}

// A uint32 little-endian length, the JSON header, the padding and the channels.
inline nlohmann::json frame_header(std::shared_ptr<std::string const> const &frame) {
  std::uint32_t length = 0;
  std::memcpy(&length, frame->data(), sizeof(length));
  return nlohmann::json::parse(std::string_view{frame->data() + sizeof(length), length});
}

inline std::optional<nlohmann::json> wait_frame_header(DeviceManager &manager, ClientId const &client,
                                                       std::function<bool(nlohmann::json const &)> const &wanted,
                                                       std::chrono::milliseconds timeout = limit) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < end) {
    auto message = next_message(manager, client, std::chrono::milliseconds(100));
    if(!message || message->frame == nullptr) {
      continue;
    }
    auto header = frame_header(message->frame);
    if(wanted(header)) {
      return std::optional<nlohmann::json>{std::move(header)};
    }
  }
  return std::nullopt;
}

// The client of the server tests. Every message read through next() is kept: the events of `client` and its last frame.
class ManagerTest : public ::testing::Test {
protected:
  void TearDown() override { manager.reset(); }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  virtual void heard(ClientId const &who, nlohmann::json const &text) {
    if(who == client && text.contains("event")) {
      events.push_back(text);
    }
  }

  virtual void heard(ClientId const &who, [[maybe_unused]] std::string const &from, device::Frame decoded) {
    if(who == client) {
      frame = std::move(decoded);
    }
  }

  // The next text message of a client, an empty object for a frame.
  std::optional<nlohmann::json> next(ClientId const &who, std::chrono::milliseconds timeout) {
    auto const message = next_message(*manager, who, timeout);
    if(!message) {
      return std::nullopt;
    }
    if(message->frame == nullptr) {
      heard(who, message->text);
      return std::optional<nlohmann::json>{std::in_place, message->text};
    }
    auto decoded = device::decode_frame(*message->frame);
    EXPECT_TRUE(decoded.has_value());
    if(decoded.has_value()) {
      heard(who, decoded->first, std::move(decoded->second));
    }
    return std::optional<nlohmann::json>{std::in_place, nlohmann::json::object()};
  }

  std::optional<nlohmann::json> wait(std::function<bool(nlohmann::json const &)> const &wanted, ClientId const &who) {
    auto const end = std::chrono::steady_clock::now() + patience;
    while(std::chrono::steady_clock::now() < end) {
      if(auto const message = next(who, std::chrono::milliseconds(50)); message && wanted(*message)) {
        return std::optional<nlohmann::json>{std::in_place, *message};
      }
    }
    return std::nullopt;
  }

  // The params of the first such event; null when none came.
  nlohmann::json until(std::string_view event, std::function<bool(nlohmann::json const &)> const &wanted, ClientId const &who) {
    auto const found =
        wait([&](nlohmann::json const &message) { return message.value("event", std::string{}) == event && wanted(message.at("params")); }, who);
    return found.has_value() ? found->at("params") : nlohmann::json();
  }

  // The whole answer.
  virtual nlohmann::json call(std::string const &method, nlohmann::json params, ClientId const &who) {
    int const id = ++next_id;
    manager->request(who, request(id, method, std::move(params)));
    auto const answer = wait([id](nlohmann::json const &message) { return message.value("id", nlohmann::json()) == id; }, who);
    EXPECT_TRUE(answer.has_value()) << method;
    return answer.value_or(nlohmann::json::object());
  }

  nlohmann::json call(std::string const &method, nlohmann::json params = nlohmann::json::object()) { return call(method, std::move(params), client); }

  // The result; fails the test on an error.
  nlohmann::json ok(std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    nlohmann::json const answer = call(method, std::move(params));
    EXPECT_TRUE(answer.contains("result")) << method << " " << answer.dump();
    return answer.value("result", nlohmann::json::object());
  }

  static std::string code_of(nlohmann::json const &answer) {
    return answer.contains("error") ? answer["error"].value("code", std::string{}) : std::string{};
  }

  void write(std::string const &device_id, std::vector<std::pair<std::string, nlohmann::json>> const &changes) {
    nlohmann::json list = nlohmann::json::array();
    for(auto const &[id, value] : changes) {
      list.push_back(nlohmann::json::array({id, value}));
    }
    auto const result = ok("device.write", {{"device", device_id}, {"changes", std::move(list)}});
    for(auto const &one : result.value("results", nlohmann::json::array())) {
      EXPECT_NE(one.value("outcome", std::string{}), "rejected") << one.dump();
    }
    written = result.value("settings_sequence", written);
  }

  // Read from the device.
  nlohmann::json value(std::string const &device_id, std::string const &parameter) {
    auto const result = ok("device.read", {{"device", device_id}, {"ids", nlohmann::json::array({parameter})}, {"refresh", true}});
    return result.value("values", nlohmann::json::object()).value(parameter, nlohmann::json{});
  }

  ClientId hello() {
    ClientId const who = manager->connect();
    ManagerTest::call("hello", {{"protocol", 2}}, who);
    return who;
  }

  // The empty string when the open failed.
  std::string open_device(ClientId const &who, std::string const &address) {
    auto const answer = ManagerTest::call("device.open", {{"address", address}}, who);
    return answer.contains("result") ? answer["result"].value("device", std::string{}) : std::string{};
  }

  void watch(ClientId const &who, std::string const &device_id) { ManagerTest::call("device.watch", {{"device", device_id}}, who); }

  rfbench::test_support::DataDirectory data; // before the manager, which reads it
  std::unique_ptr<DeviceManager> manager;
  ClientId client;
  std::uint64_t written = 0; // the settings sequence of the last write()
  std::vector<nlohmann::json> events;
  std::optional<device::Frame> frame;
  int next_id = 0;
  std::chrono::seconds patience = limit; // of one wait
};

class Server : public ManagerTest {
protected:
  void SetUp() override {
    manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_SERVER_PLUGINS}, std::vector<std::string>{});
  }
};

// The sim analyzer: a tone at 100 MHz, -40 dBm, over a noise floor.
class SimAnalyzer : public Server {
protected:
  static constexpr auto run_limit = std::chrono::seconds(30);

  void open(std::string const &options = "speed=1000") {
    client = hello();
    address = "sim:analyzer?" + options;
    device = open_device(client, address);
    ASSERT_FALSE(device.empty());
    watch(client, device);
  }

  using ManagerTest::call;
  using ManagerTest::write;

  nlohmann::json call(std::string const &method, nlohmann::json params, ClientId const &who) override {
    params["device"] = device;
    return ManagerTest::call(method, std::move(params), who);
  }

  void write(std::vector<std::pair<std::string, nlohmann::json>> const &changes) { write(device, changes); }

  std::string address;
  std::string device;
};

} // namespace server_test
