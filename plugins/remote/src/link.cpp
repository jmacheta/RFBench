// The connection to the remote server over civetweb's WebSocket client. civetweb's thread checks the size and the form
// of every message and leaves it in the inbox.

#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#include "civetweb.h"

#include "remote_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::plugins::remote {
namespace {

constexpr std::size_t max_waiting_texts = 10000;
constexpr std::size_t max_streams = 64;
constexpr std::size_t max_waiting_frames = 1024;
constexpr int max_nesting = 32;
constexpr unsigned fin_bit = 0x80U;
constexpr unsigned opcode_mask = 0x0FU;

// A JSON text nested deeper than any message of the protocol would overflow the stack of a recursive walk.
bool nested_too_deep(std::string_view text) {
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (char const character : text) {
    if (in_string) {
      in_string = escaped || character != '"';
      escaped = !escaped && character == '\\';
    } else if (character == '"') {
      in_string = true;
    } else if (character == '[' || character == '{') {
      if (++depth > max_nesting) {
        return true;
      }
    } else if (character == ']' || character == '}') {
      --depth;
    }
  }
  return false;
}

} // namespace

struct Inbox {
  struct Stream {
    std::deque<std::pair<RemoteFrame, std::size_t>> frames; // with their sizes on the wire
    std::size_t bytes = 0;
    std::uint64_t sequence = 0; // of the last frame queued, as the remote counts it
  };

  // of the message under way; only civetweb's thread uses these
  std::string fragments;
  unsigned fragmented = 0; // its opcode; 0: none is under way

  std::mutex mutex;
  std::condition_variable changed;
  std::deque<std::pair<nlohmann::json, std::size_t>> texts; // with their sizes on the wire
  std::size_t text_bytes = 0;
  device::Id popped; // the stream the last frame was taken from
  std::map<device::Id, Stream> streams;
  std::set<device::Id> queued;
  std::uint64_t arrivals = 0; // messages taken in
  std::uint64_t seen = 0;     // arrivals the owner has waited for
  std::optional<std::string> failure;
  SteadyTime received = std::chrono::steady_clock::now();

  // Takes one frame of the connection; false ends the connection.
  bool take(unsigned bits, std::string_view payload) {
    unsigned opcode = bits & opcode_mask;
    std::optional<nlohmann::json> text;
    std::optional<RemoteFrame> frame;
    std::string whole;
    std::string why = join(opcode, (bits & fin_bit) != 0, payload, whole);
    if (why.empty()) {
      why = read_message(opcode, payload, text, frame);
    }
    {
      std::scoped_lock const lock{mutex};
      received = std::chrono::steady_clock::now();
      ++arrivals;
      if (text.has_value()) {
        text_bytes += payload.size();
        texts.emplace_back(std::move(*text), payload.size());
        if (texts.size() > max_waiting_texts || text_bytes > Link::max_frame_bytes) {
          why = "the server sent more messages than the limit";
        }
      }
      if (frame.has_value() && (streams.size() < max_streams || streams.contains(frame->frame.stream))) {
        push(std::move(*frame), payload.size());
      }
      if (!why.empty() && !failure.has_value()) {
        failure = why;
      }
    }
    changed.notify_all();
    return why.empty();
  }

  // Joins the fragments of a message: the end of one puts its opcode and `whole` in place of what arrived, a part before
  // the end reads as a ping. Returns why the connection ends, "" when it goes on.
  std::string join(unsigned &opcode, bool last, std::string_view &payload, std::string &whole) {
    if (opcode >= MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE) {
      return {}; // a control frame may stand between the fragments
    }
    bool const starts = opcode != MG_WEBSOCKET_OPCODE_CONTINUATION;
    if (starts && fragmented == 0 && last) {
      return {};
    }
    if (starts == (fragmented != 0)) {
      return "the server sent fragments out of order";
    }
    fragmented = starts ? opcode : fragmented;
    std::size_t const limit = fragmented == MG_WEBSOCKET_OPCODE_TEXT ? Link::max_text_bytes : Link::max_frame_bytes;
    if (payload.size() > limit - fragments.size()) {
      return "the server sent a message beyond the limits";
    }
    fragments.append(payload);
    opcode = MG_WEBSOCKET_OPCODE_PING;
    if (last) {
      opcode = std::exchange(fragmented, 0U);
      whole = std::exchange(fragments, {});
      payload = whole;
    }
    return {};
  }

