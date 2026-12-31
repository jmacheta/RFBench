// rfb-plugin-host <module> <name> <channel>: one discovery or one device per process; it ends when the channel does.

#include <chrono>
#include <cstdio>
#include <optional>
#include <print>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <crtdbg.h>
#include <stdlib.h>
#include <windows.h>
#endif

#include "messages.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/plugin.hpp"
#include "wire.hpp"

namespace {

using namespace rfbench;
using host::Malformed;
using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

// The server is gone, or sent what it should not.
class Server {
public:
  explicit Server(host::Wire &wire) : wire(wire) {}

  // nullopt when the channel ended. A stop that arrives between calls is stale.
  std::optional<json> request() {
    while(true) {
      auto const message = wire.receive(milliseconds::max());
      if(!message.has_value()) {
        return std::nullopt;
      }
      if(!message->has_value()) {
        continue;
      }
      auto body = parse(**message);
      if(body.contains("call")) {
        stop = stop_of(body);
        return std::optional<json>{std::in_place, std::move(body)};
      }
    }
  }

  device::StopReason stop_requested() {
    while(true) {
      auto const message = wire.receive(milliseconds{0});
      if(!message.has_value()) {
        return device::StopReason::close;
      }
      if(!message->has_value()) {
        return stop;
      }
      stop = stop_of(parse(**message));
    }
  }

  // A message the server would refuse ends the process, so that no call is left waiting for it.
  void send(json const &message) {
    auto const text = device::json_text(message);
    if(text.size() > host::max_message_bytes) {
      throw Malformed{"a message beyond the limit"};
    }
    std::ignore = wire.send(host::Kind::json, text, milliseconds::max());
  }

  // One beyond the limit is logged and left out.
  void send_frame(device::Frame const &frame) {
    auto const message = device::encode_frame(frame, "");
    if(message.size() > host::max_message_bytes) {
      send({{"event", "log"},
            {"level", static_cast<int>(device::Level::warning)},
            {"message", "a frame of " + frame.stream + " is beyond the message limit"}});
      return;
    }
    std::ignore = wire.send(host::Kind::frame, message, milliseconds::max());
  }

private:
  static json parse(host::Message const &message) {
    auto body = host::parse(message.payload);
    if(message.kind == host::Kind::frame || !body.has_value()) {
      throw Malformed{"a malformed request"};
    }
    return std::move(*body);
  }

  static device::StopReason stop_of(json const &body) { return host::enum_from(body.at("stop"), device::StopReason::close); }

  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): it borrows what outlives it
  host::Wire &wire;
  device::StopReason stop = device::StopReason::none;
};

class Relay final : public device::Sink {
public:
  explicit Relay(Server &server) : server(server) {}

  void report(double fraction, std::string_view note) override {
    server.send({{"event", "report"}, {"fraction", device::to_json(device::Value{fraction})}, {"note", note}});
  }
  void busy_until(steady_clock::time_point expected_end, std::string_view note) override {
    auto const left = expected_end == steady_clock::time_point::max()
                          ? milliseconds{-1}
                          : std::max(std::chrono::duration_cast<milliseconds>(expected_end - steady_clock::now()), milliseconds{0});
    server.send({{"event", "busy"}, {"ms", left.count()}, {"note", note}});
  }
  void not_busy() override { server.send({{"event", "not_busy"}}); }
  [[nodiscard]] device::StopReason stop_requested() const override { return last_stop = server.stop_requested(); }
  void frame(device::Frame frame) override { server.send_frame(frame); }
  void changed(device::Values values, std::uint64_t settings_sequence) override {
    server.send({{"event", "changed"}, {"values", device::to_json(values)}, {"sequence", settings_sequence}});
  }
  void schema_changed() override { server.send({{"event", "schema_changed"}}); }

  // What the running call's stop_requested() answered last.
  mutable device::StopReason last_stop = device::StopReason::none;

private:
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): it borrows what outlives it
  Server &server;
};

