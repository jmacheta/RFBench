// Text messages are never dropped and go before frames; the frames wait per (device, stream), by its delivery mode.

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/server/device_manager.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {
namespace {

// Null for another message; the queue merges these per id.
std::string const *values_device(nlohmann::json const &message) {
  if(!message.is_object()) {
    return nullptr;
  }
  auto const name = message.find("event");
  if(name == message.end() || !name->is_string() || *name != "device.values") {
    return nullptr;
  }
  auto const params = message.find("params");
  if(params == message.end() || !params->is_object()) {
    return nullptr;
  }
  auto const device = params->find("device");
  if(device == params->end() || !device->is_string()) {
    return nullptr;
  }
  return &device->get_ref<std::string const &>();
}

} // namespace

void SendQueue::push_text(nlohmann::json message) {
  device::Lock const lock{mutex};
  if(closed) {
    return;
  }
  std::string const *const device_id = values_device(message);
  // Only when both this and the last queued message are device.values.
  nlohmann::json const *values = nullptr;
  if(device_id != nullptr) {
    auto const &params = message.at("params");
    if(params.contains("values") && params["values"].is_object()) {
      values = &params["values"];
    }
  }
  if(values != nullptr && !text.empty()) {
    nlohmann::json &last = text.back();
    if(std::string const *const last_device = values_device(last); last_device != nullptr && *last_device == *device_id) {
      auto &last_values = last["params"]["values"];
      if(last_values.is_object()) {
        for(auto const &[id, value] : values->items()) {
          last_values[id] = value;
        }
        if(message.at("params").contains("settings_sequence")) {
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

void SendQueue::push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame, bool running) {
  RFBENCH_ASSERT(frame != nullptr);
  device::Lock const lock{mutex};
  if(closed) {
    return;
  }
  auto const mode = stream_modes.find(std::make_pair(device, stream));
  if(mode == stream_modes.end() || mode->second == Delivery::none) {
    return; // the client does not want this stream
  }
  auto found = std::ranges::find_if(waiting, [&](Waiting const &one) { return one.device == device && one.stream == stream; });
  if(found == waiting.end()) {
    found = waiting.insert(waiting.end(), Waiting{.device = device, .stream = stream, .frames = {}});
  }
  if(mode->second == Delivery::latest) {
    if(running && !found->frames.empty() && found->whole) {
      return; // a running sweep must not take the place of a whole one
    }
    found->frames.clear(); // a newer frame replaces the unsent one
    found->bytes = 0;
  }
  found->bytes += frame->size();
  found->frames.push_back(std::move(frame));
  found->whole = !running;
  while(found->frames.size() > 1 && (found->frames.size() > all_max_frames || found->bytes > all_max_bytes)) {
    RFBENCH_ASSERT(found->bytes >= found->frames.front()->size());
    found->bytes -= found->frames.front()->size();
    found->frames.pop_front(); // the jump in the frames' sequence tells the client
  }
  cv.notify_one();
}

void SendQueue::set_stream(std::string const &device, device::Id const &stream, Delivery mode) {
  stream_modes[{device, stream}] = mode;
  if(mode == Delivery::none) {
    std::erase_if(waiting, [&](Waiting const &one) { return one.device == device && one.stream == stream; });
  }
}

void SendQueue::set_streams(std::string const &device, std::map<device::Id, Delivery> const &modes) {
  device::Lock const lock{mutex};
  for(auto const &[stream, mode] : modes) {
    set_stream(device, stream, mode);
  }
}

void SendQueue::add_streams(std::string const &device, std::map<device::Id, Delivery> const &modes) {
  device::Lock const lock{mutex};
  for(auto const &[stream, mode] : modes) {
    if(!stream_modes.contains({device, stream})) {
      set_stream(device, stream, mode);
    }
  }
}

void SendQueue::forget(std::string const &device) {
  device::Lock const lock{mutex};
  std::erase_if(waiting, [&](Waiting const &one) { return one.device == device; });
  std::erase_if(stream_modes, [&](auto const &one) { return one.first.first == device; });
}

bool SendQueue::wants(std::string const &device, device::Id const &stream) const {
  device::Lock const lock{mutex};
  auto const found = stream_modes.find(std::make_pair(device, stream));
  return found != stream_modes.end() && found->second != Delivery::none;
}

std::optional<Outgoing> SendQueue::pop(std::chrono::milliseconds timeout) {
  device::Lock lock{mutex};
  auto const has_frame = [](Waiting const &one) { return !one.frames.empty(); };
  cv.wait_for(lock, timeout, [&]() RFBENCH_REQUIRES(mutex) { return closed || !text.empty() || std::ranges::any_of(waiting, has_frame); });
  if(closed) {
    return std::nullopt;
  }
  if(!text.empty()) {
    Outgoing out{std::move(text.front())};
    text.pop_front();
    return out;
  }
  // One frame per stream in turn, so that a full "all" queue starves no other stream.
  for(std::size_t looked = 0; looked < waiting.size(); ++looked) {
    std::size_t const index = (turn + looked) % waiting.size();
    Waiting &one = waiting[index];
    if(has_frame(one)) {
      EncodedFrame frame = std::move(one.frames.front());
      one.frames.pop_front();
      RFBENCH_ASSERT(one.bytes >= frame->size() && (one.bytes > frame->size() || one.frames.empty()));
      one.bytes -= frame->size();
      turn = index + 1;
      return Outgoing{std::move(frame)};
    }
  }
  return std::nullopt; // the wait ran out
}

void SendQueue::close() {
  {
    device::Lock const lock{mutex};
    closed = true;
    text.clear();
    waiting.clear();
  }
  cv.notify_all();
}

} // namespace rfbench::server
