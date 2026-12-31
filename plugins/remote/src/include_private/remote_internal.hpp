#ifndef RFBENCH_PLUGINS_REMOTE_REMOTE_INTERNAL_HPP
#define RFBENCH_PLUGINS_REMOTE_REMOTE_INTERNAL_HPP

// The remote server is untrusted input throughout.

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/udp_socket.hpp"

namespace rfbench::plugins::remote {

using SteadyTime = std::chrono::steady_clock::time_point;

// How long a silent peer is waited for, and how often it is pinged meanwhile.
constexpr std::chrono::seconds silence_limit{5};
constexpr std::chrono::seconds ping_every{1};

struct ServerAddress {
  std::string spec; // as written: <host>[:<port>]
  std::string host; // an IPv6 address keeps its brackets
  std::uint16_t port = 8080;
};

// "<host>[:<port>]" with an IPv6 address in brackets.
device::Result<ServerAddress> parse_server(std::string_view text);

struct Neighbour {
  std::string address; // the sender's, never one the packet claims
  std::uint16_t port = 0;
  std::string name; // its host name
};

inline constexpr std::size_t max_neighbours = 16;

// Without this process's own instance and without a second answer of one instance, at most max_neighbours.
std::vector<Neighbour> neighbours(std::vector<transport::Datagram> const &received, std::uint64_t own_instance);

struct RemoteFrame {
  std::string device;
  device::Frame frame;
};

struct Inbox;

// civetweb's thread only fills the inbox; every other member is called by the owner's thread.
class Link {
public:
  static constexpr std::size_t max_text_bytes = 16U << 20U;
  static constexpr std::size_t max_frame_bytes = 64U << 20U;

  static device::Result<std::unique_ptr<Link>> connect(ServerAddress const &server, SteadyTime deadline, device::Progress const &progress);
  ~Link();
  Link(Link const &) = delete;
  Link &operator=(Link const &) = delete;
  Link(Link &&) = delete;
  Link &operator=(Link &&) = delete;

  bool send(nlohmann::json const &message);
  std::optional<nlohmann::json> pop_text();
  std::optional<RemoteFrame> pop_frame();
  // Returns when something arrived or the span is over.
  void wait(std::chrono::milliseconds span);
  // nullopt while it is up.
  [[nodiscard]] std::optional<std::string> failure() const;
  [[nodiscard]] SteadyTime last_received() const;
  // Of the other streams only the newest frame waits.
  void set_queued_streams(std::set<device::Id> streams);
  void drop_frames();

private:
  Link(std::shared_ptr<Inbox> inbox, void *connection) : inbox(std::move(inbox)), connection(connection) {}

  std::shared_ptr<Inbox> inbox;
  void *connection; // mg_connection
};

struct LogNotice {
  device::Level level;
  std::string message;
};
struct BusyNotice {
  std::optional<SteadyTime> until; // nullopt: not busy
  std::string note;
};
struct SweepNotice {
  double fraction;
  std::string note;
};
struct OperationNotice {
  std::string operation;
  double fraction;
  std::string note;
};
struct DoneNotice {
  std::string operation;
  nlohmann::json params; // "result" or "error"
};
// monostate: the event only changed the mirror.
using Notice = std::variant<std::monostate, LogNotice, BusyNotice, SweepNotice, OperationNotice, DoneNotice>;

struct Mirror {
  std::string device; // at the remote server; empty until it answered device.open
  device::Schema schema;
  device::Schema received_schema; // to tell a change
  std::uint64_t schema_version = 0;
  std::uint64_t schema_events = 0;
  std::map<device::Id, device::Value> values;
  std::uint64_t values_events = 0;
  std::uint64_t settings_sequence = 1;
  std::optional<device::Error> gone; // the remote server closed the device
  bool unresponsive = false;

