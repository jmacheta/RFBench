// The exchange with the server: requests with their deadlines, the events that arrive meanwhile, the ping of a quiet
// server.

#include <algorithm>
#include <utility>

#include "remote_internal.hpp"

namespace rfbench::plugins::remote {
namespace {

using nlohmann::json;
using std::chrono::steady_clock;

constexpr std::chrono::milliseconds wait_step{20};
constexpr std::chrono::seconds busy_margin{30};
constexpr std::chrono::minutes busy_without_end{10};

} // namespace

device::Result<std::unique_ptr<Session>> Session::connect(ServerAddress const &server, SteadyTime deadline,
                                                          device::Progress &progress, device::Host *host) {
  auto link = Link::connect(server, deadline, progress);
  if (!link.has_value()) {
    return std::unexpected(link.error());
  }
  std::unique_ptr<Session> session{new Session(std::move(*link), server.spec, host)};
  auto const hello = session->request("hello", {{"client", "relay"}, {"protocol", 1}}, progress, silence_limit);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  auto const protocol = hello->find("protocol");
  if (protocol == hello->end() || *protocol != 1) {
    return std::unexpected(device::Error{.code = device::Code::unsupported,
                                         .message = "remote " + server.spec + " speaks another protocol version",
                                         .id = ""});
  }
  return session;
}

void Session::fail(std::string why) {
  if (!broken.has_value()) {
    broken = std::move(why);
  }
}

std::optional<device::Error> Session::lost() const {
  if (mirror.gone.has_value()) {
    return mirror.gone;
  }
  auto const why = broken.has_value() ? broken : link->failure();
  if (!why.has_value()) {
    return std::nullopt;
  }
  return device::Error{.code = device::Code::disconnected, .message = "remote " + server + ": " + *why, .id = ""};
}

void Session::resume() { resumed = steady_clock::now(); }

void Session::post(std::string const &method, json params) {
  if (!link->send(json{{"id", ++next_id}, {"method", method}, {"params", std::move(params)}})) {
    fail("the connection to the server is lost");
  }
}

void Session::take(json const &message, device::Progress &progress, device::Sink *sink) {
  if (auto const id = message.find("id"); id != message.end()) {
    if (*id == awaited) {
      answer = message;
    }
    return; // the answer of a ping or of a posted request
  }
  auto notice = mirror.apply(message);
  if (!notice.has_value()) {
    fail(notice.error().message);
    return;
  }
  if (auto const *log = std::get_if<LogNotice>(&*notice)) {
    if (host != nullptr) {
      host->log(log->level, log->message);
    }
  } else if (auto const *state = std::get_if<BusyNotice>(&*notice)) {
    busy = state->until;
    if (state->until.has_value()) {
      busy_floor = std::max(busy_floor, *state->until == SteadyTime::max() ? steady_clock::now() + busy_without_end
                                                                           : *state->until);
      progress.busy_until(*state->until, state->note);
    } else {
      busy_floor = SteadyTime{};
      progress.not_busy();
    }
  } else if (auto const *sweep = std::get_if<SweepNotice>(&*notice)) {
    if (sink != nullptr) {
      sink->report(sweep->fraction, sweep->note);
    }
  } else if (auto const *step = std::get_if<OperationNotice>(&*notice)) {
    operation = *step;
  } else if (auto *ended = std::get_if<DoneNotice>(&*notice)) {
    done = std::move(*ended);
  }
}

bool Session::pump(device::Progress &progress, device::Sink *sink) {
  bool moved = false;
  while (!broken.has_value()) {
    auto const message = link->pop_text();
    if (!message.has_value()) {
      break;
    }
    moved = true;
    take(*message, progress, sink);
  }
  if (sink != nullptr && !broken.has_value()) {
    if (auto remote = link->pop_frame(); remote.has_value()) {
      moved = true;
      // a frame of another device, or of a stream of an earlier schema, is not this device's
      if (remote->device == mirror.device &&
          std::ranges::find(mirror.schema.streams, remote->frame.stream, &device::Stream::id) != mirror.schema.streams.end()) {
        sink->frame(std::move(remote->frame));
      }
    }
  }
  auto const now = steady_clock::now();
  if (!moved && !broken.has_value()) {
    if (now - std::max(link->last_received(), resumed) > silence_limit) {
      fail("the server does not answer");
    } else if (now - link->last_received() > ping_every && now - pinged > ping_every) {
      pinged = now;
      post("devices.list", json::object());
    }
    link->wait(wait_step);
  }
  return moved;
}

device::Result<json> Session::request(std::string const &method, json params, device::Progress &progress,
                                      std::chrono::seconds patience) {
  if (auto const error = lost(); error.has_value()) {
    return std::unexpected(*error);
  }
  resume();
  auto const start = steady_clock::now();
  answer.reset();
  post(method, std::move(params));
  awaited = next_id;
  std::int64_t const mine = awaited;
  while (true) {
    if (answer.has_value() && (*answer)["id"] == mine) {
      break;
    }
    if (auto const error = lost(); error.has_value() && !mirror.gone.has_value()) {
      return std::unexpected(*error);
    }
    if (progress.stop_requested() == device::StopReason::close) {
      return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "closed", .id = ""});
    }
    if (steady_clock::now() > std::max(start + patience, busy_floor + busy_margin)) {
      return std::unexpected(device::Error{.code = device::Code::timeout,
                                           .message = "remote " + server + " did not answer " + method + " in time",
                                           .id = ""});
    }
    pump(progress, nullptr);
  }
  if (auto const error = answer->find("error"); error != answer->end()) {
    device::Error decoded = decode_error(*error);
    auto const code = error->find("code");
    if (code != error->end() && *code == "no_such_device") {
      mirror.gone = decoded;
    }
    return std::unexpected(std::move(decoded));
  }
  auto const result = answer->find("result");
  if (result == answer->end() || !result->is_object()) {
    fail("the server sent an answer without a result");
    return std::unexpected(lost().value_or(device::Error{.code = device::Code::disconnected, .message = "no result", .id = ""}));
  }
  return *result;
}

} // namespace rfbench::plugins::remote
