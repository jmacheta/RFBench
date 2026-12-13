// The per-client send queue (doc/server.md#send-queue-per-client): text messages are never dropped and device.values of
// one device are merged per id; per (device, stream) the newest frame waits and a stream set to "none" is dropped.

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/server/device_manager.hpp"

namespace rfbench::server {
namespace {

// The device of a device.values message, when it is one; the send queue merges those per id.
std::string const *values_device(nlohmann::json const &message) {
  if (!message.is_object()) {
    return nullptr;
  }
  auto const name = message.find("event");
  if (name == message.end() || !name->is_string() || *name != "device.values") {
    return nullptr;
  }
  auto const params = message.find("params");
  if (params == message.end() || !params->is_object()) {
    return nullptr;
  }
  auto const device = params->find("device");
  if (device == params->end() || !device->is_string()) {
    return nullptr;
  }
  return &device->get_ref<std::string const &>();
}

} // namespace

void SendQueue::push_text(nlohmann::json message) {
  std::scoped_lock const lock{mutex};
  if (closed) {
    return;
  }
  std::string const *const device_id = values_device(message);
  // Merge only when both this and the last queued message are device.values carrying a values object.
  nlohmann::json const *values = nullptr;
  if (device_id != nullptr) {
    auto const &params = message.at("params");
    if (params.contains("values") && params["values"].is_object()) {
      values = &params["values"];
    }
  }
  if (values != nullptr && !text.empty()) {
    nlohmann::json &last = text.back();
    if (std::string const *const last_device = values_device(last); last_device != nullptr && *last_device == *device_id) {
      auto &last_values = last["params"]["values"];
      if (last_values.is_object()) {
        for (auto const &[id, value] : values->items()) {
          last_values[id] = value;
        }
        if (message.at("params").contains("settings_sequence")) {
          last["params"]["settings_sequence"] = message.at("params").at("settings_sequence"); // the newest value wins
        }
        cv.notify_one();
        return;
      }
    }
  }
  text.push_back(std::move(message));
  cv.notify_one();
}

void SendQueue::push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame) {
  std::scoped_lock const lock{mutex};
  if (closed) {
    return;
  }
  auto const mode = stream_modes.find(std::make_pair(device, stream));
  if (mode == stream_modes.end() || mode->second == "none") {
    return; // the client does not want this stream
  }
  for (auto &waiting : frames) {
    if (waiting.device == device && waiting.stream == stream) {
      waiting.bytes = std::move(frame); // latest: a newer frame replaces the unsent one
      cv.notify_one();
      return;
    }
  }
  frames.push_back(Frame{.device = device, .stream = stream, .bytes = std::move(frame)});
  cv.notify_one();
}

void SendQueue::set_streams(std::string const &device, std::map<device::Id, std::string> const &modes, bool only_new) {
  std::scoped_lock const lock{mutex};
  for (auto const &[stream, mode] : modes) {
    if (only_new && stream_modes.contains({device, stream})) {
      continue;
    }
    stream_modes[{device, stream}] = mode;
    if (mode == "none") {
      std::erase_if(frames, [&](Frame const &frame) { return frame.device == device && frame.stream == stream; });
    }
  }
}

bool SendQueue::wants(std::string const &device, device::Id const &stream) const {
  std::scoped_lock const lock{mutex};
  auto const found = stream_modes.find(std::make_pair(device, stream));
  return found != stream_modes.end() && found->second != "none";
}

std::optional<Outgoing> SendQueue::pop(std::chrono::milliseconds timeout) {
  std::unique_lock lock{mutex};
  cv.wait_for(lock, timeout, [this] { return closed || !text.empty() || !frames.empty(); });
  if (closed) {
    return std::nullopt;
  }
  if (!text.empty()) {
    Outgoing out{std::move(text.front())};
    text.pop_front();
    return out;
  }
  if (frames.empty()) {
    return std::nullopt; // the wait ran out
  }
  Frame next = std::move(frames.front());
  frames.pop_front();
  return Outgoing{std::move(next.bytes)};
}

void SendQueue::close() {
  {
    std::scoped_lock const lock{mutex};
    closed = true;
    text.clear();
    frames.clear();
  }
  cv.notify_all();
}

} // namespace rfbench::server