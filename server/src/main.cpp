// The rfb command line: `rfb devices` lists one discovery round, `rfb serve` runs the server; SIGINT and SIGTERM end
// serve through the shutdown order. On Windows the console control events (Ctrl+C, Ctrl+Break, the console closing) do.

#ifdef _WIN32
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <argparse/argparse.hpp>
#include <nlohmann/json.hpp>

#include "rfbench/server/announcer.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"
#include "rfbench/server/logging.hpp"
#include "rfbench/transport/udp_socket.hpp"

namespace {

using rfbench::device::Level;
using rfbench::server::Announcer;
using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
using rfbench::server::HttpServer;
using rfbench::server::SendQueue;

// The exit codes: 1 for a run that failed, 2 for a command line the usage does not cover.
constexpr int exit_error = 1;
constexpr int exit_usage = 2;
// The port serve listens on when --port does not name one.
constexpr std::uint16_t default_port = 8080;

#ifdef _WIN32
// Set by the console control handler, waited for by serve.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the handler takes no argument
HANDLE stop_event = nullptr;

BOOL WINAPI on_console_event(DWORD type) {
  SetEvent(stop_event);
  if(type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) {
    Sleep(INFINITE); // Windows ends the process when this returns, and serve is still shutting down
  }
  return TRUE;
}
#else
// The self-pipe the signal handlers write to; poll on it is what ends serve.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the signal handler writes it; it must stay mutable and outlive the handler
std::array<int, 2> signal_pipe{{-1, -1}};
#endif

/**
 * Makes the signals (console events) that end serve wake wait_for_stop.
 *
 * @return false when the system refuses, with the reason on stderr
 */
bool catch_stop_requests() {
#ifdef _WIN32
  stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if(stop_event == nullptr || SetConsoleCtrlHandler(on_console_event, TRUE) == FALSE) {
    std::cerr << "rfb: cannot set the console control handler\n";
    return false;
  }
  SetConsoleCtrlHandler(nullptr, FALSE); // a parent may have turned Ctrl+C off for its children
#else
  if(pipe(signal_pipe.data()) != 0) {
    std::perror("rfb: pipe");
    return false;
  }
  struct sigaction action{};
  action.sa_handler = +[](int) {
    auto const saved = errno;
    ssize_t const written = write(signal_pipe[1], "s", 1);
    (void)written;
    errno = saved;
  };
  sigaction(SIGINT, &action, nullptr);
  sigaction(SIGTERM, &action, nullptr);
#endif
  return true;
}

void wait_for_stop() {
#ifdef _WIN32
  WaitForSingleObject(stop_event, INFINITE);
#else
  struct pollfd watcher{.fd = signal_pipe[0], .events = POLLIN, .revents = 0};
  poll(&watcher, 1, -1); // until SIGINT or SIGTERM
#endif
}

/**
 * The directory of the running executable; the default plugin and web UI directories hang next to it.
 *
 * @param argv0 argv[0], the fallback when the system does not name the executable
 *
 * @return the directory of the executable
 */
std::filesystem::path executable_dir(std::string const &argv0) {
#ifdef _WIN32
  std::array<wchar_t, 32768> path{}; // the longest path Windows names
  if(DWORD const length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())); length > 0) {
    return std::filesystem::path{std::wstring_view{path.data(), length}}.parent_path();
  }
#else
  std::error_code ignored;
  if(auto const path = std::filesystem::read_symlink("/proc/self/exe", ignored); !ignored && !path.empty()) {
    return path.parent_path();
  }
#endif
  return std::filesystem::path{argv0}.parent_path();
}

// One parsed command line: the subcommand and its options, with their defaults.
struct CommandLine {
  std::string subcommand;
  std::uint16_t port = default_port;
  std::string bind = "127.0.0.1";
  std::vector<std::filesystem::path> plugin_dirs;
  std::filesystem::path webui;
  std::vector<std::string> configured;
  Level log_level = Level::info;
  std::filesystem::path log_file;
  rfbench::server::PluginHosting hosting;
  bool announce = true;
};

// The log level a --log-level value names.
Level level_from_name(std::string const &name) {
  if(name == "trace") {
    return Level::trace;
  }
  if(name == "debug") {
    return Level::debug;
  }
  if(name == "warning") {
    return Level::warning;
  }
  if(name == "error") {
    return Level::error;
  }
  return Level::info;
}

