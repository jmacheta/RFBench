// rfb token: the token store, which session.hello accepts tokens of besides the engine file's operator token.
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "commands.hpp"
#include "rfbench/security.hpp"

namespace {

/**
 * Reports a command line error.
 *
 * @param message what is wrong
 *
 * @return the exit code 2
 */
int usage_error(std::string_view message) {
  std::println(stderr, "rfb token: {}", message);
  return 2;
}

/**
 * Prints the link to the GUI with a new token and the certificate's fingerprint, when the running engine listens on the network.
 *
 * @param token the token
 */
void print_network_link(std::string_view token) {
  auto const directory = engine_directory();
  if(!directory.has_value()) {
    return;
  }
  std::ifstream in{*directory / "engine.json"};
  nlohmann::json const engine = nlohmann::json::parse(in, nullptr, false);
  if(engine.is_object() && engine.contains("network_url") && engine["network_url"].is_string() && engine.contains("fingerprint")) {
    std::println("the GUI on another machine: {}/#token={}", engine["network_url"].get<std::string>(), token);
    std::println("certificate SHA-256 fingerprint: {}", engine["fingerprint"].get<std::string>());
  }
}

} // namespace

int token_command(std::span<std::string_view const> args) {
  auto const config = config_directory();
  if(!config.has_value()) {
    std::println(stderr, "rfb token: neither XDG_CONFIG_HOME nor HOME is set");
    return 1;
  }
  std::filesystem::path const store = *config / "tokens.json";
  std::string_view const action = args.empty() ? std::string_view{} : args.front();
  try {
    if(action == "create") {
      std::string role;
      std::string label;
      for(std::size_t i = 1; i < args.size(); i += 2) {
        if((args[i] != "--role" && args[i] != "--label") || i + 1 == args.size()) {
          return usage_error(std::format("{} needs a value or is unknown", args[i]));
        }
        (args[i] == "--role" ? role : label) = args[i + 1];
      }
      if(role.empty()) {
        return usage_error("create needs --role operator|script|agent");
      }
      std::string const token = rfbench::add_token(store, role, label);
      std::println("{}", token);
      print_network_link(token);
      std::println(stderr, "rfb token: the store keeps only a hash, so the token is shown this once");
      return 0;
    }
    if(action == "list" && args.size() == 1) {
      for(rfbench::StoredToken const &token : rfbench::read_tokens(store)) {
        std::println("{}\t{}", token.label, token.role);
      }
      return 0;
    }
    if(action == "revoke" && args.size() == 2) {
      if(!rfbench::revoke_token(store, args[1])) {
        std::println(stderr, "rfb token: no token is labelled {}", args[1]);
        return 1;
      }
      return 0;
    }
  } catch(std::invalid_argument const &error) {
    return usage_error(error.what());
  } catch(std::exception const &error) {
    std::println(stderr, "rfb token: {}", error.what());
    return 1;
  }
  return usage_error("the actions are create --role <role> [--label <label>], list, revoke <label>");
}
