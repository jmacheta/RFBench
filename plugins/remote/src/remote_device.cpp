// Watches the remote device only while it is watched itself, or for the length of a write or an action, so that the remote device
// sweeps no more than a local one would.

#include <algorithm>
#include <set>
#include <tuple>
#include <utility>

#include "remote_internal.hpp"
#include "rfbench/device/helpers.hpp"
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

class RemoteDevice final : public device::Device {
public:
  explicit RemoteDevice(std::unique_ptr<Session> session) RFBENCH_PRE(session != nullptr) : session(std::move(session)) {}

  RemoteDevice(RemoteDevice const &) = delete;
  RemoteDevice &operator=(RemoteDevice const &) = delete;
  RemoteDevice(RemoteDevice &&) = delete;
  RemoteDevice &operator=(RemoteDevice &&) = delete;

  // The server closes the device unless somebody else uses it there. Asked for, so that it is done when this returns.
  ~RemoteDevice() override {
    if(!session->mirror.device.empty() && !session->lost().has_value()) {
      try {
        device::SilentProgress progress;
        session->forget_busy(); // a close does not wait out a sweep
        std::ignore = session->request("device.close", target(), progress, close_patience);
      } catch(...) { // NOLINT(bugprone-empty-catch): the close of a device must not throw
      }
    }
  }

  device::Result<void> open(std::string const &inner, device::Progress &progress) {
    auto const opened = session->request("device.open", {{"address", inner}}, progress, open_patience);
    if(!opened.has_value()) {
      return std::unexpected(opened.error());
    }
    auto const id = opened->find("device");
    if(id == opened->end() || !id->is_string() || id->get<std::string>().empty()) {
      return std::unexpected(malformed("no device id"));
    }
    session->mirror.device = id->get<std::string>();
    if(auto const watched = watch(json::object(), progress); !watched.has_value()) {
      return std::unexpected(watched.error());
    }
    seen_schema = session->mirror.schema_version;
    for(auto const &[id, value] : session->mirror.values) {
      reported[id] = device::to_json(value);
    }
    return unwatch(progress);
  }

  device::Schema schema() override {
    seen_schema = session->mirror.schema_version;
    return session->mirror.schema;
  }

  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override {
    json params = target();
    params["ids"] = std::vector<device::Id>(ids.begin(), ids.end());
    params["refresh"] = true;
    auto const result = session->request("device.read", std::move(params), progress, write_patience);
    if(!result.has_value()) {
      return std::unexpected(result.error());
    }
    auto const found = result->find("values");
    if(found == result->end()) {
      return std::unexpected(malformed("a read without values"));
    }
    auto values = decode_values(*found, session->mirror.schema.parameters);
    if(values.has_value()) {
      take(*values);
    }
    return values;
  }

  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override {
    bool const was_watching = watching;
    if(!was_watching) {
      if(auto const watched = watch(modes(false), progress); !watched.has_value()) {
        return std::unexpected(watched.error());
      }
    }
    json params = target();
    params["changes"] = json::array();
    for(auto const &[id, value] : changes) {
      params["changes"].push_back(json::array({id, device::to_json(value)}));
    }
    auto report = [&]() -> device::Result<device::WriteReport> {
      auto const result = session->request("device.write", std::move(params), progress, write_patience);
      if(!result.has_value()) {
        return std::unexpected(result.error());
      }
      return decode_report(*result, changes, session->mirror.schema.parameters);
    }();
    if(report.has_value()) {
      // the schema event of a write arrives before its answer
      report->schema_changed = session->mirror.schema_version != seen_schema;
      session->mirror.settings_sequence = report->settings_sequence;
      take(report->changed);
    }
    if(!was_watching) {
      std::ignore = unwatch(progress); // a lost connection shows at the next call
    }
    return report;
  }

  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override {
    bool const was_watching = watching;
    if(!was_watching) {
      if(is_single_sweep(action)) { // the server would sweep at once, with nobody to take the frame
        armed = action;
        return device::Values{};
      }
      if(auto const watched = watch(modes(false), progress); !watched.has_value()) {
        return std::unexpected(watched.error());
      }
    }
    auto result = run_watched(action, arguments, progress);
    if(!was_watching && progress.stop_requested() != device::StopReason::close) {
      std::ignore = unwatch(progress);
    }
    return result;
  }

