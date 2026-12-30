#ifndef RFBENCH_TRANSPORT_STREAM_HPP
#define RFBENCH_TRANSPORT_STREAM_HPP

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"

// The byte streams that drivers talk to devices over. A stream is used from one thread at a time.

namespace rfbench::transport {

/**
 * Why a call failed: after a timeout a read may be repeated (a write that timed out may have sent a part), after the others
 * not. aborted and device come from protocols over a stream (SCPI): the caller's abort, and an error the instrument reported.
 */
enum class Status { timeout, disconnected, in_use, failed, aborted, device };

struct Error {
  Status status;
  std::string message;
};

template <class T> using Result = std::expected<T, Error>;

// A device's byte stream: a serial port, a TCP connection, a recording of one, or a replay of a recording.
class Stream {
public:
  Stream() = default;
  Stream(Stream const &) = delete;
  Stream &operator=(Stream const &) = delete;
  Stream(Stream &&) = default;
  Stream &operator=(Stream &&) = default;
  virtual ~Stream() = default;

  /**
   * Sends bytes to the device.
   *
   * @param data the bytes
   *
   * @return nothing, or why they could not be sent
   */
  [[nodiscard]] virtual Result<void> write(std::string_view data) = 0;

  /**
   * Reads up to and including a delimiter. Bytes read after a timeout stay for the next call.
   *
   * @param delimiter the bytes that end the reply
   * @param timeout how long to wait for the delimiter
   *
   * @return the bytes with the delimiter at their end, or why there are none (Status::timeout when the delimiter did not arrive)
   */
  [[nodiscard]] virtual Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) = 0;

  /**
   * The bytes a read_until that timed out has collected so far; the next one starts with them.
   *
   * @return the bytes, valid until the next call; empty for a stream that does not show them
   */
  [[nodiscard]] virtual std::string_view waiting() const { return {}; }

  /** Drops the bytes that arrived and were not read. */
  virtual void discard_input() = 0;
};

/**
 * Wraps a stream so that every exchange is appended to a JSON Lines file with its time since the recording began, one line per write or read:
 * {"t":0.012,"dir":"tx","data":"version\r"} for what the driver sent and "rx" for what it received; bytes that are not UTF-8 are
 * written as "hex" in place of "data". Reads that time out leave no line; a failure that is no timeout leaves {"dir":"eof","data":<message>}
 * for a device that is gone and {"dir":"error","data":<message>} for any other. A file that can no longer be written fails one write.
 *
 * @param inner the stream to record
 * @param file the file to create
 *
 * @return the recording stream, or why the file cannot be written
 */
[[nodiscard]] Result<std::unique_ptr<Stream>> record(std::unique_ptr<Stream> inner, std::filesystem::path const &file) RFBENCH_PRE(inner != nullptr);

/**
 * Wraps a stream so that every write and every successful read is reported to the sink, one line each, for a log at the
 * trace level. A write reports "> <text>", a read "< <text> (+<ms> ms)" with the milliseconds since the previous write;
 * bytes that are printable ASCII (CR and LF as \r and \n) are shown as text, any others as "N bytes: 0a 1b" with
 * their first 16 bytes, and a line longer than 200 characters is cut with "…". The bytes pass through unchanged, so a
 * recording of the wrapped stream stays byte-identical.
 *
 * @param inner the stream to trace
 * @param sink where each line goes
 *
 * @return the tracing stream
 */
[[nodiscard]] std::unique_ptr<Stream> traced(std::unique_ptr<Stream> inner, std::function<void(std::string)> sink)
    RFBENCH_PRE(inner != nullptr && sink != nullptr);

/**
 * Opens a recording as a stream: a write must send what the recording has next, and a read returns what the recording has next
 * without waiting, or times out (after the timeout, as a silent device does) when the recording has a write or nothing next. A
 * {"dir":"quiet"} line makes one read time out and is then used up; {"dir":"eof"} makes every call fail with Status::disconnected from
 * there on, and {"dir":"error","data":<message>} every call fail with Status::failed.
 *
 * @param file the recording
 *
 * @return the replaying stream, or why the file cannot be read
 */
[[nodiscard]] Result<std::unique_ptr<Stream>> replay(std::filesystem::path const &file);

} // namespace rfbench::transport

#endif
