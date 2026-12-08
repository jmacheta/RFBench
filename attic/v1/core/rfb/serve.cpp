// rfb serve: the API server, with the engine file that local clients find it by, until Ctrl-C or SIGTERM.
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>

#include <arpa/inet.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "commands.hpp"
#include "rfbench/installation.hpp"
#include "rfbench/security.hpp"
#include "rfbench/server.hpp"

namespace {

using namespace std::chrono_literals;

constexpr std::chrono::milliseconds signal_poll = 50ms; // how often serve looks for Ctrl-C and SIGTERM

std::atomic<bool> stopping = false; // set by SIGINT and SIGTERM
static_assert(std::atomic<bool>::is_always_lock_free, "a signal handler may only touch a lock-free atomic");

/**
 * Finds a directory of the user from an XDG variable.
 *
 * @param variable the XDG variable
 * @param below the directory under HOME when the variable is unset or not absolute
 *
 * @return <variable>/rfbench or $HOME/<below>/rfbench; nothing without either
 */
[[nodiscard]] std::optional<std::filesystem::path> user_directory(char const *variable, char const *below) {
  for(auto const &[name, under] : {std::pair{variable, ""}, std::pair{"HOME", below}}) {
    char const *const value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): read before any thread starts
    if(value != nullptr && std::filesystem::path{value}.is_absolute()) {
      return std::filesystem::path{value} / under / "rfbench";
    }
  }
  return std::nullopt;
}

/**
 * Reports a command line error.
 *
 * @param message what is wrong
 *
 * @return the exit code 2
 */
int usage_error(std::string_view message) {
  std::println(stderr, "rfb serve: {}", message);
  return 2;
}

} // namespace

std::optional<std::filesystem::path> engine_directory() { return user_directory("XDG_RUNTIME_DIR", ".cache"); }

std::optional<std::filesystem::path> config_directory() { return user_directory("XDG_CONFIG_HOME", ".config"); }

int serve_command(std::span<std::string_view const> args) {
  rfbench::ServerOptions options;
  bool secure = false;
  for(std::size_t i = 0; i < args.size(); ++i) {
    std::string_view const arg = args[i];
    if(arg == "--tls" || arg == "--remote-outputs") {
      (arg == "--tls" ? secure : options.remote_outputs) = true;
      continue;
    }
    if((arg != "--port" && arg != "--listen" && arg != "--max-output-dbm") || i + 1 == args.size()) {
      return usage_error(arg.starts_with("--") ? std::format("{} needs a value or is unknown", arg) : std::format("unexpected argument '{}'", arg));
    }
    std::string_view const value = args[++i];
    if(arg == "--listen") {
      options.address = value;
      if(std::array<unsigned char, 16> bytes{};
         inet_pton(AF_INET, options.address.c_str(), bytes.data()) != 1 && inet_pton(AF_INET6, options.address.c_str(), bytes.data()) != 1) {
        return usage_error(std::format("'{}' is not an IP address", value));
      }
    } else if(arg == "--max-output-dbm") {
      if(auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), options.max_output_level_dbm);
         error != std::errc{} || end != value.data() + value.size() || !std::isfinite(options.max_output_level_dbm)) {
        return usage_error(std::format("'{}' is not a level in dBm", value));
      }
    } else if(auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), options.port);
              error != std::errc{} || end != value.data() + value.size()) {
      return usage_error(std::format("'{}' is not a port", value));
    }
  }
  auto const directory = engine_directory();
  auto const config = config_directory();
  if(!directory.has_value() || !config.has_value()) {
    std::println(stderr, "rfb serve: neither the XDG directories nor HOME are set, so clients could not find the engine");
    return 1;
  }
  bool const is_network = !rfbench::is_loopback_address(options.address);
  secure = secure || is_network;
  if(secure && !rfbench::has_tls()) {
    std::println(stderr, "rfb serve: this rfb is built without OpenSSL, so it cannot use TLS, which listening on the network needs");
    return 1;
  }
  std::string fingerprint;
  if(secure) {
    options.certificate = *config / "certificate.pem";
    options.private_key = *config / "key.pem";
    try {
      fingerprint = rfbench::ensure_certificate(options.certificate, options.private_key, {options.address});
    } catch(std::exception const &error) {
      std::println(stderr, "rfb serve: {}", error.what());
      return 1;
    }
  }
  std::filesystem::path const file = *directory / "engine.json";
  options.token = rfbench::make_token();
  options.token_file = *config / "tokens.json";
  options.gui_directory = rfbench::gui_directory().value_or(std::filesystem::path{});
  std::optional<rfbench::Server> server;
  try {
    server.emplace(options);
  } catch(std::invalid_argument const &error) {
    return usage_error(error.what());
  } catch(std::exception const &error) {
    std::println(stderr, "rfb serve: cannot listen on {} port {}: {}", options.address, options.port, error.what());
    return 1;
  }
  std::string const host = rfbench::local_host(options.address);
  std::string_view const scheme = secure ? "https" : "http";
  nlohmann::ordered_json description{{"port", server->port()}, {"token", options.token}, {"pid", getpid()}, {"host", host}};
  if(secure) {
    description["fingerprint"] = fingerprint;
  }
  if(is_network) {
    // what another machine reaches: the address listened on, or this machine's name when it listens on every interface
    std::string const network_host = host.starts_with("127.") || host == "[::1]" ? rfbench::host_name() : host;
    description["network_url"] = std::format("https://{}:{}", network_host, server->port());
  }
  try {
    rfbench::write_private_file(file, description.dump() + "\n");
  } catch(std::exception const &error) {
    std::println(stderr, "rfb serve: {}", error.what());
    return 1;
  }
  std::ignore = std::signal(SIGINT, [](int) { stopping = true; }); // installing a handler for a valid signal does not fail
  std::ignore = std::signal(SIGTERM, [](int) { stopping = true; });
  std::println("rfb serve: {}://{}:{}/api, token in {}", secure ? "wss" : "ws", host, server->port(), file.string());
  if(secure) {
    std::println("rfb serve: certificate {}, SHA-256 fingerprint {}", options.certificate.string(), fingerprint);
  }
  if(std::error_code ignored; std::filesystem::is_regular_file(options.gui_directory / "index.html", ignored)) {
    // the token is in the fragment, which the browser keeps to itself; the operator token works on this machine only
    std::println("rfb serve: the GUI at {}://{}:{}/#token={}", scheme, host, server->port(), options.token);
  }
  if(is_network) {
    std::println("rfb serve: for another machine, 'rfb token create --role <role>' makes a token and prints its link");
  }
  std::ignore = std::fflush(stdout); // the line also through a pipe; a failed flush shows when the program writes again
  while(!stopping) {
    std::this_thread::sleep_for(signal_poll);
  }
  std::error_code ignored;
  std::ignore = std::filesystem::remove(file, ignored); // a file that is already gone is fine
  return 0;
}
