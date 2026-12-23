#ifndef RFBENCH_TRANSPORT_SCPI_HPP
#define RFBENCH_TRANSPORT_SCPI_HPP

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// How an instrument reports errors: the SCPI error queue (SYST:ERR?, `<code>,"<text>"` until code 0), or only the IEEE 488.2 event status
// register (*ESR?, whose query, device, execution and command error bits are errors).
enum class ScpiErrors { queue, event_status };

// What differs between instruments' SCPI; a SCPI profile describes it.
struct ScpiDialect {
  std::string terminator = "\n";         // ends every command and reply
  std::string error_query = "SYST:ERR?"; // asks for the next error
  ScpiErrors errors = ScpiErrors::queue;
  std::chrono::milliseconds timeout{5000};  // for a reply
  std::chrono::milliseconds abort_grace{0}; // an aborted call waits this long for the reply it asked for and drops it
};

// SCPI over a stream: commands, queries, the instrument's errors and completion by polling. Every wait reads in slices of 10 ms and ends
// with Status::aborted as soon as the abort function says so, so that a driver's abort ends a call at once.
class Scpi {
public:
  /**
   * Starts a session.
   *
   * @param stream the instrument's stream
   * @param dialect its SCPI's differences
   * @param is_aborted tells whether the running call was aborted; any thread's abort may set what it reads
   */
  Scpi(std::unique_ptr<Stream> stream, ScpiDialect dialect, std::function<bool()> is_aborted);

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
   * refused fails with Status::device rather than a timeout.
   *
   * @param query the query without its terminator
   *
   * @return the reply without its terminator, or why there is none
   */
  [[nodiscard]] Result<std::string> query(std::string_view query);

  /**
   * Reads the instrument's errors: the whole queue, or the event status register, which reading clears.
   *
   * @return nothing when it reports none, else Status::device with the first error
   */
  [[nodiscard]] Result<void> check_errors();

  /**
   * Repeats a query until its reply is the expected one: completion by polling (a status, a finished flag) instead of a blocking *OPC?.
   *
   * @param query the query without its terminator
   * @param expected the reply that ends the wait
   * @param timeout how long to poll; when it passes the call fails with Status::timeout and may be repeated
   * @param interval the pause between two queries
   *
   * @return nothing once the reply came, or why it did not
   */
  [[nodiscard]] Result<void> poll(std::string_view query, std::string_view expected, std::chrono::milliseconds timeout,
                                  std::chrono::milliseconds interval);

  /**
   * Reads one reply in short slices.
   *
   * @param timeout how long to wait
   *
   * @return the reply without its terminator, or why there is none
   */
  [[nodiscard]] Result<std::string> read_reply(std::chrono::milliseconds timeout);

private:
  std::unique_ptr<Stream> stream;
  ScpiDialect dialect;
  std::function<bool()> is_aborted;
};

} // namespace rfbench::transport

#endif
