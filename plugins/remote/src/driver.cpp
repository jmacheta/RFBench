// The driver: the address, discovery over the servers the user named, and open.

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <map>
#include <thread>
#include <tuple>
#include <utility>

#include "remote_internal.hpp"
#include "rfbench/plugins/remote/remote.hpp"

namespace rfbench::plugins::remote {
namespace {

using device::Found;
using nlohmann::json;

constexpr std::size_t max_found = 256;
constexpr std::string_view prefix = "remote:";

device::Error invalid(std::string message) {
  return device::Error{.code = device::Code::invalid_argument, .message = std::move(message), .id = ""};
}

// The percent-encoding that lets an address carry another one.
std::string encode_option(std::string_view text) {
  std::string out;
  for (char const character : text) {
    if (character == '%') {
      out += "%25";
    } else if (character == '?') {
      out += "%3F";
    } else if (character == '&') {
      out += "%26";
    } else if (character == '=') {
      out += "%3D";
    } else {
      out += character;
    }
  }
  return out;
}

// The server and the address there of a `remote:` address.
device::Result<std::pair<ServerAddress, std::string>> split(std::string_view address) {
  auto const parsed = device::parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  auto const inner = parsed->options.find("inner");
  if (parsed->plugin != "remote" || inner == parsed->options.end() || parsed->options.size() != 1) {
    return std::unexpected(invalid("a remote address is remote:<host>[:<port>]?inner=<address there>: " + std::string(address)));
  }
  auto server = parse_server(parsed->locator);
  if (!server.has_value()) {
    return std::unexpected(server.error());
  }
  return std::pair{std::move(*server), inner->second};
}

// The progress of a discovery request: it closes at the deadline.
class Deadline final : public device::Progress {
public:
  explicit Deadline(SteadyTime end) : end(end) {}
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(SteadyTime /*expected_end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] device::StopReason stop_requested() const override {
    return std::chrono::steady_clock::now() >= end ? device::StopReason::close : device::StopReason::none;
  }

private:
  SteadyTime end;
};

// What one server's discovery lists; `wanted` keeps only the addresses configured here, mapping the address there to the
// one written here; empty `wanted`: every device.
std::vector<Found> ask(ServerAddress const &server, std::map<std::string, std::string> const &wanted, SteadyTime deadline) {
  Deadline progress{deadline};
  auto session = Session::connect(server, deadline, progress, nullptr);
  auto const answer = session.has_value()
                          ? (*session)->request("devices.discover", json::object(), progress, std::chrono::seconds{30})
                          : device::Result<json>{std::unexpected(session.error())};
  if (!answer.has_value()) {
    // the plugin has no log channel outside an open device
    std::cerr << "remote: discovery of " + server.spec + " failed: " + answer.error().message + "\n";
    return {};
  }
  std::vector<Found> found;
  auto const devices = answer->find("devices");
  if (devices == answer->end() || !devices->is_array()) {
    return found;
  }
  auto const text = [](json const &entry, char const *name) {
    auto const value = entry.find(name);
    return value != entry.end() && value->is_string() ? value->get<std::string>() : std::string{};
  };
  for (auto const &entry : *devices) {
    if (!entry.is_object() || found.size() == max_found) {
      continue;
    }
    std::string const inner = text(entry, "address");
    if (inner.empty() || inner.starts_with(prefix)) { // no chains and no loops
      continue;
    }
    std::string address;
    if (wanted.empty()) {
      address = std::string(prefix) + server.spec + "?inner=" + encode_option(inner);
    } else if (auto const configured = wanted.find(inner); configured != wanted.end()) {
      address = configured->second;
    } else {
      continue;
    }
    std::string const serial = text(entry, "serial");
    auto const in_use = entry.find("in_use");
    // the server is part of the serial: two servers may each hold a device of the same serial
    found.push_back(Found{.address = std::move(address),
                          .label = text(entry, "label"),
                          .serial = serial.empty() ? std::string{} : server.spec + "-" + serial,
                          .in_use = in_use != entry.end() && *in_use == true});
  }
  return found;
}

} // namespace

device::Result<ServerAddress> parse_server(std::string_view text) {
  ServerAddress server{.spec = std::string(text), .host = std::string(text)};
  auto const bracket = text.starts_with('[') ? text.find(']') : std::string_view::npos;
  auto const colon = text.rfind(':');
  bool const has_port = colon != std::string_view::npos && (bracket == std::string_view::npos || colon > bracket);
  if (has_port) {
    server.host = std::string(text.substr(0, colon));
    std::string_view const digits = text.substr(colon + 1);
    auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), server.port);
    if (error != std::errc{} || end != digits.data() + digits.size() || server.port == 0) {
      return std::unexpected(invalid("not a port: " + std::string(text)));
    }
  }
  bool const bracketed = server.host.size() > 2 && server.host.front() == '[' && server.host.back() == ']';
  if (server.host.empty() || (!bracketed && server.host.find_first_of(":[]") != std::string::npos) ||
      server.host.find_first_of("/?&= \r\n") != std::string::npos) {
    return std::unexpected(invalid("a server is <host>[:<port>], an IPv6 address in brackets: " + std::string(text)));
  }
  return server;
}

std::vector<Found> RemoteDriver::discover(device::DiscoveryContext const &context) {
  if (std::chrono::steady_clock::now() >= context.deadline) {
    return {};
  }
  // the servers to ask, each with the addresses configured for it; a server of RFBENCH_REMOTES lists everything
  std::map<std::string, std::pair<ServerAddress, std::map<std::string, std::string>>> servers;
  for (std::string const &address : context.configured) {
    if (auto const parts = split(address); parts.has_value()) {
      auto &server = servers[parts->first.spec];
      server.first = parts->first;
      server.second.emplace(parts->second, address);
    }
  }
  char const *const variable = std::getenv("RFBENCH_REMOTES"); // NOLINT(concurrency-mt-unsafe): nothing here sets it
  std::string_view list = variable == nullptr ? std::string_view{} : std::string_view{variable};
  while (!list.empty()) {
    auto const comma = list.find(',');
    std::string_view const item = list.substr(0, comma);
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    if (auto const server = parse_server(item); server.has_value()) {
      servers[server->spec] = {*server, {}};
    }
  }
  if (servers.empty()) {
    return {};
  }
  {
    // A server that asks itself, or two that ask each other, would go round for ever: a round that starts while one is
    // asking answers with the last result.
    std::scoped_lock const lock{mutex};
    if (asking) {
      return last;
    }
    asking = true;
  }
  std::vector<std::vector<Found>> answers(servers.size());
  {
    std::vector<std::jthread> threads;
    threads.reserve(servers.size());
    std::size_t index = 0;
    for (auto const &[spec, server] : servers) {
      threads.emplace_back([&answer = answers[index++], &server, deadline = context.deadline] {
        try {
          answer = ask(server.first, server.second, deadline);
        } catch (...) { // NOLINT(bugprone-empty-catch): a server that cannot be asked lists nothing
        }
      });
    }
  }
  std::vector<Found> found;
  for (auto &answer : answers) {
    for (auto &item : answer) {
      item.in_use = item.in_use || std::ranges::find(context.open, item.address) != context.open.end();
      found.push_back(std::move(item));
    }
  }
  std::scoped_lock const lock{mutex};
  asking = false;
  last = found;
  return found;
}

device::Result<std::unique_ptr<device::Device>> RemoteDriver::open(std::string_view address, device::Host &host,
                                                                   device::Progress &progress) {
  auto const parts = split(address);
  if (!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  return open_remote(parts->first, parts->second, host, progress);
}

} // namespace rfbench::plugins::remote
