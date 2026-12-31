#ifndef RFBENCH_TRANSPORT_SCPI_HPP
#define RFBENCH_TRANSPORT_SCPI_HPP

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

/**
 * How an instrument reports errors: the SCPI error queue (SYST:ERR?, `<code>,"<text>"` until code 0), or only the IEEE 488.2
 * event status register (*ESR?, whose query, device, execution and command error bits are errors).
 */
enum class ScpiErrors { queue, event_status };

/** The error bits of *ESR?: query, device-dependent, execution and command error. */
inline constexpr unsigned event_status_errors = 0x3CU;

/** What differs between instruments' SCPI; a SCPI profile describes it. */
struct ScpiDialect {
  ScpiErrors errors = ScpiErrors::queue;
  std::chrono::milliseconds timeout{5000}; // for a reply
};

/**
 * SCPI over a stream: commands, queries and the instrument's errors. Every wait reads in slices of 10 ms and ends
 * with Status::aborted as soon as the abort function says so, so that a driver's abort ends a call at once.
 */
class Scpi {
public:
  /**
   * Starts a session.
   *
   * @param stream the instrument's stream
   * @param dialect its SCPI's differences
   * @param is_aborted tells whether the running call was aborted; any thread's abort may set what it reads
   */
  Scpi(std::unique_ptr<Stream> stream, ScpiDialect dialect, std::function<bool()> is_aborted) RFBENCH_PRE(stream != nullptr && is_aborted != nullptr);

  /**
   * Sends a command without checking it.
   *
   * @param command the command without its terminator
   *
   * @return nothing, or why it could not be sent
   */
  [[nodiscard]] Result<void> write(std::string_view command);

  /**
   * Sends a command and checks that the instrument reports no error.
   *
   * @param command the command without its terminator
   *
   * @return nothing, or why it failed (Status::device with the instrument's error)
   */
  [[nodiscard]] Result<void> command(std::string_view command);

  /**
   * Sends a query and reads its reply. A query that gets no reply in time is checked against the instrument's errors, so that one it
   * refused fails with Status::device rather than a timeout. With an error queue, a reply that comes after that question is still
   * returned.
   *
   * @param query the query without its terminator
   *
   * @return the reply without its terminator, or why there is none
   */
  [[nodiscard]] Result<std::string> query(std::string_view query);

  /**
   * query() with another first wait, for an instrument that says nothing to a query it refuses.
   *
   * @param query the query without its terminator
   * @param wait how long before the errors are asked for
   *
   * @return the reply without its terminator, or why there is none
   */
  [[nodiscard]] Result<std::string> query(std::string_view query, std::chrono::milliseconds wait);

  /**
   * Reads the instrument's errors: the whole queue, or the event status register, which reading clears.
   *
   * @return nothing when it reports none, else Status::device with the first error
   */
  [[nodiscard]] Result<void> check_errors();

  /**
   * Reads one reply in short slices.
   *
   * @param timeout how long to wait
   *
   * @return the reply without its terminator, or why there is none
   */
  [[nodiscard]] Result<std::string> read_reply(std::chrono::milliseconds timeout);

private:
  [[nodiscard]] std::string_view error_query() const;
  // Reads the error queue to its end; `line` is a reply to SYST:ERR? already read.
  [[nodiscard]] Result<void> read_queue(std::optional<std::string> line);

  std::unique_ptr<Stream> stream;
  ScpiDialect dialect;
  std::function<bool()> is_aborted;
};

} // namespace rfbench::transport

#endif
