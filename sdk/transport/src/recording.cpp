// The recording and replaying streams: the file is JSON Lines, a header and then one object per write ("tx"), read ("rx") or event of the
// device: "quiet" (one read finds nothing), "eof" (the port closes) and "error" (a call fails, with the message in "data").
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

namespace {

constexpr std::string_view header_key = "rfbench_serial_recording";
constexpr int format_version = 1;
constexpr std::size_t shown_size = 80;
constexpr std::string_view hex_digits = "0123456789abcdef";
// One hexadecimal digit is 4 bits of a byte.
constexpr std::uint32_t hex_digit_bits = 4;
constexpr std::uint32_t hex_digit_mask = 0xFU;

/**
 * Quotes bytes for a message: escaped, cut at a length that fits a line.
 *
 * @param data the bytes
 *
 * @return the JSON string of them, with invalid UTF-8 replaced
 */
[[nodiscard]] std::string quote_text(std::string_view data) {
  bool const cut = data.size() > shown_size;
  std::string const text = nlohmann::json(std::string{data.substr(0, shown_size)}).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  return cut ? text + "..." : text;
}

/**
 * Writes bytes as a hexadecimal string.
 *
 * @param data the bytes
 *
 * @return two digits per byte
 */
[[nodiscard]] std::string to_hex(std::string_view data) {
  std::string text;
  for(char const byte : data) {
    text += hex_digits[static_cast<unsigned char>(byte) >> hex_digit_bits];
    text += hex_digits[static_cast<unsigned char>(byte) & hex_digit_mask];
  }
  return text;
}

/**
 * Reads bytes from a hexadecimal string.
 *
 * @param text two digits per byte
 *
 * @return the bytes, or nothing when the text is not hexadecimal
 */
[[nodiscard]] std::optional<std::string> from_hex(std::string_view text) {
  if(text.size() % 2 != 0) {
    return std::nullopt;
  }
  std::string data;
  for(std::size_t index = 0; index < text.size(); index += 2) {
    auto const high = hex_digits.find(text[index]);
    auto const low = hex_digits.find(text[index + 1]);
    if(high == std::string_view::npos || low == std::string_view::npos) {
      return std::nullopt;
    }
    data += static_cast<char>((high << hex_digit_bits) | low);
  }
  return data;
}

// Passes every call to the stream it wraps and appends what succeeded to the file.
class Recorder final : public Stream {
public:
  Recorder(std::unique_ptr<Stream> inner, std::ofstream file) : inner{std::move(inner)}, file{std::move(file)} {}

  [[nodiscard]] Result<void> write(std::string_view data) override {
    auto result = inner->write(data);
    if(result.has_value()) {
      append("tx", data);
    } else {
      append_failure(result.error());
    }
    return result;
  }

  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto result = inner->read_until(delimiter, timeout);
    if(result.has_value()) {
      append("rx", *result);
    } else {
      append_failure(result.error());
    }
    return result;
  }

  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<Stream> inner;
  std::ofstream file;
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): the recording's zero point is fixed when it opens and never moves again
  std::chrono::steady_clock::time_point const start = std::chrono::steady_clock::now();

  /**
   * Appends the event of a failure, unless it is a timeout.
   *
   * @param error what the stream reported
   */
  void append_failure(Error const &error) {
    if(error.status != Status::timeout) {
      append(error.status == Status::disconnected ? "eof" : "error", error.message);
    }
  }

  /**
   * Appends one line and flushes it, so that a crash loses nothing.
   *
   * @param direction "tx", "rx", "eof" or "error"
   * @param data the bytes
   */
  void append(std::string_view direction, std::string_view data) {
    double const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    nlohmann::ordered_json line{{"t", std::round(seconds * 1e6) / 1e6}, {"dir", direction}, {"data", std::string{data}}};
    std::string text;
    try {
      text = line.dump();
    } catch(nlohmann::json::type_error const &) { // not UTF-8
      line.erase("data");
      line["hex"] = to_hex(data);
      text = line.dump();
    }
    file << text << '\n' << std::flush;
  }
};

// What a recording has at a point: the driver's write, the device's reply, a read that finds nothing, a closed port, a failing call.
enum class Kind : std::uint8_t { write, read, quiet, eof, error };

// One event of a recording.
struct Event {
  Kind kind;
  std::string data;
  std::size_t line;
};

// Serves a recording to the driver that made it.
class Replay final : public Stream {
public:
  explicit Replay(std::vector<Event> events) : events{std::move(events)} {}

