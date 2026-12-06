// The engine executable: plugin search, logging and the commands.
#include <algorithm>
#include <filesystem>
#include <format>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "commands.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/log.hpp"
#include "rfbench/plugin_search.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench/version.hpp"

namespace {

constexpr std::string_view usage = R"(Usage: rfb [--log-level debug|info|warning|error] [--plugin-path <dir>]... <command> [options]
       rfb --version | --help

Options:
  --plugin-path <dir>   search this directory for plugin modules too (repeatable)

Commands:
  serve [--port <n>] [--listen <address>] [--tls] [--max-output-dbm <dBm>] [--remote-outputs]
            run the API server at ws://127.0.0.1:7350/api until Ctrl-C; --port 0 picks a free port; the port and the
            operator token go to $XDG_RUNTIME_DIR/rfbench/engine.json; an address that is not a loopback address, or
            --tls, serves over TLS with the certificate in $XDG_CONFIG_HOME/rfbench, made at the first start;
            --max-output-dbm sets every instrument's maximum output level (-10 without it), --remote-outputs lets
            agents and clients on other machines switch outputs on
  token create --role operator|script|agent [--label <label>] | token list | token revoke <label>
            manage the tokens that clients, on other machines too, present; create prints the token once
  plugins   list the plugins and the modules that were refused
  discover  list the devices the drivers find: address, vendor, model, serial, label
  sweep <address> [--center <Hz>] [--span <Hz>] [--start <Hz> --stop <Hz>] [--points <n>] [--rbw <Hz>]
        [--format csv|json] [--output <file>]
            take one trace; numbers accept 100e6 and the suffixes k, M, G
  watch <address> [settings as in sweep] [--count <n>]
            sweep continuously and print a line per trace (time, settings generation, points, peak); Ctrl-C stops
  capture <address> [--center <Hz>] [--rate <Hz>] [--bandwidth <Hz>] [--gain <dB>] (--seconds <s> | --samples <n>)
          -o <file>
            record IQ samples as SigMF (<file>.sigmf-data, <file>.sigmf-meta) and print a line per second of samples
)";

/**
 * Reports a command line error.
 *
 * @param message what is wrong
 *
 * @return the exit code 2
 */
int usage_error(std::string_view message) {
  std::println(stderr, "rfb: {}\nTry 'rfb --help'.", message);
  return 2;
}

/**
 * Prints the plugins and the refusals.
 *
 * @return the exit code 0
 */
int list_plugins() {
  auto const plugins = rfbench::plugins();
  auto const errors = rfbench::plugin_errors();
  if(plugins.empty() && errors.empty()) {
    std::println("no plugins");
  }
  auto width = [&](auto member) {
    return std::ranges::max(plugins | std::views::transform([&](rfbench::PluginInfo const &plugin) { return (plugin.*member).size(); }), {});
  };
  auto const name_width = width(&rfbench::PluginInfo::name);
  auto const version_width = width(&rfbench::PluginInfo::version);
  auto const origin_width = width(&rfbench::PluginInfo::origin);
  for(rfbench::PluginInfo const &plugin : plugins) {
    std::string const drivers = plugin.drivers.empty() ? "-" : std::ranges::to<std::string>(plugin.drivers | std::views::join_with(','));
    std::println("{:<{}} {:<{}} {:<{}} {}", plugin.name, name_width, plugin.version, version_width, plugin.origin, origin_width, drivers);
  }
  for(std::string const &error : errors) {
    std::println("refused: {}", error);
  }
  return 0;
}

/**
 * Prints the devices that the drivers found.
 *
 * @return the exit code 0
 */
int list_devices() {
  for(rfbench::DeviceInfo const &device : rfbench::discover()) {
    std::println("{}\t{}\t{}\t{}\t{}", device.address, device.vendor, device.model, device.serial, device.label);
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
  std::vector<std::string_view> rest; // the command and its own arguments
  for(std::size_t i = 0; i < args.size(); ++i) {
    std::string_view const arg = args[i];
    if(arg == "--help") {
      std::print("{}", usage);
      return 0;
    }
    if(arg == "--version") {
      std::println("rfb {}", rfbench::version());
      return 0;
    }
    if(arg == "--log-level" || arg == "--plugin-path") {
      if(i + 1 == args.size()) {
        return usage_error(std::format("{} needs a value", arg));
      }
      std::string_view const value = args[++i];
      if(arg == "--plugin-path") {
        plugin_paths.emplace_back(value);
      } else if(auto const level = rfbench::parse_log_level(value); level.has_value()) {
        rfbench::set_log_level(*level);
      } else {
        return usage_error(std::format("unknown log level '{}'", value));
      }
    } else {
      rest.push_back(arg);
    }
  }
  if(rest.empty()) {
    return usage_error("no command");
  }
  std::string_view const command = rest.front();
  if(command == "token") {
    return token_command(std::span{rest}.subspan(1));
  }
  if(command != "serve" && command != "plugins" && command != "discover" && command != "sweep" && command != "watch" && command != "capture") {
    return usage_error(command.starts_with('-') ? std::format("unknown option '{}'", command) : std::format("unknown command '{}'", command));
  }
  if((command == "plugins" || command == "discover") && rest.size() > 1) {
    return usage_error(std::format("unexpected argument '{}'", rest[1]));
  }
  std::vector<std::filesystem::path> directories = rfbench::default_plugin_directories();
  directories.insert(directories.end(), plugin_paths.begin(), plugin_paths.end());
  rfbench::load_plugins(directories);
  if(command == "plugins") {
    return list_plugins();
  }
  if(command == "discover") {
    return list_devices();
  }
  if(command == "serve") {
    return serve_command(std::span{rest}.subspan(1));
  }
  if(command == "capture") {
    return capture_command(std::span{rest}.subspan(1));
  }
  return command == "sweep" ? sweep_command(std::span{rest}.subspan(1)) : watch_command(std::span{rest}.subspan(1));
}

} // namespace

int main(int argc, char **argv) {
  std::vector<std::string_view> const args(argv + 1, argv + argc); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): argv is a C array
  int const code = run(args);
  rfbench::shutdown_plugins();
  return code;
}