/**
 * Parses argv into a CommandLine. argparse reports a command line it does not cover as an exception; the message and the
 * usage of the subcommand it names go to the caller, which prints both and ends with the usage code.
 *
 * @param argc the argument count
 * @param argv the arguments
 * @param error the message of the failure, empty on success
 * @param usage_text the usage of the parser that failed
 *
 * @return the command line, or nullopt when it is not one the usage covers
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): error and usage_text are different outputs; a wrapper type adds noise
std::optional<CommandLine> parse_command_line(int argc, char **argv, std::string &error, std::string &usage_text) {
  argparse::ArgumentParser program{"rfb", RFBENCH_VERSION};
  program.add_description("Controls RF measurement instruments from a web browser.");

  // The options both subcommands have; only one of them runs, so they share these stores.
  std::vector<std::string> plugin_texts;
  std::vector<std::string> address_texts;
  std::string level_text = "info";
  std::filesystem::path log_file;
  std::vector<std::string> hosting_texts;
  auto add_shared = [&](argparse::ArgumentParser &parser) {
    parser.add_argument("--plugins")
        .metavar("<dir>")
        .append()
        .help("a directory of plugin modules (default: plugins/ next to the executable)")
        .store_into(plugin_texts);
    parser.add_argument("--plugin-host")
        .metavar("<name>=<on|off>")
        .append()
        .help("run a plugin in a host process of its own, or in the server, whatever its installation says")
        .store_into(hosting_texts);
    parser.add_argument("--address")
        .metavar("<a>")
        .append()
        .help("an address discovery cannot find, e.g. fsh:192.168.11.117 (default: none)")
        .store_into(address_texts);
    parser.add_argument("--log-level")
        .metavar("<trace|debug|info|warning|error>")
        .choices("trace", "debug", "info", "warning", "error")
        .help("the lowest level the log keeps (default: info)")
        .store_into(level_text);
    parser.add_argument("--log-file").metavar("<path>").help("append the log to this file (default: none)").store_into(log_file);
  };

  argparse::ArgumentParser devices{"devices", RFBENCH_VERSION, argparse::default_arguments::help};
  devices.add_description("List the instruments the plugins can find.");
  add_shared(devices);

  argparse::ArgumentParser serve{"serve", RFBENCH_VERSION, argparse::default_arguments::help};
  serve.add_description("Run the server and the web UI.");
  std::uint16_t port = default_port;
  std::string bind = "127.0.0.1";
  std::filesystem::path webui;
  serve.add_argument("--port").metavar("<n>").help("the port to listen on (default: 8080)").store_into(port);
  serve.add_argument("--bind").metavar("<ip>").help("the address to listen on (default: 127.0.0.1)").store_into(bind);
  bool no_announce = false;
  serve.add_argument("--no-announce").help("do not answer the discovery queries of other servers").store_into(no_announce);
  serve.add_argument("--webui").metavar("<dir>").help("the directory of the web UI files (default: webui/ next to the executable)").store_into(webui);
  add_shared(serve);

  program.add_subparser(devices);
  program.add_subparser(serve);

  try {
    program.parse_args(argc, argv);
  } catch(std::exception const &failure) {
    error = failure.what();
    usage_text = program.usage();
    if(argc > 1 && std::string_view{argv[1]} == "devices") {
      usage_text = devices.usage();
    } else if(argc > 1 && std::string_view{argv[1]} == "serve") {
      usage_text = serve.usage();
    }
    return std::nullopt;
  }

  auto const used = [&](std::string const &name) { return program.is_subcommand_used(name); };
  if(!used("devices") && !used("serve")) {
    error = "there is no subcommand";
    usage_text = program.usage();
    return std::nullopt;
  }

  CommandLine cmd;
  cmd.subcommand = used("devices") ? "devices" : "serve";
  cmd.port = port;
  cmd.bind = bind;
  cmd.webui = webui;
  cmd.announce = !no_announce;
  cmd.log_level = level_from_name(level_text);
  cmd.log_file = log_file;
  for(std::string const &dir : plugin_texts) {
    cmd.plugin_dirs.emplace_back(dir);
  }
  cmd.configured = address_texts;
  for(std::string const &text : hosting_texts) {
    auto const split = text.find('=');
    std::string const choice = split == std::string::npos ? "" : text.substr(split + 1);
    if(choice != "on" && choice != "off") {
      error = "--plugin-host expects <name>=on or <name>=off, not " + text;
      usage_text = program.usage();
      return std::nullopt;
    }
    cmd.hosting.overrides[text.substr(0, split)] = choice == "on";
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
std::optional<nlohmann::json> wait_answer(std::shared_ptr<SendQueue> const &queue, int id, std::chrono::seconds timeout) {
  auto const end = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < end) {
    auto const message = queue->pop(std::chrono::milliseconds(500));
    if(!message.has_value() || !std::holds_alternative<nlohmann::json>(*message)) {
      continue;
    }
    auto const &text = std::get<nlohmann::json>(*message);
    if(text.contains("id") && text["id"] == id) {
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
  DeviceManager manager{cmd.plugin_dirs, cmd.configured, {}, cmd.hosting};
  ClientId const client = manager.connect();
  auto const queue = manager.queue(client);
  manager.request(client, {{"id", 1}, {"method", "hello"}, {"params", {{"client", "rfb"}, {"protocol", 2}}}});
  manager.request(client, {{"id", 2}, {"method", "devices.discover"}});
  // The manager gives the round its 5 s deadline; the wait only covers the queue and the pool.
  auto const answer = wait_answer(queue, 2, std::chrono::seconds(15));
  if(!answer.has_value()) {
    std::cerr << "rfb: the discovery did not answer\n";
    return exit_error;
  }
  if(answer->contains("error")) {
    std::cerr << "rfb: " << (*answer)["error"].value("message", std::string{}) << '\n';
    return exit_error;
  }
  for(auto const &device : (*answer)["result"].at("devices")) {
    std::cout << device.value("address", std::string{}) << '\t' << device.value("label", std::string{}) << '\t'
              << device.value("serial", std::string{});
    if(device.value("in_use", false)) {
      std::cout << "\tin use";
    }
    std::cout << '\n';
  }
  return 0;
}

/**
 * `rfb serve`: the HttpServer over the DeviceManager; a SIGINT or SIGTERM wakes the main thread, which ends the
 * server and then the manager.
 *
 * @param cmd the parsed command line
 *
 * @return the exit code: 0, or 1 when civetweb could not listen
 */
