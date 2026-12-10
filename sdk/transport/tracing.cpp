// The tracing stream (doc/plugin_guide.md#transport): one line per write and per successful read, for the log at the
// trace level. The bytes pass through unchanged, so a recording of the wrapped stream stays byte-identical.
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {
namespace {

// The longest a trace line is; a longer one is cut and ends with "…".
constexpr std::size_t max_line = 200;
// How many bytes of a binary exchange are shown in hexadecimal.
constexpr std::size_t shown_bytes = 16;
constexpr char hex_digits[] = "0123456789abcdef";

/**
 * Tells whether bytes can be shown as text: printable ASCII, with CR and LF escaped.
 *
 * @param data the bytes
 *
 * @return true when every byte is printable ASCII, CR or LF
 */
[[nodiscard]] bool is_text(std::string_view data) {
  for (char const byte : data) {
    auto const value = static_cast<unsigned char>(byte);
    if (value != '\r' && value != '\n' && (value < 0x20U || value > 0x7EU)) {
      return false;
    }
  }
  return true;
}

/**
 * Renders bytes for one trace line.
 *
 * @param data the bytes
 *
 * @return the text with CR and LF escaped, or the count and the first bytes in hexadecimal
 */
[[nodiscard]] std::string render(std::string_view data) {
  if (!is_text(data)) {
    std::string text = std::to_string(data.size()) + " bytes:";
    for (std::size_t i = 0; i < data.size() && i < shown_bytes; ++i) {
      auto const value = static_cast<unsigned char>(data[i]);
      text += ' ';
      text += hex_digits[value >> 4U];
      text += hex_digits[value & 0xFU];
    }
    return text;
  }
  std::string text;
  text.reserve(data.size());
  for (char const byte : data) {
    if (byte == '\r') {
      text += "\\r";
    } else if (byte == '\n') {
      text += "\\n";
    } else {
      text += byte;
    }
  }
  return text;
}

/**
 * Cuts a line that grew past the length the trace shows.
 *
 * @param line the line
 *
 * @return the line, cut at max_line characters and ended with "…" when it was longer
 */
[[nodiscard]] std::string cut(std::string line) {
  if (line.size() <= max_line) {
    return line;
  }
  line.resize(max_line - 1);
  line += "\xE2\x80\xA6"; // "…"
  return line;
}

// Passes every call to the stream it wraps and reports what succeeded.
class Tracer final : public Stream {
public:
  Tracer(std::unique_ptr<Stream> inner, std::function<void(std::string)> sink)
    : inner_{std::move(inner)}, sink_{std::move(sink)}, last_write_{std::chrono::steady_clock::now()} {}

  [[nodiscard]] Result<void> write(std::string_view data) override {
    auto result = inner_->write(data);
    if (result) {
      last_write_ = std::chrono::steady_clock::now();
      report("> " + render(data));
    }
    return result;
  }

  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto result = inner_->read_until(delimiter, timeout);
    if (result) {
      auto const waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - last_write_);
      report("< " + render(*result) + " (+" + std::to_string(waited.count()) + " ms)");
    }
    return result;
  }

  void discard_input() override { inner_->discard_input(); }

private:
  std::unique_ptr<Stream> inner_;
  std::function<void(std::string)> sink_;
  std::chrono::steady_clock::time_point last_write_;

  /**
   * Sends one line to the sink.
   *
   * @param line the line, cut to the length the trace shows
   */
  void report(std::string line) {
    if (sink_) {
      sink_(cut(std::move(line)));
    }
  }
};

} // namespace

std::unique_ptr<Stream> traced(std::unique_ptr<Stream> inner, std::function<void(std::string)> sink) {
  return std::make_unique<Tracer>(std::move(inner), std::move(sink));
}

} // namespace rfbench::transport