  // An error when it is not the event it claims to be.
  device::Result<Notice> apply(nlohmann::json const &message);
};

// {id: value} by the types of `parameters`; an id they do not hold is left out.
device::Result<device::Values> decode_values(nlohmann::json const &object, std::vector<device::Parameter> const &parameters);
device::Error decode_error(nlohmann::json const &object);
// An io_error: "the server sent <what>".
device::Error malformed(std::string what);
// Empty when the member is missing or no string.
std::string text_of(nlohmann::json const &object, std::string_view name);
device::Result<device::WriteReport> decode_report(nlohmann::json const &result, device::Values const &changes,
                                                  std::vector<device::Parameter> const &parameters);

class Session {
public:
  static device::Result<std::unique_ptr<Session>> connect(ServerAddress const &server, SteadyTime deadline, device::Progress &progress,
                                                          device::Host *host);

  // Events are handled while waiting. `patience` is beyond the time the remote device says it is busy.
  device::Result<nlohmann::json> request(std::string const &method, nlohmann::json params, device::Progress &progress, std::chrono::seconds patience);
  // Does not wait for the answer.
  void post(std::string const &method, nlohmann::json params);
  // Pings a quiet server and waits a few milliseconds when there was nothing. True when a frame or an event went through.
  bool pump(device::Progress &progress, device::Sink *sink);
  // Pumps until `done`; fails when the server is lost, a close is asked or `deadline` passes, with `late`.
  template <std::invocable Done, std::invocable Deadline>
  device::Result<void> pump_until(Done done, Deadline deadline, device::Progress &progress, device::Error const &late) {
    while(!done()) {
      // a device the server closed still gets its answers: whoever waits for something else ends in `done`
      if(auto const error = lost(); error.has_value() && !mirror.gone.has_value()) {
        return std::unexpected(*error);
      }
      if(progress.stop_requested() == device::StopReason::close) {
        return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "closed", .id = ""});
      }
      if(std::chrono::steady_clock::now() > deadline()) {
        return std::unexpected(late);
      }
      pump(progress, nullptr);
    }
    return {};
  }
  // The end of a sweep the server announced is not waited for any more. True when it was busy.
  bool forget_busy() {
    busy_floor = {};
    return std::exchange(busy, std::nullopt).has_value();
  }
  [[nodiscard]] SteadyTime busy_end() const { return busy_floor; }
  // Before a new operation.
  void forget_operation() {
    done.clear();
    operation.reset();
  }
  // The "result" or "error" of an operation that ended; nullptr before.
  [[nodiscard]] nlohmann::json const *end_of(std::string const &operation_id) const {
    auto const found = std::ranges::find(done, operation_id, &DoneNotice::operation);
    return found == done.end() ? nullptr : &found->params;
  }
  [[nodiscard]] std::optional<OperationNotice> take_operation() { return std::exchange(operation, std::nullopt); }
  // Silence is counted from here.
  void resume();
  // nullopt while the device is reachable.
  [[nodiscard]] std::optional<device::Error> lost() const;

  Mirror mirror;
  std::unique_ptr<Link> link;
  std::optional<SteadyTime> busy; // what the remote device last said

private:
  Session(std::unique_ptr<Link> link, std::string server, device::Host *host) RFBENCH_PRE(link != nullptr)
      : link(std::move(link)), server(std::move(server)), host(host) {}
  void take(nlohmann::json const &message, device::Progress &progress, device::Sink *sink);
  void fail(std::string why);

  std::string server;
  device::Host *host;
  std::int64_t next_id = 0;
  std::int64_t awaited = 0;
  std::optional<nlohmann::json> answer;
  std::optional<std::string> broken;
  std::deque<DoneNotice> done;              // ended since forget_operation, the newest few
  std::optional<OperationNotice> operation; // the last progress of an operation
  SteadyTime busy_floor{};                  // the latest end the server ever announced
  SteadyTime resumed{};
  SteadyTime pinged{};
};

// `inner` is the device's address at the server.
device::Result<std::unique_ptr<device::Device>> open_remote(ServerAddress const &server, std::string const &inner, device::Host &host,
                                                            device::Progress &progress);

} // namespace rfbench::plugins::remote

#endif
