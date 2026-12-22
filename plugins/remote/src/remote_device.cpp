// The relayed device: every call of the device model as requests of the protocol. It watches the remote device only
// while it is watched itself, or for the length of a write or an action, so that the remote device sweeps no more than a
// local one would.

#include <algorithm>
#include <set>
#include <tuple>
#include <utility>

#include "remote_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::plugins::remote {
namespace {

using nlohmann::json;
using std::chrono::seconds;
using std::chrono::steady_clock;

constexpr seconds answer_patience{30};
constexpr seconds write_patience{60};
constexpr seconds open_patience{600};
constexpr seconds action_patience{600}; // beyond the last progress an action reported
constexpr seconds heartbeat_every{10};
constexpr seconds close_patience{1};

// The progress of a call nothing watches: the close of the device.
class Unwatched final : public device::Progress {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(SteadyTime /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] device::StopReason stop_requested() const override { return device::StopReason::none; }
};

device::Error bad_answer(std::string what) {
  return device::Error{.code = device::Code::io_error, .message = "the server sent " + std::move(what), .id = ""};
}

class RemoteDevice final : public device::Device {
public:
  explicit RemoteDevice(std::unique_ptr<Session> session) : session(std::move(session)) {}

  RemoteDevice(RemoteDevice const &) = delete;
  RemoteDevice &operator=(RemoteDevice const &) = delete;
  RemoteDevice(RemoteDevice &&) = delete;
  RemoteDevice &operator=(RemoteDevice &&) = delete;

  // A device this connection opened is closed again, one that was open before keeps running and only loses the control.
  // Both are asked for, so that it is done when this returns and not when the server notices the closed connection.
  ~RemoteDevice() override {
    if (!session->mirror.device.empty() && !session->lost().has_value()) {
      try {
        Unwatched progress;
        session->busy_floor = {}; // a close does not wait out a sweep
        std::ignore = session->request(opened_here ? "device.close" : "device.release_control", target(), progress, close_patience);
      } catch (...) { // NOLINT(bugprone-empty-catch): the close of a device must not throw
      }
    }
  }

  device::Result<void> open(std::string const &inner, device::Progress &progress) {
    auto const list = session->request("devices.list", json::object(), progress, answer_patience);
    if (!list.has_value()) {
      return std::unexpected(list.error());
    }
    auto const opened = session->request("device.open", {{"address", inner}}, progress, open_patience);
    if (!opened.has_value()) {
      return std::unexpected(opened.error());
    }
    auto const id = opened->find("device");
    if (id == opened->end() || !id->is_string() || id->get<std::string>().empty()) {
      return std::unexpected(bad_answer("no device id"));
    }
    session->mirror.device = id->get<std::string>();
    opened_here = true;
    if (auto const devices = list->find("devices"); devices != list->end() && devices->is_array()) {
      opened_here = std::ranges::none_of(*devices, [&](json const &entry) {
        return entry.is_object() && entry.contains("device") && entry["device"] == *id;
      });
    }
    // control is free for the taking or it is not; a write tries again
    std::ignore = take_control(progress);
    if (auto const watched = watch(json::object(), progress); !watched.has_value()) {
      return std::unexpected(watched.error());
    }
    seen_schema = session->mirror.schema_version;
    remember(session->mirror.values);
    return unwatch(progress);
  }

  device::Schema schema() override {
    seen_schema = session->mirror.schema_version;
    return session->mirror.schema;
  }

