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

#include "rfbench/device/json.hpp"
#include "rfbench/device/plugin.hpp"
#include "wire.hpp"

namespace {

using namespace rfbench;
using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

struct Malformed : std::runtime_error {
  using std::runtime_error::runtime_error;
};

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
    std::ignore = wire.send('J', text, milliseconds::max());
  }

  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): it borrows what outlives it
  host::Wire &wire;

private:
  static json parse(host::Message const &message) {
    auto body = host::parse(message.payload);
    if(message.is_frame || !body.has_value()) {
      throw Malformed{"a malformed request"};
    }
    return std::move(*body);
  }

  static device::StopReason stop_of(json const &body) {
    auto const value = body.at("stop").get<int>();
    if(value < 0 || value > static_cast<int>(device::StopReason::close)) {
      throw Malformed{"an unknown stop reason"};
    }
    return static_cast<device::StopReason>(value);
  }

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
  void frame(device::Frame frame) override {
    auto const message = device::encode_frame(frame, "");
    if(message.size() > host::max_message_bytes) {
      server.send({{"event", "log"},
                   {"level", static_cast<int>(device::Level::warning)},
                   {"message", "a frame of " + frame.stream + " is beyond the message limit"}});
      return;
    }
    std::ignore = server.wire.send('F', message, milliseconds::max());
  }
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

device::DiscoveryContext context_from_json(json const &from) {
  device::DiscoveryContext context;
  for(auto const &port : from.at("serial_ports")) {
    context.serial_ports.push_back({.path = port.at("path").get<std::string>(),
                                    .vendor_id = port.at("vendor").get<std::uint16_t>(),
                                    .product_id = port.at("product_id").get<std::uint16_t>(),
                                    .serial = port.at("serial").get<std::string>(),
                                    .product = port.at("product").get<std::string>(),
                                    .manufacturer = port.at("manufacturer").get<std::string>()});
  }
  for(auto const &item : from.at("usb")) {
    context.usb.push_back({.vendor_id = item.at("vendor").get<std::uint16_t>(),
                           .product_id = item.at("product_id").get<std::uint16_t>(),
                           .serial = item.at("serial").get<std::string>(),
                           .product = item.at("product").get<std::string>(),
                           .manufacturer = item.at("manufacturer").get<std::string>()});
  }
  context.configured = from.at("configured").get<std::vector<std::string>>();
  context.open = from.at("open").get<std::vector<std::string>>();
  context.deadline = steady_clock::now() + milliseconds{from.at("ms").get<std::int64_t>()};
  return context;
}

json found_to_json(std::vector<device::Found> const &found) {
  json list = json::array();
  for(auto const &item : found) {
    list.push_back({{"address", item.address}, {"label", item.label}, {"serial", item.serial}, {"in_use", item.in_use}, {"role", item.role}});
  }
  return list;
}

json device_call(device::Device &device, json const &request, Relay &relay) {
  auto const call = request.at("call").get<std::string>();
  auto const failed = [](device::Error const &error) { return json{{"error", device::to_json(error)}}; };
  if(call == "schema") {
    return {{"result", device::to_json(device.schema())}};
  }
  if(call == "read") {
    auto const ids = request.at("ids").get<std::vector<device::Id>>();
    auto const values = device.read(std::span<device::Id const>{ids}, relay);
    return values.has_value() ? json{{"result", device::to_json(*values)}} : failed(values.error());
  }
  if(call == "write") {
    auto const parameters = device.schema().parameters;
    device::Values changes;
    for(auto const &entry : request.at("changes")) {
      auto const id = entry.at(0).get<std::string>();
      auto decoded = device::values_from_json(json{{id, entry.at(1)}}, parameters);
      if(!decoded.has_value()) {
        return failed(decoded.error());
      }
      changes.push_back(std::move(decoded->front()));
    }
    auto const report = device.write(changes, relay);
    if(!report.has_value()) {
      return failed(report.error());
    }
    json results = json::array();
    for(auto const &result : report->results) {
      results.push_back(
          {{"id", result.id}, {"outcome", static_cast<int>(result.outcome)}, {"value", device::to_json(result.value)}, {"message", result.message}});
    }
    return {{"result",
             {{"results", std::move(results)},
              {"changed", device::to_json(report->changed)},
              {"sequence", report->settings_sequence},
              {"schema_changed", report->schema_changed}}}};
  }
  if(call == "run") {
    auto const action = request.at("action").get<std::string>();
    auto const schema = device.schema();
    auto const found = std::ranges::find(schema.actions, action, &device::Action::id);
    auto const arguments =
        device::values_from_json(request.at("arguments"), found == schema.actions.end() ? std::vector<device::Parameter>{} : found->arguments);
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

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one loop over the calls, in the order they arrive
void serve(Server &server, std::filesystem::path const &module, std::string const &name) {
  std::shared_ptr<device::PluginLibrary> library;
  std::unique_ptr<ForwardedHost> forwarded;
  std::unique_ptr<device::Device> device;
  Relay relay{server};
  bool opened = false; // the driver may still hold a session
  // The driver's sessions must have ended first: the end of the process ends the threads that do it.
  auto const close = [&] {
    device.reset();
    if(!std::exchange(opened, false)) {
      return;
    }
    server.send({{"event", "releasing"}});
    if(!library->driver().wait_until_released(host::release_patience)) {
      forwarded->log(device::Level::warning, "the device's session did not end in time");
    }
  };
  while(auto const request = server.request()) {
    auto const call = request->at("call").get<std::string>();
    if(call == "close") {
      close();
      server.send({{"result", json::object()}});
      return;
    }
    json reply;
    try {
      if(library == nullptr) {
        auto loaded = device::PluginLibrary::load(module);
        if(!loaded.has_value()) {
          server.send({{"error", device::to_json(loaded.error())}});
          return;
        }
        library = std::move(*loaded);
        if(library->driver().name() != name) {
          server.send({{"error", device::to_json(device::Error{.code = device::Code::unsupported,
                                                               .message = module.string() + " is the plugin " +
                                                                          std::string{library->driver().name()} + ", not " + name,
                                                               .id = ""})}});
          return;
        }
      }
      if(call == "discover") {
        reply = {{"result", found_to_json(library->driver().discover(context_from_json(request->at("context"))))}};
      } else if(call == "open" && device == nullptr) {
        forwarded = std::make_unique<ForwardedHost>(server, static_cast<device::Level>(std::clamp(request->at("log_level").get<int>(), 0, 4)),
                                                    request->at("data_directory").get<std::string>());
        opened = true;
        auto result = library->driver().open(request->at("address").get<std::string>(), *forwarded, relay);
        if(result.has_value()) {
          device = std::move(*result);
          reply = {{"result", json::object()}};
        } else {
          reply = {{"error", device::to_json(result.error())}};
        }
      } else if(device != nullptr) {
        reply = device_call(*device, *request, relay);
      } else {
        throw Malformed{"a call without a device"};
      }
    } catch(Malformed const &) {
      throw;
    } catch(json::exception const &) {
      throw;
    } catch(std::exception const &e) {
      reply = {{"error", device::to_json(device::Error{.code = device::Code::device_error, .message = e.what(), .id = ""})}};
    } catch(...) {
      reply = {{"error", device::to_json(device::Error{.code = device::Code::device_error, .message = "the device threw an exception", .id = ""})}};
    }
    if(device == nullptr) {
      close(); // a failed open may have left a session that is still ending
    }
    server.send(reply);
  }
  close(); // the server went away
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
