#include "rfbench/device/device.hpp"

#include <cctype>
#include <optional>

namespace rfbench::device {
namespace {

constexpr std::string_view hex_digits = "0123456789ABCDEF";

// nullopt when a % does not start a complete hex escape.
std::optional<std::string> percent_decode(std::string_view text) {
  if(text.find('%') == std::string_view::npos) {
    return std::string(text);
  }
  std::string out;
  out.reserve(text.size());
  for(std::size_t i = 0; i < text.size(); ++i) {
    if(text[i] != '%') {
      out += text[i];
      continue;
    }
    if(i + 2 >= text.size()) {
      return std::nullopt;
    }
    auto const high = hex_digits.find(static_cast<char>(std::toupper(static_cast<unsigned char>(text[i + 1]))));
    auto const low = hex_digits.find(static_cast<char>(std::toupper(static_cast<unsigned char>(text[i + 2]))));
    if(high == std::string_view::npos || low == std::string_view::npos) {
      return std::nullopt;
    }
    out += static_cast<char>((high * 16) + low);
    i += 2;
  }
  return out;
}

Error invalid(std::string message) { return Error{.code = Code::invalid_argument, .message = std::move(message), .id = ""}; }

} // namespace

std::string percent_encode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for(char const character : text) {
    if(std::string_view{"?&=%"}.contains(character)) {
      auto const byte = static_cast<unsigned char>(character);
      out += '%';
      out += hex_digits[byte / hex_digits.size()];
      out += hex_digits[byte % hex_digits.size()];
    } else {
      out += character;
    }
  }
  return out;
}

Result<Address> parse_address(std::string_view address) {
  auto const colon = address.find(':');
  if(colon == std::string_view::npos || colon == 0) {
    return std::unexpected(invalid("an address is <plugin>:<locator>[?<key>=<value>[&...]]: " + std::string(address)));
  }
  Address parsed;
  parsed.plugin = std::string(address.substr(0, colon));
  std::string_view rest = address.substr(colon + 1);
  std::string_view options;
  bool has_query = false;
  if(auto const question = rest.find('?'); question != std::string_view::npos) {
    has_query = true;
    options = rest.substr(question + 1);
    rest = rest.substr(0, question);
  }
  if(rest.empty() || (has_query && options.empty())) {
    return std::unexpected(invalid("an address is <plugin>:<locator>[?<key>=<value>[&...]]: " + std::string(address)));
  }
  auto const locator = percent_decode(rest);
  if(!locator) {
    return std::unexpected(invalid("the locator holds a malformed percent escape: " + std::string(address)));
  }
  parsed.locator = *locator;
  if(!options.empty()) {
    for(;;) { // an empty segment (double or trailing '&') is refused
      auto const ampersand = options.find('&');
      auto const option = options.substr(0, ampersand);
      auto const equals = option.find('=');
      if(option.empty() || equals == std::string_view::npos || equals == 0) {
        return std::unexpected(invalid("an option is <key>=<value>: " + std::string(option)));
      }
      // Keys are not encoded; decoding them is harmless.
      auto const key = percent_decode(option.substr(0, equals));
      auto const value = percent_decode(option.substr(equals + 1));
      if(!key || !value) {
        return std::unexpected(invalid("the option holds a malformed percent escape: " + std::string(option)));
      }
      parsed.options[*key] = *value;
      if(ampersand == std::string_view::npos) {
        break;
      }
      options = options.substr(ampersand + 1);
    }
  }
  return parsed;
}

Error to_device_error(transport::Error const &error) {
  auto const code = [&error] {
    switch(error.status) {
    case transport::Status::timeout:
      return Code::timeout;
    case transport::Status::disconnected:
      return Code::disconnected;
    case transport::Status::in_use:
      return Code::busy;
    case transport::Status::aborted:
      return Code::cancelled;
    case transport::Status::device:
      return Code::device_error;
    case transport::Status::failed:
      return Code::io_error;
    }
    return Code::io_error; // unreachable: every Status is listed
  }();
  return Error{.code = code, .message = error.message, .id = ""};
}

} // namespace rfbench::device
