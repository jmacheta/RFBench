#include "rfbench/log.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

#include <fmt/base.h>

namespace rfbench {

namespace {

constexpr std::array<std::string_view, 4> level_names{"debug", "info", "warning", "error"};

std::atomic<RfbenchLogLevel> threshold{RFBENCH_LOG_INFO};
std::mutex write_mutex;

} // namespace

void set_log_level(RfbenchLogLevel level) { threshold = level; }

void log(RfbenchLogLevel level, std::string_view message) {
  if(level < threshold) {
    return;
  }
  auto const index = static_cast<std::size_t>(level);
  std::scoped_lock const lock{write_mutex};
  fmt::println(stderr, "{} {}", level_names[index < level_names.size() ? index : level_names.size() - 1], message);
}

std::optional<RfbenchLogLevel> parse_log_level(std::string_view name) {
  for(std::uint32_t level = 0; level < level_names.size(); ++level) {
    if(name == level_names[level]) {
      return static_cast<RfbenchLogLevel>(level);
    }
  }
  return std::nullopt;
}

} // namespace rfbench