  [[nodiscard]] Result<void> write(std::string_view data) override {
    if(auto const gone = ended(); gone.has_value()) {
      return std::unexpected{*gone};
    }
    if(next == events.size() || events[next].kind != Kind::write) {
      return std::unexpected{
          Error{.status = Status::failed, .message = "replay: the driver sent " + quote_text(data) + " where the recording has " + describe_next()}};
    }
    Event const &event = events[next];
    if(event.data != data) {
      return std::unexpected{Error{.status = Status::failed,
                                   .message = "replay line " + std::to_string(event.line) + ": the driver sent " + quote_text(data) +
                                              ", the recording has " + quote_text(event.data)}};
    }
    ++next;
    return {};
  }

  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(auto const gone = ended(); gone.has_value()) {
      return std::unexpected{*gone};
    }
    if(next == events.size() || events[next].kind == Kind::write || events[next].kind == Kind::quiet) {
      std::this_thread::sleep_for(timeout); // a silent device
      auto error = Error{.status = Status::timeout, .message = "replay: no reply, the recording has " + describe_next()};
      if(next < events.size() && events[next].kind == Kind::quiet) {
        ++next; // the device is silent for this read only
      }
      return std::unexpected{std::move(error)};
    }
    Event const &event = events[next];
    if(!event.data.ends_with(delimiter)) {
      return std::unexpected{Error{.status = Status::failed,
                                   .message = "replay line " + std::to_string(event.line) + ": the driver waits for " + quote_text(delimiter) +
                                              ", the recording has " + quote_text(event.data)}};
    }
    ++next;
    return event.data;
  }

  void discard_input() override {}

private:
  std::vector<Event> events;
  std::size_t next = 0;

  /**
   * Tells what a call finds when the recording is at an end or a failure: these events stay, so every later call finds them too.
   *
   * @return the error, or nothing when the recording goes on
   */
  [[nodiscard]] std::optional<Error> ended() const {
    if(next == events.size()) {
      return std::nullopt;
    }
    Event const &event = events[next];
    if(event.kind == Kind::eof) {
      return Error{.status = Status::disconnected, .message = "replay: the recording ends with the port closed"};
    }
    if(event.kind == Kind::error) {
      return Error{.status = Status::failed, .message = event.data};
    }
    return std::nullopt;
  }

  /**
   * Describes the event that the driver's next call must match.
   *
   * @return the text for a message
   */
  [[nodiscard]] std::string describe_next() const {
    if(next == events.size()) {
      return "nothing more";
    }
    return std::string{events[next].kind == Kind::write ? "a write of " : "a reply of "} + quote_text(events[next].data) + " at line " +
           std::to_string(events[next].line);
  }
};

/**
 * Makes an error of a recording that cannot be read.
 *
 * @param message what is wrong
 *
 * @return the error
 */
[[nodiscard]] std::unexpected<Error> unreadable(std::string message) {
  return std::unexpected{Error{.status = Status::failed, .message = std::move(message)}};
}

/**
 * Decodes one recording line into its event: the data or hex of a tx or rx line, the fixed data of quiet, eof or error.
 *
 * @param json the parsed line
 * @param line the line's number, which the event carries
 *
 * @return the event, or nothing when the dir is none of those
 */
[[nodiscard]] std::optional<Event> event_from_line(nlohmann::json const &json, std::size_t line) {
  std::string const direction = json.value("dir", "");
  std::optional<std::string> data;
  if(json.contains("data") && json["data"].is_string()) {
    data = json["data"].get<std::string>();
  } else if(json.contains("hex") && json["hex"].is_string()) {
    data = from_hex(json["hex"].get<std::string>());
  }
  std::optional<Kind> kind;
  if((direction == "tx" || direction == "rx") && data.has_value()) {
    kind = direction == "tx" ? Kind::write : Kind::read;
  } else if(direction == "quiet" || direction == "eof") {
    kind = direction == "quiet" ? Kind::quiet : Kind::eof;
    data = "";
  } else if(direction == "error") {
    kind = Kind::error;
    data = data.value_or("error");
  }
  if(!kind.has_value() || !data.has_value()) { // every kind above sets its data; the check keeps the read visible
    return std::nullopt;
  }
  return Event{.kind = *kind, .data = std::move(*data), .line = line};
}

} // namespace

Result<std::unique_ptr<Stream>> record(std::unique_ptr<Stream> inner, std::filesystem::path const &file) {
  std::ofstream out{file};
  out << nlohmann::json{{header_key, format_version}}.dump() << '\n' << std::flush;
  if(!out) {
    return unreadable("cannot write the recording " + file.string());
  }
  return std::make_unique<Recorder>(std::move(inner), std::move(out));
}

Result<std::unique_ptr<Stream>> replay(std::filesystem::path const &file) {
  std::ifstream input{file};
  if(!input) {
    return unreadable("cannot read the recording " + file.string());
  }
  std::vector<Event> events;
  std::string text;
  std::size_t line = 1;
  for(; std::getline(input, text); ++line) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(!json.is_object()) {
      return unreadable(file.string() + " line " + std::to_string(line) + ": not a JSON object");
    }
    if(line == 1) {
      if(json.value(std::string{header_key}, 0) != format_version) {
        return unreadable(file.string() + " is no serial recording of this version");
      }
      continue;
    }
    auto event = event_from_line(json, line);
    if(!event.has_value()) {
      return unreadable(file.string() + " line " + std::to_string(line) + ": no dir tx or rx with data or hex, quiet, eof or error");
    }
    events.push_back(std::move(*event));
  }
  if(line == 1) {
    return unreadable(file.string() + " is empty");
  }
  return std::make_unique<Replay>(std::move(events));
}

} // namespace rfbench::transport
