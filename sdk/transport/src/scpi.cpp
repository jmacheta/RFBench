#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds slice{10};
constexpr int most_errors = 32;        // read from a queue at once; more are left there
constexpr unsigned error_bits = 0x3CU; // query, device-dependent, execution and command error
constexpr std::array<std::string_view, 4> error_names{"a query error", "a device-dependent error", "an execution error", "a command error"};

[[nodiscard]] std::unexpected<Error> aborted() { return std::unexpected{Error{.status = Status::aborted, .message = "aborted"}}; }

} // namespace

Scpi::Scpi(std::unique_ptr<Stream> stream, ScpiDialect dialect, std::function<bool()> is_aborted)
    : stream{std::move(stream)}, dialect{std::move(dialect)}, is_aborted{std::move(is_aborted)} {
  RFBENCH_ASSERT(this->stream != nullptr && this->is_aborted != nullptr && !this->dialect.terminator.empty());
}

Result<void> Scpi::write(std::string_view command) { return stream->write(std::string{command} + dialect.terminator); }

Result<void> Scpi::command(std::string_view command) {
  if(auto const written = write(command); !written.has_value()) {
    return written;
  }
  auto checked = check_errors();
  if(!checked.has_value() && checked.error().status == Status::device) {
    checked.error().message = "'" + std::string{command} + "': " + checked.error().message;
  }
  return checked;
}

Result<std::string> Scpi::read_reply(std::chrono::milliseconds timeout) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  while(true) {
    if(is_aborted()) {
      if(dialect.abort_grace > std::chrono::milliseconds{0}) {
        std::ignore = stream->read_until(dialect.terminator, dialect.abort_grace); // the reply of the abandoned call must not become the next one's
      }
      return aborted();
    }
    auto const left =
        std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
    auto reply = stream->read_until(dialect.terminator, std::min(left, slice));
    if(reply.has_value()) {
      RFBENCH_ASSERT(reply->ends_with(dialect.terminator));
      reply->resize(reply->size() - dialect.terminator.size());
      if(reply->ends_with('\r')) {
        reply->pop_back();
      }
      return reply;
    }
    if(reply.error().status != Status::timeout || left == std::chrono::milliseconds{0}) {
      return reply;
    }
  }
}

Result<std::string> Scpi::query(std::string_view query) {
  stream->discard_input(); // a late reply to an abandoned query is not this one's
  if(auto const written = write(query); !written.has_value()) {
    return std::unexpected{written.error()};
  }
  auto reply = read_reply(dialect.timeout);
  if(!reply.has_value() && reply.error().status == Status::timeout) {
    if(auto const checked = check_errors(); !checked.has_value()) {
      return std::unexpected{Error{.status = checked.error().status, .message = "'" + std::string{query} + "': " + checked.error().message}};
    }
    reply.error().message = "no reply to '" + std::string{query} + "'";
  }
  return reply;
}

Result<void> Scpi::check_errors() {
  std::optional<Error> first; // of the queue; the rest of it is read away
  for(int count = 0; count < most_errors; ++count) {
    stream->discard_input(); // a late reply to an abandoned query is no error
    if(auto const written = write(dialect.error_query); !written.has_value()) {
      return written;
    }
    auto const reply = read_reply(dialect.timeout);
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    std::string_view text = *reply;
    if(text.starts_with('+')) {
      text.remove_prefix(1);
    }
    int code = 0;
    if(std::from_chars(text.data(), text.data() + text.size(), code).ec != std::errc{}) {
      return std::unexpected{Error{.status = Status::failed, .message = "the instrument answers '" + *reply + "' to " + dialect.error_query}};
    }
    if(dialect.errors == ScpiErrors::event_status) {
      unsigned const bits = static_cast<unsigned>(code) & error_bits;
      if(bits == 0) {
        return {};
      }
      auto const name = error_names.at(static_cast<std::size_t>(std::countr_zero(bits)) - 2);
      return std::unexpected{
          Error{.status = Status::device, .message = "the instrument reports " + std::string{name} + " (event status " + *reply + ")"}};
    }
    if(code == 0) {
      break;
    }
    if(!first.has_value()) {
      first = Error{.status = Status::device, .message = "the instrument reports " + *reply};
    }
  }
  if(first.has_value()) {
    return std::unexpected{*std::move(first)};
  }
  return {};
}

Result<void> Scpi::poll(std::string_view query, std::string_view expected, std::chrono::milliseconds timeout, std::chrono::milliseconds interval) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  while(true) {
    auto const reply = this->query(query);
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    if(*reply == expected) {
      return {};
    }
    auto const pause_end = std::min(deadline, std::chrono::steady_clock::now() + interval);
    while(std::chrono::steady_clock::now() < pause_end) {
      if(is_aborted()) {
        return aborted();
      }
      std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(slice, pause_end - std::chrono::steady_clock::now()));
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected{
          Error{.status = Status::timeout, .message = "'" + std::string{query} + "' did not answer '" + std::string{expected} + "' in time"}};
    }
  }
}

} // namespace rfbench::transport
