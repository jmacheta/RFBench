// The server's side of the process host: one call at a time from the caller's thread, the host's progress and frames
// passed on to the caller while it waits, and the stop request pushed to the host when it changes.

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

#include "rfbench/device/json.hpp"
#include "rfbench/host/hosted.hpp"
#include "wire.hpp"

namespace rfbench::host {
namespace {

using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr milliseconds poll_step{10};
constexpr milliseconds send_patience{5000};
constexpr milliseconds stop_grace{3000}; // a call asked to close returns within this, else the host is killed
constexpr milliseconds close_patience{3000};
constexpr milliseconds exit_grace{1000};
// Beyond the host's own wait for the sessions its driver closed.
constexpr auto releasing_patience = release_patience + milliseconds{5000};
constexpr milliseconds schema_patience{10000}; // schema() does no device I/O
constexpr milliseconds discover_margin{500};
constexpr auto no_limit = steady_clock::time_point::max();

// The Progress of a call nothing watches.
class Unwatched final : public device::Progress {
public:
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] device::StopReason stop_requested() const override { return device::StopReason::none; }
};

device::Error error_from_json(json const &object) {
  std::string const name = object.at("code").get<std::string>();
  device::Error error{.code = device::Code::device_error, .message = object.at("message").get<std::string>(), .id = object.value("target", "")};
  for(auto const code : {device::Code::invalid_argument, device::Code::unsupported, device::Code::busy, device::Code::timeout,
                         device::Code::cancelled, device::Code::device_error, device::Code::disconnected, device::Code::io_error}) {
    if(device::enum_name(code) == name) {
      error.code = code;
    }
  }
  return error;
}

template <class T> T value_or_throw(device::Result<T> result) {
  if(!result.has_value()) {
    throw std::runtime_error(result.error().message);
  }
  return std::move(*result);
}

// One host process and the channel to it.
class Process {
public:
  static device::Result<std::unique_ptr<Process>> start(std::string const &name, std::filesystem::path const &module,
                                                        std::filesystem::path const &program) {
    auto spawned = transport::ChildProcess::start_with_channel(program, {module.string(), name});
    if(!spawned.has_value()) {
      return std::unexpected(device::Error{.code = device::Code::io_error, .message = spawned.error().message, .id = ""});
    }
    return std::make_unique<Process>(name, std::move(*spawned));
  }

  Process(std::string name, transport::Spawned spawned)
      : name(std::move(name)), child(std::move(spawned.process)), wire(std::in_place, std::move(spawned.channel)) {}

  Process(Process const &) = delete;
  Process &operator=(Process const &) = delete;
  Process(Process &&) = delete;
  Process &operator=(Process &&) = delete;

  // The host ends on the closed channel; one that does not is stopped. The sessions its driver closed have ended by then:
  // the host answers a close and a failed open only after them.
  ~Process() {
    wire.reset();
    for(auto waited = milliseconds{0}; waited < exit_grace && child.is_running(); waited += poll_step) {
      std::this_thread::sleep_for(poll_step);
    }
    child.stop(exit_grace);
  }

  [[nodiscard]] bool alive() const { return wire.has_value(); }

