// The packet links: the USB link over libusb-1.0, the recorder and the replay of a recorded session and the trace
// wrapper of a log at Level::trace.

#include "link.hpp"
#include "librevna_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <libusb-1.0/libusb.h>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// The endpoints of the device (FW usb.c:8-10).
constexpr std::uint8_t endpoint_data_out = 0x01; // protocol data from the host
constexpr std::uint8_t endpoint_data_in = 0x81;  // protocol data from the device
constexpr std::uint8_t endpoint_log_in = 0x82;   // the ASCII debug log
constexpr int interface_number = 0;
constexpr int send_timeout_ms = 1000;  // a send is a blocking bulk transfer
constexpr int read_slice_ms = 20;      // the longest a single read of 0x81 waits
constexpr int log_timeout_ms = 1;      // the debug log is drained beside the data
constexpr std::size_t read_buffer_size = 1024; // the largest packet is 308 bytes; the buffer spans several
constexpr std::chrono::milliseconds stale_partial{250}; // a partial packet that has not grown for this long is dropped

constexpr std::string_view hex_digits = "0123456789abcdef";

[[nodiscard]] std::string to_hex(std::span<std::uint8_t const> data) {
  std::string text;
  text.reserve(data.size() * 2);
  for (std::uint8_t const byte : data) {
    text += hex_digits[byte >> 4U];
    text += hex_digits[byte & 0xFU]; // NOLINT(readability-magic-numbers): the low nibble of a byte
  }
  return text;
}

[[nodiscard]] std::optional<std::vector<std::uint8_t>> from_hex(std::string_view text) {
  if (text.size() % 2 != 0) {
    return std::nullopt;
  }
  std::vector<std::uint8_t> data;
  data.reserve(text.size() / 2);
  for (std::size_t index = 0; index < text.size(); index += 2) {
    auto const high = hex_digits.find(text[index]);
    auto const low = hex_digits.find(text[index + 1]);
    if (high == std::string_view::npos || low == std::string_view::npos) {
      return std::nullopt;
    }
    data.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(high) << 4U) | static_cast<unsigned>(low)));
  }
  return data;
}

// A libusb failure as a device error: a claim another program holds is busy, a device that is gone during a transfer is
// disconnected, any other failure an io_error with libusb_strerror in the message.
[[nodiscard]] Error usb_error(int code, std::string_view what) {
  Code device_code = Code::io_error;
  if (code == LIBUSB_ERROR_BUSY) {
    device_code = Code::busy;
  } else if (code == LIBUSB_ERROR_NO_DEVICE) {
    device_code = Code::disconnected;
  }
  std::string_view const hint = code == LIBUSB_ERROR_ACCESS ? " (this user may not open the USB device: a udev rule is missing)" : "";
  return Error{.code = device_code, .message = "librevna: " + std::string{what} + ": " + libusb_strerror(static_cast<libusb_error>(code)) + std::string{hint}, .id = ""};
}

// The LibreVNA on USB: interface 0 claimed, the bulk endpoints talked to. The destructor sends nothing; it releases the
// interface, closes the handle and ends the context.
class UsbLink final : public PacketLink {
public:
  UsbLink(libusb_context *context, libusb_device_handle *handle) : context{context}, handle{handle} {}
  UsbLink(UsbLink const &) = delete;
  UsbLink &operator=(UsbLink const &) = delete;
  UsbLink(UsbLink &&) = delete;
  UsbLink &operator=(UsbLink &&) = delete;
  ~UsbLink() override {
    libusb_release_interface(handle, interface_number);
    libusb_close(handle);
    libusb_exit(context);
  }

  [[nodiscard]] Result<void> send(Packet const &packet) override {
    auto wire = encode_packet(packet.type, packet.payload);
    if (!wire.has_value()) {
      return std::unexpected{wire.error()};
    }
    int transferred = 0;
    auto const wanted = static_cast<int>(wire->size());
    auto const done = libusb_bulk_transfer(handle, endpoint_data_out, wire->data(), wanted, &transferred, send_timeout_ms);
    if (done != 0 || transferred != wanted) {
      return std::unexpected{usb_error(done != 0 ? done : LIBUSB_ERROR_IO, "sending " + std::string{packet_name(packet.type)})};
    }
    return {};
  }

  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) override {
    auto const read = [this](std::span<std::uint8_t> buffer, int &transferred, unsigned int wait_ms) {
      return libusb_bulk_transfer(handle, endpoint_data_in, buffer.data(), static_cast<int>(buffer.size()), &transferred, wait_ms);
    };
    return receive_packet(decoder_, last_byte_, timeout, read, [this] { drain_log(); });
  }

  void discard_input() override { decoder_.discard(); }

