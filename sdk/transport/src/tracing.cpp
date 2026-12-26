// The bytes pass through unchanged, so a recording of the wrapped stream stays byte-identical.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {
namespace {

// A longer line is cut and ends with "…".
constexpr std::size_t max_line = 200;
// of a binary exchange
constexpr std::size_t shown_bytes = 16;
constexpr std::string_view hex_digits = "0123456789abcdef";
constexpr std::uint32_t first_printable_ascii = 0x20U;
constexpr std::uint32_t last_printable_ascii = 0x7EU;
constexpr std::uint32_t hex_digit_bits = 4;
constexpr std::uint32_t hex_digit_mask = 0xFU;

/** Printable ASCII, CR and LF. */
[[nodiscard]] bool is_text(std::string_view data) {
  return std::ranges::all_of(data, [](char const byte) {
    auto const value = static_cast<unsigned char>(byte);
    return value == '\r' || value == '\n' || (value >= first_printable_ascii && value <= last_printable_ascii);
  });
}

/** CR and LF escaped; of binary data the count and the first bytes in hexadecimal. */
[[nodiscard]] std::string render(std::string_view data) {
  if(!is_text(data)) {
    std::string text = std::to_string(data.size()) + " bytes:";
    for(std::size_t shown = 0; shown < data.size() && shown < shown_bytes; ++shown) {
      auto const value = static_cast<unsigned char>(data[shown]);
      text += ' ';
      text += hex_digits[value >> hex_digit_bits];
      text += hex_digits[value & hex_digit_mask];
    }
    return text;
  }
  std::string text;
  text.reserve(data.size());
  for(char const byte : data) {
    if(byte == '\r') {
      text += "\\r";
    } else if(byte == '\n') {
      text += "\\n";
    } else {
      text += byte;
    }
  }
  return text;
}

[[nodiscard]] std::string cut(std::string line) {
  if(line.size() <= max_line) {
    return line;
  }
  line.resize(max_line - 1);
  line += "\xE2\x80\xA6"; // "…"
  return line;
}

class Tracer final : public Stream {
public:
  Tracer(std::unique_ptr<Stream> inner, std::function<void(std::string)> sink)
      : inner(std::move(inner)), sink(std::move(sink)), last_write(std::chrono::steady_clock::now()) {}

  [[nodiscard]] Result<void> write(std::string_view data) override {
    auto result = inner->write(data);
    if(result.has_value()) {
      last_write = std::chrono::steady_clock::now();
      report("> " + render(data));
    }
    return result;
  }

  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto result = inner->read_until(delimiter, timeout);
    if(result.has_value()) {
      auto const waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - last_write);
      report("< " + render(*result) + " (+" + std::to_string(waited.count()) + " ms)");
    }
    return result;
  }

  [[nodiscard]] std::string_view waiting() const override { return inner->waiting(); }
  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<Stream> inner;
  std::function<void(std::string)> sink;
  std::chrono::steady_clock::time_point last_write;

  void report(std::string line) {
    if(sink) {
      sink(cut(std::move(line)));
    }
  }
};

} // namespace

std::unique_ptr<Stream> traced(std::unique_ptr<Stream> inner, std::function<void(std::string)> sink) {
  return std::make_unique<Tracer>(std::move(inner), std::move(sink));
}

} // namespace rfbench::transport
