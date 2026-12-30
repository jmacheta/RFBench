#include "esr_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <tuple>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr auto slice = std::chrono::milliseconds(10);
constexpr unsigned error_bits = 0x3CU; // of *ESR?: query, device, execution and command error
constexpr std::size_t float_bytes = 4;

struct BlockSize {
  std::size_t header = 0;
  std::size_t data = 0;
};

/** Nothing while the header is not whole. */
Result<std::optional<BlockSize>> block_size(std::string_view start) {
  auto const digit = [&start](std::size_t place) -> std::optional<std::size_t> {
    return start[place] >= '0' && start[place] <= '9' ? std::optional{static_cast<std::size_t>(start[place] - '0')} : std::nullopt;
  };
  if(start.size() < 2) {
    return std::optional<BlockSize>{};
  }
  auto const digits = digit(1);
  if(start[0] != '#' || !digits.has_value() || *digits == 0) {
    return fail(Code::device_error, "the reply is no block of data");
  }
  if(start.size() < 2 + *digits) {
    return std::optional<BlockSize>{};
  }
  BlockSize size{.header = 2 + *digits, .data = 0};
  for(auto const place : iota(std::size_t{2}, size.header)) {
    auto const next = digit(place);
    if(!next.has_value()) {
      return fail(Code::device_error, "the length of the block is no number");
    }
    size.data = (size.data * 10) + *next;
  }
  if(size.data > max_scan_points * float_bytes) {
    return fail(Code::device_error, std::format("the block of {} bytes is too long", size.data));
  }
  return std::optional{size};
}

} // namespace

Result<std::vector<float>> parse_esr_block(std::string_view block) {
  auto const size = block_size(block);
  if(!size.has_value()) {
    return std::unexpected(size.error());
  }
  if(!size->has_value() || block.size() < (*size)->header + (*size)->data || (*size)->data % float_bytes != 0) {
    return fail(Code::device_error, std::format("the block of {} bytes is not whole", block.size()));
  }
  std::string_view const data = block.substr((*size)->header, (*size)->data);
  std::vector<float> numbers(data.size() / float_bytes);
  static_assert(std::endian::native == std::endian::little, "the instrument sends little endian");
  if(!numbers.empty()) {
    std::memcpy(numbers.data(), data.data(), data.size());
  }
  return numbers;
}

Result<std::vector<double>> parse_esr_list(std::string_view reply) {
  std::vector<double> numbers;
  if(trim(reply).empty()) {
    return numbers;
  }
  for(auto const part : split(reply, ',')) {
    auto const number = parse_number(part);
    if(!number.has_value()) {
      return fail(Code::device_error, std::format("the list holds '{}', no number", part));
    }
    numbers.push_back(*number);
  }
  return numbers;
}

/** A refused query gets no reply, only an error in the queue, which is read after `refusal_wait`. */
Result<std::string> EsrDevice::ask(std::string_view query) {
  stream->discard_input();
  auto reply = scpi.write(query).and_then([this] { return scpi.read_reply(options.refusal_wait); });
  if(reply.has_value()) {
    return *std::move(reply);
  }
  if(reply.error().status != transport::Status::timeout) {
    return std::unexpected(to_device_error(reply.error()));
  }
  reply = scpi.write("SYST:ERR?").and_then([this] { return scpi.read_reply(options.reply_limit); });
  if(!reply.has_value()) {
    return std::unexpected(to_device_error(reply.error()));
  }
  if(!reply->contains(",\"")) { // a slow reply; that to SYST:ERR? follows it
    std::ignore = scpi.read_reply(options.reply_limit);
    return *std::move(reply);
  }
  std::ignore = scpi.check_errors(); // empties the queue
  return fail(Code::device_error, std::format("no reply to '{}': {}", query, *reply));
}

Result<void> EsrDevice::send(std::string_view command) {
  if(auto const sent = scpi.command(command); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  return {};
}

Result<std::vector<float>> EsrDevice::ask_block(std::string_view query) {
  stream->discard_input();
  if(auto const sent = scpi.write("FORM REAL,32;:" + std::string{query}); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  std::string block;
  auto deadline = std::chrono::steady_clock::now() + options.reply_limit;
  for(;;) {
    auto const stop = current == nullptr ? StopReason::none : current->stop_requested();
    if(stop == StopReason::close || stop == StopReason::cancel) {
      return fail(Code::cancelled, "the reading was ended");
    }
    auto part = stream->read_until("\n", slice); // a byte of the data may be a line end
    if(part.has_value()) {
      block += *part;
      deadline = std::chrono::steady_clock::now() + options.reply_limit;
      auto const size = block_size(block);
      if(!size.has_value()) {
        return std::unexpected(size.error());
      }
      if(size->has_value() && block.size() > (*size)->header + (*size)->data) {
        return parse_esr_block(block);
      }
    } else if(part.error().status != transport::Status::timeout) {
      return std::unexpected(to_device_error(part.error()));
    } else if(std::chrono::steady_clock::now() >= deadline) {
      if(auto const checked = scpi.check_errors(); !checked.has_value()) {
        return std::unexpected(to_device_error(checked.error()));
      }
      return fail(Code::timeout, std::format("no whole reply to {}", query));
    }
  }
}

Result<std::vector<double>> EsrDevice::ask_list(std::string_view query) {
  auto const reply = ask("FORM ASC;:" + std::string{query});
  return reply.has_value() ? parse_esr_list(*reply) : std::unexpected(reply.error());
}

/** Answers once every command before it has ended. */
Result<void> EsrDevice::wait_ready(std::chrono::milliseconds limit) {
  stream->discard_input();
  auto reply = scpi.write("*OPC?").and_then([&] { return scpi.read_reply(limit); });
  if(!reply.has_value()) {
    return std::unexpected(to_device_error(reply.error()));
  }
  if(auto const checked = scpi.check_errors(); !checked.has_value()) {
    return std::unexpected(to_device_error(checked.error()));
  }
  return {};
}

Result<bool> EsrDevice::measurement_ended() {
  auto const reply = ask("*ESR?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const number = parse_number(*reply);
  if(!number.has_value() || *number < 0 || *number > 255) { // NOLINT(readability-magic-numbers) one byte
    return fail(Code::device_error, std::format("it answers '{}' to *ESR?", *reply));
  }
  auto const bits = static_cast<unsigned>(*number);
  if((bits & error_bits) != 0) {
    if(auto const checked = scpi.check_errors(); !checked.has_value()) {
      return std::unexpected(to_device_error(checked.error()));
    }
    return fail(Code::device_error, std::format("the measurement failed (event status {})", bits));
  }
  return (bits & 1U) != 0;
}

} // namespace rfbench::plugins::esr