int run_serve(CommandLine const &cmd) {
  if(!catch_stop_requests()) {
    return exit_error;
  }

  {
    DeviceManager manager{cmd.plugin_dirs, cmd.configured, {}, cmd.hosting};
    auto started = HttpServer::start(manager, cmd.bind, cmd.port, cmd.webui);
    if(!started.has_value()) {
      rfbench::server::logging::server_log(Level::error, "civetweb could not listen: " + started.error().message);
      return exit_error; // the process ends here; the pipe goes with it
    }
    // The server goes first (it stops civetweb), then the manager (worker pool, then every runner).
    HttpServer const server{std::move(*started)};
    std::string const plugins = [&] {
      std::string names;
      for(std::string const &name : manager.plugins()) {
        names += (names.empty() ? "" : ", ") + name;
      }
      return names;
    }();
    rfbench::server::logging::server_log(Level::info, "listening on " + cmd.bind + ":" + std::to_string(server.port()) + ", web UI " +
                                                          cmd.webui.string() + ", plugins: " + plugins);
    // Set by main: the discovery the remote plugin uses too, and the id by which it leaves this server out.
    std::unique_ptr<Announcer> announcer;
    auto const target = rfbench::transport::discovery_target(std::getenv("RFBENCH_DISCOVERY")); // NOLINT(concurrency-mt-unsafe)
    char const *const instance = std::getenv("RFBENCH_INSTANCE");                               // NOLINT(concurrency-mt-unsafe)
    if(cmd.announce && target.has_value() && instance != nullptr) {
      announcer = Announcer::start(
          *target, cmd.bind, {.instance = std::strtoull(instance, nullptr, 10), .port = server.port(), .name = rfbench::transport::host_name()});
    }
    wait_for_stop();
  }
#ifndef _WIN32
  // The pipe closes only after both destructors, so a signal during shutdown cannot write into a reused descriptor.
  close(signal_pipe[0]);
  close(signal_pipe[1]);
#endif
  return 0;
}

/**
 * What the remote plugin and the announcer read: a random id of this process, and the discovery of the local network
 * unless the environment says otherwise. Called before any thread starts.
 */
void set_discovery_environment() {
  std::random_device random;
  std::string const instance = std::to_string((std::uint64_t{random()} << 32U) | random());
#ifdef _WIN32
  _putenv_s("RFBENCH_INSTANCE", instance.c_str());
  if(std::getenv("RFBENCH_DISCOVERY") == nullptr) {
    _putenv_s("RFBENCH_DISCOVERY", "lan");
  }
#else
  setenv("RFBENCH_INSTANCE", instance.c_str(), 1); // NOLINT(concurrency-mt-unsafe,misc-include-cleaner)
  setenv("RFBENCH_DISCOVERY", "lan", 0);           // NOLINT(concurrency-mt-unsafe,misc-include-cleaner)
#endif
}

} // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): a top-level catch would change how an unexpected failure exits, which is out of scope here
int main(int argc, char **argv) {
  std::string error;
  std::string usage_text;
  auto const cmd = parse_command_line(argc, argv, error, usage_text);
  if(!cmd.has_value()) {
    std::cerr << "rfb: " << error << '\n' << usage_text;
    return exit_usage;
  }
  CommandLine options = *cmd;
  if(options.plugin_dirs.empty()) {
    options.plugin_dirs = {executable_dir(argv[0]) / "plugins"};
  }
  if(options.webui.empty()) {
    options.webui = executable_dir(argv[0]) / "webui";
  }
#ifdef _WIN32
  options.hosting.program = executable_dir(argv[0]) / "rfb-plugin-host.exe";
#else
  options.hosting.program = executable_dir(argv[0]) / "rfb-plugin-host";
#endif
  set_discovery_environment();
  rfbench::server::logging::start(options.log_level, options.log_file);
  if(options.subcommand == "devices") {
    return run_devices(options);
  }
  return run_serve(options);
}
