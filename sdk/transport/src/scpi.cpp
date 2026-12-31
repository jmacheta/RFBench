#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds slice{10};
constexpr std::string_view terminator = "\n"; // ends every command and reply
constexpr int most_errors = 32;               // read from a queue at once; more are left there
constexpr unsigned error_bits = 0x3CU;        // query, device-dependent, execution and command error
constexpr std::array<std::string_view, 4> error_names{"a query error", "a device-dependent error", "an execution error", "a command error"};

[[nodiscard]] std::unexpected<Error> aborted() { return std::unexpected{Error{.status = Status::aborted, .message = "aborted"}}; }

/** The number at the start of a reply, and the text behind it. */
[[nodiscard]] std::optional<std::pair<int, std::string_view>> leading_number(std::string_view text) {
  if(text.starts_with('+')) {
    text.remove_prefix(1);
  }
  int number = 0;
  auto const [end, failure] = std::from_chars(text.data(), text.data() + text.size(), number);
  if(failure != std::errc{}) {
    return std::nullopt;
  }
  return std::pair{number, std::string_view{end, text.data() + text.size()}};
}

/** The code of a `<code>,"<text>"` reply of the error queue; nothing for another line, such as a late reply. */
[[nodiscard]] std::optional<int> queued_code(std::string_view reply) {
  auto const number = leading_number(reply);
  return number.has_value() && number->second.starts_with(",\"") ? std::optional{number->first} : std::nullopt;
}

} // namespace

Scpi::Scpi(std::unique_ptr<Stream> stream, ScpiDialect dialect, std::function<bool()> is_aborted)
    : stream{std::move(stream)}, dialect{dialect}, is_aborted{std::move(is_aborted)} {}

std::string_view Scpi::error_query() const { return dialect.errors == ScpiErrors::queue ? "SYST:ERR?" : "*ESR?"; }

Result<void> Scpi::write(std::string_view command) { return stream->write(std::string{command}.append(terminator)); }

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
      return aborted();
    }
    auto const left =
        std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
    auto reply = stream->read_until(terminator, std::min(left, slice));
    if(reply.has_value()) {
      RFBENCH_ASSERT(reply->ends_with(terminator));
      reply->resize(reply->size() - terminator.size());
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

Result<std::string> Scpi::query(std::string_view query) { return this->query(query, dialect.timeout); }

Result<std::string> Scpi::query(std::string_view query, std::chrono::milliseconds wait) {
  stream->discard_input(); // a late reply to an abandoned query is not this one's
  if(auto const written = write(query); !written.has_value()) {
    return std::unexpected{written.error()};
  }
  auto reply = read_reply(wait);
  if(reply.has_value() || reply.error().status != Status::timeout) {
    return reply;
  }
  auto const failed = [&](Error const &error) {
    return std::unexpected{Error{.status = error.status, .message = "'" + std::string{query} + "': " + error.message}};
  };
  Result<void> checked;
  if(dialect.errors == ScpiErrors::event_status) {
    checked = check_errors();
  } else {
    // nothing is discarded here: the reply may only be late, and then comes before the one of the error queue
    if(auto const written = write(error_query()); !written.has_value()) {
      return std::unexpected{written.error()};
    }
    auto first = read_reply(dialect.timeout);
    if(!first.has_value()) {
      return failed(first.error());
    }
    if(!queued_code(*first).has_value()) {
      std::ignore = read_reply(dialect.timeout); // the error queue's
      return first;
    }
    checked = read_queue(*std::move(first));
  }
  if(!checked.has_value()) {
    return failed(checked.error());
  }
  reply.error().message = "no reply to '" + std::string{query} + "'";
  return reply;
}

Result<void> Scpi::check_errors() {
  if(dialect.errors == ScpiErrors::queue) {
    return read_queue(std::nullopt);
  }
  stream->discard_input(); // a late reply to an abandoned query is no error
  if(auto const written = write(error_query()); !written.has_value()) {
    return written;
  }
  auto const reply = read_reply(dialect.timeout);
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const number = leading_number(*reply);
  if(!number.has_value()) {
    return std::unexpected{Error{.status = Status::failed, .message = "the instrument answers '" + *reply + "' to " + std::string{error_query()}}};
  }
  unsigned const bits = static_cast<unsigned>(number->first) & error_bits;
  if(bits == 0) {
    return {};
  }
  auto const name = error_names.at(static_cast<std::size_t>(std::countr_zero(bits)) - 2);
  return std::unexpected{
      Error{.status = Status::device, .message = "the instrument reports " + std::string{name} + " (event status " + *reply + ")"}};
}

Result<void> Scpi::read_queue(std::optional<std::string> line) {
  std::optional<Error> first; // of the queue; the rest of it is read away
  bool ask = !line.has_value();
  for(int count = 0; count < most_errors; ++count) {
    if(ask) {
      stream->discard_input();
      if(auto const written = write(error_query()); !written.has_value()) {
        return written;
      }
    }
    if(!line.has_value()) {
      auto reply = read_reply(dialect.timeout);
      if(!reply.has_value()) {
        return std::unexpected{reply.error()};
      }
      line = *std::move(reply);
    }
    auto const code = queued_code(*line);
    ask = code.has_value(); // a late reply is skipped, and the queue's is still to come
    if(code == 0) {
      break;
    }
    if(code.has_value() && !first.has_value()) {
      first = Error{.status = Status::device, .message = "the instrument reports " + *line};
    }
    line.reset();
  }
  if(first.has_value()) {
    return std::unexpected{*std::move(first)};
  }
  return {};
}

} // namespace rfbench::transport
