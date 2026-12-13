// The address of a LibreVNA: one form, the USB serial (librevna.md §1).

#include "librevna_internal.hpp"

#include <algorithm>
#include <cctype>
#include <ranges>
#include <string>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

Result<LibreVnaLocator> parse_librevna_locator(std::string_view text) {
  if (text.empty()) {
    return std::unexpected{invalid_error("the serial is empty")};
  }
  if (text.find(':') != std::string_view::npos) {
    return std::unexpected{invalid_error("the locator '" + std::string{text} + "' has a ':': a LibreVNA is reached by its USB serial only")};
  }
  if (!std::ranges::all_of(text, [](unsigned char letter) { return std::isalnum(letter) != 0; })) {
    return std::unexpected{invalid_error("the serial '" + std::string{text} + "' must be letters and digits")};
  }
  return LibreVnaLocator{.serial = std::string{text}};
}

} // namespace rfbench::plugins::librevna