private:
  libusb_context *context;
  libusb_device_handle *handle;
  PacketDecoder decoder_;
  SteadyTime last_byte_ = steady_now();

  // Reads and drops the debug log; its failures do not matter, the data endpoint reports the device.
  void drain_log() {
    std::array<std::uint8_t, 64> buffer{};
    int transferred = 0;
    std::ignore = libusb_bulk_transfer(handle, endpoint_log_in, buffer.data(), static_cast<int>(buffer.size()), &transferred, log_timeout_ms);
  }
};

// Appends every packet sent and received to the JSON Lines file, one line each, flushed so a crash loses nothing.
class PacketRecorder final : public PacketLink {
public:
  PacketRecorder(std::unique_ptr<PacketLink> inner, std::ofstream file) : inner{std::move(inner)}, file{std::move(file)} {}

  [[nodiscard]] Result<void> send(Packet const &packet) override {
    auto const result = inner->send(packet);
    if (result.has_value()) {
      if (auto const wire = encode_packet(packet.type, packet.payload); wire.has_value()) {
        append("tx", to_hex(*wire));
      }
    } else {
      append_failure(result.error());
    }
    return result;
  }

  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) override {
    auto const result = inner->receive(timeout);
    if (!result.has_value()) {
      append_failure(result.error());
    } else if (result->has_value()) {
      Packet const &packet = **result;
      if (auto const wire = encode_packet(packet.type, packet.payload); wire.has_value()) {
        append("rx", to_hex(*wire));
      }
    }
    return result;
  }

  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<PacketLink> inner;
  std::ofstream file;
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): the recording's zero point is fixed when it opens
  SteadyTime const start = steady_now();

  void append_failure(Error const &error) {
    if (error.code != Code::timeout) {
      append(error.code == Code::disconnected ? "eof" : "error", error.message);
    }
  }

  void append(std::string_view direction, std::string const &value) {
    double const seconds = std::chrono::duration<double>(steady_now() - start).count();
    // tx/rx carry the packet bytes as "hex"; eof and error carry their message as "data", the shape transport::record writes (stream.hpp:63).
    std::string const field = direction == "eof" || direction == "error" ? "data" : "hex";
    nlohmann::ordered_json line{{"t", std::round(seconds * 1e6) / 1e6}, {"dir", direction}};
    line[field] = value;
    file << line.dump() << '\n' << std::flush;
  }
};

// One event of a recording: a packet the plugin sent ("tx"), one the device sent ("rx"), a read that finds nothing
// ("quiet"), a link that is gone ("eof") or a failing call ("error").
enum class Kind : std::uint8_t { write, read, quiet, eof, error };

struct Event {
  Kind kind;
  std::string data; // the packet bytes as hex, or the message of an error
  std::size_t line;
};

// Serves a recording to the plugin that made it: a send must match the recording's next "tx" packet.
class ReplayLink final : public PacketLink {
public:
  explicit ReplayLink(std::vector<Event> events) : events{std::move(events)} {}

  [[nodiscard]] Result<void> send(Packet const &packet) override {
    if (auto const gone = ended(); gone.has_value()) {
      return std::unexpected{*gone};
    }
    auto const wire = encode_packet(packet.type, packet.payload);
    if (!wire.has_value()) {
      return std::unexpected{wire.error()};
    }
    if (next == events.size() || events[next].kind != Kind::write) {
      return std::unexpected{Error{.code = Code::io_error,
                                   .message = "replay: the plugin sent " + std::string{packet_name(packet.type)} + ", the recording has " +
                                              describe_next(),
                                   .id = ""}};
    }
    Event const &event = events[next];
    if (event.data != to_hex(*wire)) {
      return std::unexpected{Error{.code = Code::io_error,
                                   .message = "replay line " + std::to_string(event.line) + ": the plugin sent " + std::string{packet_name(packet.type)} +
                                              ", the recording has " + describe_next(),
                                   .id = ""}};
    }
    ++next;
    return {};
  }

  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) override {
    if (auto const gone = ended(); gone.has_value()) {
      return std::unexpected{*gone};
    }
    if (next == events.size() || events[next].kind != Kind::read) {
      std::this_thread::sleep_for(timeout); // a silent device
      if (next < events.size() && events[next].kind == Kind::quiet) {
        ++next; // the device is silent for this receive only
      }
      return std::nullopt;
    }
    Event const &event = events[next];
    auto const wire = from_hex(event.data);
    if (!wire.has_value()) {
      return std::unexpected{Error{.code = Code::io_error, .message = "replay line " + std::to_string(event.line) + ": not hexadecimal", .id = ""}};
    }
    PacketDecoder decoder;
    decoder.feed(*wire);
    auto packet = decoder.next_packet();
    if (!packet.has_value()) {
      return std::unexpected{Error{.code = Code::io_error, .message = "replay line " + std::to_string(event.line) + ": the bytes are no packet", .id = ""}};
    }
    ++next;
    return packet;
  }

  void discard_input() override {}

