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

#include "rfbench/server/device_manager.hpp"
#include "rfbench/test_support/data_directory.hpp"

namespace server_test {

namespace device = rfbench::device;
using rfbench::server::ClientId;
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
  for(;;) {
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

class ManagerTest : public ::testing::Test {
protected:
  void TearDown() override { manager.reset(); }

  [[nodiscard]] static nlohmann::json request(int id, std::string const &method, nlohmann::json params = nlohmann::json::object()) {
    return nlohmann::json{{"id", id}, {"method", method}, {"params", std::move(params)}};
  }

  ClientId hello() {
    ClientId const client = manager->connect();
    int const id = ++next_id;
    manager->request(client, request(id, "hello", {{"protocol", 2}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
    return client;
  }

  // The empty string when the open failed.
  std::string open_device(ClientId const &client, std::string const &address) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.open", {{"address", address}}));
    auto const answer = wait_answer(*manager, client, id);
    EXPECT_TRUE(answer.has_value());
    if(!answer.has_value() || !answer->contains("result")) {
      return {};
    }
    return (*answer)["result"].value("device", std::string{});
  }

  void watch(ClientId const &client, std::string const &device) {
    int const id = ++next_id;
    manager->request(client, request(id, "device.watch", {{"device", device}}));
    EXPECT_TRUE(wait_answer(*manager, client, id).has_value());
  }

  rfbench::test_support::DataDirectory data; // before the manager, which reads it
  std::unique_ptr<DeviceManager> manager;
  int next_id = 0;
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

  nlohmann::json call(std::string const &method, nlohmann::json params, ClientId const &who) {
    int const id = ++next_id;
    params["device"] = device;
    manager->request(who, request(id, method, std::move(params)));
    return wait_answer(*manager, who, id).value_or(nlohmann::json::object());
  }

  void write(std::vector<std::pair<std::string, nlohmann::json>> const &values) {
    nlohmann::json changes = nlohmann::json::array();
    for(auto const &[id, value] : values) {
      changes.push_back(nlohmann::json::array({id, value}));
    }
    auto const answer = call("device.write", {{"changes", std::move(changes)}}, client);
    ASSERT_TRUE(answer.contains("result")) << answer.dump();
  }

  ClientId client;
  std::string address;
  std::string device;
};

} // namespace server_test