  using device::Device::read;
  device::Result<device::Values> read(std::span<const device::Id> ids, device::Progress &progress) override {
    json params = target();
    params["ids"] = std::vector<device::Id>(ids.begin(), ids.end());
    params["refresh"] = true;
    auto const result = session->request("device.read", std::move(params), progress, write_patience);
    if (!result.has_value()) {
      return std::unexpected(result.error());
    }
    auto const found = result->find("values");
    if (found == result->end()) {
      return std::unexpected(bad_answer("a read without values"));
    }
    auto values = decode_values(*found, session->mirror.schema.parameters);
    if (values.has_value()) {
      for (auto const &[id, value] : *values) {
        session->mirror.values[id] = value;
        reported[id] = device::to_json(value);
      }
    }
    return values;
  }

  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override {
    if (auto const control = take_control(progress); !control.has_value()) {
      return std::unexpected(control.error());
    }
    bool const was_watching = watching;
    if (!was_watching) {
      if (auto const watched = watch(modes(false), progress); !watched.has_value()) {
        return std::unexpected(watched.error());
      }
    }
    json params = target();
    params["changes"] = json::array();
    for (auto const &[id, value] : changes) {
      params["changes"].push_back(json::array({id, device::to_json(value)}));
    }
    auto report = [&]() -> device::Result<device::WriteReport> {
      auto const result = session->request("device.write", std::move(params), progress, write_patience);
      if (!result.has_value()) {
        return std::unexpected(result.error());
      }
      return decode_report(*result, session->mirror.schema.parameters);
    }();
    if (report.has_value()) {
      // the schema event of a write arrives before its answer
      report->schema_changed = session->mirror.schema_version != seen_schema;
      session->mirror.settings_sequence = report->settings_sequence;
      for (auto const &[id, value] : report->changed) {
        session->mirror.values[id] = value;
        reported[id] = device::to_json(value);
      }
    }
    if (!was_watching) {
      std::ignore = unwatch(progress); // a lost connection shows at the next call
    }
    return report;
  }

  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments,
                                     device::Progress &progress) override {
    if (auto const control = take_control(progress); !control.has_value()) {
      return std::unexpected(control.error());
    }
    bool const was_watching = watching;
    if (!was_watching) {
      if (auto const watched = watch(modes(false), progress); !watched.has_value()) {
        return std::unexpected(watched.error());
      }
    }
    auto result = run_watched(action, arguments, progress);
    if (!was_watching && progress.stop_requested() != device::StopReason::close) {
      std::ignore = unwatch(progress);
    }
    return result;
  }

  device::Result<void> acquire(device::Sink &sink) override {
    session->resume();
    auto heard = steady_clock::now();
    while (true) {
      switch (sink.stop_requested()) {
      case device::StopReason::close:
        return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "closed", .id = ""});
      case device::StopReason::idle:
        return watching ? unwatch(sink) : device::Result<void>{};
      case device::StopReason::pause:
        return {};
      case device::StopReason::none:
      case device::StopReason::cancel:
        break;
      }
      if (auto const error = session->lost(); error.has_value()) {
        return std::unexpected(*error);
      }
      if (!watching || !streaming || watched_schema != session->mirror.schema_version) {
        streaming = true;
        if (auto const watched = watch(modes(true), sink); !watched.has_value()) {
          return std::unexpected(watched.error());
        }
      }
      if (session->mirror.schema_version != seen_schema) {
        sink.schema_changed();
        return {};
      }
      report_changes(sink);
      if (session->pump(sink, &sink)) {
        heard = steady_clock::now();
      } else if (steady_clock::now() - heard > heartbeat_every && !session->busy.has_value() &&
                 !session->mirror.unresponsive) {
        sink.not_busy(); // a stopped device sends nothing, and the runner's watchdog needs to hear of it
        heard = steady_clock::now();
      }
    }
  }

