// An answer queued under the manager mutex carries its log line, which is written once the mutex is released.

#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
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
  auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - stats.window_begin).count();
  auto const frames = static_cast<double>(stats.frames);
  return device_id + " " + address + ": " + one_decimal(frames / seconds) + " frames/s, interval mean " +
         std::to_string(std::llround(stats.interval_sum_ms / frames)) + " ms max " + std::to_string(std::llround(stats.interval_max_ms)) +
         " ms, acquire mean " + std::to_string(std::llround(stats.acquire_sum_ms / frames)) + " ms";
}

} // namespace

// Null when the client is gone: a response to it is dropped.
std::shared_ptr<SendQueue> DeviceManager::Impl::queue_of(std::weak_ptr<Client> const &who) {
  auto const client = who.lock();
  return client != nullptr ? client->queue : nullptr;
}

void DeviceManager::Impl::reply(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json result, RequestLog const &log) {
  auto const client = who.lock();
  if(client == nullptr) {
    return; // the client is gone
  }
  auto const queued = queue_answer(client->queue, client->id, id, std::move(result), log);
  logging::server_log(queued.level, queued.line);
}

// Nothing when the client is gone.
void DeviceManager::Impl::reply_event(std::weak_ptr<Client> const &who, nlohmann::json message) {
  if(auto const queue = queue_of(who)) {
    queue->push_text(std::move(message));
  }
}

void DeviceManager::Impl::reply_error(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &code, std::string message,
                                      std::string target, RequestLog const &log) {
  auto const client = who.lock();
  if(client == nullptr) {
    return;
  }
  auto const queued = queue_error(client->queue, client->id, id, code, std::move(message), std::move(target), log);
  logging::server_log(queued.level, queued.line);
}

QueuedAnswer DeviceManager::Impl::queue_answer(std::shared_ptr<SendQueue> const &queue, ClientId const &client, nlohmann::json const &id,
                                               nlohmann::json result, RequestLog const &log) {
  if(queue == nullptr) {
    return {}; // the client is gone
  }
  queue->push_text(nlohmann::json{{"id", id}, {"result", std::move(result)}});
  return QueuedAnswer{.line = answer_line(client, log, "ok"), .level = device::Level::debug};
}

QueuedAnswer DeviceManager::Impl::queue_error(std::shared_ptr<SendQueue> const &queue, ClientId const &client, nlohmann::json const &id,
                                              std::string const &code, std::string message, std::string target, RequestLog const &log) {
  if(queue == nullptr) {
    return {}; // the client is gone
  }
  std::string line = client + " " + log.method + " " + log.id + " " + code + " " + std::to_string(elapsed_ms(log.begin)) + " ms: " + message;
  nlohmann::json body{{"code", code}, {"message", std::move(message)}};
  if(!target.empty()) {
    body["target"] = std::move(target);
  }
  queue->push_text(nlohmann::json{{"id", id}, {"error", std::move(body)}});
  return QueuedAnswer{.line = std::move(line), .level = device::Level::warning};
}

QueuedAnswer DeviceManager::Impl::refuse(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &code, std::string message,
                                         RequestLog const &log, std::string target) {
  auto const client = who.lock();
  if(client == nullptr) {
    return {};
  }
  return queue_error(client->queue, client->id, id, code, std::move(message), std::move(target), log);
}

QueuedAnswer DeviceManager::Impl::refuse(std::weak_ptr<Client> const &who, nlohmann::json const &id, Refusal const &refusal, RequestLog const &log) {
  return refuse(who, id, refusal.code, refusal.message, log);
}

QueuedAnswer DeviceManager::Impl::answer(std::weak_ptr<Client> const &who, nlohmann::json const &id, Answer result, RequestLog const &log) {
  if(!result.has_value()) {
    return refuse(who, id, result.error(), log);
  }
  auto const client = who.lock();
  return client == nullptr ? QueuedAnswer{} : queue_answer(client->queue, client->id, id, std::move(*result), log);
}

void DeviceManager::Impl::write_answer(QueuedAnswer const &queued) {
  if(!queued.line.empty()) {
    logging::server_log(queued.level, queued.line);
  }
}

// The mutex must be held.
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
      std::unique_lock lock{stats_mutex};
      stats_cv.wait_for(lock, stats_period, [this] { return stats_stopping; });
      if(stats_stopping) {
        return;
      }
    }
    std::vector<std::string> lines;
    {
      std::scoped_lock const lock{mutex};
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
    std::scoped_lock const lock{stats_mutex};
    stats_stopping = true;
  }
  stats_cv.notify_all();
  if(stats.joinable()) {
    stats.join();
  }
}

} // namespace rfbench::server