  // One request and its result. `limit`: when a host that has not answered is killed.
  device::Result<json> call(json request, device::Progress &progress, device::Sink *sink, device::Host *host,
                            steady_clock::time_point limit = no_limit) {
    if(!wire.has_value()) {
      return std::unexpected(lost());
    }
    auto stop = progress.stop_requested();
    request["stop"] = static_cast<int>(stop);
    if(!wire->send_json(request, send_patience)) {
      return std::unexpected(end("does not take requests"));
    }
    auto close_deadline = no_limit;
    releasing = false;
    bool waits_for_release = false;
    while(true) {
      auto const message = wire->receive(poll_step); // NOLINT(bugprone-unchecked-optional-access): end() alone resets it, and returns
      if(!message.has_value()) {
        return std::unexpected(end("ended unexpectedly"));
      }
      if(message->has_value()) {
        try {
          if(auto result = take(**message, progress, sink, host); result.has_value()) {
            return std::move(*result);
          }
        } catch(std::exception const &e) {
          return std::unexpected(end(std::string{"sent a malformed message: "} + e.what()));
        }
      }
      if(auto const now = progress.stop_requested(); now != stop) {
        stop = now;
        std::ignore = wire->send_json({{"stop", static_cast<int>(stop)}}, send_patience); // NOLINT(bugprone-unchecked-optional-access): as above
      }
      // the call has returned, and the host waits for a session to end: that wait has a limit of its own
      if(releasing && !waits_for_release) {
        waits_for_release = true;
        limit = steady_clock::now() + releasing_patience;
        close_deadline = no_limit;
      }
      if(stop == device::StopReason::close && close_deadline == no_limit && !waits_for_release) {
        close_deadline = steady_clock::now() + stop_grace;
      }
      if(steady_clock::now() >= std::min(limit, close_deadline)) {
        std::ignore = end("did not answer and was stopped");
        return std::unexpected(device::Error{.code = stop == device::StopReason::close ? device::Code::cancelled : device::Code::timeout,
                                             .message = "the " + name + " plugin host did not answer and was stopped",
                                             .id = ""});
      }
    }
  }

private:
  // nullopt: the message was an event.
  std::optional<device::Result<json>> take(Message const &message, device::Progress &progress, device::Sink *sink, device::Host *host) {
    if(message.is_frame) {
      auto decoded = value_or_throw(device::decode_frame(message.payload));
      if(sink != nullptr) {
        sink->frame(std::move(decoded.second));
      }
      return std::nullopt;
    }
    auto parsed = parse(message.payload);
    if(!parsed.has_value()) {
      throw std::runtime_error(parsed.error());
    }
    json &body = *parsed;
    if(auto const error = body.find("error"); error != body.end()) {
      return std::unexpected(error_from_json(*error));
    }
    if(auto const result = body.find("result"); result != body.end()) {
      return std::move(*result);
    }
    std::string const event = body.at("event").get<std::string>();
    if(event == "report") {
      auto const fraction = value_or_throw(device::value_from_json(body.at("fraction"), device::Type::real));
      progress.report(std::get<double>(fraction), body.at("note").get<std::string>());
    } else if(event == "busy") {
      auto const left = body.at("ms").get<std::int64_t>();
      constexpr std::int64_t year_ms = 366LL * 24 * 3600 * 1000;
      progress.busy_until(left < 0 || left > year_ms ? steady_clock::time_point::max() : steady_clock::now() + milliseconds{left},
                          body.at("note").get<std::string>());
    } else if(event == "releasing") {
      releasing = true;
    } else if(event == "not_busy") {
      progress.not_busy();
    } else if(event == "log") {
      auto const level = std::clamp(body.at("level").get<int>(), 0, static_cast<int>(device::Level::error));
      if(host != nullptr) {
        host->log(static_cast<device::Level>(level), body.at("message").get<std::string>());
      }
    } else if(event == "changed" && sink != nullptr) {
      sink->changed(value_or_throw(device::values_from_json(body.at("values"), parameters)), body.at("sequence").get<std::uint64_t>());
    } else if(event == "schema_changed" && sink != nullptr) {
      sink->schema_changed();
    } else {
      throw std::runtime_error("an unknown event");
    }
    return std::nullopt;
  }

  // Gives the host up: it is stopped, and every later call fails.
  device::Error end(std::string const &why) {
    reason = "the " + name + " plugin host " + why;
    wire.reset();
    child.stop(exit_grace);
    return lost();
  }

  [[nodiscard]] device::Error lost() const { return device::Error{.code = device::Code::disconnected, .message = reason, .id = ""}; }

  std::string name;
  std::string reason;
  bool releasing = false; // the host said so during the running call
  transport::ChildProcess child;
  std::optional<Wire> wire;

public:
  std::vector<device::Parameter> parameters; // of the device's last schema: the types of the values it sends
};

class HostedDevice final : public device::Device {
public:
  HostedDevice(std::unique_ptr<Process> process, device::Host &host) : process(std::move(process)), host(host) {}

  HostedDevice(HostedDevice const &) = delete;
  HostedDevice &operator=(HostedDevice const &) = delete;
  HostedDevice(HostedDevice &&) = delete;
  HostedDevice &operator=(HostedDevice &&) = delete;

  ~HostedDevice() override {
    if(!process->alive()) {
      return;
    }
    try {
      Unwatched progress;
      std::ignore = process->call({{"call", "close"}}, progress, nullptr, &host, steady_clock::now() + close_patience);
    } catch(...) { // NOLINT(bugprone-empty-catch): the close of a device must not throw
    }
  }