private:
  std::vector<Event> events;
  std::size_t next = 0;

  // The errors that stay: an eof or an error event answers every later call too.
  [[nodiscard]] std::optional<Error> ended() const {
    if (next == events.size()) {
      return std::nullopt;
    }
    Event const &event = events[next];
    if (event.kind == Kind::eof) {
      return Error{.code = Code::disconnected, .message = "replay: the recording ends with the device gone", .id = ""};
    }
    if (event.kind == Kind::error) {
      return Error{.code = Code::io_error, .message = event.data, .id = ""};
    }
    return std::nullopt;
  }

  [[nodiscard]] std::string describe_next() const {
    if (next == events.size()) {
      return "nothing more";
    }
    return std::string{events[next].kind == Kind::write ? "a send" : "a receive"} + " at line " + std::to_string(events[next].line);
  }
};

// Reports every packet to the log sink, one line each; the packets pass through unchanged.
class TracedLink final : public PacketLink {
public:
  TracedLink(std::unique_ptr<PacketLink> inner, std::function<void(std::string)> sink) : inner{std::move(inner)}, sink{std::move(sink)} {}

  [[nodiscard]] Result<void> send(Packet const &packet) override {
    auto const result = inner->send(packet);
    sink(line(">", packet));
    return result;
  }

  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) override {
    auto const result = inner->receive(timeout);
    if (result.has_value() && result->has_value()) {
      sink(line("<", **result));
    }
    return result;
  }

  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<PacketLink> inner;
  std::function<void(std::string)> sink;

  [[nodiscard]] static std::string line(std::string_view direction, Packet const &packet) {
    auto const wire = encode_packet(packet.type, packet.payload);
    std::string shown = wire.has_value() ? to_hex({wire->data(), std::min<std::size_t>(wire->size(), 16)}) : std::string{};
    if (wire.has_value() && wire->size() > 16) {
      shown += "…";
    }
    return std::string{direction} + " " + std::string{packet_name(packet.type)} + " (" + std::to_string(packet.payload.size()) + " bytes: " + shown +
           ")";
  }
};

// One recording line as an event.
[[nodiscard]] std::optional<Event> event_from_line(nlohmann::json const &json, std::size_t line) {
  std::string const direction = json.value("dir", "");
  std::optional<Kind> kind;
  std::string data;
  if (direction == "tx" || direction == "rx") {
    if (!json.contains("hex") || !json["hex"].is_string()) {
      return std::nullopt;
    }
    kind = direction == "tx" ? Kind::write : Kind::read;
    data = json["hex"].get<std::string>();
  } else if (direction == "quiet" || direction == "eof") {
    kind = direction == "quiet" ? Kind::quiet : Kind::eof;
  } else if (direction == "error") {
    kind = Kind::error;
    data = json.contains("data") && json["data"].is_string() ? json["data"].get<std::string>() : "error";
  }
  if (!kind.has_value()) {
    return std::nullopt;
  }
  return Event{.kind = *kind, .data = std::move(data), .line = line};
}

[[nodiscard]] std::unexpected<Error> unreadable(std::string message) {
  return std::unexpected{Error{.code = Code::io_error, .message = "librevna: " + std::move(message), .id = ""}};
}

} // namespace

Result<std::optional<Packet>> receive_packet(PacketDecoder &decoder, SteadyTime &last_byte, std::chrono::milliseconds timeout,
                                             BulkRead const &read, std::function<void()> const &after_read) {
  if (auto packet = decoder.next_packet()) {
    return packet; // the last bulk read held more than one packet
  }
  auto const deadline = steady_now() + timeout;
  while (true) {
    auto const now = steady_now();
    if (now >= deadline) {
      return std::nullopt;
    }
    // A partial packet that has not grown for a while is dropped: the FIFO reset can cut the stream mid-packet.
    if (!decoder.empty() && now - last_byte >= stale_partial) {
      decoder.discard();
    }
    auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    auto const wait_ms = static_cast<unsigned int>(std::min<std::int64_t>(read_slice_ms, std::max<std::int64_t>(1, left)));
    std::array<std::uint8_t, read_buffer_size> buffer{};
    int transferred = 0;
    auto const done = read(buffer, transferred, wait_ms);
    if (done != 0 && done != LIBUSB_ERROR_TIMEOUT) {
      return std::unexpected{usb_error(done, "receiving")};
    }
    // A timed out bulk transfer can still have moved bytes.
    if (transferred > 0) {
      last_byte = steady_now();
      decoder.feed({buffer.data(), static_cast<std::size_t>(transferred)});
      if (auto packet = decoder.next_packet()) {
        return packet;
      }
    }
    after_read();
  }
}

