#include "siglent_internal.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

Result<SiglentIdentity> parse_siglent_identity(std::string_view reply) {
  constexpr std::size_t fields = 4;
  constexpr std::size_t digits_at = 3;
  auto const parts = split(reply, ',');
  if(parts.size() >= fields) {
    std::string maker{parts[0]};
    std::ranges::transform(maker, maker.begin(), [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
    std::string_view const model = parts[1];
    bool const known = model.starts_with("SSA3") || model.starts_with("SVA1");
    auto const number = model.size() >= digits_at + 4 ? parse_number(model.substr(digits_at + 2, 2)).value_or(0) : 0;
    if(maker.starts_with("siglent") && known && number > 0) { // SSA3032X: 3.2 GHz
      constexpr double step_hz = 100e6;
      return SiglentIdentity{
          .model = std::string{model}, .serial = std::string{parts[2]}, .firmware = std::string{parts[3]}, .max_frequency_hz = number * step_hz};
    }
  }
  return fail(Code::unsupported, std::format("this is no Siglent SSA3000X or SVA1000X: it answers '{}' to *IDN?", reply));
}

Result<std::vector<float>> parse_siglent_trace(std::string_view reply) {
  std::vector<float> numbers;
  reply = trim(reply);
  if(reply.ends_with(',')) {
    reply.remove_suffix(1);
  }
  for(auto const part : split(reply, ',')) {
    auto const number = parse_number(part);
    if(!number.has_value()) {
      return fail(Code::device_error, std::format("the trace holds '{}', no number", part));
    }
    numbers.push_back(static_cast<float>(*number));
  }
  return numbers.empty() ? fail(Code::device_error, "the trace is empty") : Result<std::vector<float>>{std::move(numbers)};
}

/** Some firmware greets before the first reply. */
Result<void> SiglentDevice::identify() {
  constexpr int lines = 3;
  if(auto const sent = scpi.write("*IDN?"); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  Result<SiglentIdentity> found = fail(Code::timeout, "no reply to *IDN?");
  for([[maybe_unused]] int const line : iota(0, lines)) {
    auto reply = scpi.read_reply(line == 0 ? options.reply_limit : options.refusal_wait);
    if(!reply.has_value()) {
      return line == 0 ? std::unexpected(to_device_error(reply.error())) : std::unexpected(found.error());
    }
    found = parse_siglent_identity(trim(*reply));
    if(found.has_value()) {
      identity = *std::move(found);
      identity_reply = *std::move(reply);
      return {};
    }
  }
  return std::unexpected(found.error());
}

Result<std::optional<std::string>> SiglentDevice::settle(std::chrono::milliseconds limit) {
  auto const deadline = std::chrono::steady_clock::now() + limit;
  if(auto const sent = scpi.write("*IDN?"); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  ++identities_due;
  std::optional<std::string> late;
  bool answered = false;
  for(;;) {
    auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    // after one identity the others follow at once, or their question was lost
    auto reply = scpi.read_reply(answered ? options.refusal_wait : std::max(left, std::chrono::milliseconds{0}));
    bool const no_more = answered && !reply.has_value() && reply.error().status == transport::Status::timeout;
    if(!reply.has_value() && !no_more) {
      unsettled = true;
      return std::unexpected(to_device_error(reply.error()));
    }
    if(!reply.has_value() || (*reply == identity_reply && --identities_due == 0)) {
      identities_due = 0;
      unsettled = false;
      return late;
    }
    if(*reply == identity_reply) {
      answered = true;
    } else {
      late = *std::move(reply);
    }
  }
}

Result<std::optional<std::string>> SiglentDevice::try_ask(std::string_view query) {
  if(unsettled) {
    if(auto const settled = settle(options.settle_limit); !settled.has_value()) {
      return std::unexpected(settled.error());
    }
  }
  stream->discard_input();
  auto reply = scpi.write(query).and_then([this] { return scpi.read_reply(options.refusal_wait); });
  if(reply.has_value()) {
    return std::optional{*std::move(reply)};
  }
  if(reply.error().status != transport::Status::timeout) {
    return std::unexpected(to_device_error(reply.error()));
  }
  auto late = settle(options.reply_limit);
  if(late.has_value() && !late->has_value()) { // the refusal must not fail the next command
    if(auto const checked = unsettle_on_timeout(scpi.check_errors());
       !checked.has_value() && checked.error().status != transport::Status::device) {
      return std::unexpected(to_device_error(checked.error()));
    }
  }
  return late;
}

Result<std::string> SiglentDevice::ask(std::string_view query) {
  auto reply = try_ask(query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  return reply->has_value() ? Result<std::string>{**std::move(reply)} : fail(Code::device_error, std::format("no reply to '{}'", query));
}

Result<void> SiglentDevice::send(std::string_view command) {
  if(unsettled) {
    if(auto const settled = settle(options.settle_limit); !settled.has_value()) {
      return std::unexpected(settled.error());
    }
  }
  auto const sent = unsettle_on_timeout(scpi.command(command));
  return sent.has_value() ? Result<void>{} : std::unexpected(to_device_error(sent.error()));
}

transport::Result<void> SiglentDevice::unsettle_on_timeout(transport::Result<void> checked) {
  if(!checked.has_value() && checked.error().status == transport::Status::timeout) {
    unsettled = true;
  }
  return checked;
}

} // namespace rfbench::plugins::siglent
