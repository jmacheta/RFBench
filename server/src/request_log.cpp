// An answer queued under the manager mutex carries its log line, which is written once the mutex is released.

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {
namespace {

std::string one_decimal(double value) {
  auto const tenths = std::llround(value * 10);
  return std::to_string(tenths / 10) + "." + std::to_string(std::abs(tenths % 10));
}

std::int64_t elapsed_ms(steady_time begin) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
}

// The client, the method, its id, the outcome and the time the request took.
std::string answer_line(ClientId const &client, RequestLog const &log, std::string_view outcome) {
  return client + " " + log.method + " " + log.id + " " + std::string{outcome} + " " + std::to_string(elapsed_ms(log.begin)) + " ms";
}

std::string statistics_line(std::string const &device_id, std::string const &address, FrameStats const &stats) {
  RFBENCH_ASSERT(stats.frames > 0);
  auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - stats.window_begin).count();
  auto const frames = static_cast<double>(stats.frames);
  return device_id + " " + address + ": " + one_decimal(frames / seconds) + " frames/s, interval mean " +
         std::to_string(std::llround(stats.interval_sum_ms / frames)) + " ms max " + std::to_string(std::llround(stats.interval_max_ms)) +
         " ms, acquire mean " + std::to_string(std::llround(stats.acquire_sum_ms / frames)) + " ms";
}

} // namespace

std::shared_ptr<SendQueue> queue_of(std::weak_ptr<Client> const &who) {
  auto const client = who.lock();
  return client != nullptr ? client->queue : nullptr;
}

QueuedAnswer queue_reply(Caller const &caller, Answer answer) {
  auto const client = caller.who.lock();
  if(client == nullptr) {
    return {};
  }
  RequestLog const &log = caller.log;
  if(answer.has_value()) {
    client->queue->push_text(nlohmann::json{{"id", caller.id}, {"result", std::move(*answer)}});
    return QueuedAnswer{.line = answer_line(client->id, log, "ok"), .level = device::Level::debug};
  }
  Refusal &refusal = answer.error();
  std::string line = answer_line(client->id, log, refusal.code) + ": " + refusal.message;
  nlohmann::json body{{"code", std::move(refusal.code)}, {"message", std::move(refusal.message)}};
  if(!refusal.target.empty()) {
    body["target"] = std::move(refusal.target);
  }
  client->queue->push_text(nlohmann::json{{"id", caller.id}, {"error", std::move(body)}});
  return QueuedAnswer{.line = std::move(line), .level = device::Level::warning};
}

void reply(Caller const &caller, Answer answer) { write_answer(queue_reply(caller, std::move(answer))); }

void reply_event(std::weak_ptr<Client> const &who, nlohmann::json message) {
  if(auto const queue = queue_of(who)) {
    queue->push_text(std::move(message));
  }
}

void write_answer(QueuedAnswer const &queued) {
  if(!queued.note.empty()) {
    logging::server_log(queued.note_level, queued.note);
  }
  if(!queued.line.empty()) {
    logging::server_log(queued.level, queued.line);
  }
}

void DeviceManager::Impl::push_to_watchers(DeviceEntry const &entry, nlohmann::json const &message) {
  for(ClientId const &watcher : entry.watchers) {
    auto const found = clients.find(watcher);
    if(found != clients.end()) {
      found->second->queue->push_text(message);
    }
  }
}

// Every stats_period one line per watched device whose window holds a frame.
void DeviceManager::Impl::stats_loop() {
  for(;;) {
    {
      device::Lock lock{stats_mutex};
      stats_cv.wait_for(lock, stats_period, [this]() RFBENCH_REQUIRES(stats_mutex) { return stats_stopping; });
      if(stats_stopping) {
        return;
      }
    }
    std::vector<std::string> lines;
    {
      device::Lock const lock{mutex};
      auto const now = clock.now();
      for(auto const &[id, entry] : devices) {
        if(entry->watchers.empty() || entry->stats.frames == 0) {
          continue; // nothing came and nothing is expected
        }
        lines.push_back(statistics_line(entry->id, entry->address, entry->stats));
        entry->stats.new_window(now);
      }
    }
    for(std::string const &line : lines) {
      logging::server_log(device::Level::info, line); // outside the manager mutex
    }
  }
}

void DeviceManager::Impl::stop_stats() {
  {
    device::Lock const lock{stats_mutex};
    stats_stopping = true;
  }
  stats_cv.notify_all();
  if(stats.joinable()) {
    stats.join();
  }
}

} // namespace rfbench::server