  // Throws when the host is gone; the runner makes a device_error of it.
  device::Schema schema() override {
    Unwatched progress;
    auto const result = value_or_throw(process->call({{"call", "schema"}}, progress, nullptr, &host, steady_clock::now() + schema_patience));
    auto decoded = value_or_throw(device::schema_from_json(result));
    process->parameters = decoded.parameters;
    actions = decoded.actions;
    return decoded;
  }

  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override {
    json request{{"call", "read"}, {"ids", std::vector<device::Id>(ids.begin(), ids.end())}};
    auto const result = process->call(std::move(request), progress, nullptr, &host);
    if(!result.has_value()) {
      return std::unexpected(result.error());
    }
    return device::values_from_json(*result, process->parameters);
  }

  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override {
    json list = json::array();
    for(auto const &[id, value] : changes) {
      list.push_back(json::array({id, device::to_json(value)}));
    }
    auto const result = process->call({{"call", "write"}, {"changes", std::move(list)}}, progress, nullptr, &host);
    if(!result.has_value()) {
      return std::unexpected(result.error());
    }
    try {
      device::WriteReport report;
      report.settings_sequence = result->at("sequence").get<std::uint64_t>();
      report.schema_changed = result->at("schema_changed").get<bool>();
      if(report.schema_changed) {
        std::ignore = schema(); // the types of the values below
      }
      for(auto const &entry : result->at("results")) {
        auto const id = entry.at("id").get<std::string>();
        auto values = value_or_throw(device::values_from_json(json{{id, entry.at("value")}}, process->parameters));
        report.results.push_back({.id = id,
                                  .outcome = static_cast<device::Outcome>(std::clamp(entry.at("outcome").get<int>(), 0, 2)),
                                  .value = std::move(values.front().second),
                                  .message = entry.at("message").get<std::string>()});
      }
      report.changed = value_or_throw(device::values_from_json(result->at("changed"), process->parameters));
      return report;
    } catch(std::exception const &e) {
      return std::unexpected(
          device::Error{.code = device::Code::io_error, .message = std::string{"a malformed write result: "} + e.what(), .id = ""});
    }
  }

  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override {
    auto const result = process->call({{"call", "run"}, {"action", action}, {"arguments", device::to_json(arguments)}}, progress, nullptr, &host);
    if(!result.has_value()) {
      return std::unexpected(result.error());
    }
    auto const found = std::ranges::find(actions, action, &device::Action::id);
    return device::values_from_json(*result, found == actions.end() ? std::vector<device::Parameter>{} : found->results);
  }

  device::Result<void> acquire(device::Sink &sink) override {
    auto result = process->call({{"call", "acquire"}}, sink, &sink, &host);
    // The plugin returned on pause, and the stop is idle by now: it has to see idle to stop what it runs.
    if(result.has_value() && result->value("stop", 0) == static_cast<int>(device::StopReason::pause) &&
       sink.stop_requested() == device::StopReason::idle) {
      result = process->call({{"call", "acquire"}}, sink, &sink, &host);
    }
    if(!result.has_value()) {
      return std::unexpected(result.error());
    }
    return {};
  }

private:
  std::unique_ptr<Process> process;
  device::Host &host;
  std::vector<device::Action> actions;
};

json describe(device::DiscoveryContext const &context) {
  json serial_ports = json::array();
  for(auto const &port : context.serial_ports) {
    serial_ports.push_back({{"path", port.path},
                            {"vendor", port.vendor_id},
                            {"product_id", port.product_id},
                            {"serial", port.serial},
                            {"product", port.product},
                            {"manufacturer", port.manufacturer}});
  }
  json usb = json::array();
  for(auto const &item : context.usb) {
    usb.push_back({{"vendor", item.vendor_id},
                   {"product_id", item.product_id},
                   {"serial", item.serial},
                   {"product", item.product},
                   {"manufacturer", item.manufacturer}});
  }
  auto const left = std::chrono::duration_cast<milliseconds>(context.deadline - steady_clock::now());
  return json{{"serial_ports", std::move(serial_ports)},
              {"usb", std::move(usb)},
              {"configured", context.configured},
              {"open", context.open},
              {"ms", left.count()}};
}

} // namespace

// A host that cannot be started or does not answer leaves its devices unlisted: the error is thrown, as by a driver.
std::vector<device::Found> HostedDriver::discover(device::DiscoveryContext const &context) {
  auto const process = value_or_throw(Process::start(driver_name, module, program));
  Unwatched progress;
  auto const result = value_or_throw(process->call({{"call", "discover"}, {"context", describe(context)}}, progress, nullptr, nullptr,
                                                   std::max(context.deadline, steady_clock::now()) + discover_margin));
  std::vector<device::Found> found;
  for(auto const &item : result) {
    found.push_back({.address = item.at("address").get<std::string>(),
                     .label = item.at("label").get<std::string>(),
                     .serial = item.at("serial").get<std::string>(),
                     .in_use = item.at("in_use").get<bool>(),
                     .role = item.value("role", "")});
  }
  return found;
}

device::Result<std::unique_ptr<device::Device>> HostedDriver::open(std::string_view address, device::Host &host, device::Progress &progress) {
  auto process = Process::start(driver_name, module, program);
  if(!process.has_value()) {
    return std::unexpected(process.error());
  }
  json request{
      {"call", "open"}, {"address", address}, {"log_level", static_cast<int>(host.log_level())}, {"data_directory", host.data_directory().string()}};
  auto const opened = (*process)->call(std::move(request), progress, nullptr, &host);
  if(!opened.has_value()) {
    return std::unexpected(opened.error());
  }
  return std::unique_ptr<device::Device>{std::make_unique<HostedDevice>(std::move(*process), host)};
}

} // namespace rfbench::host
