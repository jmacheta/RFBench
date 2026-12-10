// The rfb command line (doc/server.md#command-line): `rfb devices` lists one discovery round, `rfb serve` runs the
// server; SIGINT and SIGTERM end serve through the shutdown order of doc/server.md#threads.

#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
using rfbench::server::HttpServer;
using rfbench::server::SendQueue;

// The exit codes: 1 for a run that failed, 2 for a command line the usage does not cover.
constexpr int exit_error = 1;
constexpr int exit_usage = 2;

// The self-pipe the signal handlers write to; poll on it is what ends serve.
int signal_pipe[2] = {-1, -1};

void usage() {
  std::fprintf(stderr,
               "usage: rfb devices [--plugins <dir>] [--address <a>]...\n"
               "       rfb serve [--port <n>] [--bind <ip>] [--plugins <dir>] [--webui <dir>] [--address <a>]...\n");
}

/**
 * The directory of the running executable; the default plugin and web UI directories hang next to it
 * (doc/server.md#files-at-run-time).
 *
 * @param argv0 argv[0], the fallback when /proc/self/exe cannot be read
 *
 * @return the directory of the executable
 */
std::filesystem::path executable_dir(std::string const &argv0) {
  std::error_code ignored;
  if (auto const path = std::filesystem::read_symlink("/proc/self/exe", ignored); !ignored && !path.empty()) {
    return path.parent_path();
  }
  return std::filesystem::path{argv0}.parent_path();
}

// One parsed command line: the subcommand and its options, with the defaults of doc/server.md#command-line.
struct CommandLine {
  std::string subcommand;
  std::uint16_t port = 8080;
  std::string bind = "127.0.0.1";
  std::vector<std::filesystem::path> plugin_dirs;
  std::filesystem::path webui;
  std::vector<std::string> configured;
};

/**
 * Parses argv into a CommandLine; an unknown subcommand, an option of the wrong subcommand or a malformed value gives
 * nullopt and the caller prints the usage.
 *
 * @param argc the argument count
 * @param argv the arguments
 *
 * @return the command line, or nullopt when it is not one the usage covers
 */
std::optional<CommandLine> parse_command_line(int argc, char **argv) {
  if (argc < 2 || (std::string_view{argv[1]} != "devices" && std::string_view{argv[1]} != "serve")) {
    return std::nullopt;
  }
  CommandLine cmd;
  cmd.subcommand = argv[1];
  bool const serving = cmd.subcommand == "serve";
  for (int i = 2; i < argc; ++i) {
    std::string const arg = argv[i];
    // The value of the option at argv[i]; false when the option has none left.
    auto value = [&](std::string &out) {
      if (i + 1 >= argc) {
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (arg == "--plugins") {
      std::string dir;
      if (!value(dir)) {
        return std::nullopt;
      }
      cmd.plugin_dirs.push_back(std::filesystem::path{std::move(dir)});
    } else if (arg == "--address") {
      std::string address;
      if (!value(address)) {
        return std::nullopt;
      }
      cmd.configured.push_back(std::move(address));
    } else if (serving && arg == "--webui") {
      std::string dir;
      if (!value(dir)) {
        return std::nullopt;
      }
      cmd.webui = std::filesystem::path{std::move(dir)};
    } else if (serving && arg == "--bind") {
      if (!value(cmd.bind)) {
        return std::nullopt;
      }
    } else if (serving && arg == "--port") {
      std::string text;
      if (!value(text)) {
        return std::nullopt;
      }
      char *end = nullptr;
      unsigned long const port = std::strtoul(text.c_str(), &end, 10);
      if (text.empty() || end == nullptr || *end != '\0' || port > 65535) {
        return std::nullopt;
      }
      cmd.port = static_cast<std::uint16_t>(port);
    } else {
      return std::nullopt; // an option this subcommand does not have
    }
  }
  return cmd;
}

/**
 * Waits for the answer of one request in a client's queue.
 *
 * @param queue the queue of the client that asked
 * @param id the id of the request
 * @param timeout at most this long in total
 *
 * @return the answer message, or nullopt when it did not come
 */
std::optional<nlohmann::json> wait_answer(std::shared_ptr<SendQueue> const &queue, int id,
                                          std::chrono::seconds timeout) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < end) {
    auto const message = queue->pop(std::chrono::milliseconds(500));
    if (!message.has_value() || !std::holds_alternative<nlohmann::json>(*message)) {
      continue;
    }
    nlohmann::json const &text = std::get<nlohmann::json>(*message);
    if (text.contains("id") && text["id"] == id) {
      return std::optional<nlohmann::json>{text};
    }
  }
  return std::nullopt;
}