  device::Result<void> acquire(device::Sink &sink) override {
    session->resume();
    auto heard = steady_clock::now();
    while(true) {
      switch(sink.stop_requested()) {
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
      if(auto const error = session->lost(); error.has_value()) {
        return std::unexpected(*error);
      }
      if(session->mirror.schema_version != seen_schema) {
        sink.schema_changed();
        return {};
      }
      if(!watching || !streaming || watched_schema != session->mirror.schema_version) {
        if(auto const watched = watch(modes(true), sink); !watched.has_value()) {
          return std::unexpected(watched.error());
        }
        streaming = true;
        continue; // it may have brought another schema
      }
      if(armed.has_value()) {
        if(auto const swept = sweep_armed(sink); !swept.has_value()) {
          return std::unexpected(swept.error());
        }
        continue;
      }
      report_changes(sink);
      if(session->pump(sink, &sink)) {
        heard = steady_clock::now();
      } else if(steady_clock::now() - heard > heartbeat_every && !session->busy.has_value() && !session->mirror.unresponsive) {
        sink.not_busy(); // a stopped device sends nothing, and the runner's watchdog needs to hear of it
        heard = steady_clock::now();
      }
    }
  }

private:
  [[nodiscard]] json target() const { return json{{"device", session->mirror.device}}; }

  [[nodiscard]] bool is_single_sweep(device::Id const &action) const {
    auto const found = std::ranges::find(session->mirror.schema.actions, action, &device::Action::id);
    return found != session->mirror.schema.actions.end() && found->tag == "spectrum.single_sweep";
  }

  // A pause cancels the sweep at the server, so that the command behind it gets its turn: the next acquire starts it again.
  device::Result<void> sweep_armed(device::Sink &sink) {
    auto const action = std::move(armed).value_or(device::Id{});
    armed.reset();
    auto const swept = run_watched(action, {}, sink);
    auto const stop = sink.stop_requested();
    if(!swept.has_value()) {
      if(swept.error().code != device::Code::cancelled || (stop != device::StopReason::pause && stop != device::StopReason::idle)) {
        return std::unexpected(swept.error());
      }
      armed = action;
    }
    return {};
  }

  // None for a watch that only follows the state.
  [[nodiscard]] json modes(bool frames) const {
    json streams = json::object();
    for(auto const &stream : session->mirror.schema.streams) {
      char const *const delivery = stream.kind == device::StreamKind::iq ? "all" : "latest";
      streams[stream.id] = frames ? delivery : "none";
    }
    return json{{"streams", std::move(streams)}};
  }

  // A new watch waits for the schema and the values it brings.
  device::Result<void> watch(json const &streams, device::Progress &progress) {
    json params = target();
    params.update(streams);
    std::set<device::Id> queued;
    for(auto const &stream : session->mirror.schema.streams) {
      if(stream.kind == device::StreamKind::iq) {
        queued.insert(stream.id);
      }
    }
    session->link->set_queued_streams(std::move(queued));
    auto const schemas = session->mirror.schema_events;
    auto const values = session->mirror.values_events;
    auto const version = session->mirror.schema_version;
    session->mirror.unresponsive = false; // a recovery while nobody watched was not heard; a watch says it when it still holds
    auto const answer = session->request("device.watch", std::move(params), progress, answer_patience);
    if(!answer.has_value()) {
      return std::unexpected(answer.error());
    }
    watched_schema = version;
    if(watching) {
      return {};
    }
    auto const deadline = steady_clock::now() + answer_patience;
    auto const brought = [&] { return session->mirror.schema_events != schemas && session->mirror.values_events != values; };
    auto const waited = session->pump_until([&] { return brought() || session->mirror.gone.has_value(); }, [&] { return deadline; }, progress,
                                            {.code = device::Code::timeout, .message = "the watch brought no schema", .id = ""});
    if(!waited.has_value()) {
      return waited;
    }
    if(!brought()) {
      return std::unexpected(session->mirror.gone.value_or(device::Error{}));
    }
    watching = true;
    return {};
  }

  device::Result<void> unwatch(device::Progress &progress) {
    watching = false;
    streaming = false;
    auto const answer = session->request("device.unwatch", target(), progress, answer_patience);
    session->link->drop_frames();
    if(session->forget_busy()) { // the end of it would not be heard
      progress.not_busy();
    }
    if(!answer.has_value()) {
      return std::unexpected(answer.error());
    }
    return {};
  }

  device::Result<device::Values> run_watched(device::Id const &action, device::Values const &arguments, device::Progress &progress) {
    json params = target();
    params["action"] = action;
    params["arguments"] = device::to_json(arguments);
    session->forget_operation();
    auto const started = session->request("device.run", std::move(params), progress, answer_patience);
    if(!started.has_value()) {
      return std::unexpected(started.error());
    }
    auto const id = started->find("operation");
    if(id == started->end() || !id->is_string()) {
      return std::unexpected(malformed("no operation id"));
    }
    std::string const mine = id->get<std::string>();
    bool cancelled = false;
    auto deadline = steady_clock::now() + action_patience;
    session->resume();
    auto const ended_here = [&] { return session->last_done().has_value() && session->last_done()->operation == mine; };
    auto const step = [&] { // after each pump: passes the progress on and the stop to the server
      if(auto const operation = session->take_operation(); operation.has_value() && operation->operation == mine) {
        progress.report(operation->fraction, operation->note);
        deadline = steady_clock::now() + (cancelled ? answer_patience : action_patience);
      }
      if(ended_here() || session->mirror.gone.has_value()) {
        return true;
      }
      if(progress.stop_requested() != device::StopReason::none && !cancelled) {
        session->post("operation.cancel", {{"operation", mine}});
        cancelled = true;
        deadline = steady_clock::now() + answer_patience;
      }
      return false;
    };
    auto const waited = session->pump_until(step, [&] { return std::max(deadline, session->busy_end() + answer_patience); }, progress,
                                            {.code = device::Code::timeout, .message = "the action " + action + " did not end", .id = action});
    if(!waited.has_value()) {
      return std::unexpected(waited.error());
    }
    if(!ended_here()) {
      return std::unexpected(session->mirror.gone.value_or(device::Error{}));
    }
    auto const &last = session->last_done();
    if(!last.has_value()) {
      return std::unexpected(malformed("no end of the operation"));
    }
    json const &ended = last->params;
    if(auto const error = ended.find("error"); error != ended.end()) {
      return std::unexpected(decode_error(*error));
    }
    auto const result = ended.find("result");
    if(result == ended.end()) {
      return std::unexpected(malformed("an operation without result or error"));
    }
    auto const found = std::ranges::find(session->mirror.schema.actions, action, &device::Action::id);
    return decode_values(*result, found == session->mirror.schema.actions.end() ? std::vector<device::Parameter>{} : found->results);
  }

  // What a call answered: the runner has it.
  void take(device::Values const &values) {
    for(auto const &[id, value] : values) {
      session->mirror.values[id] = value;
      reported[id] = device::to_json(value);
    }
  }

  // Those that differ from what the runner was last told.
  void report_changes(device::Sink &sink) {
    if(told_values == session->mirror.values_events) {
      return;
    }
    told_values = session->mirror.values_events;
    device::Values changes;
    for(auto const &[id, value] : session->mirror.values) {
      auto encoded = device::to_json(value);
      auto const known = reported.find(id);
      if(known == reported.end() || known->second != encoded) {
        reported[id] = std::move(encoded);
        changes.emplace_back(id, value);
      }
    }
    if(!changes.empty()) {
      sink.changed(std::move(changes), session->mirror.settings_sequence);
    }
  }

  std::unique_ptr<Session> session;
  bool watching = false;
  bool streaming = false;           // the watch asks for frames
  std::optional<device::Id> armed;  // a single sweep asked for while nobody watched
  std::uint64_t watched_schema = 0; // the schema whose streams the watch names
  std::uint64_t seen_schema = 0;    // the schema the runner was last given
  std::uint64_t told_values = 0;
  std::map<device::Id, json> reported;
};

} // namespace

device::Result<std::unique_ptr<device::Device>> open_remote(ServerAddress const &server, std::string const &inner, device::Host &host,
                                                            device::Progress &progress) {
  auto session = Session::connect(server, steady_clock::now() + seconds{10}, progress, &host);
  if(!session.has_value()) {
    return std::unexpected(session.error());
  }
  auto remote = std::make_unique<RemoteDevice>(std::move(*session));
  if(auto const opened = remote->open(inner, progress); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  return std::unique_ptr<device::Device>{std::move(remote)};
}

} // namespace rfbench::plugins::remote
