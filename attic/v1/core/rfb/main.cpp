// The engine executable: plugin search, logging and the commands.
#include <algorithm>
#include <filesystem>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#ifdef RFBENCH_SERVER
#include "commands.hpp"
#endif
#include "rfbench/instrument.hpp"
#include "rfbench/log.hpp"
#include "rfbench/plugin_search.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench/version.hpp"

namespace {

constexpr std::string_view usage_head = R"(Usage: rfb [--log-level debug|info|warning|error] [--plugin-path <dir>]... <command> [options]
       rfb --version | --help

Options:
  --plugin-path <dir>   search this directory for plugin modules too (repeatable)

Commands:
)";

constexpr std::string_view devices_usage = R"(  devices   list the loaded plugins with their versions, the refused modules with the reason, and the
            devices the drivers find: address, vendor, model, serial, label; takes no measurement
)";

#ifdef RFBENCH_SERVER
constexpr std::string_view server_usage = R"(  serve [--port <n>] [--listen <address>] [--tls] [--max-output-dbm <dBm>] [--remote-outputs]
            run the API server at ws://127.0.0.1:7350/api until Ctrl-C; --port 0 picks a free port; the port and the
            operator token go to $XDG_RUNTIME_DIR/rfbench/engine.json; an address that is not a loopback address, or
            --tls, serves over TLS with the certificate in $XDG_CONFIG_HOME/rfbench, made at the first start;
            --max-output-dbm sets every instrument's maximum output level (-10 without it), --remote-outputs lets
            agents and clients on other machines switch outputs on
  token create --role operator|script|agent [--label <label>] | token list | token revoke <label>
            manage the tokens that clients, on other machines too, present; create prints the token once
)";
#endif

/**
 * Prints the usage of the commands that this build has.
 */
void print_usage() {
  fmt::print("{}", usage_head);
#ifdef RFBENCH_SERVER
  fmt::print("{}", server_usage);
#endif
  fmt::print("{}", devices_usage);
}

/**
 * Reports a command line error.
 *
 * @param message what is wrong
 *
 * @return the exit code 2
 */
int usage_error(std::string_view message) {
  fmt::println(stderr, "rfb: {}\nTry 'rfb --help'.", message);
  return 2;
}

/**
 * Prints the loaded plugins and the refused modules, then the devices that the drivers found.
 *
 * @return the exit code 0
 */
int list_devices() {
  auto const plugins = rfbench::plugins();
  auto const errors = rfbench::plugin_errors();
  if(plugins.empty() && errors.empty()) {
    fmt::println("no plugins");
  }
  auto width = [&](auto member) {
    return std::ranges::max(plugins | std::views::transform([&](rfbench::PluginInfo const &plugin) { return (plugin.*member).size(); }), {});
  };
  auto const name_width = width(&rfbench::PluginInfo::name);
  auto const version_width = width(&rfbench::PluginInfo::version);
  auto const origin_width = width(&rfbench::PluginInfo::origin);
  for(rfbench::PluginInfo const &plugin : plugins) {
    std::string const drivers = plugin.drivers.empty() ? "-" : std::ranges::to<std::string>(plugin.drivers | std::views::join_with(','));
    fmt::println("{:<{}} {:<{}} {:<{}} {}", plugin.name, name_width, plugin.version, version_width, plugin.origin, origin_width, drivers);
  }
  for(std::string const &error : errors) {
    fmt::println("refused: {}", error);
  }
  for(rfbench::DeviceInfo const &device : rfbench::discover()) {
    fmt::println("{}\t{}\t{}\t{}\t{}", device.address, device.vendor, device.model, device.serial, device.label);
  }
  return 0;
}

/**
 * Runs the command line.
 *
 * @param args the arguments after the program name
 *
 * @return the exit code: 0, 1 when a command failed, or 2 for a command line error
 */
int run(std::span<std::string_view const> args) {
  std::vector<std::filesystem::path> plugin_paths;
  // the global options stand only before the command; from the first argument that is not one on, everything is the command's own
  std::size_t first = 0;
  for(; first < args.size(); ++first) {
    std::string_view const arg = args[first];
    if(arg == "--help") {
      print_usage();
      return 0;
    }
    if(arg == "--version") {
      fmt::println("rfb {}", rfbench::version());
      return 0;
    }
    if(arg == "--log-level" || arg == "--plugin-path") {
      if(first + 1 == args.size()) {
        return usage_error(fmt::format("{} needs a value", arg));
      }
      std::string_view const value = args[++first];
      if(arg == "--plugin-path") {
        plugin_paths.emplace_back(value);
      } else if(auto const level = rfbench::parse_log_level(value); level.has_value()) {
        rfbench::set_log_level(*level);
      } else {
        return usage_error(fmt::format("unknown log level '{}'", value));
      }
    } else {
      break;
    }
  }
  std::span<std::string_view const> const rest = args.subspan(first); // the command and its own arguments
  if(rest.empty()) {
    return usage_error("no command");
  }
  std::string_view const command = rest.front();
  auto load = [&] {
    std::vector<std::filesystem::path> directories = rfbench::default_plugin_directories();
    directories.insert(directories.end(), plugin_paths.begin(), plugin_paths.end());
    rfbench::load_plugins(directories);
  };
#ifdef RFBENCH_SERVER
  if(command == "token") {
    return token_command(std::span{rest}.subspan(1));
  }
  if(command == "serve") {
    load();
    return serve_command(std::span{rest}.subspan(1));
  }
#endif
  if(command != "devices") {
    return usage_error(command.starts_with('-') ? fmt::format("unknown option '{}'", command) : fmt::format("unknown command '{}'", command));
  }
  if(rest.size() > 1) {
    return usage_error(fmt::format("unexpected argument '{}'", rest[1]));
  }
  load();
  return list_devices();
}

} // namespace

int main(int argc, char **argv) {
  std::vector<std::string_view> const args(argv + 1, argv + argc); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): argv is a C array
  int code = 1;
  try { // an escaping bad_alloc or filesystem error ends with a line, not with terminate
    code = run(args);
  } catch(std::exception const &error) {
    fmt::println(stderr, "rfb: {}", error.what());
  } catch(...) {
    fmt::println(stderr, "rfb: an unknown error");
  }
  rfbench::shutdown_plugins();
  return code;
}
