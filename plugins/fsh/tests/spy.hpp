#ifndef RFBENCH_FSH_TESTS_SPY_HPP
#define RFBENCH_FSH_TESTS_SPY_HPP

// The spy of a replayed FSH stream: the log of every write the plugin made and every reply it read, and the stream that
// writes it. The unit tests and the conformance suite share it.

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::fsh_spy {

namespace transport = rfbench::transport;

// What the spy saw on the stream: every write the plugin made and every reply it read, in order.
struct Entry {
  bool write;
  std::string data;
};

class SpyLog {
public:
  void add(bool write, std::string_view data) {
    std::scoped_lock const lock{mutex};
    logged_entries.push_back(Entry{.write = write, .data = std::string{data}});
  }
  [[nodiscard]] std::vector<Entry> entries() const {
    std::scoped_lock const lock{mutex};
    return logged_entries;
  }
  [[nodiscard]] std::size_t size() const {
    std::scoped_lock const lock{mutex};
    return logged_entries.size();
  }
  // The writes from an entry on, without the error queries that follow every checked command.
  [[nodiscard]] std::vector<std::string> writes_from(std::size_t first, bool with_error_queries = false) const {
    std::scoped_lock const lock{mutex};
    std::vector<std::string> out;
    for (std::size_t const index : std::views::iota(first, logged_entries.size())) {
      if (logged_entries[index].write && (with_error_queries || logged_entries[index].data != "SYST:ERR?\n")) {
        out.push_back(logged_entries[index].data);
      }
    }
    return out;
  }
  // How many times `command` was written after the last write of `since` (from `first` on when `since` is empty).
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters) the command and the line that resets the count are literals or "" at every call; their names say which is which
  [[nodiscard]] int count_writes(std::string_view command, std::string_view since, std::size_t first = 0) const {
    std::scoped_lock const lock{mutex};
    int count = 0;
    for (std::size_t const index : std::views::iota(first, logged_entries.size())) {
      auto const &entry = logged_entries[index];
      if (!entry.write) {
        continue;
      }
      if (!since.empty() && entry.data == since) {
        count = 0;
      } else if (entry.data == command) {
        ++count;
      }
    }
    return count;
  }

private:
  mutable std::mutex mutex;
  std::vector<Entry> logged_entries;
};

class SpyStream final : public transport::Stream {
public:
  SpyStream(std::unique_ptr<transport::Stream> inner, std::shared_ptr<SpyLog> log)
      : inner{std::move(inner)}, log{std::move(log)} {}
  transport::Result<void> write(std::string_view data) override {
    log->add(true, data);
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if (reply.has_value()) {
      log->add(false, *reply);
    }
    return reply;
  }
  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<transport::Stream> inner;
  std::shared_ptr<SpyLog> log;
};

} // namespace rfbench::fsh_spy

#endif
