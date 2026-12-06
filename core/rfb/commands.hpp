#ifndef RFBENCH_RFB_COMMANDS_HPP
#define RFBENCH_RFB_COMMANDS_HPP

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

#include <nlohmann/json.hpp>

#include "rfbench/instrument.hpp"

// The commands of rfb that live outside main.cpp.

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

/**
 * Runs `rfb sweep`: opens an instrument, configures the given settings, takes one trace and writes it.
 *
 * @param args the arguments after the command name
 *
 * @return the exit code: 0, 1 when the instrument failed, 2 for a command line error
 */
int sweep_command(std::span<std::string_view const> args);

/**
 * Runs `rfb watch`: opens an instrument, configures the given settings, subscribes and prints a summary line per trace until --count
 * traces or Ctrl-C.
 *
 * @param args the arguments after the command name
 *
 * @return the exit code: 0, 1 when the instrument failed or is disconnected, 2 for a command line error
 */
int watch_command(std::span<std::string_view const> args);

/**
 * Runs `rfb capture`: opens an instrument, configures the given IQ settings and writes the samples as a SigMF recording.
 *
 * @param args the arguments after the command name
 *
 * @return the exit code: 0, 1 when the instrument failed or a file cannot be written, 2 for a command line error
 */
int capture_command(std::span<std::string_view const> args);

/**
 * Parses a number such as 100e6, 1.5G, 100M or 10k.
 *
 * @param text the text; the suffixes are k, M and G
 *
 * @return the value, or nothing when the text is not a finite number
 */
[[nodiscard]] std::optional<double> parse_number(std::string_view text);

/**
 * Describes a trace as JSON: the address, the applied settings, the metadata, and the frequency and level arrays.
 *
 * @param address the instrument's address
 * @param trace the trace
 *
 * @return the object, keys in the order they are written
 */
[[nodiscard]] nlohmann::ordered_json trace_json(std::string_view address, rfbench::Trace const &trace);

/**
 * Renders a trace's JSON as CSV: `# key=value` lines for everything but the arrays, then the rows frequency_hz,level.
 *
 * @param description the object that trace_json made
 *
 * @return the text
 */
[[nodiscard]] std::string trace_csv(nlohmann::ordered_json const &description);

#endif