class ForwardedHost final : public device::Host {
public:
  ForwardedHost(Server &server, device::Level level, std::filesystem::path directory)
      : server(server), level(level), directory(std::move(directory)) {}

  // ponytail: a line logged while no call runs reaches the server with the next one
  void log(device::Level severity, std::string message) override {
    server.send({{"event", "log"}, {"level", static_cast<int>(severity)}, {"message", message}});
  }
  [[nodiscard]] device::Level log_level() const override { return level; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return directory; }

private:
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): it borrows what outlives it
  Server &server;
  device::Level level;
  std::filesystem::path directory;
};

// A request that does not decode is the server's mistake; what the device throws later is its own.
template <class Decode> auto decoded(Decode const &decode) {
  try {
    return decode();
  } catch(json::exception const &) {
    throw Malformed{"a malformed request"};
  }
}

template <class Value> Value field(json const &request, char const *key) {
  return decoded([&] { return request.at(key).get<Value>(); });
}

json device_call(device::Device &device, json const &request, Relay &relay) {
  auto const call = field<std::string>(request, "call");
  auto const failed = [](device::Error const &error) { return json{{"error", device::to_json(error)}}; };
  if(call == "schema") {
    return {{"result", device::to_json(device.schema())}};
  }
  if(call == "read") {
    auto const ids = field<std::vector<device::Id>>(request, "ids");
    auto const values = device.read(std::span<device::Id const>{ids}, relay);
    return values.has_value() ? json{{"result", device::to_json(*values)}} : failed(values.error());
  }
  if(call == "write") {
    auto const parameters = device.schema().parameters;
    device::Values changes;
    for(auto const &entry : field<json>(request, "changes")) {
      auto value = decoded([&] { return device::values_from_json(json{{entry.at(0).get<std::string>(), entry.at(1)}}, parameters); });
      if(!value.has_value()) {
        return failed(value.error());
      }
      changes.push_back(std::move(value->front()));
    }
    auto const report = device.write(changes, relay);
    if(!report.has_value()) {
      return failed(report.error());
    }
    return {{"result", host::report_to_json(*report)}};
  }
  if(call == "run") {
    auto const action = field<std::string>(request, "action");
    auto const schema = device.schema();
    auto const found = std::ranges::find(schema.actions, action, &device::Action::id);
    auto const given = field<json>(request, "arguments");
    auto const arguments =
        decoded([&] { return device::values_from_json(given, found == schema.actions.end() ? std::vector<device::Parameter>{} : found->arguments); });
    if(!arguments.has_value()) {
      return failed(arguments.error());
    }
    auto const results = device.run(action, *arguments, relay);
    return results.has_value() ? json{{"result", device::to_json(*results)}} : failed(results.error());
  }
  if(call == "acquire") {
    relay.last_stop = device::StopReason::none;
    auto const done = device.acquire(relay);
    return done.has_value() ? json{{"result", {{"stop", static_cast<int>(relay.last_stop)}}}} : failed(done.error());
  }
  throw Malformed{"an unknown call"};
}

json failure(device::Code code, std::string message) {
  return {{"error", device::to_json(device::Error{.code = code, .message = std::move(message), .id = ""})}};
}

// The module of this process, and the device once it is open.
class HostedPlugin {
public:
  HostedPlugin(Server &server, std::filesystem::path module, std::string name)
      : server(server), module(std::move(module)), name(std::move(name)), relay(server) {}
  HostedPlugin(HostedPlugin const &) = delete;
  HostedPlugin &operator=(HostedPlugin const &) = delete;
  HostedPlugin(HostedPlugin &&) = delete;
  HostedPlugin &operator=(HostedPlugin &&) = delete;

  // also on the way out by an exception
  ~HostedPlugin() {
    try {
      close();
    } catch(...) { // NOLINT(bugprone-empty-catch): the process ends, and nobody is left to tell
    }
  }

