#ifndef RFBENCH_PLUGINS_REMOTE_REMOTE_INTERNAL_HPP
#define RFBENCH_PLUGINS_REMOTE_REMOTE_INTERNAL_HPP

// The parts of the remote plugin: the connection (Link), the copy of the remote device's state that its messages build
// (Mirror), and the exchange of requests over both (Session). The remote server is untrusted input throughout.

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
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

// A server that answered the discovery query.
struct Neighbour {
  std::string address; // the sender's, never one the packet claims
  std::uint16_t port = 0;
  std::string name; // its host name
};

inline constexpr std::size_t max_neighbours = 16;

// The servers among the datagrams received: valid answers only, without this process's own instance and without a second
// answer of one instance, at most max_neighbours.
std::vector<Neighbour> neighbours(std::vector<transport::Datagram> const &received, std::uint64_t own_instance);

// --- the connection ---------------------------------------------------------------------------------------------

struct RemoteFrame {
  std::string device;
  device::Frame frame;
};

struct Inbox;

// One WebSocket connection. civetweb's thread only fills the inbox; every other member is called by the owner's thread.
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
  // Why the connection is unusable; nullopt while it is up.
  [[nodiscard]] std::optional<std::string> failure() const;
  [[nodiscard]] SteadyTime last_received() const;
  // The streams whose frames queue up; of the others only the newest frame waits.
  void set_queued_streams(std::set<device::Id> streams);
  void drop_frames();

private:
  Link(std::shared_ptr<Inbox> inbox, void *connection) : inbox(std::move(inbox)), connection(connection) {}

  std::shared_ptr<Inbox> inbox;
  void *connection; // mg_connection
};

// --- the copy of the remote device ------------------------------------------------------------------------------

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
// What an event asks its receiver to pass on; monostate: it only changed the mirror.
using Notice = std::variant<std::monostate, LogNotice, BusyNotice, SweepNotice, OperationNotice, DoneNotice>;

struct Mirror {
  std::string device; // the device's id at the remote server; empty until it answered device.open
  device::Schema schema;
  std::string schema_text;          // the schema's canonical JSON, to tell a change
  std::uint64_t schema_version = 0; // counts the changes
  std::uint64_t schema_events = 0;
  std::map<device::Id, device::Value> values;
  std::uint64_t values_events = 0;
  std::uint64_t settings_sequence = 1;
  std::optional<device::Error> gone; // the remote server closed the device
  bool unresponsive = false;

  // One event of the protocol; an error when it is not the event it claims to be.
  device::Result<Notice> apply(nlohmann::json const &message);
};

// {id: value} decoded by the types of `parameters`; an id they do not hold decodes by its form.
device::Result<device::Values> decode_values(nlohmann::json const &object, std::vector<device::Parameter> const &parameters);
// The error object of the protocol.
device::Error decode_error(nlohmann::json const &object);
// The result of device.write.
device::Result<device::WriteReport> decode_report(nlohmann::json const &result, std::vector<device::Parameter> const &parameters);

// --- requests -----------------------------------------------------------------------------------------------------

class Session {
public:
  // Connects and says hello.
  static device::Result<std::unique_ptr<Session>> connect(ServerAddress const &server, SteadyTime deadline, device::Progress &progress,
                                                          device::Host *host);

  // One request and its result; events are handled while waiting. `patience` is how long the answer may take beyond the
  // time the remote device says it is busy.
  device::Result<nlohmann::json> request(std::string const &method, nlohmann::json params, device::Progress &progress, std::chrono::seconds patience);
  // Sends a request and does not wait for its answer.
  void post(std::string const &method, nlohmann::json params);
  // Takes in what arrived, pings a quiet server, and waits a few milliseconds when there was nothing. With a sink the
  // frames and the sweep progress go to it. True when a frame or an event went through.
  bool pump(device::Progress &progress, device::Sink *sink);
  // The start of a device call: silence is counted from here.
  void resume();
  // Why nothing more can be asked; nullopt while the device is reachable.
  [[nodiscard]] std::optional<device::Error> lost() const;

  Mirror mirror;
  std::unique_ptr<Link> link;
  std::optional<DoneNotice> done;           // the last finished operation
  std::optional<OperationNotice> operation; // the last progress of an operation
  std::optional<SteadyTime> busy;           // what the remote device last said
  SteadyTime busy_floor{};                  // the latest end it ever announced

private:
  Session(std::unique_ptr<Link> link, std::string server, device::Host *host) : link(std::move(link)), server(std::move(server)), host(host) {}
  void take(nlohmann::json const &message, device::Progress &progress, device::Sink *sink);
  void fail(std::string why);

  std::string server;
  device::Host *host;
  std::int64_t next_id = 0;
  std::int64_t awaited = 0;
  std::optional<nlohmann::json> answer;
  std::optional<std::string> broken;
  SteadyTime resumed{};
  SteadyTime pinged{};
};

// Opens the device `inner` of the server.
device::Result<std::unique_ptr<device::Device>> open_remote(ServerAddress const &server, std::string const &inner, device::Host &host,
                                                            device::Progress &progress);

} // namespace rfbench::plugins::remote

#endif
