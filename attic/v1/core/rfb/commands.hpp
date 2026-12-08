#ifndef RFBENCH_RFB_COMMANDS_HPP
#define RFBENCH_RFB_COMMANDS_HPP

#include <span>
#include <string_view>

#ifdef RFBENCH_SERVER

// The commands of rfb that exist only with RFBENCH_SERVER=ON and live outside main.cpp.

#include <filesystem>
#include <optional>

/**
 * Runs `rfb serve`: the API server until Ctrl-C or SIGTERM, with the engine file in the user's runtime directory meanwhile.
 *
 * @param args the arguments after the command name
 *
 * @return the exit code: 0, 1 when it cannot listen or write the engine file, 2 for a command line error
 */
int serve_command(std::span<std::string_view const> args);

/**
 * Runs `rfb token`: creates, lists and revokes the tokens of the token store.
 *
 * @param args the arguments after the command name
 *
 * @return the exit code: 0, 1 when the store cannot be read or written or has no such token, 2 for a command line error
 */
int token_command(std::span<std::string_view const> args);

/**
 * Finds the directory of the engine file.
 *
 * @return $XDG_RUNTIME_DIR/rfbench, or ~/.cache/rfbench when XDG_RUNTIME_DIR is unset or not absolute; nothing without either
 */
[[nodiscard]] std::optional<std::filesystem::path> engine_directory();

/**
 * Finds the directory of the token store and the certificate.
 *
 * @return $XDG_CONFIG_HOME/rfbench, or ~/.config/rfbench when XDG_CONFIG_HOME is unset or not absolute; nothing without either
 */
[[nodiscard]] std::optional<std::filesystem::path> config_directory();

#endif

#endif