  // Decodes a whole message into `text` or `frame`; returns why the connection ends, "" when it goes on.
  static std::string read_message(unsigned opcode, std::string_view payload, std::optional<nlohmann::json> &text,
                                  std::optional<RemoteFrame> &frame) {
    if (opcode == MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE) {
      return "the server closed the connection";
    }
    if (opcode == MG_WEBSOCKET_OPCODE_PING || opcode == MG_WEBSOCKET_OPCODE_PONG) {
      return {}; // only counts as a sign of life
    }
    if (opcode == MG_WEBSOCKET_OPCODE_TEXT) {
      if (payload.size() > Link::max_text_bytes || nested_too_deep(payload)) {
        return "the server sent a message beyond the limits";
      }
      auto parsed = nlohmann::json::parse(payload, nullptr, false);
      if (!parsed.is_object()) {
        return "the server sent a malformed message";
      }
      text = std::move(parsed);
      return {};
    }
    if (opcode != MG_WEBSOCKET_OPCODE_BINARY) {
      return "the server sent an unknown kind of message";
    }
    if (payload.size() > Link::max_frame_bytes) {
      return "the server sent a frame beyond the limit";
    }
    auto decoded = device::decode_frame(payload);
    if (!decoded.has_value()) {
      return "the server sent a malformed frame: " + decoded.error().message;
    }
    frame = RemoteFrame{.device = std::move(decoded->first), .frame = std::move(decoded->second)};
    return {};
  }

  // The mutex is held.
  void push(RemoteFrame frame, std::size_t wire_bytes) {
    bool const queues = queued.contains(frame.frame.stream);
    Stream &stream = streams[frame.frame.stream];
    if (!queues) {
      stream = Stream{};
    }
    // the local runner numbers the frames anew, so what the server dropped shows as a gap
    if (queues && stream.sequence != 0 && frame.frame.sequence != stream.sequence + 1) {
      frame.frame.gap = true;
    }
    stream.sequence = frame.frame.sequence;
    stream.bytes += wire_bytes;
    stream.frames.emplace_back(std::move(frame), wire_bytes);
    while (stream.frames.size() > 1 && (stream.frames.size() > max_waiting_frames || stream.bytes > Link::max_frame_bytes)) {
      stream.bytes -= stream.frames.front().second;
      stream.frames.pop_front();
      stream.frames.front().first.frame.gap = true;
    }
  }
};

namespace {

int on_data(struct mg_connection * /*conn*/, int bits, char *data, size_t length, void *user) {
  auto *inbox = static_cast<Inbox *>(user);
  try {
    return inbox->take(static_cast<unsigned>(bits), std::string_view{data, length}) ? 1 : 0;
  } catch (...) { // out of memory: the connection ends, civetweb's thread must not throw
    std::scoped_lock const lock{inbox->mutex};
    inbox->failure = "a message of the server could not be taken in";
    inbox->changed.notify_all();
    return 0;
  }
}

void on_close(const struct mg_connection * /*conn*/, void *user) {
  auto *inbox = static_cast<Inbox *>(user);
  {
    std::scoped_lock const lock{inbox->mutex};
    if (!inbox->failure.has_value()) {
      inbox->failure = "the connection to the server is lost";
    }
  }
  inbox->changed.notify_all();
}

} // namespace