  // Why the module is not the plugin asked for, or nothing; a loaded one stays.
  std::optional<json> load() {
    if(library != nullptr) {
      return std::nullopt;
    }
    auto loaded = device::PluginLibrary::load(module);
    if(!loaded.has_value()) {
      return json{{"error", device::to_json(loaded.error())}};
    }
    library = std::move(*loaded);
    if(library->driver().name() != name) {
      return failure(device::Code::unsupported, module.string() + " is the plugin " + std::string{library->driver().name()} + ", not " + name);
    }
    return std::nullopt;
  }

  // What a call other than close answers; a failed one leaves no session behind.
  json answer(std::string const &call, json const &request) {
    json reply;
    try {
      if(call == "discover") {
        auto const context = decoded([&] { return host::context_from_json(request.at("context")); });
        reply = {{"result", host::found_to_json(library->driver().discover(context))}};
      } else if(call == "open" && device == nullptr) {
        reply = open(request);
      } else if(device != nullptr) {
        reply = device_call(*device, request, relay);
      } else {
        throw Malformed{"a call without a device"};
      }
    } catch(Malformed const &) {
      throw;
    } catch(std::exception const &e) {
      reply = failure(device::Code::device_error, e.what());
    } catch(...) {
      reply = failure(device::Code::device_error, "the device threw an exception");
    }
    if(device == nullptr) {
      close(); // a failed open may have left a session that is still ending
    }
    return reply;
  }

  // The driver's sessions must have ended first: the end of the process ends the threads that do it.
  void close() {
    device.reset();
    if(!std::exchange(opened, false)) {
      return;
    }
    server.send({{"event", "releasing"}});
    if(!library->driver().wait_until_released(host::release_patience)) {
      forwarded->log(device::Level::warning, "the device's session did not end in time");
    }
  }

private:
  json open(json const &request) {
    auto const level = decoded([&] { return host::enum_from(request.at("log_level"), device::Level::error); });
    forwarded = std::make_unique<ForwardedHost>(server, level, field<std::string>(request, "data_directory"));
    auto const address = field<std::string>(request, "address");
    opened = true;
    auto result = library->driver().open(address, *forwarded, relay);
    if(!result.has_value()) {
      return {{"error", device::to_json(result.error())}};
    }
    device = std::move(*result);
    return {{"result", json::object()}};
  }

  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): it borrows what outlives it
  Server &server;
  std::filesystem::path module;
  std::string name;
  // in the order of their lifetimes
  std::shared_ptr<device::PluginLibrary> library;
  std::unique_ptr<ForwardedHost> forwarded;
  std::unique_ptr<device::Device> device;
  Relay relay;
  bool opened = false; // the driver may still hold a session
};

void serve(Server &server, std::filesystem::path const &module, std::string const &name) {
  HostedPlugin plugin{server, module, name};
  while(auto const request = server.request()) {
    auto const call = request->at("call").get<std::string>();
    if(call == "close") {
      plugin.close();
      server.send({{"result", json::object()}});
      return;
    }
    if(auto const refused = plugin.load(); refused.has_value()) {
      server.send(*refused);
      return;
    }
    server.send(plugin.answer(call, *request));
  }
}

} // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): std::println to stderr in the handler is all that can throw there
int main(int argc, char **argv) {
#ifdef _WIN32
  // a crash in the plugin ends the process: no dialog may hold it open
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
  if(argc != 4) {
    std::println(stderr, "rfb-plugin-host is started by rfb: <module> <name> <channel>");
    return 2;
  }
  try {
    auto channel = transport::Channel::inherited(argv[3]);
    if(!channel.has_value()) {
      std::println(stderr, "rfb-plugin-host: {}", channel.error().message);
      return 2;
    }
    host::Wire wire{std::move(*channel)};
    Server server{wire};
    serve(server, argv[1], argv[2]);
    return 0;
  } catch(std::exception const &e) {
    std::println(stderr, "rfb-plugin-host: {}", e.what());
    return 1;
  }
}
