#ifndef RFBENCH_LOG_HPP
#define RFBENCH_LOG_HPP

#include <optional>
#include <string_view>

#include "rfbench/plugin.h"

// The core's logger: lines of "<level> <message>" on stderr.

namespace rfbench {

/**
 * Sets the threshold of the process: messages below it are dropped. It starts at info.
 *
 * @param level the lowest level that is written
 */
void set_log_level(RfbenchLogLevel level);

/**
 * Writes one line to stderr when the level reaches the threshold. It is thread-safe.
 *
 * @param level the message's level
 * @param message the text, without a line ending
 */
void log(RfbenchLogLevel level, std::string_view message);

/**
 * Converts a level name to a level.
 *
 * @param name "debug", "info", "warning" or "error"
 *
 * @return the level, or nothing for any other text
 */
[[nodiscard]] std::optional<RfbenchLogLevel> parse_log_level(std::string_view name);

} // namespace rfbench

#endif