device::Result<std::unique_ptr<Link>> Link::connect(ServerAddress const &server, SteadyTime deadline,
                                                    device::Progress const &progress) {
  struct Attempt {
    std::mutex mutex;
    std::condition_variable ended;
    bool done = false;
    bool abandoned = false;
    struct mg_connection *connection = nullptr;
    std::string error;
  };
  auto attempt = std::make_shared<Attempt>();
  auto inbox = std::make_shared<Inbox>();
  // civetweb's connect and upgrade have timeouts of their own, far beyond a discovery deadline, and no way to stop
  // them; the thread is left behind when the deadline passes and closes what it gets.
  std::thread([attempt, inbox, server] {
    std::array<char, 256> error{};
    struct mg_connection *connection = mg_connect_websocket_client(
        server.host.c_str(), server.port, 0, error.data(), error.size(), "/ws", nullptr, &on_data, &on_close, inbox.get());
    std::unique_lock lock{attempt->mutex};
    if (attempt->abandoned) {
      lock.unlock();
      if (connection != nullptr) {
        mg_close_connection(connection);
      }
      return;
    }
    attempt->connection = connection;
    attempt->error = error.data();
    attempt->done = true;
    attempt->ended.notify_all();
  }).detach();

  std::unique_lock lock{attempt->mutex};
  while (!attempt->done) {
    if (progress.stop_requested() == device::StopReason::close || std::chrono::steady_clock::now() >= deadline) {
      attempt->abandoned = true;
      return std::unexpected(device::Error{.code = progress.stop_requested() == device::StopReason::close
                                                       ? device::Code::cancelled
                                                       : device::Code::timeout,
                                           .message = "no connection to " + server.spec,
                                           .id = ""});
    }
    attempt->ended.wait_for(lock, std::chrono::milliseconds(20));
  }
  if (attempt->connection == nullptr) {
    return std::unexpected(device::Error{.code = device::Code::disconnected,
                                         .message = "no connection to " + server.spec + ": " + attempt->error,
                                         .id = ""});
  }
  return std::unique_ptr<Link>(new Link(std::move(inbox), attempt->connection));
}

Link::~Link() { mg_close_connection(static_cast<struct mg_connection *>(connection)); } // joins civetweb's thread

bool Link::send(nlohmann::json const &message) {
  std::string const text = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  return mg_websocket_client_write(static_cast<struct mg_connection *>(connection), MG_WEBSOCKET_OPCODE_TEXT,
                                   text.data(), text.size()) > 0;
}

std::optional<nlohmann::json> Link::pop_text() {
  std::scoped_lock const lock{inbox->mutex};
  if (inbox->texts.empty()) {
    return std::nullopt;
  }
  nlohmann::json text = std::move(inbox->texts.front().first);
  inbox->text_bytes -= inbox->texts.front().second;
  inbox->texts.pop_front();
  return std::optional<nlohmann::json>{std::move(text)};
}

std::optional<RemoteFrame> Link::pop_frame() {
  std::scoped_lock const lock{inbox->mutex};
  // the streams take turns: one that is faster than its reader does not starve the others
  auto next = inbox->streams.upper_bound(inbox->popped);
  for (std::size_t tried = 0; tried < inbox->streams.size(); ++tried, ++next) {
    if (next == inbox->streams.end()) {
      next = inbox->streams.begin();
    }
    auto &[id, stream] = *next;
    if (!stream.frames.empty()) {
      RemoteFrame frame = std::move(stream.frames.front().first);
      stream.bytes -= stream.frames.front().second;
      stream.frames.pop_front();
      inbox->popped = id;
      return frame;
    }
  }
  return std::nullopt;
}

void Link::wait(std::chrono::milliseconds span) {
  std::unique_lock lock{inbox->mutex};
  inbox->changed.wait_for(lock, span, [this] { return inbox->arrivals != inbox->seen || inbox->failure.has_value(); });
  inbox->seen = inbox->arrivals;
}

std::optional<std::string> Link::failure() const {
  std::scoped_lock const lock{inbox->mutex};
  return inbox->failure;
}

SteadyTime Link::last_received() const {
  std::scoped_lock const lock{inbox->mutex};
  return inbox->received;
}

void Link::set_queued_streams(std::set<device::Id> streams) {
  std::scoped_lock const lock{inbox->mutex};
  inbox->queued = std::move(streams);
}

void Link::drop_frames() {
  std::scoped_lock const lock{inbox->mutex};
  inbox->streams.clear();
}

} // namespace rfbench::plugins::remote
