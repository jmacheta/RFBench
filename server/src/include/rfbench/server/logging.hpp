#ifndef RFBENCH_SERVER_LOGGING_HPP
#define RFBENCH_SERVER_LOGGING_HPP

#include <filesystem>
#include <string>

#include "rfbench/device/device.hpp"

// The log of the server and of its plugins (doc/server.md#logging): one spdlog logger named "server" and one per plugin,
// a colour sink on stderr and, with --log-file, a file sink.

namespace rfbench::server::logging {

/**
 * Sets up the loggers: the level they keep and, when a file is named, the file sink beside the stderr sink.
 *
 * @param level the lowest level the log keeps
 * @param file the log file, empty for none
 */
void start(device::Level level, std::filesystem::path const &file);

/**
 * The lowest level the log keeps.
 *
 * @return the level
 */
[[nodiscard]] device::Level level();

/**
 * One line of the server's own log.
 *
 * @param level the severity
 * @param message the text
 */
void server_log(device::Level level, std::string const &message);

/**
 * One line of a plugin's log, on the logger named after it.
 *
 * @param plugin the plugin's name
 * @param level the severity
 * @param message the text
 */
void plugin_log(std::string const &plugin, device::Level level, std::string const &message);

} // namespace rfbench::server::logging

#endif