/**
 * `rfb devices`: one discovery round through a DeviceManager, one line per device on stdout.
 *
 * @param cmd the parsed command line
 *
 * @return the exit code: 0, or 1 when the round did not answer
 */
int run_devices(CommandLine const &cmd) {
  DeviceManager manager{cmd.plugin_dirs, cmd.configured};
  ClientId const client = manager.connect();
  auto const queue = manager.queue(client);
  manager.request(client, {{"id", 1}, {"method", "hello"}, {"params", {{"client", "rfb"}, {"protocol", 1}}}});
  manager.request(client, {{"id", 2}, {"method", "devices.discover"}});
  // The manager gives the round its 5 s deadline; the wait only covers the queue and the pool.
  auto const answer = wait_answer(queue, 2, std::chrono::seconds(15));
  if (!answer.has_value()) {
    std::fprintf(stderr, "rfb: the discovery did not answer\n");
    return exit_error;
  }
  if (answer->contains("error")) {
    std::fprintf(stderr, "rfb: %s\n", (*answer)["error"].value("message", std::string{}).c_str());
    return exit_error;
  }
  for (auto const &device : (*answer)["result"].at("devices")) {
    std::cout << device.value("address", std::string{}) << '\t' << device.value("label", std::string{}) << '\t'
              << device.value("serial", std::string{});
    if (device.value("in_use", false)) {
      std::cout << "\tin use";
    }
    std::cout << '\n';
  }
  return 0;
}

/**
 * `rfb serve`: the HttpServer over the DeviceManager; a SIGINT or SIGTERM wakes the main thread, which ends the
 * server and then the manager, the shutdown order of doc/server.md#threads.
 *
 * @param cmd the parsed command line
 *
 * @return the exit code: 0, or 1 when civetweb could not listen
 */
int run_serve(CommandLine const &cmd) {
  if (pipe(signal_pipe) != 0) {
    std::perror("rfb: pipe");
    return exit_error;
  }
  struct sigaction action {};
  action.sa_handler = +[](int) {
    auto const saved = errno;
    ssize_t const written = write(signal_pipe[1], "s", 1);
    (void)written;
    errno = saved;
  };
  sigaction(SIGINT, &action, nullptr);
  sigaction(SIGTERM, &action, nullptr);

  {
    DeviceManager manager{cmd.plugin_dirs, cmd.configured};
    auto started = HttpServer::start(manager, cmd.bind, cmd.port, cmd.webui);
    if (!started.has_value()) {
      std::fprintf(stderr, "rfb: %s\n", started.error().message.c_str());
      return exit_error; // the process ends here; the pipe goes with it
    }
    // The server goes first (it stops civetweb), then the manager (worker pool, then every runner).
    HttpServer server{std::move(*started)};
    struct pollfd watcher {signal_pipe[0], POLLIN, 0};
    poll(&watcher, 1, -1); // until SIGINT or SIGTERM
  }
  // The pipe closes only after both destructors, so a signal during shutdown cannot write into a reused descriptor.
  close(signal_pipe[0]);
  close(signal_pipe[1]);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  auto const cmd = parse_command_line(argc, argv);
  if (!cmd.has_value()) {
    usage();
    return exit_usage;
  }
  CommandLine options = *cmd;
  if (options.plugin_dirs.empty()) {
    options.plugin_dirs = {executable_dir(argv[0]) / "plugins"};
  }
  if (options.webui.empty()) {
    options.webui = executable_dir(argv[0]) / "webui";
  }
  if (options.subcommand == "devices") {
    return run_devices(options);
  }
  return run_serve(options);
}