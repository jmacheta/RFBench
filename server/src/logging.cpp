// The log of the server and of its plugins (doc/server.md#logging): spdlog loggers named "server" and after each plugin,
// one colour sink on stderr and one file sink when --log-file names a file.
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "rfbench/server/logging.hpp"

namespace rfbench::server::logging {
namespace {

// The line of a log entry: the time, the level in colour, the logger and the message.
constexpr std::string_view pattern = "%H:%M:%S.%e %^%-7l%$ [%n] %v";

// The sinks every logger writes to; empty until start() ran, so a line goes nowhere then.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the module's sink list, filled by start() and read by every logger
std::vector<spdlog::sink_ptr> sinks;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the kept level, set by start() and read on every write
std::atomic<device::Level> kept = device::Level::debug;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guards the registry look-up-or-make in logger_of
std::mutex mutex;

// One device Level as the spdlog level of the same name.
spdlog::level::level_enum to_spdlog(device::Level level) {
  switch (level) {
  case device::Level::trace:
    return spdlog::level::trace;
  case device::Level::debug:
    return spdlog::level::debug;
  case device::Level::info:
    return spdlog::level::info;
  case device::Level::warning:
    return spdlog::level::warn;
  case device::Level::error:
    return spdlog::level::err;
  }
  return spdlog::level::info; // unreachable: every Level is listed
}

/**
 * The logger of one name, made with the sinks when it does not exist yet.
 *
 * @param name the logger's name, "server" or a plugin's
 *
 * @return the logger
 */
std::shared_ptr<spdlog::logger> logger_of(std::string const &name) {
  if (auto const found = spdlog::get(name); found != nullptr) {
    return found;
  }
  auto created = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
  created->set_level(to_spdlog(kept));
  created->set_pattern(std::string{pattern});
  created->flush_on(spdlog::level::warn); // the rest is flushed every second (start)
  spdlog::register_logger(created);
  return created;
}

/**
 * Writes one message to the logger of a name, and makes that logger when it does not exist yet.
 *
 * @param name the logger's name, "server" or a plugin's
 * @param level the message's level
 * @param message what to write
 */
void write(std::string const &name, device::Level level, std::string const &message) {
  if (level < kept) {
    return;
  }
  std::shared_ptr<spdlog::logger> logger;
  {
    std::scoped_lock const lock{mutex}; // the registry is thread safe; its look-up-or-make is not
    logger = logger_of(name);
  }
  logger->log(to_spdlog(level), message); // the sinks lock themselves; no global lock while writing
}

} // namespace

void start(device::Level level, std::filesystem::path const &file) {
  std::scoped_lock const lock{mutex};
  kept = level;
  sinks.clear();
  sinks.push_back(std::make_shared<spdlog::sinks::stderr_color_sink_mt>());
  if (!file.empty()) {
    sinks.push_back(std::make_shared<spdlog::sinks::basic_file_sink_mt>(file.string(), false));
  }
  spdlog::drop_all(); // a logger made before start() would keep its empty sinks; every logger is remade with them
  logger_of("server");
  spdlog::flush_every(std::chrono::seconds{1});
}

device::Level level() { return kept; }

void server_log(device::Level level, std::string const &message) { write("server", level, message); }

void plugin_log(std::string const &plugin, device::Level level, std::string const &message) {
  write(plugin, level, message);
}

} // namespace rfbench::server::logging