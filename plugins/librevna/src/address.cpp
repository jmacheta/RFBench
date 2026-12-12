// The address of a LibreVNA, the identity of its GUI and the list of commands the plugin never sends (librevna.md §1, §2).

#include "librevna_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <string>
#include <string_view>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::uint16_t max_port = 65535;

Error invalid(std::string message) { return Error{.code = Code::invalid_argument, .message = "librevna: " + std::move(message), .id = ""}; }

bool is_alphanumeric(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, [](unsigned char letter) { return std::isalnum(letter) != 0; });
}

bool is_host_name(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, [](unsigned char letter) { return std::isalnum(letter) != 0 || letter == '.' || letter == '-'; });
}

// The list of librevna.md §2: reset, firmware update, manual hardware control, and what reads or writes files and preferences of the GUI. A
// prefix covers the long spelling of a word.
constexpr std::array<std::string_view, 9> forbidden_prefixes{"*RST",         "DEV:UPD",      "MAN:",         "DEV:SETUP:",    "VNA:CAL:SAVE",
                                                             "VNA:CAL:LOAD", "VNA:CAL:KIT",  "DEV:PREF",     "DEV:APPLYPREF"};

// The long spellings of the first word of a command, as the GUI accepts them.
std::string short_head(std::string head) {
  for (auto const &[long_word, short_word] : {std::pair{"DEVICE:", "DEV:"}, std::pair{"MANUAL:", "MAN:"}}) {
    if (head.starts_with(long_word)) {
      return short_word + head.substr(std::string_view{long_word}.size());
    }
  }
  return head;
}

} // namespace

Result<LibreVnaLocator> parse_librevna_locator(std::string_view text) {
  auto const colon = text.find(':');
  if (colon == std::string_view::npos) {
    if (!is_alphanumeric(text)) {
      return std::unexpected{invalid("the serial '" + std::string{text} + "' must be letters and digits")};
    }
    return LibreVnaLocator{.serial = std::string{text}, .host = "", .port = 0};
  }
  auto const host = text.substr(0, colon);
  auto const port_text = text.substr(colon + 1);
  if (!is_host_name(host)) {
    return std::unexpected{invalid("the host '" + std::string{host} + "' must be a host name or an IPv4 address")};
  }
  if (port_text.find(':') != std::string_view::npos) {
    return std::unexpected{invalid("the locator '" + std::string{text} + "' has more than one ':'")};
  }
  unsigned port = 0;
  auto const [end, error] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
  if (port_text.empty() || error != std::errc{} || end != port_text.data() + port_text.size() || port == 0 || port > max_port) {
    return std::unexpected{invalid("the port '" + std::string{port_text} + "' must be a decimal number from 1 to 65535")};
  }
  return LibreVnaLocator{.serial = "", .host = std::string{host}, .port = static_cast<std::uint16_t>(port)};
}

bool is_librevna_idn(std::string_view reply) {
  auto const parts = split_list(reply);
  return parts.size() == 4 && parts.at(0) == "LibreVNA" && parts.at(1) == "LibreVNA-GUI";
}

bool is_never_sent(std::string_view command) {
  auto const line = upper(trim(command));
  auto const head = short_head(line.substr(0, line.find(' ')));
  return std::ranges::any_of(forbidden_prefixes, [&](std::string_view prefix) { return head.starts_with(prefix); });
}

} // namespace rfbench::plugins::librevna