Result<std::unique_ptr<PacketLink>> open_usb_link(std::string const &serial) {
  libusb_context *context = nullptr;
  if (auto const init = libusb_init(&context); init != 0) {
    return std::unexpected{usb_error(init, "initialising libusb")};
  }
  libusb_device **devices = nullptr;
  auto const count = libusb_get_device_list(context, &devices);
  if (count < 0) {
    libusb_exit(context);
    return std::unexpected{usb_error(static_cast<int>(count), "listing the USB devices")};
  }
  std::optional<Error> first_failure;
  for (libusb_device *const *entry = devices; *entry != nullptr; ++entry) {
    libusb_device_descriptor descriptor{};
    if (libusb_get_device_descriptor(*entry, &descriptor) != 0 || descriptor.idVendor != usb_vendor_id || descriptor.idProduct != usb_product_id ||
        descriptor.iSerialNumber == 0) {
      continue;
    }
    libusb_device_handle *handle = nullptr;
    auto const opened = libusb_open(*entry, &handle);
    if (opened != 0) {
      if (!first_failure.has_value()) {
        first_failure = usb_error(opened, "opening the LibreVNA");
      }
      continue;
    }
    std::array<char, 64> text{};
    if (libusb_get_string_descriptor_ascii(handle, descriptor.iSerialNumber,
                                           // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the libusb signature takes unsigned char*
                                           reinterpret_cast<unsigned char *>(text.data()), static_cast<int>(text.size())) <= 0 ||
        std::string_view{text.data()} != serial) {
      libusb_close(handle);
      continue;
    }
    if (auto const claimed = libusb_claim_interface(handle, interface_number); claimed != 0) {
      libusb_close(handle);
      libusb_free_device_list(devices, 1);
      libusb_exit(context); // every other exit path releases the context; a failed claim must not leak it
      return std::unexpected{usb_error(claimed, "claiming the interface of the LibreVNA " + serial)};
    }
    libusb_free_device_list(devices, 1);
    return std::make_unique<UsbLink>(context, handle);
  }
  libusb_free_device_list(devices, 1);
  libusb_exit(context);
  if (first_failure.has_value()) {
    return std::unexpected{*first_failure};
  }
  return std::unexpected{Error{.code = Code::disconnected, .message = "librevna: no LibreVNA " + serial + " on USB", .id = ""}};
}

Result<std::unique_ptr<PacketLink>> record_packets(std::unique_ptr<PacketLink> inner, std::filesystem::path const &file) {
  std::ofstream out{file};
  out << nlohmann::json{{"rfbench_packet_recording", 1}}.dump() << '\n' << std::flush;
  if (!out) {
    return unreadable("cannot write the recording " + file.string());
  }
  return std::make_unique<PacketRecorder>(std::move(inner), std::move(out));
}

Result<std::unique_ptr<PacketLink>> replay_link(std::filesystem::path const &file) {
  std::ifstream input{file};
  if (!input) {
    return unreadable("cannot read the recording " + file.string());
  }
  std::vector<Event> events;
  std::string text;
  std::size_t line = 1;
  for (; std::getline(input, text); ++line) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object()) {
      return unreadable(file.string() + " line " + std::to_string(line) + ": not a JSON object");
    }
    if (line == 1) {
      if (json.value("rfbench_packet_recording", 0) != 1) {
        return unreadable(file.string() + " is no packet recording of this version");
      }
      continue;
    }
    auto event = event_from_line(json, line);
    if (!event.has_value()) {
      return unreadable(file.string() + " line " + std::to_string(line) + ": no dir tx or rx with hex, quiet, eof or error");
    }
    events.push_back(std::move(*event));
  }
  if (line == 1) {
    return unreadable(file.string() + " is empty");
  }
  return std::make_unique<ReplayLink>(std::move(events));
}

std::unique_ptr<PacketLink> traced_link(std::unique_ptr<PacketLink> inner, std::function<void(std::string)> sink) {
  return std::make_unique<TracedLink>(std::move(inner), std::move(sink));
}

} // namespace rfbench::plugins::librevna