private:
  [[nodiscard]] json target() const { return json{{"device", session->mirror.device}}; }

  // The delivery of each stream: none for a watch that only follows the state.
  [[nodiscard]] json modes(bool frames) const {
    json streams = json::object();
    for (auto const &stream : session->mirror.schema.streams) {
      char const *const delivery = stream.kind == device::StreamKind::iq ? "all" : "latest";
      streams[stream.id] = frames ? delivery : "none";
    }
    return json{{"streams", std::move(streams)}};
  }

  // Watches, or changes the streams of the watch; a new watch waits for the schema and the values it brings.
  device::Result<void> watch(json const &streams, device::Progress &progress) {
    json params = target();
    params.update(streams);
    std::set<device::Id> queued;
    for (auto const &stream : session->mirror.schema.streams) {
      if (stream.kind == device::StreamKind::iq) {
        queued.insert(stream.id);
      }
    }
    session->link->set_queued_streams(std::move(queued));
    auto const schemas = session->mirror.schema_events;
    auto const values = session->mirror.values_events;
    watched_schema = session->mirror.schema_version;
    auto const answer = session->request("device.watch", std::move(params), progress, answer_patience);
    if (!answer.has_value()) {
      return std::unexpected(answer.error());
    }
    if (watching) {
      return {};
    }
    auto const deadline = steady_clock::now() + answer_patience;
    while (session->mirror.schema_events == schemas || session->mirror.values_events == values) {
      if (auto const error = session->lost(); error.has_value()) {
        return std::unexpected(*error);
      }
      if (progress.stop_requested() == device::StopReason::close) {
        return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "closed", .id = ""});
      }
      if (steady_clock::now() > deadline) {
        return std::unexpected(
            device::Error{.code = device::Code::timeout, .message = "the watch brought no schema", .id = ""});
      }
      session->pump(progress, nullptr);
    }
    watching = true;
    return {};
  }

  device::Result<void> unwatch(device::Progress &progress) {
    watching = false;
    streaming = false;
    auto const answer = session->request("device.unwatch", target(), progress, answer_patience);
    session->link->drop_frames();
    session->busy_floor = {};
    if (session->busy.has_value()) { // the end of it would not be heard
      session->busy.reset();
      progress.not_busy();
    }
    if (!answer.has_value()) {
      return std::unexpected(answer.error());
    }
    return {};
  }

  // Asked before every write and action, as the holder may ask again: control is lost unnoticed when the remote device
  // was closed and opened again, and another client that holds it is named by the refusal.
  device::Result<void> take_control(device::Progress &progress) {
    auto const taken = session->request("device.take_control", target(), progress, answer_patience);
    if (!taken.has_value()) {
      return std::unexpected(taken.error());
    }
    return {};
  }

  device::Result<device::Values> run_watched(device::Id const &action, device::Values const &arguments,
                                             device::Progress &progress) {
    json params = target();
    params["action"] = action;
    params["arguments"] = device::to_json(arguments);
    session->done.reset();
    session->operation.reset();
    auto const started = session->request("device.run", std::move(params), progress, answer_patience);
    if (!started.has_value()) {
      return std::unexpected(started.error());
    }
    auto const id = started->find("operation");
    if (id == started->end() || !id->is_string()) {
      return std::unexpected(bad_answer("no operation id"));
    }
    std::string const mine = id->get<std::string>();
    bool cancelled = false;
    auto deadline = steady_clock::now() + action_patience;
    session->resume();
    while (!session->done.has_value() || session->done->operation != mine) {
      if (auto const error = session->lost(); error.has_value()) {
        return std::unexpected(*error);
      }
      auto const stop = progress.stop_requested();
      if (stop != device::StopReason::none && !cancelled) {
        session->post("operation.cancel", {{"operation", mine}});
        cancelled = true;
        deadline = steady_clock::now() + answer_patience;
      }
      if (stop == device::StopReason::close) {
        return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "closed", .id = ""});
      }
      if (steady_clock::now() > std::max(deadline, session->busy_floor + answer_patience)) {
        return std::unexpected(
            device::Error{.code = device::Code::timeout, .message = "the action " + action + " did not end", .id = action});
      }
      session->pump(progress, nullptr);
      if (session->operation.has_value() && session->operation->operation == mine) {
        progress.report(session->operation->fraction, session->operation->note);
        session->operation.reset();
        deadline = steady_clock::now() + (cancelled ? answer_patience : action_patience);
      }
    }
    json const &ended = session->done->params;
    if (auto const error = ended.find("error"); error != ended.end()) {
      return std::unexpected(decode_error(*error));
    }
    auto const result = ended.find("result");
    if (result == ended.end()) {
      return std::unexpected(bad_answer("an operation without result or error"));
    }
    auto const found = std::ranges::find(session->mirror.schema.actions, action, &device::Action::id);
    return decode_values(*result, found == session->mirror.schema.actions.end() ? std::vector<device::Parameter>{}
                                                                                : found->results);
  }

  void remember(std::map<device::Id, device::Value> const &values) {
    for (auto const &[id, value] : values) {
      reported[id] = device::to_json(value);
    }
  }

  // The values that differ from what the runner was last told.
  void report_changes(device::Sink &sink) {
    if (told_values == session->mirror.values_events) {
      return;
    }
    told_values = session->mirror.values_events;
    device::Values changes;
    for (auto const &[id, value] : session->mirror.values) {
      auto encoded = device::to_json(value);
      auto const known = reported.find(id);
      if (known == reported.end() || known->second != encoded) {
        reported[id] = std::move(encoded);
        changes.emplace_back(id, value);
      }
    }
    if (!changes.empty()) {
      sink.changed(std::move(changes), session->mirror.settings_sequence);
    }
  }

  std::unique_ptr<Session> session;
  bool opened_here = false;
  bool watching = false;
  bool streaming = false;          // the watch asks for frames
  std::uint64_t watched_schema = 0; // the schema whose streams the watch names
  std::uint64_t seen_schema = 0;    // the schema the runner was last given
  std::uint64_t told_values = 0;
  std::map<device::Id, json> reported;
};

} // namespace

device::Result<std::unique_ptr<device::Device>> open_remote(ServerAddress const &server, std::string const &inner,
                                                            device::Host &host, device::Progress &progress) {
  auto session = Session::connect(server, steady_clock::now() + seconds{10}, progress, &host);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  auto remote = std::make_unique<RemoteDevice>(std::move(*session));
  if (auto const opened = remote->open(inner, progress); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  return std::unique_ptr<device::Device>{std::move(remote)};
}

} // namespace rfbench::plugins::remote
